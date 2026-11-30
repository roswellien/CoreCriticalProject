// Ours: the browser build's front end (docs/web-trial.md), a feasibility test.
// It sets up what frontend/sdl/mw3_main.cpp's run() sets up for a plain start,
// without the launcher, network, editor, mods screens or movies, and runs the
// original's main loop (App::run 0x0058fd70) as written. The browser gets the
// thread back only where the loop waits: the pump's wait, each present (a
// Flip waits for the display too) and a game file's first use. Those three
// are the FIX (A) here; Asyncify lets C++ stop there and resume.
//
// The drawing is WebGL2 (web_render3d.h); the 2D frames go through it as on
// the native builds (SdlScreen2D).
#include <SDL3/SDL.h>
#include <emscripten.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/sdl_platform.h"
#include "frontend/sdl/sdl_twod_host.h"
#include "frontend/web/web_render3d.h"
#include "gamez/zinput/zinput.h"
#include "gamez/ztwod/twod_host.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/app.h"
#include "mech3/app_engine.h"
#include "mech3/app_states.h"
#include "mech3/mission.h"
#include "mech3/options.h"
#include "platform/render_record.h"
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
// The renderer comparison's (docs/web-trial.md): a recording fetched in, a frame's BMP sent out.
EM_ASYNC_JS(int, web_fetch_to, (const char* url, const char* path), {
  const r = await fetch(UTF8ToString(url));
  if (!r.ok) return 0;
  FS.writeFile(UTF8ToString(path), new Uint8Array(await r.arrayBuffer()));
  return 1;
});
EM_ASYNC_JS(void, web_post_file, (const char* path, const char* name), {
  await fetch("/file/" + UTF8ToString(name), { method: "POST", body: FS.readFile(UTF8ToString(path)) });
});

namespace {

constexpr int kW = 640, kH = 480;

// FIX (A): a found file under the install is fetched on its first use.
void fetch_found(const std::string& p) {
  if (web_query_int("trace", 0)) std::printf("mw3: found %s\n", p.c_str());
  const std::string n = std::filesystem::path(p).lexically_normal().string();  // "zbd/./interp.zbd" comes too
  if (n.rfind("/mw3/", 0) == 0 && web_file_pending(n.c_str())) web_file_fetch(n.c_str());
}

// The game's window: the canvas (its title the page's).
class WebWindow : public platform::Window {
 public:
  explicit WebWindow(SDL_Window* w) : w_(w) {}
  uint32_t create(const std::string& title, int, int) override {
    SDL_SetWindowTitle(w_, title.c_str());
    return sdlfe::SdlWindow::kHwnd;
  }
  void set_title(const std::string& title) override { SDL_SetWindowTitle(w_, title.c_str()); }
  void show() override {}
  void client_size(int* w, int* h) override { *w = kW, *h = kH; }

 private:
  SDL_Window* w_;
};

// The game's time between frames, not the wait for the browser's (the trial's report).
struct FrameWork {
  double resumed = 0, ms = 0, max = 0;
  int frames = 0;
  void reset() { ms = max = 0, frames = 0; }
  void wait() {
    const double before = emscripten_get_now();
    if (resumed > 0) {
      const double work = before - resumed;
      ms += work, max = std::max(max, work), ++frames;
    }
    web_next_frame();  // FIX (A): Flip's wait, the browser's frame
    resumed = emscripten_get_now();
  }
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

// A recording played into this renderer, the frames asked for read back and sent as BMPs (mw3r3dreplay's).
int replay_shots(webfe::WebRender3D& render, const char* url) {
  char* list = web_query_text("shots");
  char* prefix = web_query_text("name");  // the frames posted as <name>-<present>.bmp
  std::set<int> wanted;
  for (char* t = std::strtok(list, ","); t; t = std::strtok(nullptr, ",")) wanted.insert(std::atoi(t));
  std::free(list);
  if (!web_fetch_to(url, "/replay.r3d")) {
    web_report("{\"error\":\"no recording\"}");
    return 1;
  }
  int saved = 0;
  std::string why;
  const bool ok = platform::replay_render3d("/replay.r3d", render, [&](int i) {
    if (!wanted.count(i)) return;
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    if (!render.read_back(&px, &w, &h)) return;
    for (uint32_t& p : px) p |= 0xff000000u;
    SDL_Surface* s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_ARGB8888, px.data(), w * 4);
    const std::string name = std::string(prefix) + (prefix[0] ? "-" : "") + std::to_string(i) + ".bmp", path = "/" + name;
    if (s && SDL_SaveBMP(s, path.c_str())) web_post_file(path.c_str(), name.c_str()), ++saved;
    SDL_DestroySurface(s);
  }, &why);
  std::free(prefix);
  const std::string line = std::string("{\"replay\":") + (ok ? "true" : "false") + ",\"saved\":" + std::to_string(saved) +
                           ",\"why\":\"" + why + "\"}";
  std::printf("mw3: %s\n", line.c_str());
  web_report(line.c_str());
  return ok ? 0 : 1;
}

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
  char* replay = web_query_text("replay");  // ?replay=<recording url>&shots=a,b: the renderer comparison
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
    std::printf("mw3: SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  // The native builds' default window, 1280 x 960: the frame drawn at that size, shown as the page scales it.
  SDL_Window* sdl_window = SDL_CreateWindow("MechWarrior 3", 2 * kW, 2 * kH, SDL_WINDOW_OPENGL);
  if (!sdl_window) {
    std::printf("mw3: window: %s\n", SDL_GetError());
    return 1;
  }
  sdlfe::FrameShape shape;
  webfe::WebRender3D render(sdl_window);
  if (!render.ok()) return 1;
  render.set_shape(&shape);
  FrameWork work;
  render.after_present = [&work] { work.wait(); };

  if (replay[0]) return replay_shots(render, replay);

  // The player's folder is at /mw3 (the page made its tree; files arrive on use), the saves at /save.
  zutl::mount("/mw3");
  zutl::set_write_dir("/save");
  zutl::mounts().confined = true;
  if (zutl::any_case("/mw3", "zbd/reader.zbd").empty()) {
    std::printf("mw3: no MechWarrior 3 folder\n");
    return 1;
  }

  WebWindow window(sdl_window);
  sdlfe::SdlInput input;
  input.window = sdl_window;
  input.shape = &shape;
  sdlfe::SdlZinHost zin_host(&input);
  zin::set_host(&zin_host);
  WebClock clock;
  WebAlert alert;
  sdlfe::SdlScreen2D screen(&render);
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
          work.reset();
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
                  "{\"result\":%d,\"passes\":%d,\"ms\":%.0f,\"core_ms\":%.0f,\"state\":\"%s\",\"frames\":%d,\"frames2d\":%d,"
                  "\"draws\":%llu,\"vertices\":%llu,\"textures\":%d,\"texture_mb\":%.1f,\"work_avg_ms\":%.2f,\"work_max_ms\":%.1f}",
                  result, passes, emscripten_get_now() - t0, core_at ? core_at - t0 : 0.0, last, render.frames, screen.frames,
                  static_cast<unsigned long long>(render.draws), static_cast<unsigned long long>(render.vertices_in),
                  render.textures_made, render.texture_bytes / 1048576.0, work.frames ? work.ms / work.frames : 0.0, work.max);
    std::printf("mw3: done %s\n", line);
    web_report(line);
    ztwod::set_host(nullptr);
    mech3::set_app(nullptr);
  }
  std::free(mission);
  std::free(replay);
  zin::set_host(nullptr);
  return result;
}
