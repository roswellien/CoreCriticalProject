#include "frontend/sdl/dedicated_session.h"

#include <algorithm>
#include <set>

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

bool DedicatedSession::open(const znet::SessionDesc& desc, uint32_t pending_timeout_ms) {
  if (desc.max_players == 0 || desc.max_players > kDedicatedMaxPlayers) return false;
  close();

  desc_ = desc;
  desc_.name = sanitize_session_name(desc.name);
  if (desc_.name.find_first_not_of(' ') == std::string::npos) desc_.name = "MW3 Dedicated Lobby";
  if (desc_.user[1] == 0) {
    desc_.user[1] = mech3::kGameVersion;
  }
  pending_timeout_ms_ = pending_timeout_ms > 0 ? pending_timeout_ms : kDedicatedPendingTimeoutMs;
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
                                               uint32_t dedicated_version) {
  if (!active_ || !peer) return znet::RefusalReason::kInvalidState;
  auto it = peers_.find(peer);
  if (it == peers_.end() || it->second.stage != PeerStage::kConnected) {
    return znet::RefusalReason::kInvalidState;
  }

  const bool protocol_matches = base_protocol == kDedicatedBaseProtocol && has_dedicated_cap &&
                                dedicated_version == kDedicatedProtocolVersion;
  if (!protocol_matches) return znet::RefusalReason::kIncompatibleProtocol;
  if (desc_.user[3] == 3) return znet::RefusalReason::kLocked;
  if (members_.size() >= desc_.max_players) return znet::RefusalReason::kFull;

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

  if (desc_.user[3] == 3) {
    result.refusal = znet::RefusalReason::kLocked;
    return result;
  }
  // Capacity is re-checked here because multiple peers can be welcomed while
  // the last slot is still open.
  if (members_.size() >= desc_.max_players) {
    result.refusal = znet::RefusalReason::kFull;
    return result;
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
  if (name_in_use(cleaned_short)) {
    result.refusal = znet::RefusalReason::kDuplicateName;
    return result;
  }

  const uint32_t id = allocate_id();
  if (id == 0) {
    result.refusal = znet::RefusalReason::kFull;
    return result;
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

uint32_t DedicatedSession::on_disconnect(void* peer) {
  if (!peer) return 0;
  auto it = peers_.find(peer);
  if (it == peers_.end()) return 0;

  const uint32_t gone_id = it->second.player_id;
  peers_.erase(it);
  if (gone_id != 0) {
    members_.erase(gone_id);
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

bool DedicatedSession::all_members_support_rounds() const {
  for (const auto& [peer, state] : peers_) {
    (void)peer;
    const bool is_admitted = state.stage == PeerStage::kAdmitted;
    if (is_admitted && state.match_protocol != kDedicatedRoundProtocolVersion) return false;
  }
  return true;
}

bool DedicatedSession::load_result_owed() const {
  for (const auto& [peer, state] : peers_) {
    (void)peer;
    if (state.load_result_owed) return true;
  }
  return false;
}

bool DedicatedSession::begin_round_load(const znet::DedicatedRoundLoad& load) {
  if (!active_ || load.generation == 0 || load.pilot_ids[0] == load.pilot_ids[1]) return false;

  std::vector<PeerState*> pilots;
  for (uint32_t pilot_id : load.pilot_ids) {
    const auto member = members_.find(pilot_id);
    if (member == members_.end()) return false;
    const auto peer = peers_.find(member->second.peer);
    if (peer == peers_.end()) return false;
    PeerState& state = peer->second;
    const bool can_load = state.match_protocol == kDedicatedRoundProtocolVersion &&
                          !state.load_result_owed && load.generation > state.round_generation;
    if (!can_load) return false;
    pilots.push_back(&state);
  }

  for (PeerState* state : pilots) {
    state->round_generation = load.generation;
    state->load_result_owed = true;
  }
  return true;
}

bool DedicatedSession::accept_load_result(void* peer, uint64_t generation) {
  auto it = peers_.find(peer);
  if (it == peers_.end()) return false;
  PeerState& state = it->second;
  if (!state.load_result_owed || state.round_generation != generation) return false;
  state.load_result_owed = false;
  return true;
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
  for (uint32_t tries = 0; tries <= kDedicatedMaxPlayers; ++tries) {
    if (next_id_ == 0) next_id_ = 1;
    const uint32_t candidate = next_id_++;
    if (!members_.count(candidate)) return candidate;
  }
  return 0;
}

bool DedicatedSession::name_in_use(const std::string& short_name) const {
  const std::string needle = ascii_lower(short_name);
  for (const auto& [id, member] : members_) {
    (void)id;
    if (ascii_lower(member.short_name) == needle) return true;
  }
  return false;
}

}  // namespace sdlfe
