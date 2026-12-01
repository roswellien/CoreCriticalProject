// Ours: the browser trial's install from the disc (docs/web-trial.md, Disc
// images). The native SETUP's own install_from_disc, unchanged, reads the
// picked disc (a cue sheet, an image or the disc's folder) mounted at /src
// through the range reads, and writes /install; the page keeps each file it
// closes in the site's storage as it goes and makes the game's copy of the
// finished install (game-folder.js, the install). Run from main, where the
// program can wait on the page's reads.
#include "upgrades/web/web_install.h"

#include <emscripten.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "mech3/game_setup.h"
#include "rekit/manifest.h"

namespace {

EM_JS(char*, web_install_source, (), {
  const s = Module.mw3Install && Module.mw3Install.source;
  return s ? stringToNewUTF8(s) : 0;
});
EM_JS(char*, web_install_patch, (), {  // the official 1.2 patch's folder, when the player gave it
  return stringToNewUTF8((Module.mw3Install && Module.mw3Install.patch) || "");
});
EM_JS(void, web_install_progress, (const char* stage, double fraction, const char* message), {
  Module.mw3InstallProgress && Module.mw3InstallProgress(UTF8ToString(stage), fraction, UTF8ToString(message));
});
EM_ASYNC_JS(int, web_install_finish, (int ok, const char* json), {
  return await Module.mw3InstallFinish(!!ok, UTF8ToString(json));
});

std::string quoted(const std::string& s) {
  std::string o = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') o += '\\';
    if (c == '\n') o += "\\n";
    else if (static_cast<unsigned char>(c) >= 0x20) o += c;
  }
  return o + "\"";
}

}  // namespace

namespace upgrades {

int web_install_if_asked() {
  char* source = web_install_source();
  if (!source) return -1;
  const std::string from = source;
  std::free(source);
  char* patch_c = web_install_patch();
  const std::string patch = patch_c;
  std::free(patch_c);
  std::printf("mw3: installing from %s%s\n", from.c_str(), patch.empty() ? "" : (" with the patch " + patch).c_str());
  // The 1.0 disc's data, with the 1.2 patch when the player gave it (nothing is fetched); a cue's CD audio as the
  // music, put in the copy's music/ below (the game's music/trackNN, zsnd_cd.h).
  const mech3::setup::Result r = mech3::setup::install_from_disc(
      from, "/install", patch, "/install-music", [](const mech3::setup::Progress& p) {
        web_install_progress(p.stage.c_str(), p.fraction, p.message.c_str());
        return true;
      });
  std::string warnings = "[";
  for (const std::string& w : r.warnings) warnings += (warnings.size() > 1 ? "," : "") + quoted(w);
  warnings += "]";
  const std::string json = "{\"ok\":" + std::string(r.ok ? "true" : "false") + ",\"summary\":" + quoted(r.summary) +
                           ",\"detail\":" + quoted(r.detail) + ",\"version\":" + quoted(r.version) +
                           ",\"files\":" + std::to_string(r.files) + ",\"movies\":" + std::to_string(r.movies) +
                           ",\"bytes\":" + std::to_string(r.bytes) + ",\"warnings\":" + warnings + "}";
  std::printf("mw3: install: %s\n", r.ok ? r.summary.c_str() : (r.summary + " " + r.detail).c_str());
  if (r.ok) {
    // The copy keeps no movies (the page let their bytes go as they were written): its record of the files (for
    // CHECK MY FILES, rekit/manifest.h) made again of what it holds.
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator("/install", ec))
      if (e.is_directory(ec) && e.path().filename() == "video") std::filesystem::remove_all(e.path(), ec);
    for (const auto& e : std::filesystem::directory_iterator("/install-music", ec)) {
      std::filesystem::create_directories("/install/music", ec);
      std::filesystem::rename(e.path(), std::filesystem::path("/install/music") / e.path().filename(), ec);
    }
    std::string why;
    if (!rekit::write_manifest("/install", {}, nullptr, &why)) std::printf("mw3: the record of the files: %s\n", why.c_str());
  }
  return web_install_finish(r.ok, json.c_str()) ? 0 : 1;
}

}  // namespace upgrades
