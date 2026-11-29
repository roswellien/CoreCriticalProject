#include "frontend/sdl/sdl_install.h"
#include "frontend/sdl/system_pickers.h"
#include "gamez/zutil/zutl_path.h"
#include "rekit/family_root.h"
#include "rekit/hash.h"
#include "rekit/search.h"

#include <sstream>
#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>


namespace sdlfe {

namespace fs = std::filesystem;

namespace {
std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}
std::string trimmed(std::string s) {
  while (!s.empty() && (s.back() == '/' || s.back() == '\\' || s.back() == ' ')) s.pop_back();
  return s;
}
std::string parent(const std::string& p) { return fs::path(p).parent_path().string(); }
}  // namespace

bool install_valid(const std::string& dir, std::string* missing) {
  std::error_code ec;
  if (!dir.empty() && fs::is_regular_file(zutl::any_case(dir, "zbd/reader.zbd"), ec)) return true;
  if (missing) {
    *missing = dir.empty() || !fs::is_directory(zutl::any_case(dir, "zbd"), ec) ? "zbd\\" : "zbd\\reader.zbd";
    if (dir.empty() || !fs::is_directory(zutl::any_case(dir, "video"), ec)) *missing += " and video\\";
  }
  return false;
}

std::string install_of_pick(const std::string& file) {
  std::string dir = trimmed(file);
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) dir = parent(dir);  // a file: its folder
  const std::string name = lower(fs::path(dir).filename().string());
  if ((name == "zbd" || name == "video") && !install_valid(dir)) dir = parent(dir);
  return dir;
}

std::string pick_source(const std::string& file, const std::vector<std::string>& kinds) {
  std::error_code ec;
  if (fs::is_directory(file, ec)) return file;
  const std::string ext = lower(fs::path(file).extension().string());
  const std::string bare = ext.empty() ? ext : ext.substr(1);
  if (bare == "bin") {  // a cue sheet's data file: the sheet
    for (const char* c : {".cue", ".CUE"}) {
      const fs::path cue = fs::path(file).replace_extension(c);
      if (fs::is_regular_file(cue, ec)) return cue.string();
    }
  }
  for (const std::string& k : kinds)
    if (bare == k) return file;
  return install_of_pick(file);
}

// MechWarrior 3's and Pirate's Moon's installers (disc SETUP.INS, value.shl):
// SOFTWARE\PUBLISHER_NAME\PRODUCT_NAME\PRODUCT_VERSION gets "Program", and
// InstallationInfo's App Paths entry for PRODUCT_KEY (mech3.exe, both games',
// so the caller checks which). Pirate's Moon's key is "MechWarrior 3 EP1"
// (its install's mw3pm.reg) and it must be installed apart from MechWarrior 3
// (its readme).
std::vector<std::string> install_candidates(bool pirates_moon) {
  rekit::SearchHints h;
  h.registry = {{pirates_moon ? "MicroProse\\MechWarrior 3 EP1\\1.0" : "MicroProse\\MechWarrior 3\\1.0", "Program"}};
  h.app_paths = {"mech3.exe"};
  if (pirates_moon) {
    h.installer_folders = {"MicroProse/MechWarrior 3 Pirate's Moon", "MicroProse/Pirate's Moon"};
    h.other_folders = {"Games/MechWarrior 3 Pirate's Moon", "Games/Pirate's Moon", "Games/PiratesMoon",
                       "MechWarrior 3 Pirate's Moon", "Pirate's Moon", "PiratesMoon"};
  } else {
    h.installer_folders = {"MicroProse/MechWarrior 3", "MicroProse/MechWarrior3"};
    h.other_folders = {"Games/MechWarrior 3", "Games/MechWarrior3", "Games/MW3", "MechWarrior 3", "MechWarrior3", "MW3"};
  }
  // MW3_SEARCH_PROGRAM_DIR (checks): the program's places taken from there, for a drop-in laid out by a test.
  const char* base = SDL_getenv("MW3_SEARCH_PROGRAM_DIR");
  if (!base) base = SDL_GetBasePath();
  return rekit::install_candidates(h, base ? base : "");
}

std::string media_dir(const std::string& install, const std::string& write_dir) {
  if (install.empty()) return write_dir;
  std::error_code ec;
  const std::filesystem::path up = std::filesystem::path(install).parent_path();
  return std::filesystem::is_regular_file(up / kGameFolderMark, ec) ? up.string() : write_dir;
}

bool read_in_place(const std::string& install) {
  std::error_code ec;
  return !install.empty() && fs::is_directory(install, ec) && !fs::exists(fs::path(install) / "mw3-install.txt", ec);
}

namespace {
// UTF-8 names as paths and back, never through the ANSI code page (2026-11-28): the codec's path is built from the
// user folder (C:\\Users\\Jörg\\...) and handed to the helper, so it holds whatever the manifest does.
#if __cplusplus >= 202002L
fs::path u8_path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
#else
fs::path u8_path(const std::string& s) { return fs::u8path(s); }
#endif
std::string u8_string(const fs::path& p) {
  const auto s = p.u8string();  // std::string before C++20, std::u8string from it
  return std::string(s.begin(), s.end());
}
// A file's SHA-256 opened by its path (wide on Windows), "" when it cannot be read.
std::string sha256_of(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return {};
  rekit::Sha256 h;
  std::vector<char> buf(1 << 20);
  while (f.read(buf.data(), static_cast<std::streamsize>(buf.size())) || f.gcount() > 0)
    h.add(reinterpret_cast<const uint8_t*>(buf.data()), static_cast<size_t>(f.gcount()));
  return f.bad() ? std::string() : h.hex();
}
}  // namespace

std::string safe_codec(const std::string& install, const std::string& write_dir, const std::vector<std::string>& shared_roots,
                       std::string* why) {
  std::string ignored;
  std::string& w = why ? *why : ignored;
  w.clear();
  std::error_code ec;
  fs::path src;
  for (const auto& e : fs::directory_iterator(u8_path(install), ec)) {  // any case, as the disc has it
    std::string n = u8_string(e.path().filename());
    for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (n == "ir50_32.dll") src = e.path();
  }
  if (src.empty() || write_dir.empty()) return {};
  const fs::path dir = u8_path(write_dir) / "codec", copy = dir / "Ir50_32.dll";
  fs::create_directories(dir, ec);
  if (!fs::copy_file(src, copy, fs::copy_options::overwrite_existing, ec) || ec)
    return w = "the Indeo codec could not be copied into " + u8_string(fs::path(dir).make_preferred()) + " (" + ec.message() + ")", std::string();
  if (sha256_of(copy) == kIndeoSha256) return u8_string(copy);
  const fs::path in = fs::weakly_canonical(u8_path(install), ec);
  for (const std::string& root : shared_roots) {
    if (root.empty()) continue;
    const fs::path r = fs::weakly_canonical(u8_path(root), ec);
    const fs::path rel = in.lexically_relative(r);
    if (!rel.empty() && *rel.begin() != "..") {
      fs::remove(copy, ec);
      return w = "the Indeo codec in " + u8_string(u8_path(install).make_preferred()) +
                 " is not the one MechWarrior 3 shipped, and that folder is shared by every user of this computer: it is not "
                 "loaded, so the movies play from their converted copies or not at all",
             std::string();
    }
  }
  return u8_string(copy);  // another build in a player's own copy (a disc of another country, perhaps), as before
}

std::vector<std::string> shared_family_roots() {
  std::vector<std::string> roots = {rekit::default_family_root(true)};
  rekit::FamilyRoot r;
  if (rekit::read_family_root(&r) && r.scope == "all") roots.push_back(r.root);
  return roots;
}

std::string own_game_files(const std::string& key, const std::string& from) {
  std::string start = from;
  if (start.empty())
    if (const char* base = SDL_GetBasePath()) start = base;
  if (start.empty()) return {};
  std::error_code ec;
  fs::path p = fs::path(start);
  for (int up = 0; up < 6 && !p.empty(); ++up, p = p.parent_path()) {  // a Mac app's Contents/Resources, then <key>
    const fs::path mark = p / kGameFolderMark;
    if (fs::is_regular_file(mark, ec)) {
      std::ifstream in(mark);
      const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      if (text.find("game=" + key + "\n") == std::string::npos) return {};  // another game's folder
      fs::path files = p / "install";
      return fs::is_directory(files, ec) ? files.make_preferred().string() : std::string();
    }
    if (p == p.parent_path()) break;
  }
  return {};
}

bool save_install(const std::string& write_dir, const std::string& install) {
  // Absolute: a relative folder (mw3 --install-to game/x from the repo) means
  // nothing to the app, which starts in another directory (PR #1, dj0nes).
  std::error_code ec;
  const fs::path abs = install.empty() ? fs::path() : fs::absolute(install, ec);
  return save_config_value(write_dir, "install", ec || abs.empty() ? install : abs.lexically_normal().string());
}

namespace {
// mw3.cfg's lines, each with its own ending, byte for byte (a CRLF file stays
// CRLF, a mixed one mixed), and the ending a new line takes: the file's first,
// else the system's.
struct CfgLines {
  std::vector<std::string> lines;  // endings included; the last may have none
#if defined(_WIN32)
  std::string eol = "\r\n";
#else
  std::string eol = "\n";
#endif
};
CfgLines read_cfg_lines(const fs::path& cfg) {
  CfgLines c;
  std::ifstream f(cfg, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  const std::string text = ss.str();
  bool seen = false;
  for (size_t at = 0; at < text.size();) {
    const size_t nl = text.find('\n', at);
    const size_t end = nl == std::string::npos ? text.size() : nl + 1;
    c.lines.push_back(text.substr(at, end - at));
    if (!seen && nl != std::string::npos) seen = true, c.eol = nl > at && text[nl - 1] == '\r' ? "\r\n" : "\n";
    at = end;
  }
  return c;
}
bool write_cfg_lines(const fs::path& cfg, const CfgLines& c) {
  std::ofstream o(cfg, std::ios::binary | std::ios::trunc);
  for (const std::string& l : c.lines) o << l;
  return static_cast<bool>(o);
}
bool is_key(const std::string& line, const std::string& key) { return line.rfind(key + "=", 0) == 0; }
}  // namespace

bool save_config_value(const std::string& write_dir, const std::string& key, const std::string& value) {
  if (write_dir.empty()) return false;
  const fs::path cfg = fs::path(write_dir) / "mw3.cfg";
  CfgLines c = read_cfg_lines(cfg);
  c.lines.erase(std::remove_if(c.lines.begin(), c.lines.end(), [&](const std::string& l) { return is_key(l, key); }), c.lines.end());
  // A last line with no ending gets the file's, so the next one starts its own.
  if (!c.lines.empty() && c.lines.back().back() != '\n') c.lines.back() += c.eol;
  c.lines.insert(c.lines.begin(), key + "=" + value + c.eol);
  return write_cfg_lines(cfg, c);
}

void apply_upgrades_config(const std::string& write_dir, const upgrades::Config& c, bool original) {
  upgrades::apply(c);
  if (upgrades::needs_migrating(c) && !write_dir.empty()) {
    for (const upgrades::Switch& sw : upgrades::switches())
      save_config_value(write_dir, std::string("upgrade_") + sw.key, c.bugfixes ? "1" : "0");
    remove_config_value(write_dir, "bugfixes");
  }
  if (original) zfix::set_upgrades(false);
}

bool remove_config_value(const std::string& write_dir, const std::string& key) {
  if (write_dir.empty()) return false;
  const fs::path cfg = fs::path(write_dir) / "mw3.cfg";
  CfgLines c = read_cfg_lines(cfg);
  const size_t before = c.lines.size();
  c.lines.erase(std::remove_if(c.lines.begin(), c.lines.end(), [&](const std::string& l) { return is_key(l, key); }), c.lines.end());
  if (c.lines.size() == before) return true;
  return write_cfg_lines(cfg, c);
}

namespace {
// Two buttons: true for Browse.
bool ask_browse(const std::string& text) {
  const SDL_MessageBoxButtonData buttons[] = {
      {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Quit"},
      {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Browse..."},
  };
  SDL_MessageBoxData box{};
  box.flags = SDL_MESSAGEBOX_INFORMATION;
  box.title = "Find your MechWarrior 3 installation";
  box.message = text.c_str();
  box.numbuttons = 2;
  box.buttons = buttons;
  int pressed = 0;
  return SDL_ShowMessageBox(&box, &pressed) && pressed == 1;
}

// SDL's open-file dialog, waited on (its answer comes through a callback while
// events are pumped; on Windows from another thread). Empty when cancelled.
std::string pick_file(const std::string& start) {
  struct Wait {
    std::atomic<bool> done{false};
    std::string file;  // set before done
  } w;
  static const SDL_DialogFileFilter filters[] = {{"MechWarrior 3 (Mech3.exe)", "exe"}, {"All files", "*"}};
  auto done = [](void* user, const char* const* list, int) {
    auto* w = static_cast<Wait*>(user);
    if (list && list[0]) w->file = list[0];
    w->done = true;
  };
  sdlfe::open_picker({sdlfe::PickerKind::kOpenFile, done, &w, nullptr, filters, 2, start.empty() ? nullptr : start.c_str()});
  while (!w.done) {
    SDL_Event e;
    SDL_WaitEventTimeout(&e, 50);
  }
  return w.file;
}
}  // namespace

std::string find_install(const std::string& configured, const std::vector<std::string>& more, bool may_ask,
                         bool* found_by_search) {
  if (found_by_search) *found_by_search = false;
  if (install_valid(configured)) return configured;
  if (found_by_search) *found_by_search = true;
  std::vector<std::string> all = install_candidates();
  all.insert(all.end(), more.begin(), more.end());
  for (const std::string& d : all)
    if (install_valid(d)) return d;
  if (!may_ask) return {};
  std::string text =
      "MechWarrior 3 needs the files of an installed MechWarrior 3, any version (its zbd folder).\n\n"
      "Choose Mech3.exe in your MechWarrior 3 folder.";
  if (!configured.empty()) text = "No MechWarrior 3 install at \"" + configured + "\" any more.\n\n" + text;
  std::string start;
  while (ask_browse(text)) {
    const std::string file = pick_file(start);
    if (file.empty()) return {};  // cancelled: quit
    const std::string dir = install_of_pick(file);
    std::string missing;
    if (install_valid(dir, &missing)) return dir;
    start = dir;
    text = "\"" + dir + "\" is not a MechWarrior 3 install: " + missing +
           (missing.find(" and ") != std::string::npos ? " are" : " is") + " missing there.\n\nChoose Mech3.exe in the folder MechWarrior 3 was installed to "
           "(the one that holds zbd and video).";
  }
  return {};
}

}  // namespace sdlfe
