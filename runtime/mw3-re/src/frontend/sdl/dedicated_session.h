#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "gamez/znetwork/znet_session.h"

namespace sdlfe {

// Wire and admission bounds for the dedicated membership transport (#1070).
// The capability tag is appended after kHello's base protocol word only by
// opted-in clients; legacy hosts ignore those trailing bytes.
constexpr uint32_t kDedicatedCapabilityMagic = 0x44454431u;  // "DED1"
constexpr uint32_t kDedicatedProtocolVersion = 1u;
constexpr uint32_t kDedicatedBaseProtocol = 2u;
constexpr uint8_t kDedicatedMatchQueryVersion = 1u;
constexpr uint8_t kDedicatedMatchProtocolVersion = 1u;
constexpr uint8_t kDedicatedRoundProtocolVersion = 2u;  // match protocol with round messages
constexpr uint32_t kDedicatedMaxPlayers = 64u;
constexpr size_t kDedicatedMaxPendingPeers = 32u;
constexpr size_t kDedicatedNameMax = 63u;
constexpr size_t kDedicatedMaxPacketBytes = 16384u;
constexpr uint32_t kDedicatedPendingTimeoutMs = 5000u;
constexpr size_t kDedicatedMaxEventsPerService = 64u;

// Validates and trims a pilot name for dedicated membership: rejects overly
// long strings, embedded NULs, ASCII control bytes, and whitespace-only names.
bool validate_dedicated_name(const std::string& raw, std::string* cleaned);

// Validates a full roster snapshot received from a dedicated server before
// replacing local state: checks capacity, nonzero unique ids, and safe unique names.
bool validate_dedicated_roster(const std::vector<znet::Transport::Member>& roster,
                               uint32_t max_players);

// Maps a wire refusal byte to a known RefusalReason (unknown values become kInvalidState).
znet::RefusalReason parse_refusal_reason(uint8_t wire_code);

// Server-side admission and membership state for a dedicated session.
// Kept separate from ENet framing so peer-connection lifecycle, capacity checks,
// name uniqueness, single registration, and pending expiry stay self-contained.
class DedicatedSession {
 public:
  struct Member {
    uint32_t id = 0;
    std::string short_name;
    std::string long_name;
    void* peer = nullptr;
  };

  struct RegisterResult {
    znet::RefusalReason refusal = znet::RefusalReason::kNone;
    Member member;
  };

  bool open(const znet::SessionDesc& desc,
            uint32_t pending_timeout_ms = kDedicatedPendingTimeoutMs);
  void close();

  bool active() const { return active_; }
  const znet::SessionDesc& desc() const { return desc_; }
  uint32_t admitted_count() const { return static_cast<uint32_t>(members_.size()); }
  size_t pending_count() const;

  // Tracks a newly connected peer; returns false when the pending table is full.
  bool on_connect(void* peer, uint32_t now_ms);

  // Validates a joiner's kHello handshake and advances it to welcomed state.
  znet::RefusalReason on_hello(void* peer, uint32_t base_protocol, bool has_dedicated_cap,
                               uint32_t dedicated_version);

  // Admits a welcomed peer as a pilot; re-checks capacity, name safety/uniqueness,
  // and enforces a single registration per connection.
  RegisterResult on_register(void* peer, const std::string& short_name,
                             const std::string& long_name);

  // Removes a disconnected peer; returns its admitted player id, or 0 if pending.
  uint32_t on_disconnect(void* peer);

  // Validates and consumes the single post-admission match availability query
  // for an admitted peer on this connection, and records the match protocol
  // both sides agreed on (0: none).
  bool on_match_query(void* peer, uint8_t agreed_protocol);

  // Whether every admitted pilot agreed to round messages (true when empty).
  bool all_members_support_rounds() const;
  // Whether any connected pilot still has to answer the last load it was sent.
  bool load_result_owed() const;
  // Marks both named pilots as owing a result for this load. Changes nothing
  // and returns false unless both can take it.
  bool begin_round_load(const znet::DedicatedRoundLoad& load);
  // Consumes the one result a peer owes for exactly this generation.
  bool accept_load_result(void* peer, uint64_t generation);
  // The connected peers that were sent this generation's load.
  std::vector<void*> round_peers(uint64_t generation) const;

  // Removes and returns pending peers whose connection age reached pending_timeout_ms_.
  std::vector<void*> collect_expired_pending(uint32_t now_ms);

  // Returns admitted members in deterministic id order (no host pilot).
  std::vector<znet::Transport::Member> roster() const;
  std::vector<void*> admitted_peers() const;
  bool is_admitted_peer(void* peer) const;
  uint32_t peer_player_id(void* peer) const;

 private:
  enum class PeerStage : uint8_t {
    kConnected = 0,
    kWelcomed = 1,
    kAdmitted = 2,
  };

  struct PeerState {
    PeerStage stage = PeerStage::kConnected;
    uint32_t connected_at_ms = 0;
    uint32_t player_id = 0;
    bool match_query_answered = false;
    uint8_t match_protocol = 0;
    uint64_t round_generation = 0;  // the last load sent to this peer
    bool load_result_owed = false;
  };

  uint32_t allocate_id();
  bool name_in_use(const std::string& short_name) const;

  bool active_ = false;
  znet::SessionDesc desc_;
  uint32_t next_id_ = 1;
  uint32_t pending_timeout_ms_ = kDedicatedPendingTimeoutMs;
  std::map<void*, PeerState> peers_;
  std::map<uint32_t, Member> members_;
};

}  // namespace sdlfe
