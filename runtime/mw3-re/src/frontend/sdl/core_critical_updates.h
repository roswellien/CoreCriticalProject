#pragma once

// Core Critical: whether upstream mech3-re's own updates are built in (CMake's MW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES,
// ON by default). Core Critical's launcher updates the game, so a Core Critical build never checks upstream's
// catalogs, never offers upstream's releases in the in-game menu and never sends upstream's install and update
// counts. A constant rather than #if, so the code it switches off keeps compiling and a test can read it.
namespace sdlfe {
#if defined(MW3_CORE_CRITICAL_NO_UPSTREAM_UPDATES)
inline constexpr bool kUpstreamUpdates = false;
#else
inline constexpr bool kUpstreamUpdates = true;
#endif
}  // namespace sdlfe
