// Ours: the browser build's front end (docs/web-trial.md), a feasibility test.
// It sets up what frontend/sdl/mw3_main.cpp's run() sets up for a plain start,
// without the launcher, network, editor, mods screens or movies, and runs the
// original's main loop (App::run 0x0058fd70) as written. The browser gets the
// thread back only where the loop waits: the pump's wait, each present (a
// Flip waits for the display too) and a game file's read (web_files.cpp). Those three
// are the FIX (A) here; Asyncify lets C++ stop there and resume.
//
// The drawing is WebGL2 (web_render3d.h); the 2D frames go through it as on
// the native builds (SdlScreen2D).
#include <SDL3/SDL.h>
#include <emscripten.h>

#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "crt/msvc_rand.h"
#include "frontend/sdl/campaign_chain.h"
#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/sdl_platform.h"
#include "frontend/sdl/sdl_twod_host.h"
#include "frontend/sdl/sdl_sound.h"
#include "frontend/web/web_files.h"
#include "frontend/web/web_input.h"
#include "mech3/game_editor.h"
#include "mech3/game_setup.h"
#include "platform/reg_file.h"
#include "rekit/zip.h"
#include "upgrades/web/web_install.h"
#include "frontend/web/web_music.h"
#include "frontend/web/web_render3d.h"
#include "gamez/zinput/zinput.h"
#include "gamez/ztwod/twod_host.h"
#include "gamez/zutil/zfix.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/app.h"
#include "mech3/app_engine.h"
#include "mech3/app_states.h"
#include "mech3/mission.h"
#include "mech3/options.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zsound/zsnd.h"
#include "platform/render_record.h"
#include "platform/silent_sound.h"

// The page's side (web/mw3.js): whether a file still has to come from the
// player's folder, and the fetch itself, awaited.
EM_ASYNC_JS(void, web_next_frame, (), { await new Promise((r) => requestAnimationFrame(() => r())); });
EM_JS(int, web_query_int, (const char* key, int fallback), {
  const v = new URLSearchParams(location.search).get(UTF8ToString(key));
  return v === null ? fallback : (parseInt(v, 10) || 0);
});
EM_JS(char*, web_query_text, (const char* key), {
  const v = new URLSearchParams(location.search).get(UTF8ToString(key)) || "";
  return stringToNewUTF8(v);
});
// A problem with the game's folder, on the page (fatal: the game does not start, said in the page's box; else a
// note under its bar).
EM_JS(void, web_problem, (const char* what, int fatal), {
  const t = UTF8ToString(what);
  if (Module.mw3Problem) Module.mw3Problem(t, !!fatal);
  Module.print("mw3: " + (fatal ? "cannot start: " : "warning: ") + t);
});
// The screen's height in the page's pixels (CSS), for a first start's 16:9 size.
EM_JS(int, web_screen_height, (), { return Math.round((window.screen && screen.height) || window.innerHeight || 0); });
EM_JS(void, web_report, (const char* what), { Module.mw3Report && Module.mw3Report(UTF8ToString(what)); });
// The sound check's (docs/web-trial.md, Sound): the page's tap on what reaches Web Audio.
EM_JS(void, web_tap, (int on), { Module.mw3Tap(!!on); });
EM_JS(int, web_audio_calls, (), { return Module.mw3AudioCalls(); });
EM_JS(void, web_music_tap, (), { Module.mw3Music.tapOn(); });
EM_ASYNC_JS(int, web_music_tap_save, (const char* name), { return await Module.mw3MusicTapSave(UTF8ToString(name)); });
EM_ASYNC_JS(int, web_tap_save, (const char* name), { return await Module.mw3TapSave(UTF8ToString(name)); });
// The renderer comparison's (docs/web-trial.md): a recording fetched in, a frame's BMP sent out.
EM_ASYNC_JS(int, web_fetch_to, (const char* url, const char* path), {
  const r = await fetch(UTF8ToString(url));
  if (!r.ok) return 0;
  FS.writeFile(UTF8ToString(path), new Uint8Array(await r.arrayBuffer()));
  return 1;
});
EM_ASYNC_JS(void, web_post_file, (const char* path, const char* name), {
  await fetch("file/" + UTF8ToString(name), { method: "POST", body: FS.readFile(UTF8ToString(path)) });
});

namespace {

constexpr int kW = 640, kH = 480;

// ?trace=1: each game file the game looks for and finds (its bytes come on reading, web_files.cpp).
void trace_found(const std::string& p) {
  if (web_query_int("trace", 0)) std::printf("mw3: found %s\n", p.c_str());
}

// The game's window: the canvas (its title the page's). The page sizes the canvas to fill itself (CSS), so the
// frame keeps its shape in it as a native window's (sdl_fit.h), letterboxed where the page's shape differs.
class WebWindow : public platform::Window {
 public:
  WebWindow(SDL_Window* w, sdlfe::FrameShape* shape) : w_(w), shape_(shape) {}
  uint32_t create(const std::string& title, int, int) override {
    SDL_SetWindowTitle(w_, title.c_str());
    return sdlfe::SdlWindow::kHwnd;
  }
  void set_title(const std::string& title) override { SDL_SetWindowTitle(w_, title.c_str()); }
  void show() override {}
  void client_size(int* w, int* h) override { *w = kW, *h = kH; }
  // As SdlWindow::frame_size, the window itself never resized: the page is its size.
  void frame_size(int width, int height, int canvas_w, int canvas_h) override {
    shape_->frame_w = width, shape_->frame_h = height;
    shape_->canvas_w = canvas_w, shape_->canvas_h = canvas_h;
    shape_->fit = zfix::options().any_resolution;
  }
  // FIX (B), as SdlWindow::first_start_size: a first start (no InGameVMode saved) plays 16:9 at the screen's
  // height (resolution.md, the first start; docs/web-trial.md, The page), not at the screen's own shape.
  bool first_start_size(int* w, int* h) override {
    if (!first_start_) return false;
    const int sh = std::clamp(web_screen_height(), 480, 2160);
    *h = sh, *w = (sh * 16 / 9 + 1) & ~1;
    return true;
  }
  void set_first_start(bool on) { first_start_ = on; }

 private:
  SDL_Window* w_;
  sdlfe::FrameShape* shape_;
  bool first_start_ = false;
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

// The game's mouse reads counted, for the input test's status (web_input_status).
struct CountingInput : sdlfe::SdlInput {
  int64_t dx = 0, dy = 0;
  int presses = 0;
  uint8_t was = 0;
  int32_t mouse_state(platform::MouseState* out) override {
    const int32_t r = SdlInput::mouse_state(out);
    if (r == 0) {
      dx += out->x, dy += out->y;
      if ((out->buttons[0] & 0x80) && !(was & 0x80)) ++presses;
      was = out->buttons[0];
    }
    return r;
  }
};
CountingInput* g_input = nullptr;
webfe::PointerWatch* g_pointer = nullptr;
const char* g_state = "";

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

uint32_t crc32(const uint8_t* p, size_t n) {
  static uint32_t table[256];
  if (!table[1])
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
  uint32_t c = 0xffffffffu;
  for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xff] ^ (c >> 8);
  return c ^ 0xffffffffu;
}

// ?filecheck=a,b: each game file read through fopen (web_files.cpp) in a shuffled order of pieces of
// mixed sizes, with seeks, and its CRC32 reported, for tests/web/test_files_ranged.py to compare.
int file_check() {
  char* list = web_query_text("filecheck");
  std::string out = "{\"files\":{";
  static const long kSizes[] = {1, 7, 4096, 65535, 65537, 13, 300000, 131072, 2, 1048577};
  uint32_t seed = 12345;
  auto next = [&seed] { return seed = seed * 1664525u + 1013904223u; };
  bool first = true;
  for (char* t = std::strtok(list, ","); t; t = std::strtok(nullptr, ",")) {
    const std::string path = std::string("/mw3/") + t;
    std::FILE* f = std::fopen(path.c_str(), "rb");
    std::string entry = "{\"error\":\"not opened\"}";
    if (f) {
      std::fseek(f, 0, SEEK_END);
      const long size = std::ftell(f);
      std::vector<uint8_t> buf(static_cast<size_t>(std::max(size, 0L)));
      std::vector<std::pair<long, long>> pieces;
      for (long at = 0, i = 0; at < size; ++i) {
        const long n = std::min(kSizes[i % 10], size - at);
        pieces.push_back({at, n});
        at += n;
      }
      for (size_t i = pieces.size(); i > 1; --i) std::swap(pieces[i - 1], pieces[next() % i]);
      long bad = 0;
      for (const auto& [at, n] : pieces) {
        if (std::fseek(f, at, SEEK_SET) != 0 || std::fread(buf.data() + at, 1, static_cast<size_t>(n), f) != static_cast<size_t>(n))
          ++bad;
        else if (std::ftell(f) != at + n)
          ++bad;
      }
      uint8_t past;  // at the end: nothing more, and EOF set
      std::fseek(f, 0, SEEK_END);
      const bool end_ok = std::fread(&past, 1, 1, f) == 0 && std::feof(f);
      std::fclose(f);
      char e[160];
      std::snprintf(e, sizeof e, "{\"size\":%ld,\"crc\":%u,\"pieces\":%zu,\"bad\":%ld,\"end_ok\":%s}", size,
                    crc32(buf.data(), buf.size()), pieces.size(), bad, end_ok ? "true" : "false");
      entry = e;
    }
    out += (first ? "\"" : ",\"") + std::string(t) + "\":" + entry;
    first = false;
  }
  std::free(list);
  const webfe::FileStats& st = webfe::file_stats();
  char tail[200];
  std::snprintf(tail, sizeof tail, "},\"cached_reads\":%llu,\"cache_mb\":%.1f}", static_cast<unsigned long long>(st.reads),
                st.cached_bytes / 1048576.0);
  out += tail;
  web_report(out.c_str());
  return 0;
}

// ?soundcheck=name[,set]: one game sound through zSound and the SDL mixer, as mw3soundcheck plays it,
// with the page's tap on; its capture is posted as sound.wav for tests/web/test_sound_web.py.
int sound_check(const char* what) {
  std::string name = what, set = "MENU";
  if (const size_t c = name.find(','); c != std::string::npos) set = name.substr(c + 1), name.resize(c);
  static int32_t lod = 2;
  zrdr::init();
  if (!zrdr::open_archive("zbd\\reader.zbd", true)) return web_report("{\"error\":\"no reader.zbd\"}"), 1;
  sdlfe::SdlSoundOutput out;
  zsnd::hooks().output = &out;
  zsnd::hooks().find_var = [](const char* n) -> void* { return std::strcmp(n, "SoundLOD") ? nullptr : &lod; };
  zsnd::init(1);
  if (!zsnd::load(1, "sounds.zrd", nullptr, 0)) return web_report("{\"error\":\"no sounds.zrd\"}"), 1;
  zsnd::load_set(set.c_str());
  zsnd::Object* s = zsnd::find(name.c_str());
  if (!s) return web_report("{\"error\":\"no such sound\"}"), 1;
  // Web Audio running and pulling (a few of its calls) before the sound starts: until then SDL feeds the
  // stream from a timer, and the switch over can shift a sound playing through it (docs/web-trial.md, Sound).
  for (int waited = 0; web_audio_calls() < 4 && waited < 3000; waited += 20) emscripten_sleep(20);
  web_tap(1);
  zsnd::VoiceBase* v = zsnd::play(s, 1.0f);
  int ms = 0;
  for (; v && ms < 5000 && zsnd::status(v) == 1; ms += 20) emscripten_sleep(20);
  emscripten_sleep(400);  // its tail through SDL's stream and the ScriptProcessor's buffers
  web_tap(0);
  const int buffers = web_tap_save("sound.wav");
  zsnd::close_device(nullptr);
  zsnd::shutdown();
  char line[160];
  std::snprintf(line, sizeof line, "{\"sound\":\"%s\",\"played\":%s,\"sounded_ms\":%d,\"buffers\":%d}", name.c_str(),
                v ? "true" : "false", ms, buffers);
  web_report(line);
  return 0;
}

// ?musiccheck=music/trackNN.ext: a track through WebMusicOutput at auxSetVolume 0x8000 (half), paused at
// 300 ms for 200 ms, turned down to 0x4000 at 800 ms, until its end comes to the pump as MCI's notify did;
// the music's tap posted as music.wav for tests/web/test_sound_web.py.
int music_check(const char* path) {
  webfe::WebMusicOutput m;
  m.set_volume(0x8000, 0x8000);
  web_music_tap();
  emscripten_sleep(200);  // the tap's node running
  const bool played = m.play(path);
  const double t0 = emscripten_get_now();
  bool ended = false, paused = false, resumed = false, lowered = false;
  double ended_at = 0;
  while (played && !ended && emscripten_get_now() - t0 < 6000) {
    emscripten_sleep(10);
    const double t = emscripten_get_now() - t0;
    if (!paused && t >= 300) m.pause(), paused = true;
    if (paused && !resumed && t >= 500) m.resume(), resumed = true;
    if (!lowered && t >= 800) m.set_volume(0x4000, 0x4000), lowered = true;
    SDL_Event e;
    while (SDL_PollEvent(&e))
      if (e.type == sdlfe::SdlPump::music_event()) ended = true, ended_at = emscripten_get_now() - t0;
  }
  emscripten_sleep(300);
  const int buffers = web_music_tap_save("music.wav");
  char line[200];
  std::snprintf(line, sizeof line, "{\"music\":\"%s\",\"played\":%s,\"ended\":%s,\"ended_ms\":%.0f,\"buffers\":%d}", path,
                played ? "true" : "false", ended ? "true" : "false", ended_at, buffers);
  web_report(line);
  return 0;
}

// ?savecheck=write|read (tests/web/test_saves_web.py): the saves folder written through each way the game writes
// (fopen, a C++ stream, the registry's file, a rename, a delete), or listed with each file's CRC-32, to check
// what a closed and reopened page kept.
int save_check(const std::string& what) {
  namespace fs = std::filesystem;
  std::error_code ec;
  std::string out;
  if (what == "write") {
    fs::create_directories("/save/pilots/games", ec);
    fs::create_directories("/save/keys", ec);
    if (std::FILE* f = std::fopen("/save/pilots/Bob.mw3", "wb")) std::fputs("bob's pilot", f), std::fclose(f);
    std::ofstream("/save/pilots/games/Bob0101.mw3", std::ios::binary) << "bob's c1m1";
    {
      platform::RegFile reg("/save/settings.reg");
      reg.open("Software\\MicroProse\\MechWarrior 3", true, true);
      reg.write(true, "SaveCheck", 1, "web", 4);
      reg.close(true);
    }
    std::ofstream("/save/keys/default.tmp", std::ios::binary) << "keys";
    fs::rename("/save/keys/default.tmp", "/save/keys/default.cfg", ec);
    std::ofstream("/save/pilots/Old.mw3", std::ios::binary) << "deleted";
    fs::remove("/save/pilots/Old.mw3", ec);
    out = "{\"wrote\":true}";
  } else {
    out = "{\"files\":{";
    bool first = true;
    for (auto it = fs::recursive_directory_iterator("/save", ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
      if (!it->is_regular_file(ec)) continue;
      std::ifstream f(it->path(), std::ios::binary);
      const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      char crc[16];
      std::snprintf(crc, sizeof crc, "%u", rekit::zip_crc(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
      out += std::string(first ? "" : ",") + "\"" + fs::relative(it->path(), "/save").generic_string() + "\":" + crc;
      first = false;
    }
    out += "}}";
  }
  web_report(out.c_str());
  return 0;
}

// ?padcheck=1: each browser pad (the page's made-up ones under ?pads=) read as the game reads a joystick, as
// tests/test_sdl_frontend.cpp's virtual gamepad: at rest, then (Module.mw3PadPress) the right trigger, the left
// stick right, the right stick up, A, Start and the d-pad down-left.
EM_JS(void, web_pad_press, (int index), { Module.mw3PadPress(index); });
int pad_check() {
  int n = 0;
  SDL_JoystickID* ids = SDL_GetJoysticks(&n);
  std::string out = "{\"pads\":[";
  for (int i = 0; i < n; ++i) {
    sdlfe::SdlInput in;
    in.joystick_want = SDL_GetJoystickNameForID(ids[i]) ? SDL_GetJoystickNameForID(ids[i]) : "";
    const bool opened = in.open(platform::Input::kJoystick);
    uint32_t flags = 1, axes = 0;
    if (opened) in.joystick_caps(&flags, &axes);
    for (uint32_t k = 0; opened && k < 6; ++k) {  // zInput's setup (joy_setup_as_zinput)
      char name[64];
      if (in.joystick_object_name(4 * k, name, sizeof name) != 0) continue;
      in.joystick_set_range(4 * k, -1000, 1000);
      in.joystick_set_deadzone(4 * k, k < 2 ? 1000 : k == 2 ? 0 : 2500);
    }
    in.set_cooperative_level(platform::Input::kJoystick, 9);
    in.acquire(platform::Input::kJoystick);
    platform::JoyState rest{}, held{};
    SDL_UpdateJoysticks();
    in.joystick_state(&rest);
    web_pad_press(i);
    SDL_UpdateJoysticks();
    in.joystick_state(&held);
    char line[400];
    std::snprintf(line, sizeof line,
                  "%s{\"name\":\"%s\",\"gamepad\":%s,\"axes\":%u,\"rest\":[%d,%d,%d,%d,%d,%d],"
                  "\"x\":%d,\"z\":%d,\"ry\":%d,\"a\":%d,\"b\":%d,\"start\":%d,\"pov\":%u}",
                  i ? "," : "", in.joystick_want.c_str(), SDL_IsGamepad(ids[i]) ? "true" : "false", axes, rest.x, rest.y,
                  rest.z, rest.rx, rest.ry, rest.rz, held.x, held.z, held.ry, held.buttons[0], held.buttons[1],
                  held.buttons[7], held.pov[0]);
    out += line;
    in.close(platform::Input::kJoystick);
  }
  SDL_free(ids);
  out += "]}";
  web_report(out.c_str());
  return 0;
}

// The input test's view (tests/web/test_input_web.py): the game's state, the pointer lock, SDL's relative mode,
// the mouse held, and what the game's mouse reads have added up.
extern "C" EMSCRIPTEN_KEEPALIVE const char* web_input_status() {
  static char line[500];
  if (!g_input) return "{}";
  // The page's test (tests/web/test_page_web.py): the frame, the window in CSS pixels and in the canvas's, and
  // where the frame sits in it.
  int ww = 0, wh = 0, pw = 0, ph = 0;
  if (g_input->window) SDL_GetWindowSize(g_input->window, &ww, &wh), SDL_GetWindowSizeInPixels(g_input->window, &pw, &ph);
  const sdlfe::FrameShape sh = g_input->shape ? *g_input->shape : sdlfe::FrameShape{};
  const sdlfe::FitRect r = sdlfe::fit_rect(static_cast<float>(pw), static_cast<float>(ph), sh);
  std::snprintf(line, sizeof line,
                "{\"state\":\"%s\",\"locked\":%s,\"relative\":%s,\"captured\":%s,\"dx\":%lld,\"dy\":%lld,"
                "\"presses\":%d,\"let_go\":%d,\"frame\":[%d,%d],\"fit\":%s,\"window\":[%d,%d],\"pixels\":[%d,%d],"
                "\"rect\":[%.0f,%.0f,%.0f,%.0f]}",
                g_state, webfe::pointer_locked() ? "true" : "false",
                g_input->window && SDL_GetWindowRelativeMouseMode(g_input->window) ? "true" : "false",
                g_input->captured() ? "true" : "false", static_cast<long long>(g_input->dx),
                static_cast<long long>(g_input->dy), g_input->presses, g_pointer ? g_pointer->let_go_count() : 0,
                sh.frame_w, sh.frame_h, sh.fit ? "true" : "false", ww, wh, pw, ph, r.x, r.y, r.w, r.h);
  return line;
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
  zutl::on_found() = trace_found;
  char* replay = web_query_text("replay");  // ?replay=<recording url>&shots=a,b: the renderer comparison
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_JOYSTICK)) {
    std::printf("mw3: SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  // The canvas is sized by the page (CSS, filling it; a replay's 1280 x 960): resizable, SDL follows the page's size
  // (a resize, fullscreen) in the canvas's pixels, one a CSS pixel as natively a point (no high density).
  SDL_Window* sdl_window = SDL_CreateWindow("MechWarrior 3", 2 * kW, 2 * kH, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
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
  if (const int installed = upgrades::web_install_if_asked(); installed >= 0) return installed;  // the disc picked
  char* check = web_query_text("filecheck");  // ?filecheck=a,b: the range layer's test
  const bool checking = check[0] != 0;
  std::free(check);
  if (checking) return file_check();
  if (web_query_int("padcheck", 0)) return pad_check();
  char* save_what = web_query_text("savecheck");  // ?savecheck=write|read: the saves' test
  if (save_what[0]) {
    const int r = save_check(save_what);
    std::free(save_what);
    return r;
  }
  std::free(save_what);
  char* track = web_query_text("musiccheck");  // ?musiccheck=music/trackNN.ext: the music's test
  if (track[0]) {
    zutl::mount("/mw3");
    const int r = music_check(track);
    std::free(track);
    return r;
  }
  std::free(track);
  char* sound_name = web_query_text("soundcheck");  // ?soundcheck=name[,set]: the sound's test
  if (sound_name[0]) {
    zutl::mount("/mw3");
    const int r = sound_check(sound_name);
    std::free(sound_name);
    return r;
  }
  std::free(sound_name);

  // The player's folder is at /mw3 (the page made its tree; files arrive on use), the saves at /save.
  zutl::mount("/mw3");
  zutl::set_write_dir("/save");
  zutl::mounts().confined = true;
  if (zutl::any_case("/mw3", "zbd/reader.zbd").empty()) {
    std::printf("mw3: no MechWarrior 3 folder\n");
    return 1;
  }

  WebWindow window(sdl_window, &shape);
  CountingInput input;
  input.window = sdl_window;
  input.shape = &shape;
  webfe::install_input_rules(sdl_window);
  webfe::PointerWatch pointer;
  g_input = &input, g_pointer = &pointer;
  sdlfe::SdlZinHost zin_host(&input);
  zin::set_host(&zin_host);
  WebClock clock;
  WebAlert alert;
  sdlfe::SdlScreen2D screen(&render);
  sdlfe::SdlSoundOutput sound;  // through Web Audio, heard once the player has clicked or pressed a key
  webfe::WebMusicOutput music;
  mech3::MountFiles files;
  // The registry's keys as a file in the write folder, as natively (docs/settings.md); kept with the saves.
  platform::RegFile settings("/save/settings.reg");

  // As the launcher's PLAY (game_setup.h, start_check): a folder the game cannot start from said plainly, the
  // missions that will not load said and played past.
  const mech3::setup::Result found = mech3::setup::start_check("/mw3", "/save", false);
  for (const std::string& w : found.warnings) web_problem(w.c_str(), 0);
  if (!found.ok) {
    std::string said = found.summary;
    const size_t at = said.find(" /mw3 has ");
    if (at != std::string::npos) said.replace(at, 10, " the folder has ");
    web_problem(said.c_str(), 1);
    web_report(("{\"problem\":\"" + said + "\"}").c_str());
    return 1;
  }

  mech3::Platform p;
  p.window = &window, p.alert = &alert, p.clock = &clock, p.input = &input, p.sound = &sound;
  p.music = &music, p.files = &files, p.render = &render, p.screen = &screen, p.settings = &settings;
  p.window_width = kW, p.window_height = kH;
  p.ram_mb = 2048;

  // ?chain=new:N (resume:N, kills:N, retry:N): the campaign as a player plays it, as --campaign-chain
  // (campaign_chain.h), without its shots; ?framems=N each pass N ms on the game's clock and ?seed=N every srand's
  // seed, as --frame-ms and --seed, so a run repeats the native one.
  char* chain_arg = web_query_text("chain");
  clock.frame_ms = static_cast<uint32_t>(std::max(0, web_query_int("framems", 0)));
  if (const int seed = web_query_int("seed", -1); seed >= 0) {
    crt::rand_fixed_seed() = static_cast<uint32_t>(seed);
    std::printf("mw3: rand seeded with %d\n", seed);
  }
  char* mission = web_query_text("mission");  // c1m1: straight into it, as --mission does
  const int frames_wanted = web_query_int("frames", 0);  // 3D frames once in a mission
  const int secs = web_query_int("secs", 0);              // or a time limit
  const bool briefing = web_query_int("briefing", 0) != 0;
  // A player's start plays a first start 16:9, as natively; a check (?frames, ?secs, ?chain) keeps the original's
  // 640x480, as natively. ?wide=1 or 0 says which, for the page's test.
  window.set_first_start(web_query_int("wide", frames_wanted == 0 && secs == 0 && !chain_arg[0] ? 1 : 0) != 0);
  int result = 1;
  {
    mech3::GameEngine engine(p, "mech3.exe -nofmv");
    sdlfe::SdlTwodHost host(&engine, &input, &window);
    ztwod::set_host(&host);
    mech3::reset_states();
    mech3::Mech3App app(&engine);
    mech3::set_app(&app);
    // FIX (A): the page is a window: the menus leave the mouse free, a mission's is held through the browser's
    // pointer lock and let go when the browser takes it back (web_input.h), as natively in a window.
    input.windowed = [] { return true; };
    input.in_mission = [&app] { return app.current() == &mech3::states().core; };
    input.pointer_free = [] { return mech3::editor_state().active != 0; };
    input.absolute_cursor = [](float x, float y) {
      zin::mouse_from_cursor(static_cast<int32_t>(std::lround(x)), static_cast<int32_t>(std::lround(y)));
    };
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
    std::unique_ptr<sdlfe::CampaignChain> chain;
    if (chain_arg[0]) {
      const std::string c = chain_arg;
      sdlfe::ChainOptions co;
      co.resume = c.rfind("resume", 0) == 0;
      co.retry = c.rfind("retry", 0) == 0;
      co.kills = co.retry || c.rfind("kills", 0) == 0;
      if (const size_t colon = c.find(':'); colon != std::string::npos) co.wins = std::atoi(c.c_str() + colon + 1);
      chain = std::make_unique<sdlfe::CampaignChain>(engine, app, nullptr, co);
      engine.on_present = [&chain](int) { chain->frame(); };
      pump.should_quit = [&chain] { return chain->done(); };
    }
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
      if (clock.frame_ms) clock.frame();
      pointer.pass(input);
      const char* now = state_name(app);
      g_state = now;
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
    char line[768];
    std::snprintf(line, sizeof line,
                  "{\"result\":%d,\"passes\":%d,\"ms\":%.0f,\"core_ms\":%.0f,\"state\":\"%s\",\"frames\":%d,\"frames2d\":%d,"
                  "\"draws\":%llu,\"vertices\":%llu,\"textures\":%d,\"texture_mb\":%.1f,\"work_avg_ms\":%.2f,\"work_max_ms\":%.1f,"
                  "\"game_files\":%d,\"cached_reads\":%llu,\"cache_mb\":%.1f}",
                  result, passes, emscripten_get_now() - t0, core_at ? core_at - t0 : 0.0, last, render.frames, screen.frames,
                  static_cast<unsigned long long>(render.draws), static_cast<unsigned long long>(render.vertices_in),
                  render.textures_made, render.texture_bytes / 1048576.0, work.frames ? work.ms / work.frames : 0.0, work.max,
                  webfe::file_stats().files, static_cast<unsigned long long>(webfe::file_stats().reads),
                  webfe::file_stats().cached_bytes / 1048576.0);
    std::printf("mw3: done %s\n", line);
    web_report(line);
    ztwod::set_host(nullptr);
    mech3::set_app(nullptr);
    g_input = nullptr, g_pointer = nullptr;
  }
  std::free(mission);
  std::free(chain_arg);
  std::free(replay);
  zin::set_host(nullptr);
  return result;
}
