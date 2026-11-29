#pragma once
// The usual folder and, through the pointer (mech3/data_folder.h), the player's
// data folder, as the game's programs start: mw3, mw3import (the launcher's own:
// launcher_folder.h, on the kit).
#include <SDL3/SDL.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "gamez/zutil/zutl_path.h"
#include "mech3/data_folder.h"
#include "rekit/family_root.h"

namespace sdlfe {

// The usual place; MW3_USUAL_FOLDER names another (checks; set but empty: as the system naming none). The family's
// folder, BattleTech/<Game> (2026-11-22: no longer MicroProse), a player's earlier one moved across once
// (data_folder::family_move): in a package only, so a development build never moves its developer's own folders.
// When SDL names none (XDG_DATA_HOME set but empty, no HOME), the platform's default is made and used, `why` saying
// so (2026-11-29: rekit::fallback_data_folder); "" when that cannot be made or written either, `why` saying why.
inline std::string usual_folder(const char* game = "MechWarrior 3", std::string* why = nullptr) {
  const char* env = std::getenv("MW3_USUAL_FOLDER");
  if (env && *env) return env;
  std::string dir;
  if (!env)
    if (char* p = SDL_GetPrefPath("BattleTech", game)) dir = p, SDL_free(p);
  while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
  if (dir.empty()) {
    std::string said;
    dir = rekit::fallback_data_folder(game, "", &said);  // beside the program: portable mode's, not decided here
    if (why) *why = said;
  }
#if defined(MW3_PACKAGE_BUILD)
  if (dir.empty()) return dir;
  const std::string used = mech3::data_folder::family_move(dir);
  if (used == dir && std::string(game) == "Pirate's Moon") mech3::data_folder::adopt_nested(dir);
  return used;
#else
  return dir.empty() ? dir : mech3::data_folder::family_move(dir, false);
#endif
}

// Windows before 10 1903: a folder of the program's or the data with letters
// outside ASCII fails in odd ways, so it is said at the start (docs/program.md,
// Names on Windows).
inline bool names_usable(const std::string& data, bool ask) {
  if (zutl::narrow_paths_utf8()) return true;
  const char* base = SDL_GetBasePath();
  const std::string program = base ? base : "";
  auto plain = [](const std::string& s) {
    for (const char c : s)
      if (static_cast<unsigned char>(c) >= 0x80) return false;
    return true;
  };
  if (plain(program) && plain(data)) return true;
  const std::string text = "This version of Windows cannot use a folder whose name has letters outside plain English "
                           "(it needs Windows 10 version 1903 or later):\n\n" + (plain(program) ? data : program);
  std::fprintf(stderr, "mw3: %s\n", text.c_str());
  if (ask) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 3", text.c_str(), nullptr);
  return false;
}

// `dir` set to the folder to use. A pointer's folder that cannot be used is said
// and asked about again (a drive to connect), and never replaced by a fresh
// folder: false when the player quits, or at once when `ask` is false. No
// folder at all (the system names none) is said, and false.
inline bool data_folder_at_start(std::string* dir, bool ask, bool* pointer = nullptr, const char* game = "MechWarrior 3") {
  std::string why;
  const std::string usual = usual_folder(game, &why);
  if (!usual.empty() && !why.empty()) std::fprintf(stderr, "mw3: %s\n", why.c_str());
  if (usual.empty()) {
    // Ours (2026-11-29): no folder for the settings and saves, not even the platform's default; played on, nothing
    // would be saved and the player would not know why.
    std::string text = why.empty() ? "the system names no folder for the game's settings and saves" : why;
    text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    text += ". Make that folder one you can write to, or set HOME, and start again.";
    std::fprintf(stderr, "mw3: %s\n", text.c_str());
    if (ask) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "MechWarrior 3", text.c_str(), nullptr);
    return false;
  }
  for (;;) {
    const mech3::data_folder::Resolved r = mech3::data_folder::resolve(usual);
    if (pointer) *pointer = r.pointer;
    if (r.error.empty()) {
      *dir = r.dir;
      return names_usable(r.dir, ask);
    }
    std::fprintf(stderr, "mw3: %s\n", r.error.c_str());
    if (!ask) return false;
    const SDL_MessageBoxButtonData buttons[] = {{SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Try again"},
                                                {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Quit"}};
    SDL_MessageBoxData box{};
    box.flags = SDL_MESSAGEBOX_ERROR, box.title = "MechWarrior 3", box.message = r.error.c_str();
    box.numbuttons = 2, box.buttons = buttons;
    int chose = 0;
    if (!SDL_ShowMessageBox(&box, &chose) || chose != 1) return false;
  }
}

}  // namespace sdlfe
