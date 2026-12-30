// Ours: a renderer recording (platform/render_record.h) played into the SDL
// GPU renderer in a hidden window, chosen frames saved as BMPs; the browser
// build plays the same file into WebGL2 (docs/web-trial.md, The renderers
// compared).
//
//   mw3r3dreplay <recording> <out dir> <width> <height> <present,present,...>
#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "frontend/sdl/sdl_platform.h"
#include "platform/render_record.h"

int main(int argc, char** argv) {
  if (argc < 6) {
    std::fprintf(stderr, "usage: mw3r3dreplay <recording> <out dir> <width> <height> <present,...>\n");
    return 2;
  }
  const std::string rec = argv[1], out = argv[2];
  const int w = std::atoi(argv[3]), h = std::atoi(argv[4]);
  std::set<int> wanted;
  std::stringstream list(argv[5]);
  for (std::string n; std::getline(list, n, ',');) wanted.insert(std::atoi(n.c_str()));
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "mw3r3dreplay: %s\n", SDL_GetError());
    return 1;
  }
  int saved = 0;
  {
    sdlfe::SdlWindow window;
    if (!window.init(true) || !window.create("", w, h) || !window.render()) {
      std::fprintf(stderr, "mw3r3dreplay: no window: %s\n", SDL_GetError());
      return 1;
    }
    sdlfe::SdlRender3D& r = *window.render();
    std::string why;
    const bool ok = platform::replay_render3d(rec, r, [&](int i) {
      if (!wanted.count(i)) return;
      std::vector<uint32_t> px;
      int fw = 0, fh = 0;
      if (!r.read_back(&px, &fw, &fh)) return;
      for (uint32_t& p : px) p |= 0xff000000u;  // opaque, as the window shows it
      SDL_Surface* s = SDL_CreateSurfaceFrom(fw, fh, SDL_PIXELFORMAT_ARGB8888, px.data(), fw * 4);
      const std::string path = out + "/" + std::to_string(i) + ".bmp";
      if (s && SDL_SaveBMP(s, path.c_str())) ++saved;
      SDL_DestroySurface(s);
    }, &why);
    if (!ok) {
      std::fprintf(stderr, "mw3r3dreplay: %s\n", why.c_str());
      return 1;
    }
    std::printf("mw3r3dreplay: %d frames saved (%s)\n", saved, r.driver_name());
  }
  SDL_Quit();
  return saved == static_cast<int>(wanted.size()) ? 0 : 1;
}
