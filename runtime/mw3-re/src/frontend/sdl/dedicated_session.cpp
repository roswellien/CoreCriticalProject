#include "frontend/sdl/dedicated_session.h"

#include <algorithm>
#include <cstring>
#include <random>
#include <set>
#include <utility>

#include "mech3/mp_version.h"

namespace sdlfe {
namespace {

std::string ascii_lower(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char ch : text) {
    if (ch >= 'A' && ch <= 'Z') {
      out.push_back(static_cast<char>(ch - 'A' + 'a'));
    } else {
      out.push_back(static_cast<char>(ch));
    }
  }
  return out;
}

std::string sanitize_session_name(const std::string& raw) {
  const size_t nul_pos = raw.find('\0');
  const size_t limit = std::min(nul_pos, kDedicatedNameMax);
  std::string out = raw.substr(0, limit);
  for (char& ch : out) {
    const unsigned char byte = static_cast<unsigned char>(ch);
    if (byte < 0x20u || byte == 0x7fu) ch = '?';
  }
  return out;
}

znet::DedicatedReturnKey make_return_key() {
  // The operating system's secure source. On Linux it must be named: the default
  // may be the processor's RDSEED instruction, which AMD's Zen 5 can answer with
  // zeros that it reports as good. Measured on a Ryzen 7 9700X: most words were 0.
#ifdef _WIN32
  std::random_device system_random;
#else
  std::random_device system_random("/dev/urandom");
#endif
  znet::DedicatedReturnKey key = {};
  for (size_t at = 0; at < key.size(); at += sizeof(uint32_t)) {
    const uint32_t word = system_random();
    std::memcpy(key.data() + at, &word, sizeof(word));
  }
  return key;
}

}  // namespace

bool validate_dedicated_name(const std::string& raw, std::string* cleaned) {
  if (raw.empty() || raw.size() > kDedicatedNameMax) return false;
  for (char ch : raw) {
    const unsigned char byte = static_cast<unsigned char>(ch);
    if (byte < 0x20u || byte == 0x7fu) return false;
  }

  size_t begin = 0;
  while (begin < raw.size() && raw[begin] == ' ') ++begin;
  size_t end = raw.size();
  while (end > begin && raw[end - 1] == ' ') --end;
  if (begin >= end) return false;

  if (cleaned) *cleaned = raw.substr(begin, end - begin);
  return true;
}

bool validate_dedicated_roster(const std::vector<znet::Transport::Member>& roster,
                               uint32_t max_players) {
  if (max_players == 0 || max_players > kDedicatedMaxPlayers) return false;
  if (roster.size() > max_players) return false;

  std::set<uint32_t> seen_ids;
  std::set<std::string> seen_names;
  for (const znet::Transport::Member& member : roster) {
    if (member.id == 0) return false;
    if (!seen_ids.insert(member.id).second) return false;

    std::string cleaned_short;
    if (!validate_dedicated_name(member.short_name, &cleaned_short)) return false;
    if (!member.long_name.empty() && !validate_dedicated_name(member.long_name, nullptr)) {
      return false;
    }

    if (!seen_names.insert(ascii_lower(cleaned_short)).second) return false;
  }
  return true;
}

znet::RefusalReason parse_refusal_reason(uint8_t wire_code) {
  switch (static_cast<znet::RefusalReason>(wire_code)) {
    case znet::RefusalReason::kNone:
    case znet::RefusalReason::kIncompatibleProtocol:
    case znet::RefusalReason::kFull:
    case znet::RefusalReason::kLocked:
    case znet::RefusalReason::kInvalidName:
    case znet::RefusalReason::kDuplicateName:
    case znet::RefusalReason::kAlreadyRegistered:
    case znet::RefusalReason::kInvalidState:
    case znet::RefusalReason::kTimeout:
    case znet::RefusalReason::kDisconnected:
    case znet::RefusalReason::kRejected:
      return static_cast<znet::RefusalReason>(wire_code);
  }
  return znet::RefusalReason::kInvalidState;
}

bool DedicatedSession::open(const znet::SessionDesc& desc, uint32_t pending_timeout_ms,
                            uint32_t place_hold_ms, bool has_late_join) {
  if (desc.max_players == 0 || desc.max_players > kDedicatedMaxPlayers) return false;
  close();

  desc_ = desc;
  desc_.name = sanitize_session_name(desc.name);
  if (desc_.name.find_first_not_of(' ') == std::string::npos) desc_.name = "MW3 Dedicated Lobby";
  if (desc_.user[1] == 0) {
    desc_.user[1] = mech3::kGameVersion;
  }
  pending_timeout_ms_ = pending_timeout_ms > 0 ? pending_timeout_ms : kDedicatedPendingTimeoutMs;
  place_hold_ms_ = place_hold_ms;
  has_late_join_ = has_late_join;
  next_id_ = 1;
  active_ = true;
  return true;
}

void DedicatedSession::close() {
  active_ = false;
  desc_ = znet::SessionDesc{};
  next_id_ = 1;
  pending_timeout_ms_ = kDedicatedPendingTimeoutMs;
  peers_.clear();
  members_.clear();
  end_round(running_round_.generation);
  place_changes_.clear();
}

size_t DedicatedSession::pending_count() const {
  size_t count = 0;
  for (const auto& [peer, state] : peers_) {
    (void)peer;
    if (state.stage != PeerStage::kAdmitted) ++count;
  }
  return count;
}

bool DedicatedSession::on_connect(void* peer, uint32_t now_ms) {
  if (!active_ || !peer) return false;
  if (peers_.count(peer)) return false;
  if (pending_count() >= kDedicatedMaxPendingPeers) return false;

  PeerState state;
  state.stage = PeerStage::kConnected;
  state.connected_at_ms = now_ms;
  state.player_id = 0;
  peers_[peer] = state;
  return true;
}

znet::RefusalReason DedicatedSession::on_hello(void* peer, uint32_t base_protocol,
                                               bool has_dedicated_cap,
                                               uint32_t dedicated_version,
                                               const znet::DedicatedReturnKey& return_key) {
  if (!active_ || !peer) return znet::RefusalReason::kInvalidState;
  auto it = peers_.find(peer);
  if (it == peers_.end() || it->second.stage != PeerStage::kConnected) {
    return znet::RefusalReason::kInvalidState;
  }

  const bool protocol_matches = base_protocol == kDedicatedBaseProtocol && has_dedicated_cap &&
                                dedicated_version == kDedicatedProtocolVersion;
  if (!protocol_matches) return znet::RefusalReason::kIncompatibleProtocol;
  const bool has_reserved_place = find_reserved_place(return_key) != nullptr;
  if (!has_reserved_place) {
    if (desc_.user[3] == 3) return znet::RefusalReason::kLocked;
    if (is_full()) return znet::RefusalReason::kFull;
  }

  it->second.return_key = return_key;
  it->second.stage = PeerStage::kWelcomed;
  return znet::RefusalReason::kNone;
}

DedicatedSession::RegisterResult DedicatedSession::on_register(void* peer,
                                                               const std::string& short_name,
                                                               const std::string& long_name) {
  RegisterResult result;
  if (!active_ || !peer) {
    result.refusal = znet::RefusalReason::kInvalidState;
    return result;
  }

  auto it = peers_.find(peer);
  if (it == peers_.end()) {
    result.refusal = znet::RefusalReason::kInvalidState;
    return result;
  }
  if (it->second.stage == PeerStage::kAdmitted) {
    result.refusal = znet::RefusalReason::kAlreadyRegistered;
    return result;
  }
  if (it->second.stage != PeerStage::kWelcomed) {
    result.refusal = znet::RefusalReason::kInvalidState;
    return result;
  }

  // Looked up again, as the place may have become free since the hello. Then this is a
  // new pilot like any other.
  Place* own_place = find_reserved_place(it->second.return_key);
  if (own_place == nullptr) {
    if (desc_.user[3] == 3) {
      result.refusal = znet::RefusalReason::kLocked;
      return result;
    }
    // Capacity is re-checked here because multiple peers can be welcomed while
    // the last slot is still open.
    if (is_full()) {
      result.refusal = znet::RefusalReason::kFull;
      return result;
    }
  }

  std::string cleaned_short;
  if (!validate_dedicated_name(short_name, &cleaned_short)) {
    result.refusal = znet::RefusalReason::kInvalidName;
    return result;
  }
  std::string cleaned_long = cleaned_short;
  if (!long_name.empty() && !validate_dedicated_name(long_name, &cleaned_long)) {
    result.refusal = znet::RefusalReason::kInvalidName;
    return result;
  }
  // Everybody knows a returning pilot by its earlier names, which nobody else could
  // take in the meantime.
  if (own_place != nullptr) {
    cleaned_short = own_place->short_name;
    cleaned_long = own_place->long_name;
  }
  if (name_in_use(cleaned_short, own_place)) {
    result.refusal = znet::RefusalReason::kDuplicateName;
    return result;
  }

  const uint32_t id = own_place != nullptr ? own_place->pilot_id : allocate_id();
  if (id == 0) {
    result.refusal = znet::RefusalReason::kFull;
    return result;
  }

  if (own_place != nullptr) {
    if (own_place->peer != nullptr) {
      // The pilot is back before the loss of its old connection was noticed.
      result.replaced_peer = own_place->peer;
      peers_.erase(own_place->peer);
      add_place_change(znet::DedicatedPlaceEvent::kPilotAway, *own_place);
    }
    own_place->peer = peer;
  }

  Member member;
  member.id = id;
  member.short_name = cleaned_short;
  member.long_name = cleaned_long;
  member.peer = peer;
  members_[id] = member;

  it->second.stage = PeerStage::kAdmitted;
  it->second.player_id = id;

  result.refusal = znet::RefusalReason::kNone;
  result.member = member;
  return result;
}

uint32_t DedicatedSession::on_disconnect(void* peer, PeerExit exit, uint32_t now_ms) {
  if (!peer) return 0;
  auto it = peers_.find(peer);
  if (it == peers_.end()) return 0;

  const uint32_t gone_id = it->second.player_id;
  peers_.erase(it);
  if (gone_id != 0) {
    members_.erase(gone_id);
  }

  if (Place* place = find_place_by_peer(peer)) {
    place->peer = nullptr;
    place->away_since_ms = now_ms;
    add_place_change(znet::DedicatedPlaceEvent::kPilotAway, *place);
    if (exit == PeerExit::kQuit) {
      place->has_left = true;
      place->return_key = {};  // quitting gives up the right to return
      add_place_change(znet::DedicatedPlaceEvent::kPilotLeft, *place);
    }
  }
  return gone_id;
}

bool DedicatedSession::on_match_query(void* peer, uint8_t agreed_protocol) {
  if (!active_ || !peer) return false;
  auto it = peers_.find(peer);
  if (it == peers_.end() || it->second.stage != PeerStage::kAdmitted) return false;
  if (it->second.match_query_answered) return false;
  it->second.match_query_answered = true;
  it->second.match_protocol = agreed_protocol;
  return true;
}

bool DedicatedSession::is_playing(const void* peer, const PeerState& state) const {
  if (find_place_by_peer(peer) == nullptr) return false;
  return state.load_result_owed || state.has_loaded_round;
}

void DedicatedSession::set_activity(void* peer, znet::DedicatedLobbyActivity activity) {
  auto it = peers_.find(peer);
  if (it == peers_.end() || is_playing(peer, it->second)) return;
  PeerState& state = it->second;
  if (state.match_protocol == kDedicatedRoundProtocolVersion) state.activity = activity;
}

void DedicatedSession::clear_ready() {
  // Who is in the MechLab stays there.
  for (auto& [peer, state] : peers_) {
    if (state.activity == znet::DedicatedLobbyActivity::kReady) {
      state.activity = znet::DedicatedLobbyActivity::kNotReady;
    }
  }
}

std::vector<znet::DedicatedLobbyPlayer> DedicatedSession::lobby_players() const {
  std::vector<znet::DedicatedLobbyPlayer> players;
  for (const auto& [id, member] : members_) {
    players.push_back({id, peers_.at(member.peer).activity});
  }
  return players;
}

std::vector<void*> DedicatedSession::peers_in_lobby() const {
  std::vector<void*> out;
  for (const auto& [peer, state] : peers_) {
    const bool has_rounds = state.match_protocol == kDedicatedRoundProtocolVersion;
    if (has_rounds && !is_playing(peer, state)) out.push_back(peer);
  }
  return out;
}

bool DedicatedSession::owes_load_result(void* peer, uint64_t generation) const {
  const auto it = peers_.find(peer);
  return it != peers_.end() && it->second.load_result_owed &&
         it->second.round_generation == generation;
}

bool DedicatedSession::all_members_support_rounds() const {
  return peers_without_rounds().empty();
}

std::vector<void*> DedicatedSession::peers_without_rounds() const {
  std::vector<void*> out;
  for (const auto& [peer, state] : peers_) {
    const bool is_admitted = state.stage == PeerStage::kAdmitted;
    if (is_admitted && state.match_protocol != kDedicatedRoundProtocolVersion) {
      out.push_back(peer);
    }
  }
  return out;
}

std::vector<void*> DedicatedSession::peers_without_rounds_for(uint32_t stay_ms,
                                                              uint32_t now_ms) const {
  std::vector<void*> out;
  for (void* peer : peers_without_rounds()) {
    if (now_ms - peers_.at(peer).connected_at_ms >= stay_ms) out.push_back(peer);
  }
  return out;
}

bool DedicatedSession::load_result_owed() const {
  for (const auto& [peer, state] : peers_) {
    (void)peer;
    if (state.load_result_owed) return true;
  }
  return false;
}

std::vector<void*> DedicatedSession::peers_owing_load_results() const {
  std::vector<void*> out;
  for (const auto& [peer, state] : peers_) {
    if (state.load_result_owed) out.push_back(peer);
  }
  return out;
}

bool DedicatedSession::begin_round_load(const znet::DedicatedRoundLoad& load) {
  if (!active_ || load.generation == 0 || is_round_running()) return false;

  std::vector<PeerState*> pilots;
  for (uint32_t pilot_id : load.pilot_ids) {
    if (pilot_id == 0) continue;
    const auto member = members_.find(pilot_id);
    if (member == members_.end()) return false;
    const auto peer = peers_.find(member->second.peer);
    if (peer == peers_.end()) return false;
    PeerState& state = peer->second;
    const bool can_load = state.match_protocol == kDedicatedRoundProtocolVersion &&
                          !state.load_result_owed && load.generation > state.round_generation;
    const bool is_named_twice = std::find(pilots.begin(), pilots.end(), &state) != pilots.end();
    if (!can_load || is_named_twice) return false;
    pilots.push_back(&state);
  }
  if (pilots.empty()) return false;

  for (PeerState* state : pilots) begin_load(state, load.generation);
  running_round_ = load;
  has_round_begun_ = false;
  for (size_t i = 0; i < places_.size(); ++i) {
    places_[i] = Place{};
    const uint32_t pilot_id = load.pilot_ids[i];
    if (pilot_id != 0) take_place(&places_[i], members_.at(pilot_id));
  }
  return true;
}

void DedicatedSession::take_place(Place* place, const Member& member) {
  *place = Place{};
  place->pilot_id = member.id;
  place->short_name = member.short_name;
  place->long_name = member.long_name;
  place->return_key = make_return_key();
  place->peer = member.peer;
}

void DedicatedSession::begin_load(PeerState* state, uint64_t generation) {
  state->activity = znet::DedicatedLobbyActivity::kNotReady;
  state->round_generation = generation;
  state->load_result_owed = true;
  state->has_loaded_round = false;
  state->craters_sent = 0;
  state->mechs_sent = {};
}

bool DedicatedSession::join_round(void* peer) {
  auto it = peers_.find(peer);
  if (!is_round_running() || it == peers_.end()) return false;
  PeerState& state = it->second;
  const bool can_load = state.stage == PeerStage::kAdmitted &&
                        state.match_protocol == kDedicatedRoundProtocolVersion &&
                        state.round_generation != running_round_.generation;
  if (!can_load) return false;

  if (const Place* own_place = find_place_by_peer(peer)) {
    add_place_change(znet::DedicatedPlaceEvent::kPilotReturned, *own_place);
  } else {
    Place* const last_place = find_place_by_key(state.return_key);
    const bool was_in_round = last_place != nullptr && last_place->is_free();
    const bool may_join = has_late_join_ || was_in_round;
    Place* const place = was_in_round ? last_place : find_free_place();
    const bool gets_mech = running_round_.rules.has_respawn || !has_round_begun_;
    if (!may_join || !gets_mech || place == nullptr) return false;
    take_place(place, members_.at(state.player_id));
    add_place_change(znet::DedicatedPlaceEvent::kPilotJoined, *place);
  }
  begin_load(&state, running_round_.generation);
  return true;
}

void DedicatedSession::note_round_begun(uint64_t generation) {
  if (is_round_running() && running_round_.generation == generation) has_round_begun_ = true;
}

DedicatedSession::Place* DedicatedSession::find_free_place() {
  // No more than the pilots that fit in, so that wrecks don't fill up the map.
  const size_t place_count = std::min<size_t>(desc_.max_players, places_.size());
  Place* left_place = nullptr;
  for (size_t i = 0; i < place_count; ++i) {
    // One that was never used comes first: the mech can be there at once.
    if (places_[i].pilot_id == 0) return &places_[i];
    if (left_place == nullptr && places_[i].is_free()) left_place = &places_[i];
  }
  return left_place;
}

znet::DedicatedRoundLoad DedicatedSession::round_load_for(void* peer) const {
  znet::DedicatedRoundLoad load = running_round_;
  for (size_t i = 0; i < places_.size(); ++i) {
    load.pilot_ids[i] = places_[i].is_free() ? 0 : places_[i].pilot_id;
  }
  if (const Place* place = find_place_by_peer(peer)) load.return_key = place->return_key;
  return load;
}

void DedicatedSession::free_expired_places(uint32_t now_ms) {
  if (!is_round_running()) return;
  for (Place& place : places_) {
    const bool is_expired = place.is_held() && now_ms - place.away_since_ms >= place_hold_ms_;
    if (!is_expired) continue;
    place.has_left = true;
    add_place_change(znet::DedicatedPlaceEvent::kPilotLeft, place);
  }
}

bool DedicatedSession::free_held_place(uint32_t pilot_id) {
  if (!is_round_running()) return false;
  for (Place& place : places_) {
    if (!place.is_held() || place.pilot_id != pilot_id) continue;
    place.has_left = true;
    place.return_key = {};
    add_place_change(znet::DedicatedPlaceEvent::kPilotLeft, place);
    return true;
  }
  return false;
}

void DedicatedSession::end_round(uint64_t generation) {
  if (generation != running_round_.generation) return;
  running_round_ = znet::DedicatedRoundLoad{};
  places_ = {};
}

bool DedicatedSession::receive_place_change(znet::DedicatedPlaceChange* out) {
  if (place_changes_.empty()) return false;
  *out = place_changes_.front();
  place_changes_.pop_front();
  return true;
}

bool DedicatedSession::accept_load_result(void* peer, uint64_t generation,
                                         bool has_loaded) {
  auto it = peers_.find(peer);
  if (it == peers_.end()) return false;
  PeerState& state = it->second;
  if (!state.load_result_owed || state.round_generation != generation) return false;
  state.load_result_owed = false;
  state.has_loaded_round = has_loaded;
  return true;
}

bool DedicatedSession::may_steer(const void* peer, uint64_t generation) const {
  const bool is_current = is_round_running() && running_round_.generation == generation;
  if (!is_current || find_place_by_peer(peer) == nullptr) return false;
  const PeerState& state = peers_.at(const_cast<void*>(peer));
  return state.round_generation == generation && state.has_loaded_round;
}

size_t DedicatedSession::note_craters_sent(void* peer, size_t count) {
  PeerState& state = peers_.at(peer);
  const size_t sent_before = state.craters_sent;
  state.craters_sent = std::max(sent_before, count);
  return sent_before;
}

void DedicatedSession::set_mech_choice(void* peer, const znet::DedicatedLoadout& choice) {
  const auto it = peers_.find(peer);
  if (it != peers_.end()) it->second.mech_choice = choice;
}

znet::DedicatedLoadoutChoice DedicatedSession::mech_choice(uint32_t pilot_id) const {
  const auto member = members_.find(pilot_id);
  if (member == members_.end()) return std::nullopt;
  const auto peer = peers_.find(member->second.peer);
  return peer != peers_.end() ? peer->second.mech_choice : std::nullopt;
}

bool DedicatedSession::note_mech_sent(void* peer, size_t place, uint32_t pilot_id) {
  PeerState& state = peers_.at(peer);
  const bool is_due = is_round_running() && places_[place].pilot_id == pilot_id &&
                      state.mechs_sent[place] != pilot_id;
  if (is_due) state.mechs_sent[place] = pilot_id;
  return is_due;
}

std::vector<void*> DedicatedSession::round_peers(uint64_t generation) const {
  std::vector<void*> out;
  if (generation == 0) return out;
  for (const auto& [peer, state] : peers_) {
    if (state.round_generation == generation) out.push_back(peer);
  }
  return out;
}

std::vector<void*> DedicatedSession::collect_expired_pending(uint32_t now_ms) {
  std::vector<void*> expired;
  if (!active_) return expired;

  for (auto it = peers_.begin(); it != peers_.end();) {
    const bool is_pending = it->second.stage != PeerStage::kAdmitted;
    const uint32_t elapsed = now_ms - it->second.connected_at_ms;
    if (is_pending && elapsed >= pending_timeout_ms_) {
      expired.push_back(it->first);
      it = peers_.erase(it);
    } else {
      ++it;
    }
  }
  return expired;
}

std::vector<znet::Transport::Member> DedicatedSession::roster() const {
  std::vector<znet::Transport::Member> out;
  out.reserve(members_.size());
  for (const auto& [id, member] : members_) {
    out.push_back(znet::Transport::Member{id, member.short_name, member.long_name});
  }
  return out;
}

std::vector<void*> DedicatedSession::admitted_peers() const {
  std::vector<void*> out;
  out.reserve(members_.size());
  for (const auto& [id, member] : members_) {
    (void)id;
    if (member.peer) out.push_back(member.peer);
  }
  return out;
}

bool DedicatedSession::is_admitted_peer(void* peer) const {
  auto it = peers_.find(peer);
  return it != peers_.end() && it->second.stage == PeerStage::kAdmitted;
}

uint32_t DedicatedSession::peer_player_id(void* peer) const {
  auto it = peers_.find(peer);
  if (it == peers_.end()) return 0;
  return it->second.player_id;
}

uint32_t DedicatedSession::allocate_id() {
  // An away pilot is no member, but keeps its id.
  const auto belongs_to_place = [this](uint32_t id) {
    const auto has_id = [id](const Place& place) { return place.pilot_id == id; };
    return std::any_of(places_.begin(), places_.end(), has_id);
  };
  for (uint32_t tries = 0; tries <= kDedicatedMaxPlayers + places_.size(); ++tries) {
    if (next_id_ == 0) next_id_ = 1;
    const uint32_t candidate = next_id_++;
    if (!members_.count(candidate) && !belongs_to_place(candidate)) return candidate;
  }
  return 0;
}

bool DedicatedSession::name_in_use(const std::string& short_name, const Place* own_place) const {
  const std::string needle = ascii_lower(short_name);
  for (const auto& [id, member] : members_) {
    // The same pilot's old connection, about to be replaced.
    const bool is_same_pilot = own_place != nullptr && own_place->pilot_id == id;
    if (!is_same_pilot && ascii_lower(member.short_name) == needle) return true;
  }
  for (const Place& place : places_) {
    const bool is_held_by_other = place.is_held() && &place != own_place;
    if (is_held_by_other && ascii_lower(place.short_name) == needle) return true;
  }
  return false;
}

bool DedicatedSession::is_full() const {
  const auto is_held = [](const Place& place) { return place.is_held(); };
  const auto held_count = is_round_running()
                              ? std::count_if(places_.begin(), places_.end(), is_held)
                              : 0;
  return members_.size() + static_cast<size_t>(held_count) >= desc_.max_players;
}

DedicatedSession::Place* DedicatedSession::find_place_by_key(
    const znet::DedicatedReturnKey& key) {
  if (!is_round_running() || key == znet::DedicatedReturnKey{}) return nullptr;
  for (Place& place : places_) {
    if (place.return_key == key) return &place;
  }
  return nullptr;
}

DedicatedSession::Place* DedicatedSession::find_reserved_place(
    const znet::DedicatedReturnKey& key) {
  Place* const place = find_place_by_key(key);
  return place != nullptr && !place->is_free() ? place : nullptr;
}

const DedicatedSession::Place* DedicatedSession::find_place_by_peer(const void* peer) const {
  if (!is_round_running() || peer == nullptr) return nullptr;
  for (const Place& place : places_) {
    if (place.peer == peer) return &place;
  }
  return nullptr;
}

DedicatedSession::Place* DedicatedSession::find_place_by_peer(const void* peer) {
  return const_cast<Place*>(std::as_const(*this).find_place_by_peer(peer));
}

void DedicatedSession::add_place_change(znet::DedicatedPlaceEvent event, const Place& place) {
  znet::DedicatedPlaceChange change;
  change.event = event;
  change.generation = running_round_.generation;
  change.place = static_cast<uint8_t>(&place - places_.data());
  change.pilot_id = place.pilot_id;
  const bool is_new_pilot = event == znet::DedicatedPlaceEvent::kPilotJoined;
  if (is_new_pilot) change.mech_choice = mech_choice(place.pilot_id);
  place_changes_.push_back(change);
}

}  // namespace sdlfe
