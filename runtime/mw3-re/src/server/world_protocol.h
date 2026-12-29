#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "gamez/znetwork/dedicated_motion.h"
#include "gamez/znetwork/dedicated_rules.h"

namespace mw3server {

// Versioned 4-byte wire magics for the supervised mw3world pipe protocol. A change
// of what follows them changes kWorldPipeFlag.
inline constexpr std::array<uint8_t, 4> kWorldRequestMagic = {'M', 'W', 'R', 4};
inline constexpr std::array<uint8_t, 4> kWorldReadyMagic = {'M', 'W', 'O', 4};
inline constexpr std::array<uint8_t, 4> kWorldStateMagic = {'M', 'W', 'S', 4};

// The only argument mw3world takes.
inline constexpr const char* kWorldPipeFlag = "--pipe-v5";

// Fixed stock multiplayer map supported by the supervised world child.
inline constexpr std::string_view kFixedWorldMap = "c1mp1";

// Request framing bounds: 4-byte little-endian payload length prefix plus payload,
// capped at 2048 bytes total on the wire.
inline constexpr size_t kWorldRequestPrefixBytes = 4;
inline constexpr size_t kMaxWorldRequestFrameBytes = 2048;
inline constexpr size_t kMaxWorldRequestPayloadBytes =
    kMaxWorldRequestFrameBytes - kWorldRequestPrefixBytes;

// Minimum valid request payload:
// magic(4) + generation(8) + pilot_ids(8) + map_len(4) + "c1mp1"(5) +
// game_root_len(4) + min_root(1) + scratch_dir_len(4) + min_scratch(1) + rules(3) = 42.
inline constexpr size_t kMinWorldRequestPayloadBytes =
    4 + 8 + 8 + 4 + 5 + 4 + 1 + 4 + 1 + znet::kDedicatedRulesBytes;

// Fixed-size success reply frame:
// magic(4) + generation(8) + 2 * (pilot_id(4) + spawn_xyz(12)) = 44 bytes.
inline constexpr size_t kWorldReadyFrameBytes = 4 + 8 + 2 * (4 + 3 * 4);

struct WorldLoadRequest {
  uint64_t generation = 0;
  std::array<uint32_t, 2> pilot_ids = {0, 0};
  std::string map_name = std::string(kFixedWorldMap);
  std::string game_root;
  std::string scratch_dir;
  znet::DedicatedRules rules;
};

struct WorldReadyPilot {
  uint32_t pilot_id = 0;
  std::array<float, 3> spawn_position = {0.0f, 0.0f, 0.0f};
};

struct WorldReadyReply {
  uint64_t generation = 0;
  std::array<WorldReadyPilot, 2> pilots = {};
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

inline bool has_distinct_valid_pilots(const std::array<uint32_t, 2>& pilot_ids) {
  return pilot_ids[0] != 0 && pilot_ids[1] != 0 && pilot_ids[0] != pilot_ids[1];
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

}  // namespace detail

inline bool validate_world_request(const WorldLoadRequest& request) {
  if (request.generation == 0) return false;
  if (!detail::has_distinct_valid_pilots(request.pilot_ids)) return false;
  if (request.map_name != kFixedWorldMap) return false;
  if (!detail::is_valid_wire_path(request.game_root)) return false;
  if (!detail::is_valid_wire_path(request.scratch_dir)) return false;
  if (!request.rules.is_valid()) return false;

  const size_t payload_bytes = 4 + 8 + 8 + 4 + request.map_name.size() + 4 +
                               request.game_root.size() + 4 + request.scratch_dir.size() +
                               znet::kDedicatedRulesBytes;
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

  const size_t payload_bytes = 4 + 8 + 8 + 4 + request.map_name.size() + 4 +
                               request.game_root.size() + 4 + request.scratch_dir.size() +
                               znet::kDedicatedRulesBytes;
  if (payload_bytes > kMaxWorldRequestPayloadBytes) return false;

  std::vector<uint8_t> encoded;
  encoded.reserve(kWorldRequestPrefixBytes + payload_bytes);

  detail::append_u32_le(encoded, static_cast<uint32_t>(payload_bytes));
  encoded.insert(encoded.end(), kWorldRequestMagic.begin(), kWorldRequestMagic.end());
  detail::append_u64_le(encoded, request.generation);
  detail::append_u32_le(encoded, request.pilot_ids[0]);
  detail::append_u32_le(encoded, request.pilot_ids[1]);
  detail::append_length_prefixed_string(encoded, request.map_name);
  detail::append_length_prefixed_string(encoded, request.game_root);
  detail::append_length_prefixed_string(encoded, request.scratch_dir);
  znet::WireWriter rules;
  znet::write_rules(&rules, request.rules);
  encoded.insert(encoded.end(), rules.b.begin(), rules.b.end());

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
  parsed.pilot_ids[0] = detail::read_u32_le(data + offset);
  offset += 4;
  parsed.pilot_ids[1] = detail::read_u32_le(data + offset);
  offset += 4;

  if (!detail::read_length_prefixed_string(data, size, &offset, &parsed.map_name)) return false;
  if (!detail::read_length_prefixed_string(data, size, &offset, &parsed.game_root)) return false;
  if (!detail::read_length_prefixed_string(data, size, &offset, &parsed.scratch_dir)) return false;

  if (size - offset != znet::kDedicatedRulesBytes) return false;
  znet::WireReader rules(data + offset, size - offset);
  if (!znet::read_rules(&rules, &parsed.rules)) return false;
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
  const std::array<uint32_t, 2> pilot_ids = {reply.pilots[0].pilot_id, reply.pilots[1].pilot_id};
  if (!detail::has_distinct_valid_pilots(pilot_ids)) return false;
  if (!detail::is_finite_position(reply.pilots[0].spawn_position) ||
      !detail::is_finite_position(reply.pilots[1].spawn_position)) {
    return false;
  }
  return detail::positions_are_distinct(reply.pilots[0].spawn_position,
                                        reply.pilots[1].spawn_position);
}

inline bool world_ready_matches_request(const WorldLoadRequest& request,
                                        const WorldReadyReply& reply) {
  if (!validate_world_request(request) || !validate_world_ready(reply)) return false;
  return reply.generation == request.generation &&
         reply.pilots[0].pilot_id == request.pilot_ids[0] &&
         reply.pilots[1].pilot_id == request.pilot_ids[1];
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

  for (size_t i = 0; i < 2; ++i) {
    detail::write_u32_le(encoded.data() + offset, reply.pilots[i].pilot_id);
    offset += 4;
    for (size_t axis = 0; axis < 3; ++axis) {
      detail::write_f32_le(encoded.data() + offset, reply.pilots[i].spawn_position[axis]);
      offset += 4;
    }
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

  for (size_t i = 0; i < 2; ++i) {
    parsed.pilots[i].pilot_id = detail::read_u32_le(data + offset);
    offset += 4;
    for (size_t axis = 0; axis < 3; ++axis) {
      parsed.pilots[i].spawn_position[axis] = detail::read_f32_le(data + offset);
      offset += 4;
    }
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
  // The place's mech belongs to `number` (a pilot id) from now on. It stops, and
  // the pilot's step numbers begin again. Also sent when the pilot goes away.
  kPilot = 2,
  // One step of the place's pilot; `number` counts that pilot's steps from 1.
  kControls = 3,
};

struct WorldOrder {
  WorldOrderKind kind = WorldOrderKind::kStart;
  uint8_t place = 0;
  uint32_t number = 0;
  znet::DedicatedControls controls;
};

// What the world reports after a step. A state that finds no room in the pipe is
// left out, but no crater may be: each report has room for one, and the world
// goes on to the next only when the pipe has taken the report.
struct WorldReport {
  znet::DedicatedWorldState state;
  uint32_t crater_number = 0;  // counted from 1 in each round; 0: none in this report
  znet::DedicatedCrater crater;
};

// Both frames have a fixed size, small enough for a pipe to take or refuse whole.
inline constexpr size_t kWorldOrderFrameBytes = 1 + 1 + 4 + znet::kDedicatedControlsBytes;
inline constexpr size_t kWorldReportFrameBytes =
    4 + znet::kDedicatedWorldStateBytes + 4 + znet::kDedicatedCraterBytes;

inline void append_world_order(const WorldOrder& order, std::vector<uint8_t>* out) {
  znet::WireWriter writer;
  writer.u8(static_cast<uint8_t>(order.kind));
  writer.u8(order.place);
  writer.u32(order.number);
  znet::write_controls(&writer, order.controls);
  out->insert(out->end(), writer.b.begin(), writer.b.end());
}

inline bool decode_world_order(const uint8_t* data, size_t size, WorldOrder* out) {
  if (size != kWorldOrderFrameBytes) return false;
  znet::WireReader reader(data, size);
  const uint8_t kind = reader.u8();
  const bool is_known = kind >= static_cast<uint8_t>(WorldOrderKind::kStart) &&
                        kind <= static_cast<uint8_t>(WorldOrderKind::kControls);
  if (!is_known) return false;
  out->kind = static_cast<WorldOrderKind>(kind);
  out->place = reader.u8();
  out->number = reader.u32();
  if (!znet::read_controls(&reader, &out->controls)) return false;
  const bool needs_number = out->kind != WorldOrderKind::kStart;
  return out->place < znet::kDedicatedPlaces && (out->number != 0) == needs_number;
}

inline std::vector<uint8_t> encode_world_report(const WorldReport& report) {
  znet::WireWriter writer;
  for (uint8_t byte : kWorldStateMagic) writer.u8(byte);
  znet::write_world_state(&writer, report.state);
  writer.u32(report.crater_number);
  znet::write_crater(&writer, report.crater);
  return writer.b;
}

inline bool decode_world_report(const uint8_t* data, size_t size, WorldReport* out) {
  if (size != kWorldReportFrameBytes) return false;
  if (std::memcmp(data, kWorldStateMagic.data(), kWorldStateMagic.size()) != 0) return false;
  znet::WireReader reader(data + kWorldStateMagic.size(), size - kWorldStateMagic.size());
  if (!znet::read_world_state(&reader, &out->state)) return false;
  out->crater_number = reader.u32();
  const bool is_valid_crater = znet::read_crater(&reader, &out->crater);
  return is_valid_crater || out->crater_number == 0;
}

}  // namespace mw3server
