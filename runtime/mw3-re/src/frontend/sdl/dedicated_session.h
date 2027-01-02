#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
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
constexpr uint8_t kDedicatedRoundProtocolVersion = znet::kDedicatedRoundProtocol;
constexpr uint32_t kDedicatedMaxPlayers = 64u;
constexpr size_t kDedicatedMaxPendingPeers = 32u;
constexpr size_t kDedicatedNameMax = 63u;
constexpr size_t kDedicatedMaxPacketBytes = 16384u;
constexpr uint32_t kDedicatedPendingTimeoutMs = 5000u;
constexpr uint32_t kDedicatedPlaceHoldMs = 120000u;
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
// While a round runs it also keeps the round's places: a pilot whose connection is
// lost can come back to its own, and nobody else gets it for a while. After that, or
// when the pilot quits, the place is free.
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
    // The returning pilot's old connection, if it still looked alive. It is
    // forgotten here; the caller has to close it.
    void* replaced_peer = nullptr;
  };

  enum class PeerExit : uint8_t {
    kLost,  // for whatever reason; the pilot may come back
    kQuit,  // the player chose to leave
  };

  bool open(const znet::SessionDesc& desc,
            uint32_t pending_timeout_ms = kDedicatedPendingTimeoutMs,
            uint32_t place_hold_ms = kDedicatedPlaceHoldMs, bool has_late_join = true);
  void close();

  bool active() const { return active_; }
  const znet::SessionDesc& desc() const { return desc_; }
  uint32_t admitted_count() const { return static_cast<uint32_t>(members_.size()); }
  size_t pending_count() const;

  // Tracks a newly connected peer; returns false when the pending table is full.
  bool on_connect(void* peer, uint32_t now_ms);

  // Validates a joiner's kHello handshake and advances it to welcomed state.
  // A valid return key gets its pilot in although the session is full. Any
  // other key is ignored.
  znet::RefusalReason on_hello(void* peer, uint32_t base_protocol, bool has_dedicated_cap,
                               uint32_t dedicated_version,
                               const znet::DedicatedReturnKey& return_key = {});

  // Admits a welcomed peer as a pilot; re-checks capacity, name safety/uniqueness,
  // and enforces a single registration per connection. A pilot that showed its
  // return key gets its earlier id back, and its names unless someone else has
  // them now.
  RegisterResult on_register(void* peer, const std::string& short_name,
                             const std::string& long_name);

  // Removes a disconnected peer; returns its admitted player id, or 0 if pending.
  uint32_t on_disconnect(void* peer, PeerExit exit, uint32_t now_ms);

  // Validates and consumes the single post-admission match availability query
  // for an admitted peer on this connection, and records the match protocol
  // both sides agreed on (0: none).
  bool on_match_query(void* peer, uint8_t agreed_protocol);

  // Takes a pilot's READY or visit to the MechLab. Ignored from a pilot of the running
  // round.
  void set_activity(void* peer, znet::DedicatedLobbyActivity activity);
  void clear_ready();
  // The admitted pilots in id order, and what each one does.
  std::vector<znet::DedicatedLobbyPlayer> lobby_players() const;
  // The connected peers that agreed to round messages and do not play: they have no place
  // in a running round, or could not load its map.
  std::vector<void*> peers_in_lobby() const;
  // Whether this peer still has to answer exactly this generation's load.
  bool owes_load_result(void* peer, uint64_t generation) const;
  // Whether every admitted pilot agreed to round messages (true when empty).
  bool all_members_support_rounds() const;
  // The admitted pilots that did not.
  std::vector<void*> peers_without_rounds() const;
  // Those of them that connected at least this long ago.
  std::vector<void*> peers_without_rounds_for(uint32_t stay_ms, uint32_t now_ms) const;
  // Whether any connected pilot still has to answer the last load it was sent.
  bool load_result_owed() const;
  std::vector<void*> peers_owing_load_results() const;
  // Gives the round's places to the named pilots and marks them all as owing a
  // result for this load. Changes nothing and returns false unless all can take it.
  bool begin_round_load(const znet::DedicatedRoundLoad& load);
  // Consumes the one result a peer owes for exactly this generation.
  bool accept_load_result(void* peer, uint64_t generation, bool has_loaded);
  // Whether this peer has a place in the running round of this generation and
  // has loaded it, so that it may steer its mech.
  bool may_steer(const void* peer, uint64_t generation) const;
  // Counts what this pilot has been sent of the running round's craters: returns
  // how many it had until now, and takes it that it gets all `count` of them.
  size_t note_craters_sent(void* peer, size_t count);
  // What this pilot said it wants to have in the next round it gets a place in.
  void set_mech_choice(void* peer, const znet::DedicatedLoadout& choice);
  znet::DedicatedLoadoutChoice mech_choice(uint32_t pilot_id) const;
  // Whether this peer must still be told of the mech that this pilot has in this
  // place, because it has not been since its load. From now on it counts as told.
  // Never for a pilot that does not have the place any more.
  bool note_mech_sent(void* peer, size_t place, uint32_t pilot_id);
  // The connected peers that were sent this generation's load.
  std::vector<void*> round_peers(uint64_t generation) const;
  // Puts an admitted pilot that supports rounds into the running one: into its own
  // place if it has returned, else into a free one. A pilot without an own place does
  // not get one if the settings say so, or if its first mech could not come, because
  // the round has begun and has no respawn. True if it must now be sent the load.
  bool join_round(void* peer);
  // All have loaded this generation's round, or are not waited for.
  void note_round_begun(uint64_t generation);
  // The running round's load as this peer must receive it, with its own key.
  znet::DedicatedRoundLoad round_load_for(void* peer) const;
  // Frees the places whose pilots have been away for too long.
  void free_expired_places(uint32_t now_ms);
  // Frees the place of a pilot who is away, which can then not return to it. False if no
  // place is held for this pilot.
  bool free_held_place(uint32_t pilot_id);
  // The round is over: its places and return keys are worth nothing any more.
  void end_round(uint64_t generation);
  // The next change to the running round's places, false when none.
  bool receive_place_change(znet::DedicatedPlaceChange* out);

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
    znet::DedicatedLobbyActivity activity = znet::DedicatedLobbyActivity::kNotReady;
    uint64_t round_generation = 0;  // the last load sent to this peer
    bool load_result_owed = false;
    bool has_loaded_round = false;  // its answer to that load
    size_t craters_sent = 0;        // since that load
    znet::DedicatedPilotIds mechs_sent = {};  // since then: whose, by place
    znet::DedicatedLoadoutChoice mech_choice;
    znet::DedicatedReturnKey return_key = {};  // as claimed; may be worthless
  };

  // One of the running round's places. An away pilot has no peer. A free place has no
  // pilot any more, but keeps the last one's id, whose mech may still be seen, and its
  // key: with that, a pilot that was away for too long may join again at any time.
  struct Place {
    uint32_t pilot_id = 0;  // 0: nobody has had it in this round
    std::string short_name;
    std::string long_name;
    znet::DedicatedReturnKey return_key = {};
    void* peer = nullptr;
    bool has_left = false;
    uint32_t away_since_ms = 0;
    bool is_free() const { return pilot_id == 0 || has_left; }
    bool is_held() const { return !is_free() && peer == nullptr; }
  };

  bool is_round_running() const { return running_round_.generation != 0; }
  // Also one that is free by now.
  Place* find_place_by_key(const znet::DedicatedReturnKey& key);
  // The place that is kept for a pilot with this key.
  Place* find_reserved_place(const znet::DedicatedReturnKey& key);
  // For a pilot that joins the running round; null if there is none.
  Place* find_free_place();
  void take_place(Place* place, const Member& member);
  static void begin_load(PeerState* state, uint64_t generation);
  const Place* find_place_by_peer(const void* peer) const;
  // Has a place in the running round, and has loaded its map or still does so.
  bool is_playing(const void* peer, const PeerState& state) const;
  Place* find_place_by_peer(const void* peer);
  void add_place_change(znet::DedicatedPlaceEvent event, const Place& place);
  bool is_full() const;  // counting the held places
  uint32_t allocate_id();
  bool name_in_use(const std::string& short_name, const Place* own_place) const;

  bool active_ = false;
  znet::SessionDesc desc_;
  uint32_t next_id_ = 1;
  uint32_t pending_timeout_ms_ = kDedicatedPendingTimeoutMs;
  std::map<void*, PeerState> peers_;
  std::map<uint32_t, Member> members_;
  uint32_t place_hold_ms_ = kDedicatedPlaceHoldMs;
  znet::DedicatedRoundLoad running_round_;  // generation 0: none; its key is unused
  bool has_round_begun_ = false;
  std::array<Place, znet::kDedicatedPlaces> places_;
  bool has_late_join_ = true;
  std::deque<znet::DedicatedPlaceChange> place_changes_;
};

}  // namespace sdlfe
