#include "upgrades/mods/entry_run.h"
#include "upgrades/mods/campaign_cards.h"
#include "upgrades/mods/campaign_entries.h"
#include "upgrades/mods/ia_mods.h"

namespace mech3 {

EntryRun& entry_run() {
  static EntryRun r;
  return r;
}

ChooserRun& chooser_run() {
  static ChooserRun r;
  return r;
}

std::string chooser_failure_message(const std::string& code) {
  if (code.empty()) return {};
  if (code == kChooserFailedStorage)
    return "The campaign's storage folder could not be created or written.";
  if (code == kChooserFailedModsMissing)
    return "Some mods required by this campaign are missing or unusable.";
  if (code == kChooserFailedMountRefused)
    return "The campaign could not be loaded from its mounted mods.";
  if (code == kChooserFailedCampaignUnavailable)
    return "This campaign is unavailable or could not be read.";
  return "This campaign could not be started.";
}

void chooser_apply_open(const std::string& write_dir, const std::string& requested_entry,
                        const std::string& failed_code) {
  ChooserRun& run = chooser_run();
  run = {};
  const std::vector<CampaignCard> cards = campaign_cards(write_dir);
  bool has_custom = false;
  bool requested_present = false;
  for (const CampaignCard& card : cards) {
    if (!card.original) has_custom = true;
    if (card.entry == requested_entry) requested_present = true;
  }
  if (!has_custom) return;
  run.open = true;
  run.entry = requested_present ? requested_entry : official_entries().front().id;
  run.failed = failed_code;
}

std::string entry_validate_for_start(const std::string& write_dir, const std::string& id,
                                     CampaignEntry* out_entry, std::string* why) {
  std::string local_why;
  std::string& message = why ? *why : local_why;
  message.clear();
  const std::vector<ModInfo> mods = mods_found(write_dir);
  const std::vector<CampaignEntry> all = campaign_entries_from(write_dir, mods);
  const CampaignEntry* e = find_entry(all, id);
  if (!e) {
    message = "there is no such campaign";
    return kChooserFailedCampaignUnavailable;
  }
  if (e->missing || !e->error.empty()) {
    message = e->error.empty() ? "the campaign is missing" : e->error;
    return kChooserFailedCampaignUnavailable;
  }
  for (const std::string& m : entry_missing_mods_from(write_dir, *e, all, mods))
    message += (message.empty() ? "its mods are not all there (untick or import them again): " : ", ") + m;
  if (!message.empty()) return kChooserFailedModsMissing;
  if (!entry_ensure(write_dir, *e, &message)) {
    if (message.empty()) message = "its storage folder could not be prepared";
    return kChooserFailedStorage;
  }
  if (out_entry) *out_entry = *e;
  return {};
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
