#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "gamez/znetwork/dedicated_loadout.h"
#include "gamez/znetwork/dedicated_motion.h"
#include "gamez/znetwork/dedicated_rules.h"
#include "mech3/dedicated_maps.h"

namespace mw3server {

// Versioned 4-byte wire magics for the supervised mw3world pipe protocol. A change
// of what follows them changes kWorldPipeFlag.
inline constexpr std::array<uint8_t, 4> kWorldRequestMagic = {'M', 'W', 'R', 6};
inline constexpr std::array<uint8_t, 4> kWorldReadyMagic = {'M', 'W', 'O', 6};
inline constexpr std::array<uint8_t, 4> kWorldStateMagic = {'M', 'W', 'S', 6};

// The only argument mw3world takes.
inline constexpr const char* kWorldPipeFlag = "--pipe-v7";

// What each of the two pipes holds. A request and a ready reply must fit, because
// neither side waits for the other one to read them.
inline constexpr size_t kWorldPipeBytes = 16384;

// By place, 0 for one without a pilot.
using WorldPilotIds = std::array<uint32_t, znet::kDedicatedPlaces>;

// Request framing bounds: 4-byte little-endian payload length prefix plus payload.
inline constexpr size_t kWorldRequestPrefixBytes = 4;
inline constexpr size_t kMaxWorldRequestFrameBytes = 12288;
static_assert(kMaxWorldRequestFrameBytes <= kWorldPipeBytes);
inline constexpr size_t kMaxWorldRequestPayloadBytes =
    kMaxWorldRequestFrameBytes - kWorldRequestPrefixBytes;

// Minimum valid request payload:
// magic(4) + generation(8) + a pilot id(4) for each place + map_len(4) + map such as
// "c1mp1"(5) + game_root_len(4) + min_root(1) + scratch_dir_len(4) + min_scratch(1) +
// rules(3) + mech rules without variants(3) + no_choice(1) for each place.
inline constexpr size_t kMinWorldRequestPayloadBytes =
    4 + 8 + znet::kDedicatedPlaces * 4 + 4 + 5 + 4 + 1 + 4 + 1 + znet::kDedicatedRulesBytes + 3 +
    znet::kDedicatedPlaces * 1;

// Fixed-size success reply frame: magic(4) + generation(8) and for each place
// pilot_id(4) + spawn_xyz(12) + the place's mech, all zeros without a pilot.
inline constexpr size_t kWorldReadyPilotBytes = 4 + 3 * 4 + znet::kDedicatedPlaceMechBytes;
inline constexpr size_t kWorldReadyFrameBytes =
    4 + 8 + znet::kDedicatedPlaces * kWorldReadyPilotBytes;
static_assert(kWorldReadyFrameBytes <= kWorldPipeBytes);

struct WorldLoadRequest {
  uint64_t generation = 0;
  WorldPilotIds pilot_ids = {};
  std::string map_name;  // a DedicatedMap's id
  std::string game_root;
  std::string scratch_dir;
  znet::DedicatedRules rules;
  znet::DedicatedMechWishes mechs;
};

struct WorldReadyPilot {
  uint32_t pilot_id = 0;
  std::array<float, 3> spawn_position = {0.0f, 0.0f, 0.0f};
  znet::DedicatedPlaceMech mech;
};

struct WorldReadyReply {
  uint64_t generation = 0;
  std::array<WorldReadyPilot, znet::kDedicatedPlaces> pilots = {};  // by place
};

namespace detail {

inline void write_u32_le(uint8_t* dst, uint32_t value) {
  dst[0] = static_cast<uint8_t>(value & 0xffu);
  dst[1] = static_cast<uint8_t>((value >> 8) & 0xffu);
  dst[2] = static_cast<uint8_t>((value >> 16) & 0xffu);
  dst[3] = static_cast<uint8_t>((value >> 24) & 0xffu);
}

inline void write_u64_le(uint8_t* dst, uint64_t value) {
  for (size_t i = 0; i < 8; ++i) {
    dst[i] = static_cast<uint8_t>((value >> (i * 8)) & 0xffu);
  }
}

inline uint32_t read_u32_le(const uint8_t* src) {
  return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8) |
         (static_cast<uint32_t>(src[2]) << 16) | (static_cast<uint32_t>(src[3]) << 24);
}

inline uint64_t read_u64_le(const uint8_t* src) {
  uint64_t value = 0;
  for (size_t i = 0; i < 8; ++i) {
    value |= static_cast<uint64_t>(src[i]) << (i * 8);
  }
  return value;
}

inline void write_f32_le(uint8_t* dst, float value) {
  static_assert(sizeof(float) == sizeof(uint32_t), "32-bit IEEE-754 float required");
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  write_u32_le(dst, bits);
}

inline float read_f32_le(const uint8_t* src) {
  static_assert(sizeof(float) == sizeof(uint32_t), "32-bit IEEE-754 float required");
  const uint32_t bits = read_u32_le(src);
  float value = 0.0f;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

inline bool is_valid_utf8_no_null(std::string_view text) {
  const size_t size = text.size();
  size_t i = 0;
  while (i < size) {
    const uint8_t b0 = static_cast<uint8_t>(text[i]);
    if (b0 == 0) return false;
    if (b0 <= 0x7fu) {
      i += 1;
      continue;
    }
    if (b0 >= 0xc2u && b0 <= 0xdfu) {
      if (i + 1 >= size) return false;
      const uint8_t b1 = static_cast<uint8_t>(text[i + 1]);
      if ((b1 & 0xc0u) != 0x80u) return false;
      i += 2;
      continue;
    }
    if (b0 >= 0xe0u && b0 <= 0xefu) {
      if (i + 2 >= size) return false;
      const uint8_t b1 = static_cast<uint8_t>(text[i + 1]);
      const uint8_t b2 = static_cast<uint8_t>(text[i + 2]);
      if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u) return false;
      if (b0 == 0xe0u && b1 < 0xa0u) return false;  // Overlong 3-byte sequence.
      if (b0 == 0xedu && b1 >= 0xa0u) return false;  // UTF-16 surrogate half.
      i += 3;
      continue;
    }
    if (b0 >= 0xf0u && b0 <= 0xf4u) {
      if (i + 3 >= size) return false;
      const uint8_t b1 = static_cast<uint8_t>(text[i + 1]);
      const uint8_t b2 = static_cast<uint8_t>(text[i + 2]);
      const uint8_t b3 = static_cast<uint8_t>(text[i + 3]);
      if ((b1 & 0xc0u) != 0x80u || (b2 & 0xc0u) != 0x80u || (b3 & 0xc0u) != 0x80u) {
        return false;
      }
      if (b0 == 0xf0u && b1 < 0x90u) return false;  // Overlong 4-byte sequence.
      if (b0 == 0xf4u && b1 > 0x8fu) return false;  // Above U+10FFFF.
      i += 4;
      continue;
    }
    return false;
  }
  return true;
}

inline bool is_absolute_wire_path(std::string_view path) {
#if defined(_WIN32)
  // Drive-letter absolute (e.g. C:\... or C:/...) or UNC/extended (\\server\share, \\?\...).
  if (path.size() >= 3 &&
      ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
      path[1] == ':' && (path[2] == '\\' || path[2] == '/')) {
    return true;
  }
  if (path.size() >= 4 && path[0] == '\\' && path[1] == '\\' && path[2] != '\\' &&
      path[2] != '/') {
    return true;
  }
  return false;
#else
  return !path.empty() && path[0] == '/';
#endif
}

inline bool is_valid_wire_path(std::string_view path) {
  return !path.empty() && path.size() <= kMaxWorldRequestPayloadBytes &&
         is_valid_utf8_no_null(path) && is_absolute_wire_path(path);
}

// At least one pilot, and none of them twice.
inline bool has_distinct_valid_pilots(const WorldPilotIds& pilot_ids) {
  bool has_any = false;
  for (size_t i = 0; i < pilot_ids.size(); ++i) {
    if (pilot_ids[i] == 0) continue;
    has_any = true;
    if (std::find(pilot_ids.begin(), pilot_ids.begin() + static_cast<std::ptrdiff_t>(i),
                  pilot_ids[i]) != pilot_ids.begin() + static_cast<std::ptrdiff_t>(i)) {
      return false;
    }
  }
  return has_any;
}

inline bool is_finite_position(const std::array<float, 3>& position) {
  return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
}

inline bool positions_are_distinct(const std::array<float, 3>& a, const std::array<float, 3>& b) {
  const double dx = static_cast<double>(a[0]) - static_cast<double>(b[0]);
  const double dy = static_cast<double>(a[1]) - static_cast<double>(b[1]);
  const double dz = static_cast<double>(a[2]) - static_cast<double>(b[2]);
  const double distance_squared = dx * dx + dy * dy + dz * dz;
  return std::isfinite(distance_squared) && distance_squared > 1e-4;
}

inline bool read_length_prefixed_string(const uint8_t* data, size_t size, size_t* offset,
                                        std::string* out) {
  if (size - *offset < 4) return false;
  const uint32_t length = read_u32_le(data + *offset);
  *offset += 4;
  if (length > size - *offset) return false;
  out->assign(reinterpret_cast<const char*>(data + *offset), length);
  *offset += length;
  return true;
}

inline void append_u32_le(std::vector<uint8_t>& out, uint32_t value) {
  const size_t pos = out.size();
  out.resize(pos + 4);
  write_u32_le(out.data() + pos, value);
}

inline void append_u64_le(std::vector<uint8_t>& out, uint64_t value) {
  const size_t pos = out.size();
  out.resize(pos + 8);
  write_u64_le(out.data() + pos, value);
}

inline void append_length_prefixed_string(std::vector<uint8_t>& out, std::string_view value) {
  append_u32_le(out, static_cast<uint32_t>(value.size()));
  const size_t pos = out.size();
  out.resize(pos + value.size());
  std::memcpy(out.data() + pos, value.data(), value.size());
}

inline void write_mech_choice(znet::WireWriter* out, const znet::DedicatedLoadoutChoice& choice) {
  out->u8(choice.has_value() ? 1 : 0);
  if (choice.has_value()) znet::write_loadout(out, *choice);
}

inline bool read_mech_choice(znet::WireReader* in, znet::DedicatedLoadoutChoice* out) {
  const uint8_t has_choice = in->u8();
  out->reset();
  if (in->bad || has_choice > 1) return false;
  return has_choice == 0 || znet::read_loadout(in, &out->emplace());
}

// Everything in a load request after the paths.
inline std::vector<uint8_t> encode_request_settings(const WorldLoadRequest& request) {
  znet::WireWriter out;
  znet::write_rules(&out, request.rules);
  znet::write_mech_rules(&out, request.mechs.rules);
  for (const znet::DedicatedLoadoutChoice& choice : request.mechs.choices) {
    write_mech_choice(&out, choice);
  }
  return out.b;
}

inline size_t request_payload_bytes(const WorldLoadRequest& request) {
  return 4 + 8 + request.pilot_ids.size() * 4 + 4 + request.map_name.size() + 4 + request.game_root.size() + 4 +
         request.scratch_dir.size() + encode_request_settings(request).size();
}

}  // namespace detail

inline bool validate_world_request(const WorldLoadRequest& request) {
  if (request.generation == 0) return false;
  if (!detail::has_distinct_valid_pilots(request.pilot_ids)) return false;
  if (mech3::find_dedicated_map(request.map_name) == nullptr) return false;
  if (!detail::is_valid_wire_path(request.game_root)) return false;
  if (!detail::is_valid_wire_path(request.scratch_dir)) return false;
  if (!request.rules.is_valid() || !request.mechs.rules.is_valid()) return false;

  const size_t payload_bytes = detail::request_payload_bytes(request);
  return payload_bytes >= kMinWorldRequestPayloadBytes &&
         payload_bytes <= kMaxWorldRequestPayloadBytes;
}

// Validates the 4-byte length prefix before allocating a payload buffer.
inline bool read_world_request_length_prefix(const uint8_t prefix[kWorldRequestPrefixBytes],
                                             uint32_t* payload_length) {
  if (prefix == nullptr || payload_length == nullptr) return false;
  const uint32_t length = detail::read_u32_le(prefix);
  if (length < kMinWorldRequestPayloadBytes || length > kMaxWorldRequestPayloadBytes) {
    return false;
  }
  *payload_length = length;
  return true;
}

inline bool encode_world_request(const WorldLoadRequest& request, std::vector<uint8_t>* out) {
  if (out == nullptr || !validate_world_request(request)) return false;

  const size_t payload_bytes = detail::request_payload_bytes(request);

  std::vector<uint8_t> encoded;
  encoded.reserve(kWorldRequestPrefixBytes + payload_bytes);

  detail::append_u32_le(encoded, static_cast<uint32_t>(payload_bytes));
  encoded.insert(encoded.end(), kWorldRequestMagic.begin(), kWorldRequestMagic.end());
  detail::append_u64_le(encoded, request.generation);
  for (uint32_t pilot_id : request.pilot_ids) detail::append_u32_le(encoded, pilot_id);
  detail::append_length_prefixed_string(encoded, request.map_name);
  detail::append_length_prefixed_string(encoded, request.game_root);
  detail::append_length_prefixed_string(encoded, request.scratch_dir);
  const std::vector<uint8_t> settings = detail::encode_request_settings(request);
  encoded.insert(encoded.end(), settings.begin(), settings.end());

  if (encoded.size() != kWorldRequestPrefixBytes + payload_bytes ||
      encoded.size() > kMaxWorldRequestFrameBytes) {
    return false;
  }

  *out = std::move(encoded);
  return true;
}

inline bool decode_world_request_payload(const uint8_t* data, size_t size,
                                         WorldLoadRequest* out) {
  if (data == nullptr || out == nullptr) return false;
  if (size < kMinWorldRequestPayloadBytes || size > kMaxWorldRequestPayloadBytes) return false;

  if (std::memcmp(data, kWorldRequestMagic.data(), kWorldRequestMagic.size()) != 0) return false;

  size_t offset = kWorldRequestMagic.size();
  WorldLoadRequest parsed;
  parsed.generation = detail::read_u64_le(data + offset);
  offset += 8;
  for (uint32_t& pilot_id : parsed.pilot_ids) {
    pilot_id = detail::read_u32_le(data + offset);
    offset += 4;
  }

  if (!detail::read_length_prefixed_string(data, size, &offset, &parsed.map_name)) return false;
  if (!detail::read_length_prefixed_string(data, size, &offset, &parsed.game_root)) return false;
  if (!detail::read_length_prefixed_string(data, size, &offset, &parsed.scratch_dir)) return false;

  znet::WireReader settings(data + offset, size - offset);
  if (!znet::read_rules(&settings, &parsed.rules)) return false;
  if (!znet::read_mech_rules(&settings, &parsed.mechs.rules)) return false;
  for (znet::DedicatedLoadoutChoice& choice : parsed.mechs.choices) {
    if (!detail::read_mech_choice(&settings, &choice)) return false;
  }
  if (settings.remaining() != 0) return false;
  if (!validate_world_request(parsed)) return false;

  *out = std::move(parsed);
  return true;
}

inline bool decode_world_request_frame(const uint8_t* data, size_t size, WorldLoadRequest* out) {
  if (data == nullptr || out == nullptr) return false;
  if (size < kWorldRequestPrefixBytes || size > kMaxWorldRequestFrameBytes) return false;

  uint32_t payload_length = 0;
  if (!read_world_request_length_prefix(data, &payload_length)) return false;
  if (size - kWorldRequestPrefixBytes != payload_length) return false;

  return decode_world_request_payload(data + kWorldRequestPrefixBytes, payload_length, out);
}

inline bool validate_world_ready(const WorldReadyReply& reply) {
  if (reply.generation == 0) return false;
  WorldPilotIds pilot_ids = {};
  for (size_t i = 0; i < pilot_ids.size(); ++i) pilot_ids[i] = reply.pilots[i].pilot_id;
  if (!detail::has_distinct_valid_pilots(pilot_ids)) return false;
  for (size_t i = 0; i < reply.pilots.size(); ++i) {
    const WorldReadyPilot& pilot = reply.pilots[i];
    if (pilot.mech.pilot_id != pilot.pilot_id) return false;
    if (pilot.pilot_id == 0) continue;
    if (!detail::is_finite_position(pilot.spawn_position)) return false;
    for (size_t j = 0; j < i; ++j) {
      const WorldReadyPilot& other = reply.pilots[j];
      const bool is_apart =
          other.pilot_id == 0 ||
          detail::positions_are_distinct(pilot.spawn_position, other.spawn_position);
      if (!is_apart) return false;
    }
  }
  return true;
}

inline bool world_ready_matches_request(const WorldLoadRequest& request,
                                        const WorldReadyReply& reply) {
  if (!validate_world_request(request) || !validate_world_ready(reply)) return false;
  for (size_t i = 0; i < reply.pilots.size(); ++i) {
    if (reply.pilots[i].pilot_id != request.pilot_ids[i]) return false;
  }
  return reply.generation == request.generation;
}

inline bool encode_world_ready(const WorldReadyReply& reply,
                               std::array<uint8_t, kWorldReadyFrameBytes>* out) {
  if (out == nullptr || !validate_world_ready(reply)) return false;

  std::array<uint8_t, kWorldReadyFrameBytes> encoded = {};
  size_t offset = 0;
  std::memcpy(encoded.data() + offset, kWorldReadyMagic.data(), kWorldReadyMagic.size());
  offset += kWorldReadyMagic.size();

  detail::write_u64_le(encoded.data() + offset, reply.generation);
  offset += 8;

  for (size_t i = 0; i < reply.pilots.size(); ++i) {
    if (reply.pilots[i].pilot_id == 0) {
      offset += kWorldReadyPilotBytes;
      continue;
    }
    detail::write_u32_le(encoded.data() + offset, reply.pilots[i].pilot_id);
    offset += 4;
    for (size_t axis = 0; axis < 3; ++axis) {
      detail::write_f32_le(encoded.data() + offset, reply.pilots[i].spawn_position[axis]);
      offset += 4;
    }
    znet::WireWriter mech;
    znet::write_place_mech(&mech, reply.pilots[i].mech);
    std::memcpy(encoded.data() + offset, mech.b.data(), mech.b.size());
    offset += mech.b.size();
  }

  *out = encoded;
  return true;
}

inline bool decode_world_ready(const uint8_t* data, size_t size, WorldReadyReply* out) {
  if (data == nullptr || out == nullptr || size != kWorldReadyFrameBytes) return false;
  if (std::memcmp(data, kWorldReadyMagic.data(), kWorldReadyMagic.size()) != 0) return false;

  size_t offset = kWorldReadyMagic.size();
  WorldReadyReply parsed;
  parsed.generation = detail::read_u64_le(data + offset);
  offset += 8;

  for (size_t i = 0; i < parsed.pilots.size(); ++i) {
    parsed.pilots[i].pilot_id = detail::read_u32_le(data + offset);
    if (parsed.pilots[i].pilot_id == 0) {
      offset += kWorldReadyPilotBytes;
      continue;
    }
    offset += 4;
    for (size_t axis = 0; axis < 3; ++axis) {
      parsed.pilots[i].spawn_position[axis] = detail::read_f32_le(data + offset);
      offset += 4;
    }
    znet::WireReader mech(data + offset, znet::kDedicatedPlaceMechBytes);
    if (!znet::read_place_mech(&mech, &parsed.pilots[i].mech)) return false;
    offset += znet::kDedicatedPlaceMechBytes;
  }

  if (!validate_world_ready(parsed)) return false;

  *out = parsed;
  return true;
}

// After the ready reply both pipes stay open for the whole round. The server
// sends orders, and the world answers with one state frame per simulation step.
enum class WorldOrderKind : uint8_t {
  // The round is active: begin to step.
  kStart = 1,
  // The place's pilot, `number` (a pilot id), has gone away or come back. The mech
  // stops, and the pilot's step numbers begin again.
  kPilot = 2,
  // One step of the place's pilot; `number` counts that pilot's steps from 1.
  kControls = 3,
  // The place belongs to `number` from now on, a new pilot, who gets a mech of their
  // own: the one chosen, if this server allows it. Only these have a `choice`.
  kNewPilot = 4,
  // The place's pilot, `number`, has left for good, and the mech leaves the round.
  kPilotLeft = 5,
};

struct WorldOrder {
  WorldOrderKind kind = WorldOrderKind::kStart;
  uint8_t place = 0;
  uint32_t number = 0;
  znet::DedicatedControls controls;
  znet::DedicatedLoadoutChoice choice;
};

// What the world reports after a step. A state that finds no room in the pipe is
// left out, but no crater and no mech may be: each report has room for one of
// each, and the world goes on to the next only when the pipe has taken the report.
// Before the round starts there are reports about new mechs only; their step is 0.
struct WorldReport {
  znet::DedicatedWorldState state;
  uint32_t crater_number = 0;  // counted from 1 in each round; 0: none in this report
  znet::DedicatedCrater crater;
  uint8_t mech_place = znet::kNoPlace;  // whose mech `mech` is; kNoPlace: none
  znet::DedicatedPlaceMech mech;
};

// An order's length depends only on its kind, its first byte.
inline constexpr size_t kWorldOrderFrameBytes = 1 + 1 + 4 + znet::kDedicatedControlsBytes;
// With zeros after the choice.
inline constexpr size_t kNewPilotOrderFrameBytes =
    kWorldOrderFrameBytes + 1 + znet::kMostDedicatedLoadoutBytes;
// A report's magic and the number of bytes that follow them, which depends on how many
// pilots there are.
inline constexpr size_t kWorldReportPrefixBytes = 4 + 4;
inline constexpr size_t kMostWorldReportPayloadBytes =
    znet::kMostDedicatedWorldStateBytes + 4 + znet::kDedicatedCraterBytes + 1 +
    znet::kDedicatedPlaceMechBytes;

inline size_t world_order_frame_bytes(uint8_t kind) {
  const bool is_new_pilot = kind == static_cast<uint8_t>(WorldOrderKind::kNewPilot);
  return is_new_pilot ? kNewPilotOrderFrameBytes : kWorldOrderFrameBytes;
}

inline void append_world_order(const WorldOrder& order, std::vector<uint8_t>* out) {
  znet::WireWriter writer;
  writer.u8(static_cast<uint8_t>(order.kind));
  writer.u8(order.place);
  writer.u32(order.number);
  znet::write_controls(&writer, order.controls);
  if (order.kind == WorldOrderKind::kNewPilot) detail::write_mech_choice(&writer, order.choice);
  writer.b.resize(world_order_frame_bytes(static_cast<uint8_t>(order.kind)));
  out->insert(out->end(), writer.b.begin(), writer.b.end());
}

inline bool decode_world_order(const uint8_t* data, size_t size, WorldOrder* out) {
  if (size == 0 || size != world_order_frame_bytes(data[0])) return false;
  znet::WireReader reader(data, size);
  const uint8_t kind = reader.u8();
  const bool is_known = kind >= static_cast<uint8_t>(WorldOrderKind::kStart) &&
                        kind <= static_cast<uint8_t>(WorldOrderKind::kPilotLeft);
  if (!is_known) return false;
  out->kind = static_cast<WorldOrderKind>(kind);
  out->place = reader.u8();
  out->number = reader.u32();
  if (!znet::read_controls(&reader, &out->controls)) return false;
  out->choice.reset();
  if (out->kind == WorldOrderKind::kNewPilot && !detail::read_mech_choice(&reader, &out->choice)) {
    return false;
  }
  const bool needs_number = out->kind != WorldOrderKind::kStart;
  return out->place < znet::kDedicatedPlaces && (out->number != 0) == needs_number;
}

inline std::vector<uint8_t> encode_world_report(const WorldReport& report) {
  znet::WireWriter writer;
  znet::write_world_state(&writer, report.state);
  writer.u32(report.crater_number);
  znet::write_crater(&writer, report.crater);
  writer.u8(report.mech_place);
  if (report.mech_place != znet::kNoPlace) znet::write_place_mech(&writer, report.mech);
  std::vector<uint8_t> frame(kWorldStateMagic.begin(), kWorldStateMagic.end());
  detail::append_u32_le(frame, static_cast<uint32_t>(writer.b.size()));
  frame.insert(frame.end(), writer.b.begin(), writer.b.end());
  return frame;
}

// Of the report that begins with these bytes. False if no report begins like that.
inline bool read_world_report_prefix(const uint8_t prefix[kWorldReportPrefixBytes],
                                     size_t* payload_bytes) {
  if (std::memcmp(prefix, kWorldStateMagic.data(), kWorldStateMagic.size()) != 0) return false;
  *payload_bytes = detail::read_u32_le(prefix + kWorldStateMagic.size());
  return *payload_bytes <= kMostWorldReportPayloadBytes;
}

inline bool decode_world_report_payload(const uint8_t* data, size_t size, WorldReport* out) {
  znet::WireReader reader(data, size);
  if (!znet::read_world_state(&reader, &out->state)) return false;
  out->crater_number = reader.u32();
  const bool is_valid_crater = znet::read_crater(&reader, &out->crater);
  if (!is_valid_crater && out->crater_number != 0) return false;
  out->mech_place = reader.u8();
  const bool has_mech = out->mech_place != znet::kNoPlace;
  if (!has_mech && out->state.step == 0) return false;  // no news at all
  if (has_mech && out->mech_place >= znet::kDedicatedPlaces) return false;
  if (has_mech && !znet::read_place_mech(&reader, &out->mech)) return false;
  return !reader.bad && reader.remaining() == 0;
}

}  // namespace mw3server
