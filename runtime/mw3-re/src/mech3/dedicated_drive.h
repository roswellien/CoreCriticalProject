#pragma once
#include <cstdint>

// Ours (#1151): the mechs of a client in a dedicated server's round. The pilot's
// own mech runs in this game at once, on the same controls that are sent to the
// server, and is kept where the server has it (pose_correction.h). The other
// pilot's mech is the game's own network mech, moved by the server's states.
// None of the original player-to-player messages are used.
//
// No mech.h here: the briefing and the app's states include this too, and their
// Handle is another type.
namespace mech3 {

struct Mech;
struct MechControls;

// Called each frame while the round is loaded: takes what the server sent.
void dedicated_drive_receive();
// The server has said where this pilot's mech is.
bool dedicated_drive_can_launch();
// The next mission launch makes that mech, there. After a launch that worked,
// the two calls below do their part in every step.
void dedicated_drive_prepare_launch();
void dedicated_drive_begin();
bool dedicated_drive_is_running();
// The round's mechs are over: the other pilot's is deleted. Must come before the
// mission is unloaded. Does nothing when there is no round.
void dedicated_drive_end();

// ---- called by the mech's own step ----

// The pilot's controls are read, and not used yet.
void dedicated_drive_before_step(MechControls& controls);
// The mech has moved.
void dedicated_drive_after_step(Mech& mech);
// A dedicated round has movement only so far. The server knows nothing of
// weapons, power or MASC, so their commands do nothing here either.
bool dedicated_drive_refuses(int32_t command);

}  // namespace mech3
