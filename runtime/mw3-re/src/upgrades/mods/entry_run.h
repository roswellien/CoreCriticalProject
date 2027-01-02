#pragma once
#include <functional>
#include <string>
#include <vector>

// Ours (docs/mods-campaigns-plan.md, Inside a campaign entry): a run started
// into a MODS campaign entry (--entry ID with --entry-play or --entry-ia)
// shows that entry's own screen only, never the main menu: the main menu's
// state opens the screen as soon as it is up, opens it again when a mission
// comes back to it, and the screen's BACK leaves (the program starts again
// plain, on MODS). Unset, the original's main menu.
namespace mech3 {
struct CampaignEntry;

struct EntryRun {
  enum Screen { kNone, kPlay, kInstantAction, kTest, kEdit, kMultiplayer } screen = kNone;
  std::string id;               // the entry (campaign_entries.h)
  std::string mod;              // the entry's own mod folder; "" the game's own
  // The campaign file it plays (CampaignEntry::played_mod, played_campaign): a copy's is usually in the mod
  // it was copied from, not in `mod`. "" the game's own campaign.
  std::string campaign_mod, campaign;
  std::function<void()> leave;  // the program's: the game closed and started again on MODS
  bool opened = false;          // its screen opened since the main menu was last entered
  bool left = false;            // leave called
  // kTest (docs/modding.md, TEST through entries): the mission the run was
  // started for, played at once with the stand-in pilot; when it ends the
  // MODS screen opens in its test mode for this entry (TEST again in place),
  // and its BACK leaves.
  std::string world;
  int32_t number = 0;
  bool started = false;         // the first mission was started
  std::string said;             // why it could not be, for the test screen
  // kEdit (step 4b): the mission opened in the editor at once; leaving the editor leaves the entry, and MODS
  // opens on `choose` when the session made a copy (upgrades/editor/save_as.h), else on this entry.
  std::string choose;
};
EntryRun& entry_run();
// The run set to play `entry`: its id, its mod and the campaign file it plays. The screen is the caller's.
void entry_run_plays(EntryRun& run, const CampaignEntry& entry);

// Launcher PLAY keeps the normal main menu. Mounts stay fixed for a game session;
// selecting a mode only needs another session when its ordered mounts differ.
struct LauncherRun {
  enum Mode { kInstantAction, kMultiplayer, kCampaign, kTraining };
  bool enabled = false;
  bool open_campaign = false;
  std::vector<std::string> mounted;
  // True only when another session was requested; false lets the caller open the mode.
  std::function<bool(Mode)> select;
};
LauncherRun& launcher_run();
std::string launcher_start_entry(const std::string& write_dir);
// Missing/broken ticks or unavailable storage open the mode plain, as at startup.
std::vector<std::string> launcher_mode_mounts(const std::string& write_dir,
                                            const std::string& id, std::string& why);
bool launcher_mode_restart(const std::vector<std::string>& mounted,
                           const std::vector<std::string>& wanted);

}  // namespace mech3
