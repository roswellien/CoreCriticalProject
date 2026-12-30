#include "frontend/web/web_music.h"

#include <SDL3/SDL.h>
#include <emscripten.h>

#include <cstdio>

#include "frontend/sdl/sdl_platform.h"
#include "gamez/zutil/zutl_path.h"

namespace {

// The page's player (mw3-page.js, Module.mw3Music): it reads and decodes the file and plays it; false when
// the file is not there.
EM_JS(int, web_music_play, (const char* path), { return Module.mw3Music.play(UTF8ToString(path)) ? 1 : 0; });
EM_JS(void, web_music_stop, (), { Module.mw3Music.stop(); });
EM_JS(void, web_music_pause, (int on), { Module.mw3Music.pause(!!on); });
EM_JS(void, web_music_gain, (float g), { Module.mw3Music.gain(g); });

}  // namespace

// The page calls this when a track has played to its end (a stopped one does not end): MCI's notify.
extern "C" EMSCRIPTEN_KEEPALIVE void web_music_ended() {
  SDL_Event e{};
  e.type = sdlfe::SdlPump::music_event();
  SDL_PushEvent(&e);
}

namespace webfe {

bool WebMusicOutput::play(const std::string& path) {
  const std::string host = zutl::find(path.c_str());
  if (host.empty() || !web_music_play(host.c_str())) {
    std::printf("mw3: music: cannot play %s\n", path.c_str());
    return false;
  }
  return true;
}

void WebMusicOutput::stop() { web_music_stop(); }
void WebMusicOutput::pause() { web_music_pause(1); }
void WebMusicOutput::resume() { web_music_pause(0); }

// auxSetVolume's two channels, 0..0xffff each, as one gain (sdl_music.cpp's).
void WebMusicOutput::set_volume(uint16_t left, uint16_t right) {
  web_music_gain((static_cast<float>(left) + static_cast<float>(right)) / (2.0f * 65535.0f));
}

}  // namespace webfe
