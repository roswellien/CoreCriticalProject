#include "check.h"
#include "frontend/sdl/core_critical_updates.h"

// Ours (#766): Core Critical's launcher updates the game, so a default configure leaves upstream's own update check,
// update offer and install counts out (MW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES, ON). mw3_main.cpp's menu_hooks then
// hands the menu an empty rekit::sdl::UpdateSource, which is not usable(): the kit's start-up check
// (StartUpdateCheck) returns before any check or count, and the menu's Updates page shows no check.
TEST(core_critical_default_build_has_no_upstream_updates) {
  EXPECT(!sdlfe::kUpstreamUpdates);
}
