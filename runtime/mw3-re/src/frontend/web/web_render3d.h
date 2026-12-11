#pragma once
// Ours: the browser's Render3D on WebGL2 (docs/web-trial.md, Rendering),
// beside the SDL GPU one (frontend/sdl/sdl_render3d), drawing the same: the
// same shader math, reversed depth, blends, mip chain, the sharp 2D layer and
// a back buffer kept across a frame's scenes. Nothing MW3-only: any game on
// platform::Render3D draws through it.
#include <SDL3/SDL.h>

#include <functional>
#include <vector>

#include "frontend/sdl/sdl_fit.h"
#include "platform/render3d.h"

namespace webfe {

class WebRender3D : public platform::Render3D {
 public:
  explicit WebRender3D(SDL_Window* window);  // the window was made with SDL_WINDOW_OPENGL
  ~WebRender3D() override;
  bool ok() const { return ok_; }
  const char* driver_name() const override { return "WebGL2"; }

  int32_t create_texture(int width, int height, const uint8_t* rgba, uint8_t type) override;
  int32_t create_screen_texture(int width, int height, const uint8_t* rgba) override;
  void set_mip_bias(float bias) override { mip_bias_ = bias; }
  void release_texture(int32_t handle) override;
  void update_texture(int32_t handle, int width, int height, const uint8_t* rgba) override;
  void set_viewport(int x, int y, int width, int height) override { vx_ = x, vy_ = y, vw_ = width, vh_ = height; }
  bool viewport(int* x, int* y, int* w, int* h) const override { return *x = vx_, *y = vy_, *w = vw_, *h = vh_, true; }
  void flush() override {
    if (!runs_.empty()) end_scene();
  }
  void clear(bool color, uint8_t r, uint8_t g, uint8_t b) override;
  void begin_scene() override;
  void end_scene() override;
  void draw(platform::Primitive type, const platform::TLVertex* vertices, int count,
            const platform::DrawState& state) override;
  void set_fog_color(uint8_t r, uint8_t g, uint8_t b) override;
  void present() override;
  bool read_back(std::vector<uint32_t>* argb, int* width, int* height) override;
  bool hold_frame() override;
  bool restore_frame() override;
  void drop_frame() override;

  void set_shape(const sdlfe::FrameShape* s) { shape_ = s; }
  std::function<void()> after_present;  // the front end's: the browser's frame

  // Counts, for the trial's report.
  uint64_t draws = 0, vertices_in = 0, texture_bytes = 0;
  int textures_made = 0, frames = 0;

 private:
  struct Texture {
    unsigned id = 0;
    int levels = 1;
    unsigned sampler_key = ~0u;  // the address modes last set on it
  };
  struct Run {
    platform::DrawState state;
    uint32_t first, count;
    float fog[3];
  };
  int32_t make_texture(int width, int height, const uint8_t* rgba, bool mips);
  void upload(const Texture& t, int width, int height, const uint8_t* rgba);
  void apply_sampler(Texture& t, uint8_t u, uint8_t v);
  bool ensure_frame();
  void make_target(unsigned* tex, int w, int h);

  SDL_Window* window_;
  SDL_GLContext gl_ = nullptr;
  bool ok_ = false;
  bool aniso_ = false;
  unsigned program_ = 0, vao_ = 0, vbuf_ = 0;
  size_t vbuf_size_ = 0;
  int u_viewport_ = -1, u_fog_ = -1, u_opts_ = -1, u_textured_ = -1, u_tex_ = -1;
  std::vector<Texture> textures_;
  float mip_bias_ = 0.0f;
  std::vector<platform::TLVertex> vertices_;
  std::vector<Run> runs_;
  int vx_ = 0, vy_ = 0, vw_ = 640, vh_ = 480;
  bool clear_color_ = true, clear_pending_ = true, frame_new_ = true;
  float clear_rgb_[3] = {0, 0, 0};
  float fog_rgb_[3] = {0, 0, 0};
  unsigned fbo_ = 0, frame_tex_ = 0, depth_rb_ = 0;  // the back buffer
  unsigned held_fbo_ = 0, held_tex_ = 0;             // a frame kept (hold_frame)
  int frame_w_ = 0, frame_h_ = 0, held_w_ = 0, held_h_ = 0;
  const sdlfe::FrameShape* shape_ = nullptr;
  sdlfe::FitRect fit_;
};

}  // namespace webfe
