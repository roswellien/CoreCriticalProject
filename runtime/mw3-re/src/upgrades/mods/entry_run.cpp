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

void entry_run_plays(EntryRun& run, const CampaignEntry& entry) {
  run.id = entry.id, run.mod = entry.mod;
  run.campaign_mod = entry.played_mod, run.campaign = entry.played_campaign;
}

std::vector<std::string> launcher_mode_mounts(const std::string& write_dir,
                                            const std::string& id, std::string& why) {
  why.clear();
  const auto all = campaign_entries(write_dir);
  const auto* entry = find_entry(all, id);
  if (!entry) {
    why = "there is no such entry";
    return {};
  }
  if (entry->missing || !entry->error.empty()) {
    why = entry->error.empty() ? "the entry is missing" : entry->error;
    return {};
  }
  for (const std::string& mod : entry_missing_mods(write_dir, *entry))
    why += (why.empty() ? "its mods are not all there (untick or import them again): " : ", ") + mod;
  if (!why.empty() || !entry_ensure(write_dir, *entry, &why)) return {};
  return entry_mount_list(write_dir, *entry);
}

bool launcher_mode_restart(const std::vector<std::string>& mounted,
                           const std::vector<std::string>& wanted) {
  return mounted != wanted;
}

}  // namespace mech3
