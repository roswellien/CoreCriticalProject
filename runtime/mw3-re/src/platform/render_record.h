#pragma once
// Ours: what a game hands its Render3D, recorded and played back into
// another (docs/web-trial.md, The renderers compared). The same stream
// replayed into two renderers draws the same frames, so their pictures can be
// compared with the game's timing left out.
//
// The recording starts at a chosen present: the textures alive then, the
// viewport, the fog color and the level bias are written first, then every
// call verbatim until the last present wanted.
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "platform/render3d.h"

namespace platform {

class RecordingRender3D : public Render3D {
 public:
  // Presents are counted from 0; [from, to) are written. `inner` draws as usual.
  RecordingRender3D(Render3D* inner, const std::string& path, int from, int to);
  ~RecordingRender3D() override;

  const char* driver_name() const override { return inner_->driver_name(); }
  int32_t create_texture(int width, int height, const uint8_t* rgba, uint8_t type) override;
  int32_t create_screen_texture(int width, int height, const uint8_t* rgba) override;
  void release_texture(int32_t handle) override;
  void set_mip_bias(float bias) override;
  void update_texture(int32_t handle, int width, int height, const uint8_t* rgba) override;
  void set_viewport(int x, int y, int width, int height) override;
  bool viewport(int* x, int* y, int* width, int* height) const override { return inner_->viewport(x, y, width, height); }
  void flush() override;
  void clear(bool color, uint8_t r, uint8_t g, uint8_t b) override;
  void clear_depth_rect(int left, int top, int right, int bottom) override;
  void begin_scene() override;
  void end_scene() override;
  void draw(Primitive type, const TLVertex* vertices, int count, const DrawState& state) override;
  void set_fog_color(uint8_t r, uint8_t g, uint8_t b) override;
  void present() override;
  bool read_back(std::vector<uint32_t>* argb, int* width, int* height) override {
    return inner_->read_back(argb, width, height);
  }
  bool hold_frame() override;
  bool restore_frame() override;
  void drop_frame() override;

  int presents() const { return presents_; }
  bool done() const { return presents_ >= to_; }

 private:
  struct Tex {
    int w = 0, h = 0;
    uint8_t type = 0;
    bool screen = false;
    std::vector<uint8_t> rgba;
  };
  bool on() const { return f_ && presents_ >= from_ && presents_ < to_; }
  void op(uint8_t code);
  void put(const void* p, size_t n);
  template <class T> void put(const T& v) { put(&v, sizeof v); }
  void put_texture(int32_t handle, const Tex& t, uint8_t code);
  void begin();  // the snapshot at `from`

  Render3D* inner_;
  std::string path_;
  std::FILE* f_ = nullptr;
  int from_, to_, presents_ = 0;
  bool started_ = false;
  std::map<int32_t, Tex> live_;
  int vp_[4] = {0, 0, 640, 480};
  uint8_t fog_[3] = {0, 0, 0};
  float bias_ = 0;
};

// Plays a recording into `r`. `before_present(i)` is called with each present's
// number (from 0 in the recording) before it is passed on, the frame complete.
// False if the file cannot be read or is not a recording.
bool replay_render3d(const std::string& path, Render3D& r, const std::function<void(int)>& before_present,
                     std::string* why = nullptr);

}  // namespace platform
