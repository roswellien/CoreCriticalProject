#include "upgrades/mods/entry_run.h"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/ia_mods.h"

namespace mech3 {

EntryRun& entry_run() {
  static EntryRun r;
  return r;
}

LauncherRun& launcher_run() {
  static LauncherRun r;
  return r;
}

std::string launcher_start_entry(const std::string& write_dir) {
  if (!entry_ticks(write_dir, kIaEntry).empty()) return kIaEntry;
  if (!entry_ticks(write_dir, kMpEntry).empty()) return kMpEntry;
  return {};
}

bool launcher_mode_restart(const std::vector<std::string>& mounted,
                           const std::vector<std::string>& wanted) {
  return mounted != wanted;
}

}  // namespace mech3
