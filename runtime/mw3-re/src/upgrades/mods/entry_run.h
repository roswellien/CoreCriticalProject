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

constexpr const char* kChooserFailedStorage = "storage";
constexpr const char* kChooserFailedModsMissing = "mods-missing";
constexpr const char* kChooserFailedMountRefused = "mount-refused";
constexpr const char* kChooserFailedCampaignUnavailable = "campaign-unavailable";

struct EntryRun {
  enum Screen { kNone, kPlay, kInstantAction, kTest, kEdit, kMultiplayer } screen = kNone;
  std::string id;               // the entry (campaign_entries.h)
  std::string mod, campaign;    // a mod's campaign: its folder and campaign= id; "" the game's own
  std::function<void()> leave;  // the program's: the game closed and started again on MODS or chooser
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
  // Ours (#1017): started from the campaign chooser (--from-chooser); leaving restarts onto
  // the chooser instead of MODS, carrying a fixed failure code when late setup failed.
  bool from_chooser = false;
  std::string chooser_failed;
};
EntryRun& entry_run();

// Ours (#1017): campaign chooser session state. `session` persists from PLAY (or
// --from-chooser) until the chooser's BACK; `open` asks MainState::update to open
// the chooser once with `entry` chosen and optional fixed failure code `failed`.
struct ChooserRun {
  bool session = false;
  bool open = false;
  std::string entry;
  std::string failed;
};
ChooserRun& chooser_run();
// Translates a fixed --chooser-failed code into player-facing text; an unknown
// non-empty code yields a general reason, empty yields empty.
std::string chooser_failure_message(const std::string& code);
// Applies --open-chooser ID [--chooser-failed CODE] at session start: selects the
// original when the requested row is gone, and leaves the chooser closed when no
// non-original campaign row exists.
void chooser_apply_open(const std::string& write_dir, const std::string& requested_entry,
                        const std::string& failed_code = {});
// Validates an entry for startup (--entry ID): returns "" with *out_entry on
// success, else one of the fixed failure codes (campaign-unavailable, mods-missing,
// storage) with human-readable details in *why for the log.
std::string entry_validate_for_start(const std::string& write_dir, const std::string& id,
                                     CampaignEntry* out_entry, std::string* why);

// Launcher PLAY keeps the normal main menu. Mounts stay fixed for a game session;
// selecting a mode only needs another session when its ordered mounts differ.
struct LauncherRun {
  enum Mode { kInstantAction, kMultiplayer, kCampaign, kTraining };
  bool enabled = false;
  bool open_campaign = false;
  std::vector<std::string> mounted;
  // True only when another session was requested; false lets the caller open the mode.
  // The second argument marks a campaign start coming from the campaign chooser.
  std::function<bool(Mode, bool)> select;
};
LauncherRun& launcher_run();
std::string launcher_start_entry(const std::string& write_dir);
// Missing/broken ticks or unavailable storage open the mode plain, as at startup.
std::vector<std::string> launcher_mode_mounts(const std::string& write_dir,
                                            const std::string& id, std::string& why);
bool launcher_mode_restart(const std::vector<std::string>& mounted,
                           const std::vector<std::string>& wanted);

}  // namespace mech3
