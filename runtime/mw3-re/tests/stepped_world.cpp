#include "stepped_world.h"

#include <chrono>
#include <thread>

namespace {
constexpr size_t kLengthBytes = 4;
constexpr std::chrono::seconds kLongestAnswer{60};  // the load reads the whole map
}  // namespace

void write_start(znet::WireWriter* out, const SteppedWorldStart& start) {
  out->str(start.game_dir);
  out->str(start.scratch_dir);
  out->u32(start.map_key);
  out->u8(start.start_point.has_value() ? 1 : 0);
  out->u8(start.start_point.value_or(0));
  for (uint32_t id : start.pilot_ids) out->u32(id);
  for (const znet::DedicatedLoadout& mech : start.mechs) write_loadout(out, mech);
  out->f32(start.duel_distance);
  out->u8(start.has_rules ? 1 : 0);
  write_rules(out, start.rules);
  out->u32(start.random_seed);
}

bool read_start(znet::WireReader* in, SteppedWorldStart* out) {
  const auto read_text = [in] {
    const std::vector<uint8_t> bytes = in->bytes();
    return std::string(bytes.begin(), bytes.end());
  };
  out->game_dir = read_text();
  out->scratch_dir = read_text();
  out->map_key = in->u32();
  const bool has_start_point = in->u8() != 0;
  const uint8_t start_point = in->u8();
  if (has_start_point) out->start_point = start_point;
  for (uint32_t& id : out->pilot_ids) id = in->u32();
  bool is_valid = true;
  for (znet::DedicatedLoadout& mech : out->mechs) is_valid = read_loadout(in, &mech) && is_valid;
  out->duel_distance = in->f32();
  out->has_rules = in->u8() != 0;
  is_valid = read_rules(in, &out->rules) && is_valid;
  out->random_seed = in->u32();
  return is_valid && !in->bad;
}

void write_order(znet::WireWriter* out, const SteppedWorldOrder& order) {
  for (const znet::DedicatedControls& controls : order.controls) write_controls(out, controls);
  out->u8(order.second_aims_by_itself ? 1 : 0);
  out->u8(static_cast<uint8_t>(order.blows.size()));
  for (const SteppedWorldOrder::Blow& blow : order.blows) {
    out->u8(blow.place);
    out->u8(static_cast<uint8_t>(blow.misfortune));
  }
}

bool read_order(znet::WireReader* in, SteppedWorldOrder* out) {
  bool is_valid = true;
  for (znet::DedicatedControls& controls : out->controls) {
    is_valid = read_controls(in, &controls) && is_valid;
  }
  out->second_aims_by_itself = in->u8() != 0;
  out->blows.resize(in->u8());
  for (SteppedWorldOrder::Blow& blow : out->blows) {
    blow.place = in->u8();
    blow.misfortune = static_cast<Misfortune>(in->u8());
    is_valid = is_valid && blow.place < znet::kDedicatedPlaces;
  }
  return is_valid && !in->bad;
}

void write_answer(znet::WireWriter* out, const SteppedWorldAnswer& answer) {
  write_world_state(out, answer.state);
  out->u8(static_cast<uint8_t>(answer.new_craters.size()));
  for (const znet::DedicatedCrater& crater : answer.new_craters) write_crater(out, crater);
  for (float fuel : answer.jet_fuel) out->f32(fuel);
}

bool read_answer(znet::WireReader* in, SteppedWorldAnswer* out) {
  bool is_valid = read_world_state(in, &out->state);
  out->new_craters.resize(in->u8());
  for (znet::DedicatedCrater& crater : out->new_craters) {
    is_valid = read_crater(in, &crater) && is_valid;
  }
  for (float& fuel : out->jet_fuel) fuel = in->f32();
  return is_valid && !in->bad;
}

std::vector<uint8_t> with_length(const std::vector<uint8_t>& message) {
  znet::WireWriter whole;
  whole.bytes(message.data(), message.size());
  return whole.b;
}

SteppedWorld::~SteppedWorld() {
  if (!child_) return;
  mw3server::detail::close_child_stdin(child_.get());  // which ends it
  const bool has_ended = mw3server::detail::wait_for_child_exit_bounded(
      child_.get(), std::chrono::milliseconds(5000));
  if (!has_ended) {
    mw3server::detail::force_terminate_child(child_.get());
    mw3server::detail::wait_for_child_exit_bounded(child_.get(), std::chrono::milliseconds(2000));
  }
  std::error_code ignored;
  std::filesystem::remove_all(scratch_dir_, ignored);
}

bool SteppedWorld::start(SteppedWorldStart start, znet::DedicatedWorldState* first_state) {
  std::filesystem::path program;
  if (!mw3server::detail::resolve_sibling_world_executable(&program)) return false;
  program.replace_filename("mw3stepped_world" + program.extension().string());
  if (!mw3server::detail::create_private_scratch_dir(&scratch_dir_)) return false;
  start.scratch_dir = scratch_dir_.u8string();

  znet::WireWriter message;
  write_start(&message, start);
  const std::vector<uint8_t> bytes = with_length(message.b);
  child_ = mw3server::detail::spawn_world_child(program, scratch_dir_, bytes.data(), bytes.size());
  SteppedWorldAnswer answer;
  if (!child_ || !receive(&answer)) return false;
  *first_state = answer.state;
  return true;
}

bool SteppedWorld::step(const SteppedWorldOrder& order, SteppedWorldAnswer* answer) {
  znet::WireWriter message;
  write_order(&message, order);
  return child_ && send(with_length(message.b)) && receive(answer);
}

bool SteppedWorld::send(const std::vector<uint8_t>& message) {
  size_t sent = 0;
  while (sent < message.size()) {
    size_t taken = 0;
    const bool is_working = mw3server::detail::write_child_orders_nonblocking(
        child_.get(), message.data() + sent, message.size() - sent, &taken);
    if (!is_working) return false;
    sent += taken;
  }
  return true;
}

bool SteppedWorld::receive(SteppedWorldAnswer* answer) {
  const auto deadline = std::chrono::steady_clock::now() + kLongestAnswer;
  std::vector<uint8_t> received;
  while (std::chrono::steady_clock::now() < deadline) {
    uint8_t buffer[4096];
    size_t count = 0;
    bool has_ended = false;
    if (!mw3server::detail::read_child_reply_nonblocking(child_.get(), buffer, sizeof(buffer),
                                                         &count, &has_ended)) {
      return false;
    }
    received.insert(received.end(), buffer, buffer + count);
    if (received.size() >= kLengthBytes) {
      znet::WireReader prefix(received.data(), kLengthBytes);
      const size_t length = prefix.u32();
      if (received.size() >= kLengthBytes + length) {
        znet::WireReader in(received.data() + kLengthBytes, length);
        return read_answer(&in, answer);
      }
    }
    if (has_ended) return false;
    if (count == 0) std::this_thread::yield();
  }
  return false;
}
