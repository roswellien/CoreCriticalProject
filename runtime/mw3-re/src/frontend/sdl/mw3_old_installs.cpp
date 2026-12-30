// Ours (2026-11-29): old installs at a player's start (mw3_old_installs.h).
#include "frontend/sdl/mw3_old_installs.h"

#include <cstdlib>
#include <filesystem>

#if defined(_WIN32)
#include "rekit/family_root.h"
#endif

namespace fs = std::filesystem;

namespace sdlfe {

extern const char kMw3KnownFiles[];  // known_files.cpp, written by CMake from tools/package/known-files.txt

namespace {

std::string env(const char* name) {
  const char* v = std::getenv(name);
  return v ? v : "";
}

void add(std::vector<std::string>* list, const std::string& p) {
  if (p.empty()) return;
  for (const std::string& q : *list)
    if (fs::path(q).lexically_normal() == fs::path(p).lexically_normal()) return;
  list->push_back(p);
}

}  // namespace

OldInstallPlaces mw3_old_install_places() {
  OldInstallPlaces p;
  if (!env("RE_KIT_TEST").empty()) {
    const std::string root = env("MW3_OLD_INSTALLS_ROOT");
    if (root.empty()) return p;
    for (const char* kind : {"pf64", "pf32", "userpf"}) add(&p.programs, (fs::path(root) / kind).string());
    for (const char* kind : {"pf64", "userpf"}) add(&p.roots, (fs::path(root) / kind / "BattleTech").string());
    return p;
  }
#if defined(_WIN32)
  add(&p.programs, env("ProgramFiles"));
  add(&p.programs, env("ProgramFiles(x86)"));
  if (const std::string local = env("LOCALAPPDATA"); !local.empty()) add(&p.programs, (fs::path(local) / "Programs").string());
  add(&p.roots, rekit::default_family_root(true));
  add(&p.roots, rekit::default_family_root(false));
  rekit::FamilyRoot r;
  if (rekit::read_family_root(&r)) add(&p.roots, r.root);
#endif
  return p;
}

const char* mw3_known_files_text() { return kMw3KnownFiles; }

bool mw3_old_install_game(const OldInstallPlaces& places, const std::string& write_dir, rekit::OldInstallGame* game, std::string* why) {
  rekit::OldInstallGame g;
  g.key = "mw3";
  for (const std::string& p : places.programs) g.folders.push_back((fs::path(p) / "MechWarrior 3 Rebuild").string());
  for (const std::string& r : places.roots) g.folders.push_back((fs::path(r) / "MechWarrior 3").string());
  g.user_folder = write_dir;
  // MechWarrior 3 alone's, and the shared one every MechWarrior 3 Setup before 1.8.3 used (installer.iss).
  g.app_ids = {"{8C7000EA-0732-4C93-ACD2-A39F84FC8CCD}", "{920C98A6-550D-41A3-839E-540B93B8F40D}"};
  g.players = {"music", "video"};
  if (!rekit::parse_known_files(kMw3KnownFiles, &g.known_files, why)) return false;
  *game = std::move(g);
  return true;
}

OldInstallsStart mw3_clear_old_installs(const rekit::OldInstallGame& game, const std::string& own_dir, const std::string& write_dir) {
  OldInstallsStart out;
  const std::vector<rekit::OldInstall> results = rekit::clear_old_installs(game, own_dir);
  for (const rekit::OldInstall& r : results) out.log.push_back("old installs: " + rekit::old_install_log(r, "MechWarrior 3"));
  out.note = rekit::old_install_note(write_dir, results, "MechWarrior 3");
  return out;
}

}  // namespace sdlfe
