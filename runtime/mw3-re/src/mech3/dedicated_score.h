#pragma once
#include <string>

#include "gamez/znetwork/dedicated_motion.h"
#include "gamez/znetwork/dedicated_rules.h"

// Ours (#1151): the score, the limits and the result of a dedicated server's round,
// shown by the original's own multiplayer game: its score table in the arena and in
// the lobby, and its messages. The server counts; nothing is counted here.
namespace mech3 {

class MultiplayerGame;

// How the round stands now. Called with each state of the server's world.
void show_dedicated_score(const znet::DedicatedWorldState& state);
// The round is over. The table keeps its lines until the lobby makes them anew.
void forget_dedicated_score();

// Puts the final scores into the round's lines, for the lobby's score table. A pilot
// who has left the server keeps the name that the line already has.
void take_final_scores(MultiplayerGame& game, const znet::DedicatedFinalScores& scores);
// Who has won, for a round that has reached a limit.
std::string dedicated_result_text(const znet::DedicatedFinalScores& scores);

}  // namespace mech3
