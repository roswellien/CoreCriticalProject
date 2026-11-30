#pragma once
// Ours: platform::MusicOutput in the browser (docs/web-trial.md, Sound): the
// CD drive behind MCI "cdaudio", as sdl_music.h is natively. The page decodes
// the track file (music/trackNN.ogg, .flac, .mp3 or .wav, whichever the
// browser decodes) and plays it through Web Audio; its end is posted to the
// message pump as MCI's MM_MCINOTIFY was. FIX (A): there is no CD drive, and
// SDL3_sound, which decodes natively, has no browser build.
#include <cstdint>
#include <string>

#include "platform/platform.h"

namespace webfe {

class WebMusicOutput : public platform::MusicOutput {
 public:
  ~WebMusicOutput() override { stop(); }
  bool play(const std::string& path) override;
  void stop() override;
  void pause() override;
  void resume() override;
  void set_volume(uint16_t left, uint16_t right) override;
};

}  // namespace webfe
