// Ours: the browser build's front end (docs/web-trial.md), a feasibility test.
// It sets up what frontend/sdl/mw3_main.cpp's run() sets up for a plain start,
// without the launcher, network, editor, mods screens or movies, and runs the
// original's main loop (App::run 0x0058fd70) as written. The browser gets the
// thread back only where the loop waits: the pump's wait, each present (a
// Flip waits for the display too) and a game file's first use. Those three
// are the FIX (A) here; Asyncify lets C++ stop there and resume.
//
// The 3D is a stub that counts what it is given (the GPU path waits for SDL's
// WebGPU backend); the 2D frames (the menus, the HUD) are shown through SDL's
// renderer.
#include <SDL3/SDL.h>
#include <emscripten.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/sdl_platform.h"
#include "frontend/sdl/sdl_twod_host.h"
#include "gamez/zinput/zinput.h"
#include "gamez/ztwod/twod_host.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/app.h"
#include "mech3/app_engine.h"
#include "mech3/app_states.h"
#include "mech3/mission.h"
#include "mech3/options.h"
#include "platform/render3d.h"
#include "platform/silent_sound.h"

// The page's side (web/mw3.js): whether a file still has to come from the
// player's folder, and the fetch itself, awaited.
EM_JS(int, web_file_pending, (const char* path), { return Module.mw3Pending(UTF8ToString(path)) ? 1 : 0; });
EM_ASYNC_JS(int, web_file_fetch, (const char* path), { return await Module.mw3Fetch(UTF8ToString(path)); });
EM_ASYNC_JS(void, web_next_frame, (), { await new Promise((r) => requestAnimationFrame(() => r())); });
EM_JS(int, web_query_int, (const char* key, int fallback), {
  const v = new URLSearchParams(location.search).get(UTF8ToString(key));
  return v === null ? fallback : (parseInt(v, 10) || 0);
});
EM_JS(char*, web_query_text, (const char* key), {
  const v = new URLSearchParams(location.search).get(UTF8ToString(key)) || "";
  return stringToNewUTF8(v);
});
EM_JS(void, web_report, (const char* what), { Module.mw3Report && Module.mw3Report(UTF8ToString(what)); });

namespace {

constexpr int kW = 640, kH = 480;

// FIX (A): a found file under the install is fetched on its first use.
void fetch_found(const std::string& p) {
  if (web_query_int("trace", 0)) std::printf("mw3: found %s\n", p.c_str());
  const std::string n = std::filesystem::path(p).lexically_normal().string();  // "zbd/./interp.zbd" comes too
  if (n.rfind("/mw3/", 0) == 0 && web_file_pending(n.c_str())) web_file_fetch(n.c_str());
}

struct View {
  SDL_Window* window = nullptr;
  SDL_Renderer* renderer = nullptr;
  SDL_Texture* frame = nullptr;    // the last 2D frame (16-bit)
  SDL_Texture* overlay = nullptr;  // the 2D layer over a 3D frame (keyed)
  bool frame_565 = true, has_overlay = false;
  std::vector<uint32_t> argb;
  int presents = 0;
  double resumed = 0, work_ms = 0, work_max = 0;  // the game's time between frames (not the wait)
  int work_frames = 0;
  uint8_t clear_rgb[3] = {0, 0, 0};

  void show(bool frame_too) {
    SDL_SetRenderDrawColor(renderer, clear_rgb[0], clear_rgb[1], clear_rgb[2], 255);
    SDL_RenderClear(renderer);
    if (frame_too && frame) SDL_RenderTexture(renderer, frame, nullptr, nullptr);
    if (!frame_too && has_overlay) SDL_RenderTexture(renderer, overlay, nullptr, nullptr);
    SDL_RenderPresent(renderer);
    ++presents;
    const double before = emscripten_get_now();
    if (resumed > 0) {
      const double work = before - resumed;
      work_ms += work;
      if (work > work_max) work_max = work;
      ++work_frames;
    }
    web_next_frame();  // FIX (A): Flip's wait, the browser's frame
    resumed = emscripten_get_now();
  }
  int frame_w = 0, frame_h = 0;
  void upload_16(SDL_Texture** tex, const uint16_t* px, int w, int h, int pitch, bool rgb565) {
    if (!*tex || frame_565 != rgb565 || frame_w != w || frame_h != h) {
      if (*tex) SDL_DestroyTexture(*tex);
      std::printf("mw3: 2D frame %d x %d (pitch %d, %s)\n", w, h, pitch, rgb565 ? "565" : "555");
      frame_w = w, frame_h = h;
      *tex = SDL_CreateTexture(renderer, rgb565 ? SDL_PIXELFORMAT_RGB565 : SDL_PIXELFORMAT_XRGB1555, SDL_TEXTUREACCESS_STREAMING, w, h);
      frame_565 = rgb565;
    }
    SDL_UpdateTexture(*tex, nullptr, px, pitch);
  }
};

class WebWindow : public platform::Window {
 public:
  explicit WebWindow(View* v) : v_(v) {}
  uint32_t create(const std::string& title, int, int) override {
    SDL_SetWindowTitle(v_->window, title.c_str());
    return sdlfe::SdlWindow::kHwnd;
  }
  void set_title(const std::string& title) override { SDL_SetWindowTitle(v_->window, title.c_str()); }
  void show() override {}
  void client_size(int* w, int* h) override { *w = kW, *h = kH; }

 private:
  View* v_;
};

class WebScreen2D : public platform::Screen2D {
 public:
  explicit WebScreen2D(View* v) : v_(v) {}
  void present_16(const uint16_t* px, int w, int h, int pitch, bool rgb565) override {
    v_->upload_16(&v_->frame, px, w, h, pitch, rgb565);
    v_->show(true);
  }
  void overlay_16(const uint16_t* px, int w, int h, int pitch, bool rgb565, uint16_t key, const uint8_t*,
                  const uint16_t*) override {
    v_->argb.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
      const uint16_t* row = reinterpret_cast<const uint16_t*>(reinterpret_cast<const uint8_t*>(px) + y * pitch);
      for (int x = 0; x < w; ++x) {
        const uint16_t p = row[x];
        uint32_t r, g, b;
        if (rgb565) r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31, r = r * 255 / 31, g = g * 255 / 63, b = b * 255 / 31;
        else r = (p >> 10) & 31, g = (p >> 5) & 31, b = p & 31, r = r * 255 / 31, g = g * 255 / 31, b = b * 255 / 31;
        v_->argb[static_cast<size_t>(y) * w + x] = p == key ? 0u : 0xff000000u | r << 16 | g << 8 | b;
      }
    }
    if (!v_->overlay) {
      v_->overlay = SDL_CreateTexture(v_->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
      SDL_SetTextureBlendMode(v_->overlay, SDL_BLENDMODE_BLEND);
    }
    SDL_UpdateTexture(v_->overlay, nullptr, v_->argb.data(), w * 4);
    v_->has_overlay = true;
  }

 private:
  View* v_;
};

// The 3D stub: what the game asks of Direct3D, counted.
class WebRender3D : public platform::Render3D {
 public:
  explicit WebRender3D(View* v) : v_(v) {}
  const char* driver_name() const override { return "Web (stub)"; }
  int32_t create_texture(int w, int h, const uint8_t*, uint8_t) override {
    texture_bytes += static_cast<uint64_t>(w) * h * 4;
    ++textures;
    return next_++;
  }
  void release_texture(int32_t) override {}
  void update_texture(int32_t, int, int, const uint8_t*) override {}
  void set_viewport(int, int, int, int) override {}
  void clear(bool color, uint8_t r, uint8_t g, uint8_t b) override {
    if (color) v_->clear_rgb[0] = r, v_->clear_rgb[1] = g, v_->clear_rgb[2] = b;
  }
  void begin_scene() override {}
  void end_scene() override {}
  void draw(platform::Primitive, const platform::TLVertex*, int count, const platform::DrawState&) override {
    ++draws;
    vertices += static_cast<uint64_t>(count);
  }
  void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
  void present() override {
    ++frames;
    v_->show(false);
    v_->has_overlay = false;
  }

  uint64_t draws = 0, vertices = 0, texture_bytes = 0;
  int textures = 0, frames = 0;

 private:
  View* v_;
  int32_t next_ = 1;
};

class WebClock : public sdlfe::SdlClock {
 public:
  void sleep(uint32_t ms) override { emscripten_sleep(ms); }  // FIX (A): Sleep() gives the browser its thread
};

class WebPump : public sdlfe::SdlPump {
 public:
  using SdlPump::SdlPump;
  void wait(uint32_t ms) override { emscripten_sleep(ms ? ms : 1); }  // FIX (A): WaitMessage, the browser's turn
};

struct WebAlert : platform::Alert {
  void abort_message(const std::string& m) override { std::printf("mw3: abort: %s\n", m.c_str()); }
  int32_t message_box(const std::string& text, const std::string& caption, uint32_t) override {
    std::printf("mw3: box: %s: %s\n", caption.c_str(), text.c_str());
    return 1;
  }
};

const char* state_name(mech3::Mech3App& app) {
  const zgame::State* s = app.current();
  auto& st = mech3::states();
  if (s == &st.core) return "core";
  if (s == &st.load) return "load";
  if (s == &st.pause) return "pause";
  if (s == &st.fade) return "fade";
  return s ? "menu-or-other" : "none";
}

}  // namespace

int main() {
  zutl::on_found() = fetch_found;
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
    std::printf("mw3: SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  View view;
  if (!SDL_CreateWindowAndRenderer("MechWarrior 3", kW, kH, 0, &view.window, &view.renderer)) {
    std::printf("mw3: window: %s\n", SDL_GetError());
    return 1;
  }
  std::printf("mw3: renderer %s\n", SDL_GetRendererName(view.renderer));
  SDL_SetRenderLogicalPresentation(view.renderer, kW, kH, SDL_LOGICAL_PRESENTATION_LETTERBOX);

  // The player's folder is at /mw3 (the page made its tree; files arrive on use), the saves at /save.
  zutl::mount("/mw3");
  zutl::set_write_dir("/save");
  zutl::mounts().confined = true;
  if (zutl::any_case("/mw3", "zbd/reader.zbd").empty()) {
    std::printf("mw3: no MechWarrior 3 folder\n");
    return 1;
  }

  WebWindow window(&view);
  sdlfe::SdlInput input;
  sdlfe::FrameShape shape;
  input.window = view.window;
  input.shape = &shape;
  sdlfe::SdlZinHost zin_host(&input);
  zin::set_host(&zin_host);
  WebClock clock;
  WebAlert alert;
  WebScreen2D screen(&view);
  WebRender3D render(&view);
  platform::SilentSoundOutput sound;
  sound.clock = &clock;
  platform::SilentMusicOutput music;
  mech3::MountFiles files;

  mech3::Platform p;
  p.window = &window, p.alert = &alert, p.clock = &clock, p.input = &input, p.sound = &sound;
  p.music = &music, p.files = &files, p.render = &render, p.screen = &screen;
  p.window_width = kW, p.window_height = kH;
  p.ram_mb = 2048;

  char* mission = web_query_text("mission");  // c1m1: straight into it, as --mission does
  const int frames_wanted = web_query_int("frames", 0);  // 3D frames once in a mission
  const int secs = web_query_int("secs", 0);              // or a time limit
  const bool briefing = web_query_int("briefing", 0) != 0;
  int result = 1;
  {
    mech3::GameEngine engine(p, "mech3.exe -nofmv");
    sdlfe::SdlTwodHost host(&engine, &input, &window);
    ztwod::set_host(&host);
    mech3::reset_states();
    mech3::Mech3App app(&engine);
    mech3::set_app(&app);
    bool launch = false;
    if (mission[0]) {
      const std::string m = mission;
      const size_t at = m.rfind('m');
      mech3::GameEngine::Launch l;
      const std::string dir = at != std::string::npos && at > 0 ? m.substr(0, at) : "c1";
      l.number = at != std::string::npos ? std::atoi(m.c_str() + at + 1) : 1;
      l.index = -1;
      for (int32_t i = 0; i < 9; ++i)
        if (dir == mech3::mission_dir(i)) l.index = i;
      if (dir == "c2") l.op = 2;
      else if (dir == "c3") l.op = 3;
      else if (dir == "c4" || dir == "c4b") l.op = 4;
      engine.set_launch(l);
      launch = l.index >= 0;
    }
    WebPump pump(&input, &app);
    int passes = 0;
    const double t0 = emscripten_get_now();
    double core_at = 0;
    const char* last = "";
    // --briefing's clicks (mw3_main): CAMPAIGN, the pilot, ACCEPT, by the game's own passes.
    struct Click { int at_ms, x, y, group; };
    // Here by time from the menu's first pass: the browser's passes are not the native frames.
    const Click clicks[] = {{3000, 70, 60, 0}, {6000, 150, 135, 0}, {9000, 470, 320, 2}};
    double menu_at = 0;
    int click_step = 0;  // 0 move, 1 press, 2 release, per click
    pump.each_pass = [&] {
      ++passes;
      const char* now = state_name(app);
      if (std::strcmp(now, last) != 0) {
        std::printf("mw3: state %s at %.0f ms, pass %d\n", now, emscripten_get_now() - t0, passes);
        if (!core_at && std::strcmp(now, "core") == 0) {
          core_at = emscripten_get_now();
          view.work_ms = view.work_max = 0, view.work_frames = 0;
        }
        last = now;
      }
      if (!menu_at && std::strcmp(now, "menu-or-other") == 0) menu_at = emscripten_get_now();
      const size_t ci = static_cast<size_t>(click_step / 3);
      if (briefing && menu_at && ci < 3 && emscripten_get_now() - menu_at >= clicks[ci].at_ms + 100 * (click_step % 3)) {
        const Click& c = clicks[ci];
        const int step = click_step++ % 3;
        std::printf("mw3: click %zu step %d at %d,%d\n", ci, step, c.x, c.y);
        if (step == 0) {
            const float dw = static_cast<float>(mech3::display().w > 0 ? mech3::display().w : kW);
            const float dh = static_cast<float>(mech3::display().h > 0 ? mech3::display().h : kH);
            const int32_t extra = std::max(0, mech3::display().w - kW);
            const float px = static_cast<float>(c.x + (c.group == 2 ? extra : c.group == 1 ? extra / 2 : 0));
            zin::mouse_set((px - dw / 2) / (dw / 2), (static_cast<float>(c.y) - dh / 2) / (dh / 2));
        } else {
          SDL_Event ev{};
          ev.type = step == 1 ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
          ev.button.button = SDL_BUTTON_LEFT;
          ev.button.down = step == 1;
          ev.button.x = static_cast<float>(c.x), ev.button.y = static_cast<float>(c.y);
          SDL_PushEvent(&ev);
        }
      }
      const bool done = (frames_wanted > 0 && core_at && render.frames >= frames_wanted) ||
                        (secs > 0 && emscripten_get_now() - t0 >= secs * 1000.0);
      if (done) pump.post_quit();
    };
    if (app.init_instance()) {
      if (launch) app.post_intro_ = &mech3::states().load;
      std::printf("mw3: running\n");
      result = app.run(pump);
    }
    char line[512];
    std::snprintf(line, sizeof line,
                  "{\"result\":%d,\"passes\":%d,\"ms\":%.0f,\"core_ms\":%.0f,\"state\":\"%s\",\"frames3d\":%d,\"presents\":%d,"
                  "\"draws\":%llu,\"vertices\":%llu,\"textures\":%d,\"texture_mb\":%.1f,\"work_avg_ms\":%.2f,\"work_max_ms\":%.1f}",
                  result, passes, emscripten_get_now() - t0, core_at ? core_at - t0 : 0.0, last, render.frames, view.presents,
                  static_cast<unsigned long long>(render.draws), static_cast<unsigned long long>(render.vertices), render.textures,
                  render.texture_bytes / 1048576.0, view.work_frames ? view.work_ms / view.work_frames : 0.0, view.work_max);
    std::printf("mw3: done %s\n", line);
    web_report(line);
    ztwod::set_host(nullptr);
    mech3::set_app(nullptr);
  }
  std::free(mission);
  zin::set_host(nullptr);
  return result;
}
