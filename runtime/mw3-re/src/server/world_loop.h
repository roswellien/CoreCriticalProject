#pragma once

#include <array>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "server/control_queue.h"
#include "server/round_rules.h"
#include "server/round_world.h"
#include "server/world_protocol.h"

namespace mw3server {

// Runs a loaded world at its own pace of 30 steps a second: takes orders from
// mw3server on one pipe and sends a report after each step on the other. Neither
// pipe ever blocks it.
class WorldLoop {
 public:
  // Both descriptors stay the caller's.
  WorldLoop(RoundWorld* world, const znet::DedicatedRules& rules, int orders_fd, int states_fd);

  // Before anything is written to the states pipe: Windows does not change the
  // mode of a pipe that holds something unread.
  bool make_pipes_nonblocking();

  // Until mw3server closes the orders pipe or *stop_requested is set (true), or
  // something is wrong with a pipe or an order (false).
  bool run(const volatile std::sig_atomic_t* stop_requested);

 private:
  enum class PipeResult { kOk, kClosed, kFailed };

  PipeResult read_available(uint8_t* buffer, size_t size, size_t* bytes_read);
  PipeResult write_available(const uint8_t* data, size_t size, size_t* bytes_written);

  PipeResult take_orders();
  bool obey(const WorldOrder& order);
  // False if a destroyed mech could not be made again.
  bool step();
  PipeResult send_report();

  RoundWorld* world_;
  int orders_fd_;
  int states_fd_;
  bool is_started_ = false;
  std::array<ControlQueue, znet::kDedicatedPlaces> queues_;
  RoundRules rules_;
  std::vector<uint8_t> unread_order_;    // the beginning of a frame that is still coming
  std::vector<uint8_t> unsent_report_;   // the rest of a frame that the pipe took only partly
  uint32_t craters_sent_ = 0;
  std::array<bool, znet::kDedicatedPlaces> has_new_mech_ = {};  // and nobody was told yet
};

}  // namespace mw3server
