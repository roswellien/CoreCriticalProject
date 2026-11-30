#include "platform/render_record.h"

#include <cstring>
#include <memory>

namespace platform {
namespace {

constexpr char kMagic[8] = {'M', 'W', 'R', '3', 'D', 'R', 'E', '1'};

enum Op : uint8_t {
  kTexture = 1, kScreenTexture, kRelease, kUpdate, kViewport, kClear, kClearDepthRect, kBegin, kEnd, kDraw,
  kFog, kBias, kPresent, kHold, kRestore, kDrop, kFlush,
};

// DrawState field by field: the stream is the same whatever the struct's padding.
constexpr size_t kStateBytes = 4 + 14;
void pack(const DrawState& s, uint8_t* o) {
  std::memcpy(o, &s.texture, 4);
  const uint8_t b[14] = {s.address_u, s.address_v, s.blend, s.multiply, s.depth_write, s.depth_always,
                         s.alpha_modulate, s.fog, s.flat, s.wireframe, s.color_select, s.texcoord, s.sharp, 0};
  std::memcpy(o + 4, b, 14);
}
DrawState unpack(const uint8_t* i) {
  DrawState s;
  std::memcpy(&s.texture, i, 4);
  const uint8_t* b = i + 4;
  s.address_u = b[0], s.address_v = b[1], s.blend = b[2], s.multiply = b[3], s.depth_write = b[4];
  s.depth_always = b[5], s.alpha_modulate = b[6], s.fog = b[7], s.flat = b[8], s.wireframe = b[9];
  s.color_select = b[10], s.texcoord = b[11], s.sharp = b[12];
  return s;
}

}  // namespace

RecordingRender3D::RecordingRender3D(Render3D* inner, const std::string& path, int from, int to)
    : inner_(inner), path_(path), from_(from), to_(to) {
  f_ = std::fopen(path.c_str(), "wb");
  if (f_) put(kMagic, sizeof kMagic);
  if (from_ <= 0) begin();
}

RecordingRender3D::~RecordingRender3D() {
  if (f_) std::fclose(f_);
}

void RecordingRender3D::put(const void* p, size_t n) {
  if (f_) std::fwrite(p, 1, n, f_);
}
void RecordingRender3D::op(uint8_t code) { put(code); }

void RecordingRender3D::put_texture(int32_t handle, const Tex& t, uint8_t code) {
  op(code);
  put(handle), put(static_cast<int32_t>(t.w)), put(static_cast<int32_t>(t.h)), put(t.type);
  put(t.rgba.data(), t.rgba.size());
}

void RecordingRender3D::begin() {
  if (started_ || !f_) return;
  started_ = true;
  for (const auto& [h, t] : live_) put_texture(h, t, t.screen ? kScreenTexture : kTexture);
  op(kViewport);
  for (int v : vp_) put(static_cast<int32_t>(v));
  op(kFog), put(fog_, 3);
  op(kBias), put(bias_);
}

int32_t RecordingRender3D::create_texture(int w, int h, const uint8_t* rgba, uint8_t type) {
  const int32_t handle = inner_->create_texture(w, h, rgba, type);
  if (handle < 0) return handle;
  Tex& t = live_[handle];
  t = Tex{w, h, type, false, std::vector<uint8_t>(rgba, rgba + static_cast<size_t>(w) * h * 4)};
  if (on()) put_texture(handle, t, kTexture);
  return handle;
}

int32_t RecordingRender3D::create_screen_texture(int w, int h, const uint8_t* rgba) {
  const int32_t handle = inner_->create_screen_texture(w, h, rgba);
  if (handle < 0) return handle;
  Tex& t = live_[handle];
  t = Tex{w, h, 1, true, std::vector<uint8_t>(rgba, rgba + static_cast<size_t>(w) * h * 4)};
  if (on()) put_texture(handle, t, kScreenTexture);
  return handle;
}

void RecordingRender3D::release_texture(int32_t handle) {
  inner_->release_texture(handle);
  live_.erase(handle);
  if (on()) op(kRelease), put(handle);
}

void RecordingRender3D::update_texture(int32_t handle, int w, int h, const uint8_t* rgba) {
  inner_->update_texture(handle, w, h, rgba);
  auto it = live_.find(handle);
  if (it != live_.end() && it->second.w == w && it->second.h == h)
    it->second.rgba.assign(rgba, rgba + static_cast<size_t>(w) * h * 4);
  if (on()) {
    op(kUpdate), put(handle), put(static_cast<int32_t>(w)), put(static_cast<int32_t>(h));
    put(rgba, static_cast<size_t>(w) * h * 4);
  }
}

void RecordingRender3D::set_mip_bias(float bias) {
  inner_->set_mip_bias(bias);
  bias_ = bias;
  if (on()) op(kBias), put(bias);
}

void RecordingRender3D::set_viewport(int x, int y, int w, int h) {
  inner_->set_viewport(x, y, w, h);
  vp_[0] = x, vp_[1] = y, vp_[2] = w, vp_[3] = h;
  if (on()) {
    op(kViewport);
    for (int v : vp_) put(static_cast<int32_t>(v));
  }
}

void RecordingRender3D::flush() {
  inner_->flush();
  if (on()) op(kFlush);
}

void RecordingRender3D::clear(bool color, uint8_t r, uint8_t g, uint8_t b) {
  inner_->clear(color, r, g, b);
  if (on()) op(kClear), put(static_cast<uint8_t>(color)), put(r), put(g), put(b);
}

void RecordingRender3D::clear_depth_rect(int left, int top, int right, int bottom) {
  inner_->clear_depth_rect(left, top, right, bottom);
  if (on()) {
    op(kClearDepthRect);
    for (int v : {left, top, right, bottom}) put(static_cast<int32_t>(v));
  }
}

void RecordingRender3D::begin_scene() {
  inner_->begin_scene();
  if (on()) op(kBegin);
}

void RecordingRender3D::end_scene() {
  inner_->end_scene();
  if (on()) op(kEnd);
}

void RecordingRender3D::draw(Primitive type, const TLVertex* v, int count, const DrawState& state) {
  inner_->draw(type, v, count, state);
  if (!on() || count < 0) return;
  uint8_t s[kStateBytes];
  pack(state, s);
  op(kDraw), put(static_cast<uint8_t>(type)), put(static_cast<int32_t>(count)), put(s, sizeof s);
  put(v, sizeof(TLVertex) * static_cast<size_t>(count));
}

void RecordingRender3D::set_fog_color(uint8_t r, uint8_t g, uint8_t b) {
  inner_->set_fog_color(r, g, b);
  fog_[0] = r, fog_[1] = g, fog_[2] = b;
  if (on()) op(kFog), put(fog_, 3);
}

void RecordingRender3D::present() {
  if (on()) op(kPresent);
  inner_->present();
  ++presents_;
  if (presents_ == from_) begin();
  if (presents_ == to_ && f_) std::fclose(f_), f_ = nullptr;
}

bool RecordingRender3D::hold_frame() {
  if (on()) op(kHold);
  return inner_->hold_frame();
}
bool RecordingRender3D::restore_frame() {
  if (on()) op(kRestore);
  return inner_->restore_frame();
}
void RecordingRender3D::drop_frame() {
  if (on()) op(kDrop);
  inner_->drop_frame();
}

bool replay_render3d(const std::string& path, Render3D& r, const std::function<void(int)>& before_present,
                     std::string* why) {
  auto fail = [why](const char* w) {
    if (why) *why = w;
    return false;
  };
  std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(std::fopen(path.c_str(), "rb"), std::fclose);
  if (!f) return fail("cannot open the recording");
  char magic[8];
  if (std::fread(magic, 1, 8, f.get()) != 8 || std::memcmp(magic, kMagic, 8) != 0) return fail("not a recording");
  auto get = [&f](void* p, size_t n) { return std::fread(p, 1, n, f.get()) == n; };
  std::map<int32_t, int32_t> handle;  // the recording's handles to the player's
  auto mapped = [&handle](int32_t h) {
    auto it = handle.find(h);
    return it == handle.end() ? -1 : it->second;
  };
  std::vector<uint8_t> buf;
  std::vector<TLVertex> verts;
  int present = 0;
  uint8_t code;
  while (get(&code, 1)) {
    switch (code) {
      case kTexture:
      case kScreenTexture: {
        int32_t h, w, ht;
        uint8_t type;
        if (!get(&h, 4) || !get(&w, 4) || !get(&ht, 4) || !get(&type, 1) || w <= 0 || ht <= 0) return fail("a short texture");
        buf.resize(static_cast<size_t>(w) * ht * 4);
        if (!get(buf.data(), buf.size())) return fail("a short texture");
        handle[h] = code == kTexture ? r.create_texture(w, ht, buf.data(), type) : r.create_screen_texture(w, ht, buf.data());
        break;
      }
      case kRelease: {
        int32_t h;
        if (!get(&h, 4)) return fail("a short release");
        r.release_texture(mapped(h));
        handle.erase(h);
        break;
      }
      case kUpdate: {
        int32_t h, w, ht;
        if (!get(&h, 4) || !get(&w, 4) || !get(&ht, 4) || w <= 0 || ht <= 0) return fail("a short update");
        buf.resize(static_cast<size_t>(w) * ht * 4);
        if (!get(buf.data(), buf.size())) return fail("a short update");
        r.update_texture(mapped(h), w, ht, buf.data());
        break;
      }
      case kViewport:
      case kClearDepthRect: {
        int32_t v[4];
        if (!get(v, sizeof v)) return fail("a short rect");
        if (code == kViewport) r.set_viewport(v[0], v[1], v[2], v[3]);
        else r.clear_depth_rect(v[0], v[1], v[2], v[3]);
        break;
      }
      case kClear: {
        uint8_t c[4];
        if (!get(c, 4)) return fail("a short clear");
        r.clear(c[0] != 0, c[1], c[2], c[3]);
        break;
      }
      case kBegin: r.begin_scene(); break;
      case kEnd: r.end_scene(); break;
      case kFlush: r.flush(); break;
      case kDraw: {
        uint8_t type, s[kStateBytes];
        int32_t n;
        if (!get(&type, 1) || !get(&n, 4) || !get(s, sizeof s) || n < 0) return fail("a short draw");
        verts.resize(static_cast<size_t>(n));
        if (!get(verts.data(), sizeof(TLVertex) * verts.size())) return fail("a short draw");
        DrawState st = unpack(s);
        st.texture = st.texture >= 0 ? mapped(st.texture) : st.texture;
        r.draw(static_cast<Primitive>(type), verts.data(), n, st);
        break;
      }
      case kFog: {
        uint8_t c[3];
        if (!get(c, 3)) return fail("a short fog");
        r.set_fog_color(c[0], c[1], c[2]);
        break;
      }
      case kBias: {
        float b;
        if (!get(&b, 4)) return fail("a short bias");
        r.set_mip_bias(b);
        break;
      }
      case kPresent:
        if (before_present) before_present(present);
        ++present;
        r.present();
        break;
      case kHold: r.hold_frame(); break;
      case kRestore: r.restore_frame(); break;
      case kDrop: r.drop_frame(); break;
      default: return fail("an unknown call");
    }
  }
  return true;
}

}  // namespace platform
