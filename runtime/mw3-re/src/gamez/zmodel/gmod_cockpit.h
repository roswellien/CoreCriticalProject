#pragma once

// Ours (#971): the scene-walk side of a mech pack's HD cockpit. The renderer
// draws the HD cockpit in place of the native cockpit subtree; this side reads
// the native subtree's live state (crack and ding activity, screen frames) so
// that no native pointer reaches the renderer.

#include "platform/render3d.h"

namespace zcls {
struct Node;
}

namespace zmod {

// Called at a visible Object3d whose world matrix is on top of the matrix
// stack. True when the renderer drew a pack's HD cockpit for this native
// cockpit root, in which case the caller skips the root's native subtree.
// False (the SDL renderer, legacy geometry, no or a dropped binding, or a
// renderer fault) leaves the native draw to the caller in the same frame.
bool draw_prepared_cockpit(zcls::Node &root);

// The native cockpit subtree's live state, stepping its screen cycles once
// for this frame. Exposed for the scene-walk checks.
platform::CockpitLiveState read_cockpit_live_state(zcls::Node &root);

// Screen slot k shows the k-th native screen animation, cpit_ania, cpit_anib,
// cpit_anic (owner decision, 2026-12-11): a fixed mapping.
constexpr unsigned screen_slot_for(unsigned animation_index) { return animation_index; }

} // namespace zmod
