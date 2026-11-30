#include "frontend/web/web_render3d.h"

#include <GLES3/gl3.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "platform/mipmaps.h"

namespace webfe {
namespace {

// sdl_render3d's shaders in GLSL ES 3.00: screen pixels in, as Direct3D's
// pre-transformed vertices; clip w = 1 / rhw keeps UVs perspective-correct.
// GL's depth is (z / w + 1) / 2, so z = (2 sz - 1) w puts sz itself in the
// depth buffer, reversed as the original's (nearer is larger).
const char* kVs = R"(#version 300 es
layout(location = 0) in vec4 xyzrhw;
layout(location = 1) in vec4 diffuse;
layout(location = 2) in vec4 specular;
layout(location = 3) in vec2 uv;
uniform vec4 u_viewport;
out vec4 v_diffuse;
out vec4 v_specular;
out vec2 v_uv;
void main() {
  float w = xyzrhw.w > 0.0 ? 1.0 / xyzrhw.w : 1.0;
  float x = (xyzrhw.x - u_viewport.x) / u_viewport.z * 2.0 - 1.0;
  float y = 1.0 - (xyzrhw.y - u_viewport.y) / u_viewport.w * 2.0;
  gl_Position = vec4(x * w, y * w, (xyzrhw.z * 2.0 - 1.0) * w, w);
  v_diffuse = diffuse.zyxw;  // ARGB in memory is B, G, R, A
  v_specular = specular.zyxw;
  v_uv = uv;
}
)";

// u_fog.w the textures' level bias; u_opts.x fog on, .y alpha modulate, .zw a
// sharp draw's frame pixels a texel (sdl_render3d's sample_sharp).
const char* kFs = R"(#version 300 es
precision highp float;
in vec4 v_diffuse;
in vec4 v_specular;
in vec2 v_uv;
uniform sampler2D u_tex;
uniform vec4 u_fog;
uniform vec4 u_opts;
uniform int u_textured;
out vec4 o;
vec4 sample_sharp(vec2 uv, vec2 scale) {
  vec2 size = vec2(textureSize(u_tex, 0));
  vec2 texel = uv * size, base = floor(texel), d = texel - base - 0.5;
  vec2 r = 0.5 - 0.5 / scale;
  vec4 c = texture(u_tex, (base + (d - clamp(d, -r, r)) * scale + 0.5) / size);
  return c.a > 0.0 ? vec4(c.rgb / c.a, c.a) : c;
}
void main() {
  vec4 c;
  if (u_textured == 1) {
    vec4 t = u_opts.z > 0.0 ? sample_sharp(v_uv, u_opts.zw) : texture(u_tex, v_uv, u_fog.w);
    c = vec4(t.rgb * v_diffuse.rgb, u_opts.y > 0.5 ? t.a * v_diffuse.a : t.a);
  } else {
    c = v_diffuse;
  }
  if (u_opts.x > 0.5) c.rgb = mix(u_fog.rgb, c.rgb, v_specular.a);
  o = c;
}
)";

GLuint compile(GLenum type, const char* src) {
  const GLuint s = glCreateShader(type);
  glShaderSource(s, 1, &src, nullptr);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[1024] = {};
    glGetShaderInfoLog(s, sizeof log, nullptr, log);
    std::printf("mw3: WebGL2 shader: %s\n", log);
  }
  return s;
}

bool same(const platform::DrawState& a, const platform::DrawState& b) {
  return a.texture == b.texture && a.address_u == b.address_u && a.address_v == b.address_v && a.blend == b.blend &&
         a.multiply == b.multiply && a.depth_write == b.depth_write && a.depth_always == b.depth_always &&
         a.alpha_modulate == b.alpha_modulate && a.fog == b.fog && a.wireframe == b.wireframe && a.sharp == b.sharp;
}

constexpr GLenum kMaxAnisotropy = 0x84FE;  // TEXTURE_MAX_ANISOTROPY_EXT

}  // namespace

WebRender3D::WebRender3D(SDL_Window* window) : window_(window) {
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
  gl_ = SDL_GL_CreateContext(window_);
  if (!gl_) {
    std::printf("mw3: WebGL2: %s\n", SDL_GetError());
    return;
  }
  SDL_GL_MakeCurrent(window_, gl_);
  const char* ext = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  aniso_ = ext && std::strstr(ext, "texture_filter_anisotropic");
  program_ = glCreateProgram();
  const GLuint vs = compile(GL_VERTEX_SHADER, kVs), fs = compile(GL_FRAGMENT_SHADER, kFs);
  glAttachShader(program_, vs);
  glAttachShader(program_, fs);
  glLinkProgram(program_);
  glDeleteShader(vs);
  glDeleteShader(fs);
  GLint linked = 0;
  glGetProgramiv(program_, GL_LINK_STATUS, &linked);
  if (!linked) {
    std::printf("mw3: WebGL2: the shaders did not link\n");
    return;
  }
  u_viewport_ = glGetUniformLocation(program_, "u_viewport");
  u_fog_ = glGetUniformLocation(program_, "u_fog");
  u_opts_ = glGetUniformLocation(program_, "u_opts");
  u_textured_ = glGetUniformLocation(program_, "u_textured");
  u_tex_ = glGetUniformLocation(program_, "u_tex");
  glGenVertexArrays(1, &vao_);
  glGenBuffers(1, &vbuf_);
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbuf_);
  const auto at = [](size_t o) { return reinterpret_cast<const void*>(o); };
  constexpr GLsizei stride = sizeof(platform::TLVertex);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, at(offsetof(platform::TLVertex, sx)));
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, at(offsetof(platform::TLVertex, diffuse)));
  glEnableVertexAttribArray(2);
  glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, at(offsetof(platform::TLVertex, specular)));
  glEnableVertexAttribArray(3);
  glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, stride, at(offsetof(platform::TLVertex, tu)));
  glBindVertexArray(0);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  ok_ = true;
}

WebRender3D::~WebRender3D() {
  if (!gl_) return;
  for (const Texture& t : textures_)
    if (t.id) glDeleteTextures(1, &t.id);
  for (GLuint* t : {&frame_tex_, &held_tex_})
    if (*t) glDeleteTextures(1, t);
  for (GLuint* f : {&fbo_, &held_fbo_})
    if (*f) glDeleteFramebuffers(1, f);
  if (depth_rb_) glDeleteRenderbuffers(1, &depth_rb_);
  if (vbuf_) glDeleteBuffers(1, &vbuf_);
  if (vao_) glDeleteVertexArrays(1, &vao_);
  if (program_) glDeleteProgram(program_);
  SDL_GL_DestroyContext(gl_);
}

int32_t WebRender3D::create_texture(int width, int height, const uint8_t* rgba, uint8_t) {
  return make_texture(width, height, rgba, true);
}

int32_t WebRender3D::create_screen_texture(int width, int height, const uint8_t* rgba) {
  return make_texture(width, height, rgba, false);
}

// The SDL renderer's: the levels from platform::mip_chain (not the GPU's own), filtered between them.
int32_t WebRender3D::make_texture(int width, int height, const uint8_t* rgba, bool mips) {
  if (!ok_ || width <= 0 || height <= 0) return -1;
  Texture t;
  for (int w = width, h = height; mips && (w > 1 || h > 1); w = std::max(1, w / 2), h = std::max(1, h / 2)) ++t.levels;
  glGenTextures(1, &t.id);
  glBindTexture(GL_TEXTURE_2D, t.id);
  glTexStorage2D(GL_TEXTURE_2D, t.levels, GL_RGBA8, width, height);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, t.levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
  if (t.levels > 1 && aniso_) glTexParameterf(GL_TEXTURE_2D, kMaxAnisotropy, 8.0f);
  upload(t, width, height, rgba);
  ++textures_made;
  texture_bytes += static_cast<uint64_t>(width) * height * 4 * (t.levels > 1 ? 4 : 3) / 3;
  textures_.push_back(t);
  return static_cast<int32_t>(textures_.size() - 1);
}

void WebRender3D::upload(const Texture& t, int width, int height, const uint8_t* rgba) {
  glBindTexture(GL_TEXTURE_2D, t.id);
  glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
  if (t.levels <= 1) return;
  const std::vector<platform::MipLevel> chain = platform::mip_chain(width, height, rgba);
  for (size_t i = 0; i < chain.size() && static_cast<int>(i) + 1 < t.levels; ++i)
    glTexSubImage2D(GL_TEXTURE_2D, static_cast<GLint>(i + 1), 0, 0, chain[i].width, chain[i].height, GL_RGBA,
                    GL_UNSIGNED_BYTE, chain[i].rgba.data());
}

void WebRender3D::update_texture(int32_t h, int width, int height, const uint8_t* rgba) {
  if (h < 0 || h >= static_cast<int32_t>(textures_.size()) || !textures_[h].id) return;
  upload(textures_[h], width, height, rgba);
}

void WebRender3D::release_texture(int32_t h) {
  if (h < 0 || h >= static_cast<int32_t>(textures_.size()) || !textures_[h].id) return;
  glDeleteTextures(1, &textures_[h].id);
  textures_[h] = Texture{};
}

// ADDRESSU/V: 1 WRAP, 3 CLAMP, set on the texture when they change.
void WebRender3D::apply_sampler(Texture& t, uint8_t u, uint8_t v) {
  const unsigned key = static_cast<unsigned>(u) << 8 | v;
  if (t.sampler_key == key) return;
  t.sampler_key = key;
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, u == 3 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, v == 3 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
}

void WebRender3D::clear(bool color, uint8_t r, uint8_t g, uint8_t b) {
  clear_pending_ = true;
  clear_color_ = color;
  clear_rgb_[0] = r / 255.0f, clear_rgb_[1] = g / 255.0f, clear_rgb_[2] = b / 255.0f;
}

void WebRender3D::set_fog_color(uint8_t r, uint8_t g, uint8_t b) {
  fog_rgb_[0] = r / 255.0f, fog_rgb_[1] = g / 255.0f, fog_rgb_[2] = b / 255.0f;
}

void WebRender3D::begin_scene() {
  vertices_.clear();
  runs_.clear();
}

// As the SDL renderer: fans as (0, i, i+1), strips in alternating order, points as tiny quads.
void WebRender3D::draw(platform::Primitive type, const platform::TLVertex* v, int count,
                       const platform::DrawState& state) {
  if (count < 1) return;
  ++draws;
  vertices_in += static_cast<uint64_t>(count);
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

void WebRender3D::make_target(GLuint* tex, int w, int h) {
  if (*tex) glDeleteTextures(1, tex);
  glGenTextures(1, tex);
  glBindTexture(GL_TEXTURE_2D, *tex);
  glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
}

// The back buffer: the frame's shape in the canvas's pixels (sdl_fit.h), kept
// across a frame's scenes and 2D layers, shown by present().
bool WebRender3D::ensure_frame() {
  if (!ok_) return false;
  int pw = 0, ph = 0;
  SDL_GetWindowSizeInPixels(window_, &pw, &ph);
  if (pw <= 0 || ph <= 0) pw = 1280, ph = 960;
  fit_ = sdlfe::fit_rect(static_cast<float>(pw), static_cast<float>(ph), shape_ ? *shape_ : sdlfe::FrameShape{});
  const int w = fit_.w >= 1 ? static_cast<int>(fit_.w) : 1, h = fit_.h >= 1 ? static_cast<int>(fit_.h) : 1;
  if (fbo_ && frame_w_ == w && frame_h_ == h) return true;
  make_target(&frame_tex_, w, h);
  if (!depth_rb_) glGenRenderbuffers(1, &depth_rb_);
  glBindRenderbuffer(GL_RENDERBUFFER, depth_rb_);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
  if (!fbo_) glGenFramebuffers(1, &fbo_);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, frame_tex_, 0);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth_rb_);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
    std::printf("mw3: WebGL2: the back buffer is incomplete\n");
    return false;
  }
  frame_w_ = w, frame_h_ = h;
  clear_pending_ = true;  // depth: a new back buffer's starts cleared
  frame_new_ = true;      // color too, even with the color clear off
  return true;
}

// One scene's draws into the back buffer in order, reversed depth
// (GEQUAL, cleared to 0 by a pending frame clear), as the SDL renderer's pass.
void WebRender3D::end_scene() {
  if (!ensure_frame()) return;
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glViewport(0, 0, frame_w_, frame_h_);
  glDisable(GL_SCISSOR_TEST);
  const bool fill = clear_pending_ && clear_color_;
  GLbitfield bits = 0;
  if (fill || frame_new_) {
    if (fill) glClearColor(clear_rgb_[0], clear_rgb_[1], clear_rgb_[2], 1);
    else glClearColor(0, 0, 0, 1);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    bits |= GL_COLOR_BUFFER_BIT;
  }
  if (clear_pending_) {
    glClearDepthf(0.0f);  // DEPTHFILL 0 (0x005777f0)
    glDepthMask(GL_TRUE);
    bits |= GL_DEPTH_BUFFER_BIT;
  }
  if (bits) glClear(bits);
  frame_new_ = false, clear_pending_ = false;
  if (runs_.empty()) return;

  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbuf_);
  const size_t bytes = vertices_.size() * sizeof(platform::TLVertex);
  if (bytes > vbuf_size_) {
    vbuf_size_ = std::max(bytes * 2, static_cast<size_t>(1) << 20);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vbuf_size_), nullptr, GL_DYNAMIC_DRAW);
  }
  glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), vertices_.data());
  glUseProgram(program_);
  glUniform4f(u_viewport_, static_cast<float>(vx_), static_cast<float>(vy_), static_cast<float>(vw_), static_cast<float>(vh_));
  glUniform1i(u_tex_, 0);
  glActiveTexture(GL_TEXTURE0);
  glEnable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);  // CULLMODE NONE: the game culls (0x0057a900)
  for (const Run& r : runs_) {
    const platform::DrawState& s = r.state;
    const bool textured = s.texture >= 0 && s.texture < static_cast<int32_t>(textures_.size()) && textures_[s.texture].id;
    if (textured) {
      Texture& t = textures_[s.texture];
      glBindTexture(GL_TEXTURE_2D, t.id);
      apply_sampler(t, s.address_u, s.address_v);
    }
    glUniform1i(u_textured_, textured ? 1 : 0);
    const float sx = s.sharp && vw_ > 0 ? static_cast<float>(frame_w_) / static_cast<float>(vw_) : 0.0f;
    const float sy = s.sharp && vh_ > 0 ? static_cast<float>(frame_h_) / static_cast<float>(vh_) : 0.0f;
    glUniform4f(u_fog_, r.fog[0], r.fog[1], r.fog[2], mip_bias_);
    glUniform4f(u_opts_, s.fog ? 1.0f : 0.0f, s.alpha_modulate ? 1.0f : 0.0f, std::max(sx, 1.0f) * (sx > 0),
                std::max(sy, 1.0f) * (sy > 0));
    if (s.blend || s.multiply) {
      glEnable(GL_BLEND);
      glBlendEquation(GL_FUNC_ADD);
      if (s.multiply) glBlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);  // SRCBLEND ZERO, DESTBLEND SRCCOLOR
      else glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    } else {
      glDisable(GL_BLEND);
    }
    glDepthMask(s.depth_write ? GL_TRUE : GL_FALSE);
    glDepthFunc(s.depth_always ? GL_ALWAYS : GL_GEQUAL);
    if (s.wireframe)  // WebGL has no line fill: each triangle's edges (a debug mode)
      for (uint32_t i = 0; i + 3 <= r.count; i += 3) glDrawArrays(GL_LINE_LOOP, static_cast<GLint>(r.first + i), 3);
    else
      glDrawArrays(GL_TRIANGLES, static_cast<GLint>(r.first), static_cast<GLsizei>(r.count));
  }
  glBindVertexArray(0);
  vertices_.clear();
  runs_.clear();
}

// The back buffer read (the fade's still, a shot) as 0xAARRGGBB, top row first.
bool WebRender3D::read_back(std::vector<uint32_t>* argb, int* width, int* height) {
  if (!fbo_ || frame_w_ <= 0 || frame_h_ <= 0) return false;
  flush();
  std::vector<uint8_t> rgba(static_cast<size_t>(frame_w_) * frame_h_ * 4);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, frame_w_, frame_h_, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
  argb->resize(static_cast<size_t>(frame_w_) * frame_h_);
  for (int y = 0; y < frame_h_; ++y) {
    const uint8_t* row = rgba.data() + static_cast<size_t>(frame_h_ - 1 - y) * frame_w_ * 4;  // GL's rows start at the bottom
    uint32_t* out = argb->data() + static_cast<size_t>(y) * frame_w_;
    for (int x = 0; x < frame_w_; ++x, row += 4)
      out[x] = static_cast<uint32_t>(row[3]) << 24 | static_cast<uint32_t>(row[0]) << 16 | static_cast<uint32_t>(row[1]) << 8 | row[2];
  }
  *width = frame_w_, *height = frame_h_;
  return true;
}

bool WebRender3D::hold_frame() {
  if (!fbo_) return false;
  flush();
  if (!held_fbo_ || held_w_ != frame_w_ || held_h_ != frame_h_) {
    make_target(&held_tex_, frame_w_, frame_h_);
    if (!held_fbo_) glGenFramebuffers(1, &held_fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, held_fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, held_tex_, 0);
    held_w_ = frame_w_, held_h_ = frame_h_;
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, held_fbo_);
  glBlitFramebuffer(0, 0, frame_w_, frame_h_, 0, 0, frame_w_, frame_h_, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  return true;
}

bool WebRender3D::restore_frame() {
  if (!held_fbo_ || !ensure_frame() || held_w_ != frame_w_ || held_h_ != frame_h_) return false;
  glBindFramebuffer(GL_READ_FRAMEBUFFER, held_fbo_);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_);
  glBlitFramebuffer(0, 0, frame_w_, frame_h_, 0, 0, frame_w_, frame_h_, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  clear_pending_ = false;  // the next pass draws over it
  frame_new_ = false;
  return true;
}

void WebRender3D::drop_frame() {
  if (held_tex_) glDeleteTextures(1, &held_tex_);
  if (held_fbo_) glDeleteFramebuffers(1, &held_fbo_);
  held_tex_ = held_fbo_ = 0, held_w_ = held_h_ = 0;
}

// The back buffer into the canvas at its fitted place, black round it; the
// browser shows the canvas when the program next gives it the thread.
void WebRender3D::present() {
  ++frames;
  if (fbo_) {
    flush();
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(window_, &pw, &ph);
    const sdlfe::FitRect r = sdlfe::fit_rect(static_cast<float>(pw), static_cast<float>(ph), shape_ ? *shape_ : sdlfe::FrameShape{});
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glViewport(0, 0, pw, ph);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
    // GL's rows from the bottom: the fitted rect's top in the canvas is ph - y - h from below.
    const int x0 = static_cast<int>(r.x), y0 = ph - static_cast<int>(r.y) - static_cast<int>(r.h);
    glBlitFramebuffer(0, 0, frame_w_, frame_h_, x0, y0, x0 + static_cast<int>(r.w), y0 + static_cast<int>(r.h),
                      GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
  }
  SDL_GL_SwapWindow(window_);
  if (after_present) after_present();
}

}  // namespace webfe
