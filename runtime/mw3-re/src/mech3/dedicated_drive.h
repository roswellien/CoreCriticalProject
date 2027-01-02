#pragma once
#include <cstdint>

// Ours (#1151): the mechs of a client in a dedicated server's round. The pilot's
// own mech runs in this game at once, on the same controls that are sent to the
// server, and is kept where the server has it (pose_correction.h). Its shots leave
// at once too, but what any shot does to any mech is only the server's to say.
// The other pilots' mechs are dedicated_opponent.h's.
// None of the original player-to-player messages are used.
//
// No mech.h here: the briefing and the app's states include this too, and their
// Handle is another type.
namespace mech3 {

struct Mech;
struct MechControls;

// Called each frame while the round is loaded: takes what the server sent.
void dedicated_drive_receive();
// The server has said which mech this pilot has, and where it is.
bool dedicated_drive_can_launch();
// The next mission launch makes that mech, there. After a launch that worked,
// the two calls below do their part in every step.
void dedicated_drive_prepare_launch();
void dedicated_drive_begin();
bool dedicated_drive_is_running();
// The server isn't heard from: the pilot's mech stands with its controls at rest.
bool dedicated_drive_is_resting();
// The round's mechs are over: those of the other pilots are deleted. Must come before the
// mission is unloaded. Does nothing when there is no round.
void dedicated_drive_end();

// ---- called by the mech's own step ----

// The pilot's controls are read, and not used yet.
void dedicated_drive_before_step(MechControls& controls);
// The mech has moved.
void dedicated_drive_after_step(Mech& mech);
// The pilot has pressed a key. True for those of znet::PilotCommand: they are sent
// to the server, and carried out here in the same step as there.
bool dedicated_drive_holds_back(int32_t command);

}  // namespace mech3
