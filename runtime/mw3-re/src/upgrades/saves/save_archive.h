#pragma once
// Ours: the player's saves as one ZIP file and back (docs/web-trial.md,
// Saves). The browser keeps a page's files in its own storage, which the
// player can't see or copy; this lets them keep a copy of their own and carry
// it to another browser or machine. Plain C++ over a folder, so the native
// builds could offer it too.
#include <cstdint>
#include <string>
#include <vector>

namespace upgrades {

constexpr const char* kSavesMark = "rebuild-saves.txt";  // the first entry of an export

struct SaveExport {
  bool ok = false;
  std::vector<uint8_t> zip;  // stored, not compressed: the saves are small
  int files = 0;
  std::string error;  // in plain words
};
// Every file under `folder` (the write folder: pilots, saved games, settings.reg, mw3.cfg, keys, mods' settings),
// except the kit's Backups folder and the logs, with kSavesMark first.
SaveExport export_saves(const std::string& folder);

struct SaveImport {
  bool ok = false;
  int files = 0, replaced = 0;  // written; of them, ones that were there with other bytes
  std::string backup;           // where the replaced ones were copied first (rekit::back_up), when any
  std::string error;            // in plain words; nothing was changed
};
// An export (or the same files zipped again by the player's own tools, stored or deflated, at the root or in one
// folder) put into `folder`. Every entry is read and checked first, so a bad archive changes nothing: a name out of
// the folder, too many or too large entries, a CRC that doesn't match, or no pilot, settings.reg or mw3.cfg in it
// is refused. Files there with other bytes are backed up first, and nothing is deleted.
SaveImport import_saves(const std::string& zip_path, const std::string& folder);

}  // namespace upgrades
