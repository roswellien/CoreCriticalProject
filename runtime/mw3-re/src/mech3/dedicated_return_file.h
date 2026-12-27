#pragma once
#include <string>

#include "gamez/znetwork/znet_session.h"

// Ours: the return key of the last dedicated round, kept in the player's own
// folder so that a restarted game gets its place back. One key at a time, and
// only for the server address it came from.
//
// The file is a convenience: without it, a restarted game joins as a new
// player. So a file that cannot be read or written is never an error.
namespace mech3 {

void save_dedicated_return_key(const std::string& server_address,
                               const znet::DedicatedReturnKey& key);
// The key for this server, all zeros when there is none.
znet::DedicatedReturnKey load_dedicated_return_key(const std::string& server_address);
// Leaves any other key alone: a second game may use the same folder.
void delete_dedicated_return_key(const std::string& server_address,
                                 const znet::DedicatedReturnKey& key);

}  // namespace mech3
