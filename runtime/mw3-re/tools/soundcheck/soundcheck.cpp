// mw3soundcheck: plays one of the game's sounds through the ported zSound on
// SDL3 audio, to hear that the chain works (docs/sound.md section 7).
//
//   build/mw3soundcheck [sound] [set] [lod]     default: menu_select MENU 2
//   build/mw3soundcheck --mix-to FILE.wav [sound] [set] [lod]   no device: the
//                        mixer pulled by hand until the sound ends, its
//                        output (stereo float, 44.1 kHz) written to FILE; the
//                        browser build's sound is compared with it
//                        (tests/web/test_sound_web.py)
//   build/mw3soundcheck --stream-to FILE.wav --after N [sound] [set] [lod]
//                        no device: SDL's own stream from the mixer's 44.1 kHz
//                        to 48 kHz, pulled 2048 frames at a time as the
//                        browser's device pulls it, the sound started after
//                        N pulls; the 48 kHz output written to FILE
//   build/mw3soundcheck --music FILE            a music file through the
//                        game's music player (sdl_music) for 3 s: whether
//                        this build decodes it (.ogg/.flac/.mp3 need SDL3_sound)
//
// Starts zSound as the game does (init, sounds.zrd, the set), plays the sound,
// waits for it to end (at most 5 s), then shuts everything down.
#include <SDL3/SDL.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "frontend/sdl/sdl_music.h"
#include "frontend/sdl/sdl_sound.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zsound/zsnd.h"
#include "gamez/zutil/zutl_path.h"

namespace {
// The mixer without a device: mix() is pulled by the caller.
class OfflineSound : public sdlfe::SdlSoundOutput {
 public:
  int32_t create() override { return 0; }
};

bool write_float_wav(const char* path, const std::vector<float>& lr, int rate) {
  std::FILE* f = std::fopen(path, "wb");
  if (!f) return false;
  const uint32_t data = static_cast<uint32_t>(lr.size() * sizeof(float));
  auto u32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
  auto u16 = [f](uint16_t v) { std::fwrite(&v, 2, 1, f); };
  std::fwrite("RIFF", 1, 4, f), u32(36 + data), std::fwrite("WAVEfmt ", 1, 8, f), u32(16);
  u16(3), u16(2), u32(static_cast<uint32_t>(rate)), u32(static_cast<uint32_t>(rate) * 8), u16(8), u16(32);  // IEEE float
  std::fwrite("data", 1, 4, f), u32(data), std::fwrite(lr.data(), 1, data, f);
  return std::fclose(f) == 0;
}

int music(const char* file) {
  if (!SDL_Init(SDL_INIT_AUDIO)) return std::fprintf(stderr, "SDL: %s\n", SDL_GetError()), 1;
  const std::filesystem::path p(file);
  zutl::mount(p.parent_path().empty() ? "." : p.parent_path().string());
  std::string ext = p.extension().string();
  if (!ext.empty()) ext.erase(0, 1);
  for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  std::printf("mw3soundcheck: .%s %s by this build\n", ext.c_str(), sdlfe::SdlMusicOutput::decodes(ext) ? "decoded" : "not decoded");
  int r = 1;
  {
    sdlfe::SdlMusicOutput m;
    if (m.play(p.filename().string())) {
      SDL_Delay(3000);
      std::printf("mw3soundcheck: %s %s after 3 s\n", file, m.playing() ? "playing" : "stopped");
      r = m.playing() ? 0 : 1;
      m.stop();
    }
  }
  SDL_Quit();
  return r;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc > 2 && std::strcmp(argv[1], "--music") == 0) return music(argv[2]);
  const char* mix_to = nullptr;
  const char* stream_to = nullptr;
  int after = 2;
  if (argc > 2 && std::strcmp(argv[1], "--mix-to") == 0) mix_to = argv[2], argc -= 2, argv += 2;
  if (argc > 4 && std::strcmp(argv[1], "--stream-to") == 0 && std::strcmp(argv[3], "--after") == 0)
    stream_to = argv[2], after = std::atoi(argv[4]), argc -= 4, argv += 4;
  if (stream_to) mix_to = stream_to;  // no device either
  const char* name = argc > 1 ? argv[1] : "menu_select";
  const char* set = argc > 2 ? argv[2] : "MENU";
  static int32_t lod = argc > 3 ? std::atoi(argv[3]) : 2;
  if (!SDL_Init(SDL_INIT_AUDIO)) return std::fprintf(stderr, "SDL: %s\n", SDL_GetError()), 1;
  zutl::mount(MW3_GAME_DIR);
  zrdr::init();
  if (!zrdr::open_archive("zbd\\reader.zbd", true)) return std::fprintf(stderr, "no reader.zbd\n"), 1;
  OfflineSound offline;
  sdlfe::SdlSoundOutput live;
  sdlfe::SdlSoundOutput& out = mix_to ? offline : live;
  zsnd::hooks().output = &out;
  zsnd::hooks().find_var = [](const char* n) -> void* { return std::strcmp(n, "SoundLOD") ? nullptr : &lod; };
  zsnd::init(1);
  if (!zsnd::load(1, "sounds.zrd", nullptr, 0)) return std::fprintf(stderr, "sounds.zrd did not load\n"), 1;
  zsnd::load_set(set);
  zsnd::Object* s = zsnd::find(name);
  if (!s) return std::fprintf(stderr, "no sound %s in set %s\n", name, set), 1;
  SDL_AudioStream* stream = nullptr;
  std::vector<float> pulled;
  auto pull = [&] {  // the browser's device: 2048 frames of 48 kHz a time
    std::vector<float> f(4096);
    SDL_GetAudioStreamData(stream, f.data(), static_cast<int>(f.size() * sizeof(float)));
    pulled.insert(pulled.end(), f.begin(), f.end());
  };
  if (stream_to) {
    const SDL_AudioSpec src{SDL_AUDIO_F32, 2, 44100}, dst{SDL_AUDIO_F32, 2, 48000};
    stream = SDL_CreateAudioStream(&src, &dst);
    SDL_SetAudioStreamGetCallback(
        stream,
        [](void* o, SDL_AudioStream* st, int additional, int) {  // as SdlSoundOutput::callback
          const int frames = additional / static_cast<int>(sizeof(float) * 2);
          if (frames <= 0) return;
          std::vector<float> b(static_cast<size_t>(frames) * 2, 0.0f);
          static_cast<sdlfe::SdlSoundOutput*>(o)->mix(b.data(), frames);
          SDL_PutAudioStreamData(st, b.data(), frames * static_cast<int>(sizeof(float) * 2));
        },
        &out);
    for (int i = 0; i < after; ++i) pull();
  }
  zsnd::VoiceBase* v = zsnd::play(s, 1.0f);
  std::printf("playing %s: %s\n", name, v ? "yes" : "no");
  int ms = 0;
  if (stream_to) {
    for (int i = 0; i < 40 && (out.playing_count() > 0 || i < 4); ++i) pull();
    SDL_DestroyAudioStream(stream);
    if (!write_float_wav(stream_to, pulled, 48000)) return std::fprintf(stderr, "cannot write %s\n", stream_to), 1;
    std::printf("streamed %zu frames to %s\n", pulled.size() / 2, stream_to);
  } else if (mix_to) {  // 1024 frames at a time (23 ms) until it ends, at most 5 s
    std::vector<float> all, part;
    for (; v && ms < 5000 && out.playing_count() > 0; ms += 23) {
      part.assign(2048, 0.0f);
      out.mix(part.data(), 1024);
      all.insert(all.end(), part.begin(), part.end());
    }
    if (!write_float_wav(mix_to, all, 44100)) return std::fprintf(stderr, "cannot write %s\n", mix_to), 1;
    std::printf("mixed %zu frames to %s\n", all.size() / 2, mix_to);
  }
  for (; !mix_to && v && ms < 5000 && zsnd::status(v) == 1; ms += 20) SDL_Delay(20);
  std::printf("sounded for about %d ms\n", ms);
  std::printf("buffers still sounding: %d\n", out.playing_count());
  zsnd::close_device(nullptr);
  zsnd::shutdown();
  SDL_Quit();
  return 0;
}
