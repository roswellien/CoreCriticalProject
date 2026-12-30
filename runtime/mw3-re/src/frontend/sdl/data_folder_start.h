#pragma once
// The usual folder and, through the pointer (mech3/data_folder.h), the player's
// data folder, as the game's programs start: mw3, mw3import (the launcher's own:
// launcher_folder.h, on the kit).
#include <SDL3/SDL.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "gamez/zutil/zutl_path.h"
#include "mech3/data_folder.h"
#include "frontend/sdl/editor_context.h"
#include "upgrades/mods/marked_remove.h"
#include "rekit/family_folder.h"
#include "rekit/family_root.h"
#include "rekit/portable.h"

namespace sdlfe {

// A checked destination snapshot, not a B2 lease or race-safe confinement.
// Call lazily when opening the editor, never during ordinary closed startup.
inline EditorOwnedPaths editor_owned_paths(const std::string& write_root) {
  namespace fs = std::filesystem;
  if (write_root.empty() || write_root.find('\0') != std::string::npos)
    throw std::invalid_argument("editor: explicit write directory required");
  const fs::path selected(write_root);
  // Windows absolute() normalizes away '..'. Resolve only the root first,
  // retaining every supplied component for the ancestor link checks below.
  const fs::path absolute_root = selected.is_absolute() ? selected :
      (selected.has_root_path() ? fs::absolute(selected.root_path()) : fs::current_path()) / selected.relative_path();
  // Check the supplied spelling too: normalization must not hide a linked
  // ancestor before '..'. Standalone writeRoot == install remains supported.
  fs::path ancestor = absolute_root.root_path();
  for (const auto& part : absolute_root.relative_path()) {
    ancestor /= part;
    if (mech3::path_is_link(ancestor.string()) || !fs::is_directory(ancestor))
      throw std::runtime_error("editor: write directory ancestor is linked or unusable");
  }
  const fs::path root = absolute_root.lexically_normal();
  const fs::path child = root / "editor";
  const fs::path ini = child / "imgui.ini", log = child / "imgui_log.txt";
  if (mech3::path_is_link(child.string())) throw std::runtime_error("editor: metadata directory is linked");
  if (fs::exists(child) && !fs::is_directory(child))
    throw std::runtime_error("editor: metadata directory is not a directory");
  // Validate both leaves before creating anything; preserve existing data on
  // a bad second leaf. An append open tests access without truncation.
  for (const auto& leaf : {ini, log}) {
    if (mech3::path_is_link(leaf.string())) throw std::runtime_error("editor: metadata file is linked");
    if (fs::exists(leaf) && (!fs::is_regular_file(leaf) || fs::hard_link_count(leaf) != 1))
      throw std::runtime_error("editor: metadata file is not a unique regular file");
  }
  fs::create_directory(child);
  bool made_ini = false, made_log = false;
  try {
    for (const auto& leaf : {ini, log}) {
      const bool existed = fs::exists(leaf);
      if (!existed) (leaf == ini ? made_ini : made_log) = true;
      std::ofstream probe(leaf, std::ios::binary | std::ios::app);
      if (!probe) throw std::runtime_error("editor: metadata destination is not writable");
      probe.close();
      if (!probe) throw std::runtime_error("editor: metadata destination close failed");
    }
  } catch (...) {
    // Remove only newly created empty leaves, never preexisting files or a tree.
    std::error_code ignored;
    if (made_ini) fs::remove(ini, ignored);
    if (made_log) fs::remove(log, ignored);
    throw;
  }
  return {ini.generic_string(), log.generic_string()};
}

// Portable (rekit/portable.h, 2026-11-30; Windows): portable.txt beside the program keeps the player's files in its
// user-data. Set once, before any folder or family lookup (the family record, old installs and family_move follow it).
inline const rekit::Portable& portable_at_start() {
  static const bool set = [] {
    const char* base = SDL_GetBasePath();
    rekit::use_portable(rekit::portable_mode(base ? base : ""));
    return true;
  }();
  (void)set;
  return rekit::portable();
}

// The start's words about it, once (the menu corner's start note): portable.txt here but the folder can't be written,
// or what came in from the usual folder.
inline std::string& portable_start_note() {
  static std::string s;
  return s;
}

// A portable copy's first start: the player's pilots, saved controls and key bindings, and the options file
// (settings.reg: no paths in it; mw3.cfg has them, and stays out) copied in from the usual folder, never moved, or from
// where MY DATA FOLDER's pointer there names (read only). Once (the kit's portable-copied.txt).
inline std::string portable_copy_in(const std::string& data, const char* game) {
  namespace fs = std::filesystem;
  const std::string base = rekit::user_data_base();
  fs::path from = base.empty() ? fs::path() : fs::path(base) / rekit::kFamilyOrg / game;  // never made: only read
  std::error_code ec;
  if (std::ifstream ptr(from / mech3::data_folder::kPointer); !from.empty() && ptr) {
    std::string line;
    std::getline(ptr, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    const fs::path to = zutl::path_from_config(line);
    if (!line.empty() && fs::is_regular_file(to / mech3::data_folder::kMarker, ec)) from = to;
  }
  rekit::PortableCarry carry;
  carry.saves = {"pilots", "configs", "keys"};
  carry.settings = {"settings.reg"};
  const rekit::PortableCopyIn c = rekit::copy_in_once(from.string(), data, carry);
  for (const std::string& n : c.names) std::printf("mw3: portable: %s copied in from %s\n", n.c_str(), from.string().c_str());
  for (const std::string& n : c.left) std::printf("mw3: portable: %s not copied\n", n.c_str());
  if (!c.error.empty()) std::printf("mw3: portable: the copy-in failed: %s\n", c.error.c_str());
  return rekit::portable_note(rekit::portable(), c, game, from.string());
}

// The usual place; MW3_USUAL_FOLDER names another (checks; set but empty: as the system naming none). The family's
// folder, BattleTech/<Game> (2026-11-22: no longer MicroProse), a player's earlier one moved across once
// (data_folder::family_move): in a package only, so a development build never moves its developer's own folders.
// When SDL names none (XDG_DATA_HOME set but empty, no HOME), the platform's default is made and used, `why` saying
// so (2026-11-29: rekit::fallback_data_folder); "" when that cannot be made or written either, `why` saying why.
inline std::string usual_folder(const char* game = "MechWarrior 3", std::string* why = nullptr) {
  const char* env = std::getenv("MW3_USUAL_FOLDER");
  if (env && *env) return env;
  if (const rekit::Portable& p = portable_at_start(); p.on) return p.data;  // <program folder>/user-data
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
  if (const rekit::Portable& p = portable_at_start(); p.on && usual == p.data) {  // no pointer followed
    portable_start_note() = portable_copy_in(p.data, game);
    *dir = p.data;
    return names_usable(p.data, ask);
  } else if (p.marked && !p.on) {  // logged each start, in the corner once for this copy (its folder in the mark)
    const std::string words = rekit::portable_note(p, {}, game, usual);
    std::printf("mw3: portable: %s\n", words.c_str());
    const char* base = SDL_GetBasePath();
    const std::filesystem::path said = std::filesystem::path(usual) / "portable-unwritable-said.txt";
    std::string was;
    if (std::ifstream in(said); in) std::getline(in, was);
    if (was != (base ? base : "")) {
      portable_start_note() = words;
      std::ofstream(said) << (base ? base : "") << "\n";
    }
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
