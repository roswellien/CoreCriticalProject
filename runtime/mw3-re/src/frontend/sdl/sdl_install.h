// Ours, not the exe's: finding the player's MechWarrior 3 install at start
// (FIX (A): the original was started from its own folder; the port is not).
// mw3.cfg's install= when it still holds the game, else the places the
// original's installer wrote, else a folder dialog. docs/program.md, The
// install.
#pragma once

#include <string>
#include <vector>
#include "rekit/search.h"
#include "upgrades/settings/upgrades.h"

namespace sdlfe {

// A folder that holds the game's data: zbd/reader.zbd (Mech3.exe is not
// needed, the port never runs it, nor video/: movies are optional). `missing`,
// when given, names what is not there ("zbd\", "zbd\ and video\").
bool install_valid(const std::string& dir, std::string* missing = nullptr);

// The install a picked file stands for: its folder, or the folder above when
// the file is in zbd/ or video/ (a picked reader.zbd).
std::string install_of_pick(const std::string& file);

// What the launcher's one picker means (2026-11-02: one option): a
// file of one of `kinds` (extensions, lower case, no dot) is itself the
// source; any other file stands for its folder (Mech3.exe, or any file in an
// installed copy or a disc's folder: install_of_pick, zbd\ and video\ up
// one). A .bin with a .cue of its name beside it is that .cue.
std::string pick_source(const std::string& file, const std::vector<std::string>& kinds);

// The folder the installer's "Program" value names: a folder, or Mech3.exe's
// full path (InstallShield's App Paths default; rekit/search.h).
using rekit::install_of_program_value;

// Where the original may be installed, in order: the installer's registry
// values (HKLM SOFTWARE\MicroProse\MechWarrior 3\1.0 "Program", Pirate's
// Moon's "MechWarrior 3 EP1"; App Paths mech3.exe; their 32-bit and
// VirtualStore views), the installer's default folders, the usual ones, the
// Wine, Proton and Lutris prefixes and the Mac's CrossOver and Whisky
// bottles, then this program's own folder and the one above it. Folders
// only: the caller checks which game each holds (map_source). The search is
// the kit's (rekit::install_candidates); these are its hints.
std::vector<std::string> install_candidates(bool pirates_moon = false);

// Ours (2026-11-22): a game's own folder, picked (sdl_games.h game_folder_in), carries this mark; its game
// files are <folder>/install, and its music and converted movies <folder>/music and <folder>/video.
constexpr const char* kGameFolderMark = "rebuild-game-folder.txt";
// Where the game's music and converted movies go and are looked for: the folder above `install` when it is a
// game's own folder (the mark), else the user folder `write_dir`, as before.
std::string media_dir(const std::string& install, const std::string& write_dir);
// The game files in this program's own game folder (issue #10, 2026-11-23): the nearest folder above `from` (this
// program's folder when empty) carrying the mark with game=`key`, its install/; "" when there is none, the mark is
// another game's, or it holds no install/ yet.
std::string own_game_files(const std::string& key, const std::string& from = {});
// An installed copy found on this computer is read where it is (2026-11-28, the kit's DESIGN.md, A player's own copy
// is read where it is), except one a rebuild's own copying made (its mw3-install.txt): that one is copied into the
// game's folder as before (issue #10, 2026-11-23).
bool read_in_place(const std::string& install);
// The Indeo 5 codec the movies' 32-bit helper loads (Windows; ours, FIX (A): sdl_vfw.h), made safe to load
// (2026-11-28): the install's Ir50_32.dll copied into this user's own folder (<write_dir>/codec), the copy hashed and
// loaded, so the file checked is the file loaded. The build MechWarrior 3 shipped (kIndeoSha256) always; another only
// when the install is in none of `shared_roots` (the all-users family folders, which every user can write): there it
// is refused and `why` says so. "" when there is none, none may be loaded, or the copy fails.
inline constexpr const char* kIndeoSha256 = "56760e0ea8c8709f4a0c34bee7289a87188aedd8bddfd05f8f62bee2f3f91238";
std::string safe_codec(const std::string& install, const std::string& write_dir, const std::vector<std::string>& shared_roots,
                       std::string* why);
// The all-users family folders: the platform's default and the recorded root when its scope is all users.
std::vector<std::string> shared_family_roots();

// mw3.cfg's install= line set to `install` (added, or replacing the old one),
// the other lines kept; false when the file cannot be written.
bool save_install(const std::string& write_dir, const std::string& install);
// mw3.cfg's KEY=VALUE line set (first, any other KEY= line dropped).
bool save_config_value(const std::string& write_dir, const std::string& key, const std::string& value);
// The key's line taken out of mw3.cfg (ours: 1.0.x's bugfixes= once migrated).
bool remove_config_value(const std::string& write_dir, const std::string& key);
// The Upgrades page's five from mw3.cfg's lines into zfix (ours): 1.0.x's
// bugfixes= written as the five keys and dropped; --original all five off for
// the run, nothing saved.
void apply_upgrades_config(const std::string& write_dir, const upgrades::Config& c, bool original);

// The search: the first valid of `configured` (mw3.cfg's) and the
// candidates; with `may_ask`, else a message box and a file dialog until a
// valid folder is picked (a wrong one says what it lacks and asks again).
// Empty when none: Quit or Cancel, or not allowed to ask.
// `found_by_search`: the result did not come from `configured`.
std::string find_install(const std::string& configured, const std::vector<std::string>& more, bool may_ask,
                         bool* found_by_search);

}  // namespace sdlfe
