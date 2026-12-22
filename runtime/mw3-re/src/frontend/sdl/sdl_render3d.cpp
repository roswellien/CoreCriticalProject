#include <string>
#include "frontend/sdl/sdl_render3d.h"
#include "frontend/sdl/editor_imgui.h"
#include "frontend/sdl/sdl_child.h"
#include "platform/mipmaps.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#if defined(__APPLE__)
#include <mach/mach.h>
#endif
#include <cstring>
#include <stdexcept>
#include <limits>  // Ours (#781): checked PNG transfer sizes

namespace sdlfe {
namespace {

// Screen pixels in, as Direct3D's pre-transformed vertices: clip w = 1 / rhw
// keeps UVs perspective-correct, depth is sz (reversed: nearer is larger).
const char* kShaders = R"(
#include <metal_stdlib>
using namespace metal;
struct In {
  float4 xyzrhw [[attribute(0)]];
  float4 diffuse [[attribute(1)]];
  float4 specular [[attribute(2)]];
  float2 uv [[attribute(3)]];
};
struct Out { float4 pos [[position]]; float4 diffuse; float4 specular; float2 uv; };
struct V { float4 viewport; };
vertex Out vs(In in [[stage_in]], constant V& v [[buffer(0)]]) {
  Out o;
  float w = in.xyzrhw.w > 0.0 ? 1.0 / in.xyzrhw.w : 1.0;
  float x = (in.xyzrhw.x - v.viewport.x) / v.viewport.z * 2.0 - 1.0;
  float y = 1.0 - (in.xyzrhw.y - v.viewport.y) / v.viewport.w * 2.0;
  o.pos = float4(x * w, y * w, in.xyzrhw.z * w, w);
  o.diffuse = in.diffuse.zyxw;     // ARGB in memory is B, G, R, A
  o.specular = in.specular.zyxw;
  o.uv = in.uv;
  return o;
}
// fog.w the textures' level bias; opts.x fog on, opts.y alpha modulate, opts.z sharp sampling enabled
struct F { float4 fog; float4 opts; };
float4 finish(float4 c, Out in, constant F& f) {
  if (f.opts.x > 0.5) c.rgb = mix(f.fog.rgb, c.rgb, in.specular.a);
  return c;
}
// Sharp bilinear: each texel flat but for one frame pixel's blend at its
// edges, so a whole scale is exactly nearest and a fractional one stays
// crisp. The texels are premultiplied, so a key's clear texel blends no black.
float4 sample_sharp(texture2d<float> t, sampler s, float2 uv) {
  float2 size = float2(t.get_width(), t.get_height());
  float2 scale = max(float2(1.0), 1.0 / max(fwidth(uv) * size, float2(0.000001)));
  float2 texel = uv * size, base = floor(texel), d = texel - base - 0.5;
  float2 r = 0.5 - 0.5 / scale;
  float4 c = t.sample(s, (base + (d - clamp(d, -r, r)) * scale + 0.5) / size);
  return c.a > 0.0 ? float4(c.rgb / c.a, c.a) : c;
}
fragment float4 fs_tex(Out in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]],
                       constant F& f [[buffer(0)]]) {
  float4 tex = f.opts.z > 0.0 ? sample_sharp(t, s, in.uv) : t.sample(s, in.uv, bias(f.fog.w));
  float4 c = float4(tex.rgb * in.diffuse.rgb, f.opts.y > 0.5 ? tex.a * in.diffuse.a : tex.a);
  return finish(c, in, f);
}
fragment float4 fs_flat(Out in [[stage_in]], constant F& f [[buffer(0)]]) {
  return finish(in.diffuse, in, f);
}
)";

uint32_t key_of(const platform::DrawState& s, bool textured) {
  return textured | s.blend << 1 | s.multiply << 2 | s.depth_write << 3 |
         s.depth_always << 4 | s.wireframe << 5 | s.additive << 6 | s.brighten << 7 |
         s.subtract << 8;
}

bool same(const platform::DrawState& a, const platform::DrawState& b) {
  return a.texture == b.texture && a.address_u == b.address_u &&
         a.address_v == b.address_v && a.blend == b.blend &&
         a.multiply == b.multiply && a.additive == b.additive && a.brighten == b.brighten &&
         a.subtract == b.subtract && a.depth_write == b.depth_write &&
         a.depth_always == b.depth_always &&
         a.alpha_modulate == b.alpha_modulate && a.fog == b.fog &&
         a.wireframe == b.wireframe && a.sharp == b.sharp && a.filter == b.filter;
}

#if defined(MW3_HAVE_DXIL)
#include "fs_flat.h"  // sdl_render3d.hlsl, by dxc (CMakeLists.txt)
#include "fs_tex.h"
#include "vs.h"
#endif
#if defined(MW3_HAVE_SPIRV)
#include "spv_fs_flat.h"  // sdl_render3d.glsl, by glslangValidator (CMakeLists.txt)
#include "spv_fs_tex.h"
#include "spv_vs.h"
#endif

SDL_GPUShader* make_shader(SDL_GPUDevice* dev, const char* entry, SDL_GPUShaderStage stage, int samplers) {
  SDL_GPUShaderCreateInfo info{};
#if defined(MW3_HAVE_DXIL)
  if (SDL_GetGPUShaderFormats(dev) & SDL_GPU_SHADERFORMAT_DXIL) {
    const std::string e = entry;
    const auto set = [&](const unsigned char* code, size_t n) { info.code = code, info.code_size = n; };
    if (e == "vs") set(kDxil_vs, sizeof kDxil_vs);
    else if (e == "fs_tex") set(kDxil_fs_tex, sizeof kDxil_fs_tex);
    else set(kDxil_fs_flat, sizeof kDxil_fs_flat);
    info.entrypoint = entry;
    info.format = SDL_GPU_SHADERFORMAT_DXIL;
  } else
#endif
#if defined(MW3_HAVE_SPIRV)
  if (SDL_GetGPUShaderFormats(dev) & SDL_GPU_SHADERFORMAT_SPIRV) {
    const std::string e = entry;
    const auto set = [&](const uint32_t* code, size_t n) { info.code = reinterpret_cast<const Uint8*>(code), info.code_size = n; };
    if (e == "vs") set(kSpv_vs, sizeof kSpv_vs);
    else if (e == "fs_tex") set(kSpv_fs_tex, sizeof kSpv_fs_tex);
    else set(kSpv_fs_flat, sizeof kSpv_fs_flat);
    info.entrypoint = "main";
    info.format = SDL_GPU_SHADERFORMAT_SPIRV;
  } else
#endif
  {
    info.code = reinterpret_cast<const Uint8*>(kShaders);
    info.code_size = std::strlen(kShaders);
    info.entrypoint = entry;
    info.format = SDL_GPU_SHADERFORMAT_MSL;
  }
  info.stage = stage;
  info.num_samplers = samplers;
  info.num_uniform_buffers = 1;
  return SDL_CreateGPUShader(dev, &info);
}

}  // namespace

SdlRender3D::SdlRender3D(SDL_GPUDevice* device, SDL_Window* window) : dev_(device), window_(window) {
  color_format_ = SDL_GetGPUSwapchainTextureFormat(dev_, window_);
  vs_ = make_shader(dev_, "vs", SDL_GPU_SHADERSTAGE_VERTEX, 0);
  fs_tex_ = make_shader(dev_, "fs_tex", SDL_GPU_SHADERSTAGE_FRAGMENT, 1);
  fs_flat_ = make_shader(dev_, "fs_flat", SDL_GPU_SHADERSTAGE_FRAGMENT, 0);
  ok_ = vs_ && fs_tex_ && fs_flat_;
  if (!ok_) std::fprintf(stderr, "SdlRender3D shaders: %s\n", SDL_GetError());
  if (SDL_GPUCommandBuffer* cmd = ok_ ? SDL_AcquireGPUCommandBuffer(dev_) : nullptr) {
    alive_fence_ = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (alive_fence_) SDL_WaitForGPUFences(dev_, true, &alive_fence_, 1);
  }
}

// FIX (A), BT-53 (docs/fixes.md): the device probe, before each command buffer that pushes uniforms.
bool SdlRender3D::alive() {
  if (lost_) return false;
  if (alive_fence_ && !query_fence(dev_, alive_fence_)) lose("the device probe");
  return !lost_;
}

void SdlRender3D::lose(const char* seen) {
  lost_ = true;
  SDL_ClearError();  // an empty submit's error carries D3D12's removed reason (docs/fixes.md)
  if (SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev_)) SDL_SubmitGPUCommandBuffer(cmd);
  const char* e = SDL_GetError();
  const std::string reason = e && *e ? e : "no reason given";
  std::printf("mw3: GPU: the graphics device stopped (seen at %s): %s\n", seen, reason.c_str());
  std::fflush(stdout);
  if (on_gpu_lost) on_gpu_lost(reason);
}

void SdlRender3D::submit(SDL_GPUCommandBuffer* cmd) {
  if (SDL_SubmitGPUCommandBuffer(cmd) || lost_) return;
  std::printf("mw3: GPU: a submit failed: %s\n", SDL_GetError());
  alive();
}

void SdlRender3D::attach_editor(EditorUiSource* source) {
  if (SDL_GetCurrentThreadID() != editor_thread_)
    throw std::logic_error("SDL editor attachment requires its producer thread");
  editor_source_ = source;
}

void SdlRender3D::detach_editor() { attach_editor(nullptr); }

SdlRender3D::~SdlRender3D() {
  flush_uploads();
  if (last_frame_) SDL_WaitForGPUFences(dev_, true, &last_frame_, 1), SDL_ReleaseGPUFence(dev_, last_frame_);
  if (alive_fence_) SDL_ReleaseGPUFence(dev_, alive_fence_);
  for (auto& [k, p] : pipelines_) SDL_ReleaseGPUGraphicsPipeline(dev_, p);
  for (auto& [k, s] : samplers_) SDL_ReleaseGPUSampler(dev_, s);
  for (SDL_GPUTexture* t : textures_)
    if (t) SDL_ReleaseGPUTexture(dev_, t);
  if (depth_) SDL_ReleaseGPUTexture(dev_, depth_);
  if (vbuf_) SDL_ReleaseGPUBuffer(dev_, vbuf_);
  for (Staging* s : {&tex_staging_, &vert_staging_})
    if (s->buf) SDL_ReleaseGPUTransferBuffer(dev_, s->buf);
  if (frame_) SDL_ReleaseGPUTexture(dev_, frame_);
  if (layer_tex_) SDL_ReleaseGPUTexture(dev_, layer_tex_);
  if (layer_staging_) SDL_ReleaseGPUTransferBuffer(dev_, layer_staging_);
  if (layer_vbuf_) SDL_ReleaseGPUBuffer(dev_, layer_vbuf_);
  if (layer_pipeline_) SDL_ReleaseGPUGraphicsPipeline(dev_, layer_pipeline_);
  if (layer_sampler_) SDL_ReleaseGPUSampler(dev_, layer_sampler_);
  for (SDL_GPUShader* s : {vs_, fs_tex_, fs_flat_})
    if (s) SDL_ReleaseGPUShader(dev_, s);
}

SDL_GPUGraphicsPipeline* SdlRender3D::pipeline(const platform::DrawState& s, bool textured) {
  const uint32_t key = key_of(s, textured);
  auto it = pipelines_.find(key);
  if (it != pipelines_.end()) return it->second;
  SDL_GPUVertexBufferDescription vb{};
  vb.slot = 0, vb.pitch = sizeof(platform::TLVertex), vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
  SDL_GPUVertexAttribute attrs[4] = {
      {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(platform::TLVertex, sx)},
      {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(platform::TLVertex, diffuse)},
      {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(platform::TLVertex, specular)},
      {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(platform::TLVertex, tu)}};
  SDL_GPUColorTargetDescription ct{};
  ct.format = color_format_;
  if (s.blend || s.multiply) {
    ct.blend_state.enable_blend = true;
    ct.blend_state.color_blend_op = ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    if (s.multiply) {  // SRCBLEND ZERO, DESTBLEND SRCCOLOR
      ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
      ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_COLOR;
    } else if (s.brighten) {  // DESTCOLOR, ONE: destination * (1 + source)
      ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_DST_COLOR;
      ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    } else if (s.subtract) {  // ONE, ONE, reverse subtract: destination - source
      ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
      ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    } else if (s.additive) {  // ONE, ONE
      ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
      ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    } else {                  // SRCALPHA, INVSRCALPHA
      ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
      ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    }
    ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
  }
  SDL_GPUGraphicsPipelineCreateInfo info{};
  info.vertex_shader = vs_, info.fragment_shader = textured ? fs_tex_ : fs_flat_;
  info.vertex_input_state.vertex_buffer_descriptions = &vb;
  info.vertex_input_state.num_vertex_buffers = 1;
  info.vertex_input_state.vertex_attributes = attrs;
  info.vertex_input_state.num_vertex_attributes = 4;
  info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
  info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;  // CULLMODE NONE: the game culls (0x0057a900)
  info.rasterizer_state.fill_mode = s.wireframe ? SDL_GPU_FILLMODE_LINE : SDL_GPU_FILLMODE_FILL;
  info.depth_stencil_state.enable_depth_test = true;
  info.depth_stencil_state.enable_depth_write = s.depth_write;
  info.depth_stencil_state.compare_op = s.depth_always ? SDL_GPU_COMPAREOP_ALWAYS : SDL_GPU_COMPAREOP_GREATER_OR_EQUAL;
  info.target_info.color_target_descriptions = &ct;
  info.target_info.num_color_targets = 1;
  info.target_info.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
  info.target_info.has_depth_stencil_target = true;
  SDL_GPUGraphicsPipeline* p = SDL_CreateGPUGraphicsPipeline(dev_, &info);
  if (!p) std::fprintf(stderr, "SdlRender3D pipeline: %s\n", SDL_GetError());
  pipelines_[key] = p;
  return p;
}

SDL_GPUSampler* SdlRender3D::sampler(uint8_t u, uint8_t v, bool nearest) {
  const uint32_t key = u << 8 | v | (nearest ? 1u << 16 : 0u);
  auto it = samplers_.find(key);
  if (it != samplers_.end()) return it->second;
  auto mode = [](uint8_t m) { return m == 3 ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT; };
  SDL_GPUSamplerCreateInfo si{};
  // TEXTUREMAG/MIN LINEAR, or nearest where the draw asks for it (TextureFilter::kNearest).
  si.min_filter = si.mag_filter = nearest ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;
  // Ours: between the levels too (trilinear), where the original's textures had one (docs/render.md, Mipmaps).
  si.mipmap_mode = nearest ? SDL_GPU_SAMPLERMIPMAPMODE_NEAREST : SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
  si.min_lod = 0.0f, si.max_lod = 1000.0f;
  // Not original: anisotropic filtering (the original sampled LINEAR only); keeps ground seen at a slant sharp.
  // Left off for a nearest draw, whose texels must stay whole.
  si.enable_anisotropy = !nearest, si.max_anisotropy = 8.0f;
  si.address_mode_u = mode(u), si.address_mode_v = mode(v), si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
  SDL_GPUSampler* s = SDL_CreateGPUSampler(dev_, &si);
  samplers_[key] = s;
  return s;
}

int32_t SdlRender3D::create_texture(int width, int height, const uint8_t* rgba, uint8_t) {
  return make_texture(width, height, rgba, true);
}

int32_t SdlRender3D::create_screen_texture(int width, int height, const uint8_t* rgba) {
  return make_texture(width, height, rgba, false);
}

int32_t SdlRender3D::make_texture(int width, int height, const uint8_t* rgba, bool mips) {
  int levels = 1;
  for (int w = width, h = height; mips && (w > 1 || h > 1); w = std::max(1, w / 2), h = std::max(1, h / 2)) ++levels;
  SDL_GPUTextureCreateInfo ti{};
  ti.type = SDL_GPU_TEXTURETYPE_2D, ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
  ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
  ti.width = width, ti.height = height, ti.layer_count_or_depth = 1, ti.num_levels = static_cast<Uint32>(levels);
  SDL_GPUTexture* t = SDL_CreateGPUTexture(dev_, &ti);
  if (!t) return -1;
  // A texture whose pixels never reached the GPU must not get a handle: the caller would show
  // uninitialised memory instead of choosing its CPU fallback.
  if (!upload(t, width, height, rgba, levels > 1)) {
    SDL_ReleaseGPUTexture(dev_, t);
    return -1;
  }
  textures_.push_back(t);
  mipped_.push_back(levels > 1);
  tex_bytes_.push_back(static_cast<uint64_t>(width) * height * 4 * (levels > 1 ? 4 : 3) / 3);
  return static_cast<int32_t>(textures_.size() - 1);
}

void SdlRender3D::update_texture(int32_t h, int width, int height, const uint8_t* rgba) {
  if (h < 0 || h >= static_cast<int32_t>(textures_.size()) || !textures_[h]) return;
  // There is no return value to carry the failure: throw, so the caller keeps its fallback.
  if (!upload(textures_[h], width, height, rgba, mipped_[static_cast<size_t>(h)]))
    throw std::runtime_error("SDL GPU texture upload failed");
}

namespace {
bool g_fail_staging_for_test = false;
}  // namespace
void SdlRender3D::fail_staging_for_test(bool fail) { g_fail_staging_for_test = fail; }

// A staging buffer of at least `bytes`, mapped. Kept between calls (made per
// call, they were a quarter of a frame; performance.md); mapping with cycle
// gives a fresh one while the GPU still reads the last.
void* SdlRender3D::map_staging(Staging& s, uint32_t bytes) {
  if (!s.buf || s.size < bytes) {
    if (s.buf) SDL_ReleaseGPUTransferBuffer(dev_, s.buf);
    s.size = bytes < 1u << 20 ? 1u << 20 : bytes;
    SDL_GPUTransferBufferCreateInfo tbi{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, s.size, 0};
    s.buf = SDL_CreateGPUTransferBuffer(dev_, &tbi);
  }
  if (g_fail_staging_for_test) return nullptr;
  return s.buf ? SDL_MapGPUTransferBuffer(dev_, s.buf, true) : nullptr;
}

// Texture uploads one after another in the staging buffer, cycled only when it is full (issue #7). One cycle an
// upload made SDL's Vulkan backend keep a 1.2 MB buffer for each texture a load uploads (c1m2's 650: 880 MB of mapped
// memory for 20 MB of textures), which NVIDIA's Linux driver ran out of. A part already written is never written
// again before a cycle, so the GPU's copies still in flight read what they were given.
void* SdlRender3D::map_tex_staging(uint32_t bytes, uint32_t* offset) {
  Staging& s = tex_staging_;
  uint32_t at = (s.used + 511u) & ~511u;  // D3D12's placement alignment
  bool cycle = false;
  if (!s.buf || s.size < bytes) {
    if (s.buf) SDL_ReleaseGPUTransferBuffer(dev_, s.buf);
    s.size = bytes < 4u << 20 ? 4u << 20 : bytes;
    SDL_GPUTransferBufferCreateInfo tbi{SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, s.size, 0};
    s.buf = SDL_CreateGPUTransferBuffer(dev_, &tbi);
    at = 0;
  } else if (at > s.size - bytes) {
    flush_uploads();
    cycle = true, at = 0;
  }
  if (!s.buf || g_fail_staging_for_test) return nullptr;
  auto* p = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(dev_, s.buf, cycle));
  if (!p) return nullptr;
  *offset = at;
  s.used = at + bytes;
  return p + at;
}

// Each level's rows 256 bytes apart and each level at a 512-byte offset: D3D12's copy rules, met here because
// without UnrestrictedBufferTextureCopyPitchSupported (Windows 10 without the Agility SDK) SDL's D3D12 backend
// makes a temporary buffer per upload and copies row by row otherwise (issue #2: the 2D layer every frame, 853
// or 800 pixels wide; mip levels narrower than 64). D3D12 only: SDL 3.4's Metal backend ignores pixels_per_row.
// False when the staging buffer or the upload command buffer could not be had; nothing was uploaded then.
bool SdlRender3D::upload(SDL_GPUTexture* t, int width, int height, const uint8_t* rgba, bool mips) {
  std::vector<platform::MipLevel> chain;
  if (mips) chain = platform::mip_chain(width, height, rgba);
  static const bool d3d12 = [this] {
    const char* d = SDL_GetGPUDeviceDriver(dev_);
    return d && std::strcmp(d, "direct3d12") == 0;
  }();
  auto pitch_of = [](int w) { return d3d12 ? (static_cast<uint32_t>(w) * 4 + 255u) & ~255u : static_cast<uint32_t>(w) * 4; };
  auto level_bytes = [&](int w, int h) {
    const uint32_t b = pitch_of(w) * static_cast<uint32_t>(h);
    return d3d12 ? (b + 511u) & ~511u : b;
  };
  uint32_t size = level_bytes(width, height);
  for (const platform::MipLevel& m : chain) size += level_bytes(m.width, m.height);
  ++n_uploads_, upload_bytes_ += size;
  uint32_t base = 0;
  auto* to = static_cast<uint8_t*>(map_tex_staging(size, &base));
  if (!to) return false;
  uint32_t at = 0;
  for (size_t level = 0; level <= chain.size(); ++level) {
    const int w = level ? chain[level - 1].width : width, h = level ? chain[level - 1].height : height;
    const uint8_t* from = level ? chain[level - 1].rgba.data() : rgba;
    const uint32_t pitch = pitch_of(w), row = static_cast<uint32_t>(w) * 4;
    for (int y = 0; y < h; ++y) std::memcpy(to + at + y * pitch, from + static_cast<size_t>(y) * row, row);
    at += level_bytes(w, h);
  }
  SDL_GPUTransferBuffer* tb = tex_staging_.buf;
  SDL_UnmapGPUTransferBuffer(dev_, tb);
  if (!upload_cmd_ && !(upload_cmd_ = SDL_AcquireGPUCommandBuffer(dev_))) return false;
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(upload_cmd_);
  uint32_t offset = base;
  for (size_t level = 0; level <= chain.size(); ++level) {
    const int w = level ? chain[level - 1].width : width, h = level ? chain[level - 1].height : height;
    SDL_GPUTextureTransferInfo src{tb, offset, d3d12 ? pitch_of(w) / 4 : 0u, d3d12 ? static_cast<Uint32>(h) : 0u};
    SDL_GPUTextureRegion dst{};
    dst.texture = t, dst.mip_level = static_cast<Uint32>(level), dst.w = w, dst.h = h, dst.d = 1;
    SDL_UploadToGPUTexture(copy, &src, &dst, false);
    offset += level_bytes(w, h);
  }
  SDL_EndGPUCopyPass(copy);
  if (++upload_n_ >= 64) flush_uploads();
  return true;
}

// Texture uploads share a command buffer (issue #7): one each, with no frame between them, a mission's load had some
// 430 in flight at once, and NVIDIA's Linux driver holds open files for each one's memory (1,024 is a usual limit;
// past it the next allocation, a readback's buffer, failed and the driver crashed).
void SdlRender3D::flush_uploads() {
  if (!upload_cmd_) return;
  submit(upload_cmd_);
  upload_cmd_ = nullptr, upload_n_ = 0;
  ++n_batches_;
}

void SdlRender3D::release_texture(int32_t h) {
  if (h < 0 || h >= static_cast<int32_t>(textures_.size()) || !textures_[h]) return;
  SDL_ReleaseGPUTexture(dev_, textures_[h]);
  textures_[h] = nullptr;
  tex_bytes_[static_cast<size_t>(h)] = 0;
}

void SdlRender3D::set_viewport(int x, int y, int w, int h) { vx_ = x, vy_ = y, vw_ = w, vh_ = h; }

// FIX (A): the frame clear (0x005777f0) fills the back buffer once; here it
// is kept for the next scene's pass, colour and depth (depth to 0).
// The GPU driver SDL picked: "metal", "vulkan", "direct3d12".
const char* SdlRender3D::driver_name() const {
  static std::string name;
  const char* d = dev_ ? SDL_GetGPUDeviceDriver(dev_) : nullptr;
  name = std::string("SDL GPU (") + (d ? d : "none") + ")";
  return name.c_str();
}

void SdlRender3D::clear(bool color, uint8_t r, uint8_t g, uint8_t b) {
  clear_pending_ = true;
  clear_color_ = color;
  clear_rgb_[0] = r / 255.0f, clear_rgb_[1] = g / 255.0f, clear_rgb_[2] = b / 255.0f;
}

void SdlRender3D::set_fog_color(uint8_t r, uint8_t g, uint8_t b) {
  fog_rgb_[0] = r / 255.0f, fog_rgb_[1] = g / 255.0f, fog_rgb_[2] = b / 255.0f;
}

void SdlRender3D::begin_scene() {
  vertices_.clear();
  runs_.clear();
}

// Fans as (0, i, i+1), strips with alternating order, points as tiny quads.
void SdlRender3D::draw(platform::Primitive type, const platform::TLVertex* v, int count,
                       const platform::DrawState& state) {
  if (state.blend && state.unsupported_blend)
    throw std::runtime_error(
        "Unsupported MW3 alpha blend factor pair: SRCBLEND=" +
        std::to_string(state.source_blend) + " DESTBLEND=" +
        std::to_string(state.destination_blend));
  if (count < 1) return;
  const auto first = static_cast<uint32_t>(vertices_.size());
  if (type == platform::Primitive::kFan) {
    for (int i = 1; i + 1 < count; ++i) vertices_.insert(vertices_.end(), {v[0], v[i], v[i + 1]});
  } else if (type == platform::Primitive::kStrip) {
    for (int i = 0; i + 2 < count; ++i)
      if (i & 1) vertices_.insert(vertices_.end(), {v[i + 1], v[i], v[i + 2]});
      else vertices_.insert(vertices_.end(), {v[i], v[i + 1], v[i + 2]});
  } else {
    for (int i = 0; i < count; ++i) {
      platform::TLVertex a = v[i], b = v[i], c = v[i], d = v[i];
      b.sx += 1, c.sy += 1, d.sx += 1, d.sy += 1;
      vertices_.insert(vertices_.end(), {a, b, c, b, d, c});
    }
  }
  const auto n = static_cast<uint32_t>(vertices_.size()) - first;
  if (n == 0) return;
  const bool same_fog = !runs_.empty() && runs_.back().fog[0] == fog_rgb_[0] && runs_.back().fog[1] == fog_rgb_[1] &&
                        runs_.back().fog[2] == fog_rgb_[2];
  if (same_fog && same(runs_.back().state, state) && runs_.back().first + runs_.back().count == first)
    runs_.back().count += n;
  else
    runs_.push_back({state, first, n, {fog_rgb_[0], fog_rgb_[1], fog_rgb_[2]}});
}

void SdlRender3D::ensure_depth(uint32_t w, uint32_t h) {
  if (depth_ && depth_w_ == w && depth_h_ == h) return;
  if (depth_) SDL_ReleaseGPUTexture(dev_, depth_);
  SDL_GPUTextureCreateInfo ti{};
  ti.type = SDL_GPU_TEXTURETYPE_2D, ti.format = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;
  ti.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET;
  ti.width = w, ti.height = h, ti.layer_count_or_depth = 1, ti.num_levels = 1;
  depth_ = SDL_CreateGPUTexture(dev_, &ti);
  depth_w_ = w, depth_h_ = h;
}

void SdlRender3D::ensure_buffer(uint32_t bytes) {
  if (vbuf_ && vbuf_size_ >= bytes) return;
  if (vbuf_) SDL_ReleaseGPUBuffer(dev_, vbuf_);
  vbuf_size_ = bytes < 1u << 20 ? 1u << 20 : bytes * 2;
  SDL_GPUBufferCreateInfo bi{SDL_GPU_BUFFERUSAGE_VERTEX, vbuf_size_, 0};
  vbuf_ = SDL_CreateGPUBuffer(dev_, &bi);
}

// The back buffer: one colour target the size of the window's pixels, kept
// across the scenes, 2D layers and quads of a frame (FIX (A): DirectDraw's
// back buffer), shown by present(). With any_resolution it is the frame's
// shape inside the window (FIX (B), sdl_fit.h), placed at fit_.
bool SdlRender3D::ensure_frame() {
  int pw = 0, ph = 0;
  SDL_GetWindowSizeInPixels(window_, &pw, &ph);
  if (pw <= 0 || ph <= 0) pw = 1280, ph = 960;
  fit_ = fit_rect(static_cast<float>(pw), static_cast<float>(ph), shape_ ? *shape_ : FrameShape{});
  const Uint32 w = fit_.w >= 1 ? static_cast<Uint32>(fit_.w) : 1, h = fit_.h >= 1 ? static_cast<Uint32>(fit_.h) : 1;
  if (frame_ && frame_w_ == w && frame_h_ == h) return true;
  if (frame_) SDL_ReleaseGPUTexture(dev_, frame_);
  SDL_GPUTextureCreateInfo ti{};
  ti.type = SDL_GPU_TEXTURETYPE_2D, ti.format = color_format_;
  ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
  ti.width = w, ti.height = h, ti.layer_count_or_depth = 1, ti.num_levels = 1;
  // D3D12's optimized clear value, opaque black as end_scene clears (else the debug layer's warning #820 at
  // every clear, the default being 0,0,0,0). Other backends ignore it.
  ti.props = SDL_CreateProperties();
  if (ti.props) SDL_SetFloatProperty(ti.props, SDL_PROP_GPU_TEXTURE_CREATE_D3D12_CLEAR_A_FLOAT, 1.0f);
  frame_ = SDL_CreateGPUTexture(dev_, &ti);
  if (ti.props) SDL_DestroyProperties(ti.props);
  frame_w_ = w, frame_h_ = h;
  clear_pending_ = true;  // depth: a new back buffer's starts cleared
  frame_new_ = true;      // colour too, even with the colour clear off (end_scene)
  return frame_ != nullptr;
}

// One scene's draws into the back buffer, in order, in one render pass with
// reversed depth (GREATER_OR_EQUAL; cleared to 0 by a pending frame clear).
void SdlRender3D::end_scene() {
  if (std::getenv("MW3_R3D_STATS"))
    std::fprintf(stderr, "Render3D scene: %zu triangles in %zu runs, %zu textures, viewport %d %d %d %d\n",
                 vertices_.size() / 3, runs_.size(), textures_.size(), vx_, vy_, vw_, vh_);
  if (!ensure_frame()) return;
  if (!alive()) return vertices_.clear(), runs_.clear();
  ++n_scenes_;
  flush_uploads();
  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev_);
  const auto bytes = static_cast<uint32_t>(vertices_.size() * sizeof(platform::TLVertex));
  void* to = bytes ? map_staging(vert_staging_, bytes) : nullptr;
  if (to) {
    ensure_buffer(bytes);
    std::memcpy(to, vertices_.data(), bytes);
    SDL_GPUTransferBuffer* tb = vert_staging_.buf;
    SDL_UnmapGPUTransferBuffer(dev_, tb);
    SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTransferBufferLocation src{tb, 0};
    SDL_GPUBufferRegion dst{vbuf_, 0, bytes};
    SDL_UploadToGPUBuffer(copy, &src, &dst, true);  // cycled: an earlier pass may still read it
    SDL_EndGPUCopyPass(copy);
  }
  const Uint32 w = frame_w_, h = frame_h_;
  ensure_depth(w, h);
  SDL_GPUColorTargetInfo ct{};
  ct.texture = frame_;
  // A new back buffer starts black even with the colour clear off (a mission's): the pixels no
  // draw reaches would show undefined memory.
  const bool fill = clear_pending_ && clear_color_;
  if (fill) ct.clear_color = {clear_rgb_[0], clear_rgb_[1], clear_rgb_[2], 1};
  else ct.clear_color = {0, 0, 0, 1};
  ct.load_op = fill || frame_new_ ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
  frame_new_ = false;
  ct.store_op = SDL_GPU_STOREOP_STORE;
  SDL_GPUDepthStencilTargetInfo dt{};
  dt.texture = depth_, dt.clear_depth = 0;  // DEPTHFILL 0 (0x005777f0)
  dt.load_op = clear_pending_ ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
  dt.store_op = SDL_GPU_STOREOP_STORE;
  clear_pending_ = false;
  SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, &dt);
  // The game's viewport (its window, e.g. 640x480) is stretched over the
  // whole target: the shader maps game pixels to NDC by the game's rect.
  SDL_GPUViewport vp{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
  SDL_SetGPUViewport(pass, &vp);
  const float vu[4] = {static_cast<float>(vx_), static_cast<float>(vy_), static_cast<float>(vw_), static_cast<float>(vh_)};
  for (const Run& r : runs_) {
    const bool textured = r.state.texture >= 0 && r.state.texture < static_cast<int32_t>(textures_.size()) &&
                          textures_[r.state.texture];
    SDL_GPUGraphicsPipeline* p = pipeline(r.state, textured);
    if (!p) continue;
    SDL_BindGPUGraphicsPipeline(pass, p);
    SDL_PushGPUVertexUniformData(cmd, 0, vu, sizeof vu);
    // A sharp draw's texel is a game pixel: the frame's pixels per game pixel.
    const bool sharp = r.state.sharp && r.state.filter == platform::TextureFilter::kDefault;
    const float sx = sharp && vw_ > 0 ? static_cast<float>(w) / static_cast<float>(vw_) : 0.0f;
    const float sy = sharp && vh_ > 0 ? static_cast<float>(h) / static_cast<float>(vh_) : 0.0f;
    const float fu[8] = {r.fog[0], r.fog[1], r.fog[2], mip_bias_, r.state.fog ? 1.0f : 0.0f,
                         r.state.alpha_modulate ? 1.0f : 0.0f, std::max(sx, 1.0f) * (sx > 0), std::max(sy, 1.0f) * (sy > 0)};
    SDL_PushGPUFragmentUniformData(cmd, 0, fu, sizeof fu);
    SDL_GPUBufferBinding vb{vbuf_, 0};
    SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
    if (textured) {
      SDL_GPUTextureSamplerBinding tsb{textures_[r.state.texture],
          sampler(r.state.address_u, r.state.address_v,
                  r.state.filter == platform::TextureFilter::kNearest)};
      SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
    }
    SDL_DrawGPUPrimitives(pass, r.count, 1, r.first, 0);
  }
  SDL_EndGPURenderPass(pass);
  submit(cmd);
  vertices_.clear();
  runs_.clear();
}

// FIX (A): the back buffer downloaded (the fade's still, the capture). The
// swapchain's format is BGRA or RGBA; either comes back as 0xAARRGGBB.
bool SdlRender3D::read_back(std::vector<uint32_t>* argb, int* width, int* height) {
  if (!frame_) return false;
  const Uint32 w = frame_w_, h = frame_h_;
  if (w == 0 || h == 0) return false;
  ++n_readbacks_;
  flush_uploads();
  // Issue #7 (Linux, Vulkan: a crash inside SDL_DownloadFromGPUTexture at a
  // mission's start and in the mech lab): each step checked; a readback that
  // cannot be made is none (the fade starts from black, the grab is empty).
  auto failed = [](const char* step) {
    static int said = 0;
    if (said++ < 3)
      std::printf("mw3: render: the frame's readback failed at %s: %s (open files %s)\n", step, SDL_GetError(), open_files().c_str());
    return false;
  };
  // The buffer at the frame's own texel size; a swapchain that is not 4 bytes
  // a pixel (a 64-bit one) is not read as 0xAARRGGBB at all.
  const Uint32 texel = SDL_GPUTextureFormatTexelBlockSize(color_format_);
  if (texel != 4) {
    static bool said = false;
    if (!said) said = true, std::printf("mw3: render: no frame readback: the window's format (%d) is %u bytes a pixel\n",
                                        static_cast<int>(color_format_), texel);
    return false;
  }
  SDL_GPUTransferBufferCreateInfo dbi{SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, w * h * texel, 0};
  SDL_GPUTransferBuffer* db = SDL_CreateGPUTransferBuffer(dev_, &dbi);
  if (!db) return failed("its buffer");
  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev_);
  if (!cmd) {
    SDL_ReleaseGPUTransferBuffer(dev_, db);
    return failed("its command buffer");
  }
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
  if (!copy) {
    SDL_CancelGPUCommandBuffer(cmd);
    SDL_ReleaseGPUTransferBuffer(dev_, db);
    return failed("its copy pass");
  }
  SDL_GPUTextureRegion src{};
  src.texture = frame_, src.w = w, src.h = h, src.d = 1;
  SDL_GPUTextureTransferInfo dst{db, 0, 0, 0};
  SDL_DownloadFromGPUTexture(copy, &src, &dst);
  SDL_EndGPUCopyPass(copy);
  SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
  if (!fence) {
    SDL_ReleaseGPUTransferBuffer(dev_, db);
    return failed("its submit");
  }
  SDL_WaitForGPUFences(dev_, true, &fence, 1);
  SDL_ReleaseGPUFence(dev_, fence);
  const auto* p = static_cast<const uint32_t*>(SDL_MapGPUTransferBuffer(dev_, db, false));
  if (!p) {
    SDL_ReleaseGPUTransferBuffer(dev_, db);
    return failed("its map");
  }
  argb->assign(p, p + static_cast<size_t>(w) * h);
  SDL_UnmapGPUTransferBuffer(dev_, db);
  SDL_ReleaseGPUTransferBuffer(dev_, db);
  if (color_format_ == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM || color_format_ == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB)
    for (uint32_t& v : *argb) v = (v & 0xff00ff00u) | (v >> 16 & 0xffu) | (v & 0xffu) << 16;
  *width = static_cast<int>(w);
  *height = static_cast<int>(h);
  return true;
}

// Flip (0x0057a850): the back buffer onto the window's swapchain (vsync), or
// into the capture file. With the window hidden there is no swapchain to wait on.
// Ours (playtest W25): the back buffer copied on the GPU, at its size, and back.
namespace {
void copy_texture(SDL_GPUDevice* dev, SDL_GPUTexture* from, SDL_GPUTexture* to, Uint32 w, Uint32 h) {
  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev);
  if (!cmd) return;
  SDL_GPUCopyPass* cp = SDL_BeginGPUCopyPass(cmd);
  SDL_GPUTextureLocation src{}, dst{};
  src.texture = from, dst.texture = to;
  SDL_CopyGPUTextureToTexture(cp, &src, &dst, w, h, 1, false);
  SDL_EndGPUCopyPass(cp);
  SDL_SubmitGPUCommandBuffer(cmd);
}
}  // namespace
bool SdlRender3D::hold_frame() {
  if (!frame_) return false;
  if (!held_ || held_w_ != frame_w_ || held_h_ != frame_h_) {
    if (held_) SDL_ReleaseGPUTexture(dev_, held_);
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D, ti.format = color_format_;
    ti.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = frame_w_, ti.height = frame_h_, ti.layer_count_or_depth = 1, ti.num_levels = 1;
    held_ = SDL_CreateGPUTexture(dev_, &ti);
    held_w_ = frame_w_, held_h_ = frame_h_;
  }
  if (!held_) return false;
  ++n_holds_;
  flush_uploads();
  copy_texture(dev_, frame_, held_, frame_w_, frame_h_);
  return true;
}
bool SdlRender3D::restore_frame() {
  if (!held_ || !ensure_frame() || held_w_ != frame_w_ || held_h_ != frame_h_) return false;
  flush_uploads();
  copy_texture(dev_, held_, frame_, frame_w_, frame_h_);
  clear_pending_ = false;  // the next pass draws over it
  frame_new_ = false;
  return true;
}
void SdlRender3D::drop_frame() {
  if (held_) SDL_ReleaseGPUTexture(dev_, held_);
  held_ = nullptr, held_w_ = held_h_ = 0;
}

// Ours (issue #2, a player's frames at about 16 a second whatever the size): every 300 shown frames, if they came
// under 40 a second, a line saying how long each took and how much of it was the wait for the window's next image
// (the display, the driver or another program) rather than the game's own work. At most five a run.
void SdlRender3D::note_frame_time(Uint64 wait_from) {
  const Uint64 now = SDL_GetPerformanceCounter();
  if (slow_last_) slow_sum_ += now - slow_last_, slow_wait_ += now - wait_from, ++slow_n_;
  slow_last_ = now;
  if (slow_n_ < 300) return;
  const double freq = static_cast<double>(SDL_GetPerformanceFrequency());
  const double each = slow_sum_ * 1000.0 / freq / slow_n_, wait = slow_wait_ * 1000.0 / freq / slow_n_;
  if (each > 25.0 && slow_said_ < 5) {
    ++slow_said_;
    std::printf("mw3: slow frames: %d shown at %.1f a second (%.1f ms each: %.1f ms the game's own work, %.1f ms "
                "waiting for the window's next image)\n", slow_n_, 1000.0 / each, each, each - wait, wait);
  }
  slow_n_ = 0, slow_sum_ = slow_wait_ = 0;
}

void SdlRender3D::set_layer(const void* rgba, int width, int height, int pitch, uint64_t serial) {
  layer_px_ = static_cast<const uint8_t*>(rgba), layer_w_ = width, layer_h_ = height, layer_pitch_ = pitch;
  layer_serial_ = serial;
}

// The layer over a captured frame (0xAARRGGBB, opaque), as the window shows it: only when it is the window's size.
void SdlRender3D::layer_over(std::vector<uint32_t>& argb, int w, int h) const {
  if (!layer_px_ || layer_w_ != w || layer_h_ != h) return;
  for (int y = 0; y < h; ++y) {
    const uint8_t* src = layer_px_ + static_cast<size_t>(y) * layer_pitch_;
    uint32_t* dst = argb.data() + static_cast<size_t>(y) * w;
    for (int x = 0; x < w; ++x, src += 4) {
      const uint32_t a = src[3], d = dst[x];
      if (!a) continue;
      const auto mix = [a](uint32_t s, uint32_t t) { return (s * a + t * (255 - a) + 127) / 255; };
      dst[x] = 0xff000000u | mix(src[0], d >> 16 & 0xff) << 16 | mix(src[1], d >> 8 & 0xff) << 8 | mix(src[2], d & 0xff);
    }
  }
}

// The layer on the window's image: its texture uploaded when it changed, one blended quad over the whole target,
// through the game's own shaders (pre-transformed vertices, the window's pixels as the viewport).
void SdlRender3D::draw_layer(SDL_GPUCommandBuffer* cmd, SDL_GPUTexture* target, Uint32 w, Uint32 h) {
  if (!layer_px_ || layer_w_ <= 0 || layer_h_ <= 0) return;
  const Uint32 lw = static_cast<Uint32>(layer_w_), lh = static_cast<Uint32>(layer_h_);
  if (!layer_tex_ || layer_tex_w_ != lw || layer_tex_h_ != lh) {
    if (layer_tex_) SDL_ReleaseGPUTexture(dev_, layer_tex_);
    SDL_GPUTextureCreateInfo ti{};
    ti.type = SDL_GPU_TEXTURETYPE_2D, ti.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;  // the menu's RGBA32 bytes
    ti.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
    ti.width = lw, ti.height = lh, ti.layer_count_or_depth = 1, ti.num_levels = 1;
    layer_tex_ = SDL_CreateGPUTexture(dev_, &ti);
    layer_tex_w_ = lw, layer_tex_h_ = lh, layer_uploaded_ = ~0ull;
    if (!layer_tex_) return;
  }
  if (!layer_vbuf_) {
    SDL_GPUBufferCreateInfo bi{};
    bi.usage = SDL_GPU_BUFFERUSAGE_VERTEX, bi.size = 6 * sizeof(platform::TLVertex);
    layer_vbuf_ = SDL_CreateGPUBuffer(dev_, &bi);
  }
  if (!layer_sampler_) {
    SDL_GPUSamplerCreateInfo si{};
    si.min_filter = si.mag_filter = SDL_GPU_FILTER_NEAREST;  // one to one
    si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    layer_sampler_ = SDL_CreateGPUSampler(dev_, &si);
  }
  if (!layer_pipeline_) {
    SDL_GPUVertexBufferDescription vb{};
    vb.slot = 0, vb.pitch = sizeof(platform::TLVertex), vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    SDL_GPUVertexAttribute attrs[4] = {
        {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(platform::TLVertex, sx)},
        {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(platform::TLVertex, diffuse)},
        {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4_NORM, offsetof(platform::TLVertex, specular)},
        {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, offsetof(platform::TLVertex, tu)}};
    SDL_GPUColorTargetDescription ct{};
    ct.format = color_format_;
    ct.blend_state.enable_blend = true;  // straight alpha
    ct.blend_state.color_blend_op = ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    ct.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    ct.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    ct.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    ct.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = vs_, info.fragment_shader = fs_tex_;
    info.vertex_input_state.vertex_buffer_descriptions = &vb;
    info.vertex_input_state.num_vertex_buffers = 1;
    info.vertex_input_state.vertex_attributes = attrs;
    info.vertex_input_state.num_vertex_attributes = 4;
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    info.target_info.color_target_descriptions = &ct;
    info.target_info.num_color_targets = 1;
    layer_pipeline_ = SDL_CreateGPUGraphicsPipeline(dev_, &info);
    if (!layer_pipeline_) std::fprintf(stderr, "SdlRender3D layer pipeline: %s\n", SDL_GetError());
  }
  if (!layer_pipeline_ || !layer_vbuf_ || !layer_sampler_) return;
  // The pixels (when they changed) and the quad, in one copy pass.
  const bool upload = layer_uploaded_ != layer_serial_;
  const uint32_t pixels = upload ? lw * lh * 4 : 0, quad = 6 * sizeof(platform::TLVertex);
  if (!layer_staging_ || layer_staging_size_ < pixels + quad) {
    if (layer_staging_) SDL_ReleaseGPUTransferBuffer(dev_, layer_staging_);
    SDL_GPUTransferBufferCreateInfo tbi{};
    tbi.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, tbi.size = std::max(pixels, lw * lh * 4) + quad;
    layer_staging_ = SDL_CreateGPUTransferBuffer(dev_, &tbi);
    layer_staging_size_ = layer_staging_ ? tbi.size : 0;
    if (!layer_staging_) return;
  }
  auto* to = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(dev_, layer_staging_, true));
  if (!to) return;
  for (Uint32 y = 0; upload && y < lh; ++y)
    std::memcpy(to + static_cast<size_t>(y) * lw * 4, layer_px_ + static_cast<size_t>(y) * layer_pitch_, lw * 4);
  platform::TLVertex v[6]{};
  const float fw = static_cast<float>(w), fh = static_cast<float>(h);
  const float corners[6][4] = {{0, 0, 0, 0}, {fw, 0, 1, 0}, {0, fh, 0, 1}, {fw, 0, 1, 0}, {fw, fh, 1, 1}, {0, fh, 0, 1}};
  for (int i = 0; i < 6; ++i) {
    v[i].sx = corners[i][0], v[i].sy = corners[i][1], v[i].sz = 0, v[i].rhw = 1;
    v[i].diffuse = 0xffffffffu, v[i].specular = 0xff000000u, v[i].tu = corners[i][2], v[i].tv = corners[i][3];
  }
  std::memcpy(to + pixels, v, quad);
  SDL_UnmapGPUTransferBuffer(dev_, layer_staging_);
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(cmd);
  if (upload) {
    SDL_GPUTextureTransferInfo src{layer_staging_, 0, lw, lh};
    SDL_GPUTextureRegion dst{};
    dst.texture = layer_tex_, dst.w = lw, dst.h = lh, dst.d = 1;
    SDL_UploadToGPUTexture(copy, &src, &dst, true);
    layer_uploaded_ = layer_serial_;
  }
  SDL_GPUTransferBufferLocation vsrc{layer_staging_, pixels};
  SDL_GPUBufferRegion vdst{layer_vbuf_, 0, quad};
  SDL_UploadToGPUBuffer(copy, &vsrc, &vdst, true);
  SDL_EndGPUCopyPass(copy);
  SDL_GPUColorTargetInfo ct{};
  ct.texture = target, ct.load_op = SDL_GPU_LOADOP_LOAD, ct.store_op = SDL_GPU_STOREOP_STORE;
  SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cmd, &ct, 1, nullptr);
  SDL_GPUViewport vp{0, 0, fw, fh, 0, 1};
  SDL_SetGPUViewport(pass, &vp);
  SDL_BindGPUGraphicsPipeline(pass, layer_pipeline_);
  const float vu[4] = {0, 0, fw, fh};
  SDL_PushGPUVertexUniformData(cmd, 0, vu, sizeof vu);
  const float fu[8] = {0, 0, 0, 0, 0, 1, 0, 0};  // no fog, alpha modulated (white: the texel's own), no sharpening
  SDL_PushGPUFragmentUniformData(cmd, 0, fu, sizeof fu);
  SDL_GPUBufferBinding vb{layer_vbuf_, 0};
  SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
  SDL_GPUTextureSamplerBinding tsb{layer_tex_, layer_sampler_};
  SDL_BindGPUFragmentSamplers(pass, 0, &tsb, 1);
  SDL_DrawGPUPrimitives(pass, 6, 1, 0, 0);
  SDL_EndGPURenderPass(pass);
}

// Ours (#781): a failed GPU allocation/map becomes a result. The BMP readback above
// retains its existing behavior; this path also keeps the displayed black bars.
bool SdlRender3D::read_png_pixels(std::vector<uint32_t>* pixels, int* width, int* height) {
  if (!frame_ || !frame_w_ || !frame_h_ ||
      uint64_t(frame_w_) * frame_h_ > std::numeric_limits<Uint32>::max() / 4)
    return false;
  SDL_GPUCommandBuffer* command = SDL_AcquireGPUCommandBuffer(dev_);
  if (!command) return false;
  SDL_GPUTransferBufferCreateInfo info{
      SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, frame_w_ * frame_h_ * 4, 0};
  SDL_GPUTransferBuffer* download = SDL_CreateGPUTransferBuffer(dev_, &info);
  if (!download) {
    SDL_CancelGPUCommandBuffer(command);
    return false;
  }
  SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(command);
  if (!copy) {
    SDL_CancelGPUCommandBuffer(command);
    SDL_ReleaseGPUTransferBuffer(dev_, download);
    return false;
  }
  SDL_GPUTextureRegion source{};
  source.texture = frame_, source.w = frame_w_, source.h = frame_h_, source.d = 1;
  SDL_GPUTextureTransferInfo destination{download, 0, 0, 0};
  SDL_DownloadFromGPUTexture(copy, &source, &destination);
  SDL_EndGPUCopyPass(copy);
  SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(command);
  const bool ready = fence && SDL_WaitForGPUFences(dev_, true, &fence, 1);
  if (fence) SDL_ReleaseGPUFence(dev_, fence);
  if (!ready) {
    SDL_ReleaseGPUTransferBuffer(dev_, download);
    return false;
  }
  const auto* mapped = static_cast<const uint32_t*>(
      SDL_MapGPUTransferBuffer(dev_, download, false));
  if (!mapped) {
    SDL_ReleaseGPUTransferBuffer(dev_, download);
    return false;
  }
  try {
    pixels->assign(mapped, mapped + static_cast<size_t>(frame_w_) * frame_h_);
  } catch (...) {
    SDL_UnmapGPUTransferBuffer(dev_, download);
    SDL_ReleaseGPUTransferBuffer(dev_, download);
    throw;
  }
  SDL_UnmapGPUTransferBuffer(dev_, download);
  SDL_ReleaseGPUTransferBuffer(dev_, download);
  if (color_format_ == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM ||
      color_format_ == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB)
    for (uint32_t& pixel : *pixels)
      pixel = (pixel & 0xff00ff00u) | (pixel >> 16 & 0xffu) | (pixel & 0xffu) << 16;
  *width = static_cast<int>(frame_w_), *height = static_cast<int>(frame_h_);
  int output_width = 0, output_height = 0;
  if (!SDL_GetWindowSizeInPixels(window_, &output_width, &output_height) ||
      output_width <= 0 || output_height <= 0)
    return false;
  if ((output_width != *width || output_height != *height) &&
      fit_.w == *width && fit_.h == *height) {
    std::vector<uint32_t> output(static_cast<size_t>(output_width) * output_height, 0xff000000u);
    const int offset_x = static_cast<int>(fit_.x), offset_y = static_cast<int>(fit_.y);
    if (offset_x < 0 || offset_y < 0 || offset_x >= output_width || offset_y >= output_height)
      return false;
    for (int y = 0; y < *height && offset_y + y < output_height; ++y)
      std::copy_n(pixels->begin() + static_cast<size_t>(y) * *width,
                  std::min(*width, output_width - offset_x),
                  output.begin() + static_cast<size_t>(offset_y + y) * output_width + offset_x);
    pixels->swap(output), *width = output_width, *height = output_height;
  }
  return true;
}

void SdlRender3D::present() {
  if (before_present) before_present();
  if (!frame_ || !alive()) {  // upstream BT-53: nothing to present once the device is lost
    // Ours (#781): a request must complete with failure even without a drawable frame.
    if (png_capture_pending())
      fail_png_capture(frame_ ? "Screenshot: the graphics device was lost" : "Screenshot has no completed SDL frame");
    return;
  }
  // MW3_GPU_COUNT=N (ours, issue #7): every N frames, the textures alive and their size, to see one that grows.
  static const int count_every = [] {
    const char* e = std::getenv("MW3_GPU_COUNT");
    return e ? std::atoi(e) : 0;
  }();
  if (count_every > 0 && presents_++ % static_cast<uint64_t>(count_every) == 0) {
    // The process's memory, which on the Mac (one memory) holds the GPU's too.
    double process_mb = 0;
#if defined(__APPLE__)
    task_vm_info_data_t vm{};
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vm), &n) == KERN_SUCCESS)
      process_mb = vm.phys_footprint / 1048576.0;
#elif defined(__linux__)
    if (FILE* f = std::fopen("/proc/self/statm", "r")) {
      long pages = 0, resident = 0;
      if (std::fscanf(f, "%ld %ld", &pages, &resident) == 2) process_mb = resident * 4096.0 / 1048576.0;
      std::fclose(f);
    }
#endif
    size_t live = 0;
    uint64_t bytes = 0;
    for (size_t i = 0; i < textures_.size(); ++i)
      if (textures_[i]) ++live, bytes += tex_bytes_[i];
    std::printf("mw3: GPU count: frame %llu, %zu textures alive of %zu made, %.1f MB; pipelines %zu, samplers %zu; "
                "since the last: %llu scenes, %llu uploads (%.1f MB), %llu readbacks, %llu holds; vertex buffer %.1f MB, "
                "staging %.1f + %.1f MB; process %.0f MB; %llu upload batches; open files %s\n",
                static_cast<unsigned long long>(presents_ - 1), live, textures_.size(), bytes / 1048576.0,
                pipelines_.size(), samplers_.size(), static_cast<unsigned long long>(n_scenes_),
                static_cast<unsigned long long>(n_uploads_), upload_bytes_ / 1048576.0,
                static_cast<unsigned long long>(n_readbacks_), static_cast<unsigned long long>(n_holds_),
                vbuf_size_ / 1048576.0, tex_staging_.size / 1048576.0, vert_staging_.size / 1048576.0, process_mb,
                static_cast<unsigned long long>(n_batches_), open_files().c_str());
    n_batches_ = n_scenes_ = n_uploads_ = upload_bytes_ = n_readbacks_ = n_holds_ = 0;
  }
  flush_uploads();
  SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(dev_);
  if (capture_path_) {
    SDL_SubmitGPUCommandBuffer(cmd);
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    if (read_back(&px, &w, &h)) {
      // Opaque, as the window shows it: the frame's alpha is no colour. An opaque draw can leave its diffuse
      // alpha there (Pirate's Moon's untextured batches pack none, 0x005984e0); saved, viewers laid it over white.
      for (uint32_t& p : px) p |= 0xff000000u;
      // The window as shown: the back buffer at its place, black round it.
      int pw = 0, ph = 0;
      SDL_GetWindowSizeInPixels(window_, &pw, &ph);
      if (pw > 0 && ph > 0 && (pw != w || ph != h) && fit_.w == w && fit_.h == h) {
        std::vector<uint32_t> all(static_cast<size_t>(pw) * ph, 0xff000000u);
        const int ox = static_cast<int>(fit_.x), oy = static_cast<int>(fit_.y);
        for (int y = 0; y < h && oy + y < ph; ++y)
          std::copy(px.begin() + static_cast<size_t>(y) * w, px.begin() + static_cast<size_t>(y) * w + std::min(w, pw - ox),
                    all.begin() + static_cast<size_t>(oy + y) * pw + ox);
        px.swap(all), w = pw, h = ph;
      }
      layer_over(px, w, h);  // the setup menu as the window shows it
      SDL_Surface* sf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_ARGB8888, px.data(), w * 4);
      SDL_SaveBMP(sf, capture_path_);
      SDL_DestroySurface(sf);
    }
    capture_path_ = nullptr;
    return;
  }
  // Ours (#781): PNG capture keeps the normal presentation below. Its download uses
  // a separate command buffer, so do not hold an unsubmitted swapchain command over it.
  if (png_capture_pending()) {
    if (!cmd) {
      fail_png_capture("Screenshot could not acquire an SDL command buffer");
      return;
    }
    SDL_SubmitGPUCommandBuffer(cmd);
    capture_png_frame();
    cmd = SDL_AcquireGPUCommandBuffer(dev_);
    if (!cmd) return;
  }
  SDL_GPUTexture* sc = nullptr;
  Uint32 w = 0, h = 0;
  const bool hidden = (SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN) != 0;
  const Uint64 wait_from = SDL_GetPerformanceCounter();
  if (!hidden && SDL_WaitAndAcquireGPUSwapchainTexture(cmd, window_, &sc, &w, &h) && sc) {
    note_frame_time(wait_from);
    if (!alive()) return (void)SDL_SubmitGPUCommandBuffer(cmd);  // FIX (A), BT-53: lost during the wait
    SDL_GPUBlitInfo bi{};
    bi.source.texture = frame_, bi.source.w = frame_w_, bi.source.h = frame_h_;
    bi.destination.texture = sc, bi.destination.w = w, bi.destination.h = h;
    bi.load_op = SDL_GPU_LOADOP_DONT_CARE;
    // With the frame's shape kept: into its rect (of the swapchain's size), the bars cleared black.
    const FitRect r = fit_rect(static_cast<float>(w), static_cast<float>(h), shape_ ? *shape_ : FrameShape{});
    if (r.x > 0 || r.y > 0 || r.w < w || r.h < h) {
      bi.destination.x = static_cast<Uint32>(r.x), bi.destination.y = static_cast<Uint32>(r.y);
      bi.destination.w = static_cast<Uint32>(r.w), bi.destination.h = static_cast<Uint32>(r.h);
      bi.load_op = SDL_GPU_LOADOP_CLEAR, bi.clear_color = {0, 0, 0, 1};
    }
    bi.filter = SDL_GPU_FILTER_LINEAR;
    SDL_BlitGPUTexture(cmd, &bi);
    // Typed host routing takes one frame; legacy overlay users stay supported
    // when no typed source is attached. Captures above never enter either path.
    if (editor_source_) {
      if (auto* editor = editor_source_->acquire_if_active())
        editor->overlay(cmd, sc, w, h);
    } else if (overlay) {
      overlay(cmd, sc, w, h);
    }
    draw_layer(cmd, sc, w, h);
    submit(cmd);
    mark_ready();  // a frame on the screen: the launcher may hide (sdl_child.h)
    return;
  }
  // No swapchain image (a hidden window, or none to be had): nothing paces
  // the frames, so at most one stays in flight.
  SDL_GPUFence* f = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
  if (last_frame_) SDL_WaitForGPUFences(dev_, true, &last_frame_, 1), SDL_ReleaseGPUFence(dev_, last_frame_);
  last_frame_ = f;
}

}  // namespace sdlfe
