#include "frontend/sdl/net_enet.h"

#include "frontend/sdl/dedicated_session.h"

// FIX (A): enet.h brings in <windows.h> on Windows; without NOMINMAX its
// min/max macros break std::min and std::max below.
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <enet/enet.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <random>

namespace sdlfe {
namespace {

// Our frames' first byte (docs/multiplayer-port.md section 2).
enum Kind : uint8_t {
  kGame = 1,      // from, to, then the MW3 message
  kHello = 2,     // joiner -> host: our protocol
  kWelcome = 3,   // host -> joiner: the session, its players, teams and data
  kCreate = 4,    // joiner -> host: a player's names
  kId = 5,        // host -> joiner: its id
  kPlayer = 6,    // host -> the others: a new player (id, names, address)
  kMesh = 7,      // a new player -> each other: which player this link is
  kGroupMade = 8, kGroupGone = 9, kGroupAdd = 10, kGroupDel = 11,
  kData = 12,     // a player's or a team's data
  kKick = 13,     // the host -> a player: leave
  kRefused = 14,           // host -> joiner: another protocol, or full
  kDesc = 15,              // host -> the others: the session's description changed (SetSessionDesc)
  kDedicatedWelcome = 16,      // dedicated host -> opted-in joiner: validated session + roster
  kDedicatedRoster = 17,       // dedicated host -> admitted clients: full ordered roster snapshot
  kDedicatedMatchQuery = 18,   // admitted client -> dedicated host: [18, version=1, requested]
  kDedicatedMatchAnswer = 19,  // the host's answer to it: [19, version=1, supported, reason]
  // Match protocol kDedicatedRoundProtocol only, each [kind, version=1, generation u64, ...]:
  kDedicatedRoundLoad = 20,    // dedicated host -> pilot: map key u32, write_pilot_ids(), return key [16], rules
  kDedicatedLoadResult = 21,   // pilot -> dedicated host: outcome u8
  kDedicatedRoundState = 22,   // dedicated host -> the round's pilots: state u8, end reason u8, final scores
  // These two go unreliably, on channel 1:
  kDedicatedControls = 23,     // pilot -> dedicated host: newest step u32, count u8, steps (newest first)
  kDedicatedWorldState = 24,   // dedicated host -> a pilot: dedicated_motion.h's pilot view
  // Reliably again, on channel 0:
  kDedicatedCraters = 25,      // dedicated host -> the round's pilots: first number u16, count u8, craters
  kDedicatedLoadProgress = 26, // pilot -> dedicated host: percent u8
  kDedicatedPilotLoads = 27,   // dedicated host -> the round's pilots: write_pilot_loads()
  // About the lobby, so without a generation:
  // client -> dedicated host: [28, version=1, DedicatedLobbyActivity u8]
  kDedicatedReady = 28,
  kDedicatedLobbyState = 29,   // dedicated host -> clients: [29, version=1], write_lobby_state()
  kDedicatedMechChoice = 30,   // client -> dedicated host: [30, version=1], write_loadout()
  // About the round: [31, version=1, generation u64, place u8], write_place_mech()
  kDedicatedPlaceMech = 31,    // dedicated host -> the round's pilots
  // Before the answer that agrees to rounds: [32, version=1], write_mech_rules()
  kDedicatedMechRules = 32,    // dedicated host -> client
};
constexpr uint8_t kRoundMessageVersion = 1;
constexpr size_t kLoadResultBytes = 11;
constexpr size_t kPlaceMechFrameBytes = 11 + znet::kDedicatedPlaceMechBytes;
constexpr size_t kLoadProgressBytes = 11;
constexpr size_t kReadyBytes = 3;
constexpr uint32_t kLoadProgressIntervalMs = 250;
constexpr size_t kRoundHeaderBytes = 10;  // kind, version, generation
constexpr size_t kControlsHeaderBytes = kRoundHeaderBytes + 5;
constexpr size_t kCratersHeaderBytes = kRoundHeaderBytes + 3;
constexpr size_t kMaxCratersPerMessage = 32;
// Per pilot. A game sends far fewer between two ticks of the server.
constexpr std::ptrdiff_t kMaxWaitingControls = 32;
constexpr uint8_t kRoundStateActive = 1;
constexpr uint8_t kRoundStateEnded = 2;
// ENet's own limit once a connection has had a round. ENet gives up only when
// a retry is due, and after a pause its retries can be a minute apart, so the
// silence limit (NetOptions) decides instead. This one only has to be longer.
constexpr uint32_t kRoundEnetTimeoutMs = 75000;
// ENet's word with a disconnect. A client that closes its session says that
// the player left; 0 stands for every other end of a connection.
constexpr uint32_t kPlayerQuit = 1;
// The server's word to a client whose place another one took with the same
// return key. Without it, both would keep taking the place from each other.
constexpr uint32_t kPlaceTakenOver = 2;
// The server's word to its clients when it closes. Its rounds are over then, and
// this is all that a client busy with something else hears: ENet throws away the
// messages that were not read yet when the disconnect arrives.
// Also for one pilot alone that the operator sends away: for that one it is the same.
constexpr uint32_t kServerClosed = 3;
// The server sends the load right after it has agreed to rounds, or never.
constexpr uint32_t kReturnLoadWaitMs = 3000;
constexpr uint32_t kProtocol = 2;  // 2: the search's answer carries the user words

znet::MatchAvailabilityReason sanitize_host_match_reason(znet::MatchAvailabilityReason reason) {
  switch (reason) {
    case znet::MatchAvailabilityReason::kMissingInputs:
    case znet::MatchAvailabilityReason::kIncompatibleProtocol:
    case znet::MatchAvailabilityReason::kSimulationUnavailable:
      return reason;
    case znet::MatchAvailabilityReason::kUnknown:
      break;
  }
  return znet::MatchAvailabilityReason::kSimulationUnavailable;
}

bool parse_match_availability_reason(uint8_t wire_code, znet::MatchAvailabilityReason* out) {
  switch (static_cast<znet::MatchAvailabilityReason>(wire_code)) {
    case znet::MatchAvailabilityReason::kMissingInputs:
    case znet::MatchAvailabilityReason::kIncompatibleProtocol:
    case znet::MatchAvailabilityReason::kSimulationUnavailable:
      *out = static_cast<znet::MatchAvailabilityReason>(wire_code);
      return true;
    case znet::MatchAvailabilityReason::kUnknown:
      break;
  }
  return false;
}

bool parse_load_outcome(uint8_t wire_code, znet::DedicatedLoadOutcome* out) {
  const bool is_known = wire_code >= static_cast<uint8_t>(znet::DedicatedLoadOutcome::kLoaded) &&
                        wire_code <= static_cast<uint8_t>(znet::DedicatedLoadOutcome::kModsActive);
  if (is_known) *out = static_cast<znet::DedicatedLoadOutcome>(wire_code);
  return is_known;
}

bool parse_round_end(uint8_t wire_code, znet::DedicatedRoundEnd* out) {
  const bool is_known = wire_code >= static_cast<uint8_t>(znet::DedicatedRoundEnd::kOperator) &&
                        wire_code <= static_cast<uint8_t>(znet::DedicatedRoundEnd::kKillLimit);
  if (is_known) *out = static_cast<znet::DedicatedRoundEnd>(wire_code);
  return is_known;
}

// Fields by offset (section 3: no structs on the wire).
struct Writer : znet::WireWriter {
  void return_key(const znet::DedicatedReturnKey& key) { b.insert(b.end(), key.begin(), key.end()); }
};
struct Reader : znet::WireReader {
  using WireReader::WireReader;
  znet::DedicatedReturnKey return_key() {
    znet::DedicatedReturnKey key = {};
    for (uint8_t& byte : key) byte = u8();
    return key;
  }
};

uint32_t now_ms() { return enet_time_get(); }

bool parse_address(const std::string& text, uint16_t default_port, ENetAddress* out) {
  std::string h = text;
  uint16_t port = default_port;
  const size_t colon = text.rfind(':');
  if (colon != std::string::npos) {
    h = text.substr(0, colon);
    port = static_cast<uint16_t>(std::atoi(text.c_str() + colon + 1));
  }
  if (h.empty()) h = "127.0.0.1";
  if (enet_address_set_host(out, h.c_str()) != 0) return false;
  out->port = port;
  return true;
}

std::string address_text(const ENetAddress& a) {
  char ip[64] = {};
  enet_address_get_host_ip(&a, ip, sizeof ip);
  return std::string(ip) + ":" + std::to_string(a.port);
}

// The search (ours): "MW3R?" asks, "MW3R!" answers with the protocol, the
// game port, the session's name, its players and limit and its four words.
constexpr char kAsk[] = "MW3R?";
constexpr char kAnswer[] = "MW3R!";
constexpr size_t kNameMax = 63;    // DirectPlay's session names; longer answers are cut
constexpr uint32_t kPlayersMax = 64;
// A host answers probes from anywhere on its game port: so that it cannot
// be a reflector for amplified traffic, a probe is padded to kAskSize (no
// answer is larger: 102 bytes at most) and shorter ones are dropped, and
// each source address gets at most kAnswersPerSecond answers.
constexpr size_t kAskSize = 128;
constexpr int kAnswersPerSecond = 4;
const uint8_t* ask_frame() {
  static uint8_t f[kAskSize] = {'M', 'W', '3', 'R', '?'};
  return f;
}
bool is_probe(const uint8_t* d, size_t n) { return n >= 5 && std::memcmp(d, kAsk, 5) == 0; }
bool probe_ok(size_t n) { return n >= kAskSize; }

std::vector<uint8_t> answer_frame(const znet::SessionDesc& desc, uint32_t players, uint16_t game_port) {
  Writer w;
  w.b.assign(kAnswer, kAnswer + 5);
  w.u32(kProtocol), w.u16(game_port), w.str(desc.name.substr(0, kNameMax)), w.u32(players), w.u32(desc.max_players);
  for (uint32_t u : desc.user) w.u32(u);
  return w.b;
}

// An answer from `from` (untrusted: a peer's packet, piece 8c's rule): the
// protocol ours, the name cut at its first NUL and at kNameMax, control
// characters as '?', the counts within the limits. False: dropped.
bool parse_answer(const uint8_t* d, size_t n, const ENetAddress& from, znet::FoundGame* out) {
  if (n < 5 || std::memcmp(d, kAnswer, 5) != 0) return false;
  Reader r(d + 5, n - 5);
  if (r.u32() != kProtocol) return false;
  ENetAddress game = from;
  game.port = r.u16();
  std::string name = r.str();
  out->players = r.u32(), out->desc.max_players = r.u32();
  for (uint32_t& u : out->desc.user) u = r.u32();
  if (r.bad || game.port == 0) return false;
  if (out->desc.max_players == 0 || out->desc.max_players > kPlayersMax || out->players > out->desc.max_players) return false;
  name = name.substr(0, std::min(name.find('\0'), kNameMax));
  for (char& ch : name)
    if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f) ch = '?';
  out->desc.name = name;
  out->address = address_text(game);
  return true;
}

}  // namespace

// Each source address's answers in the last second (the host's probes).
struct AnswerLimit {
  struct Window {
    uint32_t start = 0;
    int count = 0;
  };
  static constexpr size_t kMostHosts = 4096;  // in one second
  std::map<uint32_t, Window> by_host;
  uint32_t cleaned_at = 0;
  bool allow(const ENetAddress& from) {
    const uint32_t now = now_ms();
    // Forget the quiet ones, but not at every probe: a flood with forged addresses would
    // make that slow.
    const bool is_time_to_clean = static_cast<int32_t>(now - cleaned_at) >= 1000;
    if (by_host.size() > 256 && is_time_to_clean) {
      cleaned_at = now;
      for (auto it = by_host.begin(); it != by_host.end();) {
        const bool is_quiet = static_cast<int32_t>(now - it->second.start) >= 1000;
        it = is_quiet ? by_host.erase(it) : std::next(it);
      }
    }
    if (by_host.size() >= kMostHosts && by_host.count(from.host) == 0) return false;
    Window& w = by_host[from.host];
    if (w.count == 0 || static_cast<int32_t>(now - w.start) >= 1000) w.start = now, w.count = 0;
    return ++w.count <= kAnswersPerSecond;
  }
};

struct EnetTransport::Impl {
  struct Player {
    uint32_t id = 0;
    std::string short_name, long_name;
    ENetPeer* link = nullptr;
    ENetAddress address{};
    bool announced = true;  // false: linked to us (kMesh) before the host told us of it (kPlayer)
    std::vector<uint8_t> data;
    std::vector<std::pair<uint8_t, std::vector<uint8_t>>> pending;  // channel, frame: before the link is up
  };
  struct Group {
    uint32_t id = 0;
    std::string name;
    std::vector<uint32_t> members;
    std::vector<uint8_t> data;
  };
  struct WatchedPeer {
    ENetPeer* peer = nullptr;
    uint32_t heard_at_ms = 0;
  };
  struct RoundLink {  // dedicated rounds: the client's status, the host's results
    znet::DedicatedRoundStatus status;
    std::deque<znet::DedicatedLoadResult> results;
    std::vector<WatchedPeer> watched;  // connections that have had a round
    std::deque<znet::DedicatedPilotControls> controls;  // the host's, from all pilots
    // The client's own steps of this load, and the server's newest answer.
    znet::DedicatedPilotControls sent_controls;
    znet::DedicatedWorldState world_state;
    bool has_new_world_state = false;
    std::vector<znet::DedicatedCrater> craters;  // the client's, since this load
    size_t craters_taken = 0;                    // by receive_crater()
    uint32_t followed_at_ms = 0;  // when a state last included this client's controls
    std::map<uint32_t, znet::DedicatedLoadProgress> progress;  // the host's, the latest by pilot
    // The client's.
    bool has_sent_progress = false;  // about this load
    uint32_t progress_sent_at_ms = 0;
    znet::DedicatedLobbyState lobby;
    uint32_t lobby_heard_at_ms = 0;
    std::optional<znet::DedicatedMechRules> mech_rules;
    std::array<std::optional<znet::DedicatedPlaceMech>, znet::kDedicatedPlaces>
        place_mechs;  // since this load
  };
  // A client's way back into its round, one attempt after the other.
  struct WayBack {
    znet::DedicatedReturnState state = znet::DedicatedReturnState::kNone;
    znet::DedicatedReturnTicket ticket;
    ENetAddress server{};
    bool has_attempt = false;  // else it waits until next_attempt_at_ms
    bool has_registered = false;
    bool is_admitted = false;  // the server agreed to rounds, or not
    uint32_t next_attempt_at_ms = 0;
    uint32_t attempt_began_ms = 0;
    uint32_t admitted_at_ms = 0;
  };
  struct Held {  // the shim's delay
    uint32_t due = 0;
    znet::Packet p;
  };

  NetOptions o;
  ENetHost* host = nullptr;
  bool opened = false, hosting = false;
  znet::SessionMode session_mode = znet::SessionMode::kLegacyPeerHost;
  znet::RefusalReason last_refusal = znet::RefusalReason::kNone;
  DedicatedSession dedicated;
  uint32_t local_id = 0, host_id = 0, next_id = 1, next_msg = 1, groups_made = 0;
  znet::SessionDesc desc;
  std::map<uint32_t, Player> players;
  std::vector<Group> groups;
  std::deque<Held> inbox;
  ENetPeer* to_host = nullptr;
  bool welcomed = false, refused = false, server_closing = false;
  uint32_t given_id = 0;
  bool match_query_sent = false;
  znet::MatchAvailability match_availability;
  RoundLink rounds;
  znet::DedicatedLoadoutChoice own_mech_choice;  // the client's; outlives its sessions
  znet::DedicatedReturnKey join_key = {};  // shown to the server when joining
  WayBack way_back;
  bool lost_running_round = false;  // what start_return() needs to know of the last session
  std::mt19937 rng{1999};
  // The LAN's answer while hosting, and the game list's search.
  ENetSocket lan = ENET_SOCKET_NULL;
  ENetSocket search = ENET_SOCKET_NULL;
  std::string search_for;
  uint32_t search_sent = 0;
  std::vector<znet::FoundGame> found;
  AnswerLimit limit;

  bool is_dedicated_host() const {
    return hosting && session_mode == znet::SessionMode::kDedicatedServer;
  }
  bool is_dedicated_client() const {
    return !hosting && session_mode == znet::SessionMode::kDedicatedServer;
  }

  std::vector<uint8_t> answer() const {
    uint32_t n = 0;
    if (is_dedicated_host()) {
      n = dedicated.admitted_count();
    } else {
      for (const auto& [id, pl] : players) n += pl.announced ? 1 : 0;
    }
    ENetAddress a{};
    if (host) enet_socket_get_address(host->socket, &a);
    return answer_frame(desc, n, a.port);
  }
  void open_lan_socket();
  void reset_client_session(bool keep_refusal);
  void clear_client_state();
  void forget_way_back();
  void continue_way_back();
  void begin_return_attempt();
  void give_up_return_attempt();
  void send_registration(const std::string& short_name, const std::string& long_name);
  void send_match_query();
  void send_refusal(ENetPeer* peer, znet::RefusalReason reason, bool disconnect);
  void broadcast_dedicated_roster();
  void apply_dedicated_roster(const std::vector<znet::Transport::Member>& next_roster);
  void on_dedicated_host_frame(ENetPeer* from, uint8_t channel, const uint8_t* d, size_t n);
  void on_dedicated_client_frame(ENetPeer* from, uint8_t channel, const uint8_t* d, size_t n);
  void on_load_result(ENetPeer* from, const uint8_t* d, size_t n);
  void on_round_load(const uint8_t* d, size_t n);
  void on_round_state(const uint8_t* d, size_t n);
  void on_controls(ENetPeer* from, const uint8_t* d, size_t n);
  void on_world_state(const uint8_t* d, size_t n);
  void on_craters(const uint8_t* d, size_t n);
  std::vector<uint32_t> disconnect_pilots(const std::vector<void*>& peers);
  void on_load_progress(ENetPeer* from, const uint8_t* d, size_t n);
  void on_pilot_loads(const uint8_t* d, size_t n);
  void on_lobby_state(const uint8_t* d, size_t n);
  void on_mech_rules(const uint8_t* d, size_t n);
  void on_place_mech(const uint8_t* d, size_t n);
  void send_mech_choice();
  bool send_activity(znet::DedicatedLobbyActivity activity);
  void send_round_load_to(ENetPeer* peer);
  void send_round_state(uint64_t generation, uint8_t state, znet::DedicatedRoundEnd reason,
                        const znet::DedicatedFinalScores& final_scores);
  void forget_connection(ENetPeer* peer, uint32_t player_id);
  void player_gone(uint32_t player_id);
  void watch_for_silence(ENetPeer* peer);
  void drop_silent_peers();
  // The answers waiting on a socket: probes answered (hosting), answers kept.
  void drain(ENetSocket s, bool answer_probes, bool keep_answers);

  Group* group(uint32_t id) {
    for (Group& g : groups)
      if (g.id == id) return &g;
    return nullptr;
  }
  Player* by_link(ENetPeer* p) {
    for (auto& [id, pl] : players)
      if (pl.link == p) return &pl;
    return nullptr;
  }
  void event(const znet::SystemEvent& e) {
    znet::Packet p;
    p.sys = e;
    const uint32_t about = e.kind == znet::kSysSendComplete ? e.msg_id : e.id;
    p.data.resize(8);
    std::memcpy(p.data.data(), &e.kind, 4);
    std::memcpy(p.data.data() + 4, &about, 4);
    hold(std::move(p));
  }
  void hold(znet::Packet&& p) { inbox.push_back(Held{now_ms() + o.delay_ms, std::move(p)}); }

  void put(ENetPeer* to, uint8_t channel, const std::vector<uint8_t>& frame) {
    put_with_flags(to, channel, frame,
                   channel == 0 ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED);
  }
  // For what is outdated soon. A frame that needs more than one datagram (a world state
  // with ten mechs or more) would be sent reliably by put(): ENet repeats its lost parts
  // although newer states are on their way.
  void put_unreliably(ENetPeer* to, uint8_t channel, const std::vector<uint8_t>& frame) {
    put_with_flags(to, channel, frame,
                   ENET_PACKET_FLAG_UNSEQUENCED | ENET_PACKET_FLAG_UNRELIABLE_FRAGMENT);
  }
  void put_with_flags(ENetPeer* to, uint8_t channel, const std::vector<uint8_t>& frame,
                      uint32_t flags) {
    if (!to) return;
    ENetPacket* pk = enet_packet_create(frame.data(), frame.size(), flags);
    enet_peer_send(to, channel, pk);
  }
  void to_player(Player& pl, uint8_t channel, const std::vector<uint8_t>& frame) {
    if (pl.link && pl.link->state == ENET_PEER_STATE_CONNECTED) put(pl.link, channel, frame);
    else pl.pending.emplace_back(channel, frame);
  }
  void to_everyone(uint8_t channel, const std::vector<uint8_t>& frame) {
    for (auto& [id, pl] : players)
      if (id != local_id) to_player(pl, channel, frame);
  }

  void wait() {
    service(o.while_waiting ? 1 : 10);
    if (o.while_waiting) o.while_waiting();
  }
  void on_frame(ENetPeer* from, uint8_t channel, const uint8_t* d, size_t n);
  void on_disconnect(ENetPeer* p, uint32_t data);
  void service(uint32_t ms);
};

namespace {
// Each ENet host's transport, for the intercept (ENet keeps no user data).
std::vector<std::pair<ENetHost*, EnetTransport::Impl*>>& intercepts() {
  static std::vector<std::pair<ENetHost*, EnetTransport::Impl*>> v;
  return v;
}
}  // namespace

EnetTransport::EnetTransport(NetOptions o) : impl_(std::make_unique<Impl>()) {
  static const bool up = enet_initialize() == 0;
  if (!up) return;
  impl_->o = o;
  if (const char* l = std::getenv("MW3_NET_LOSS")) impl_->o.loss = std::atof(l);
  if (const char* d = std::getenv("MW3_NET_DELAY")) impl_->o.delay_ms = static_cast<uint32_t>(std::atoi(d));
  ENetAddress a{};
  if (enet_address_set_host(&a, o.bind.c_str()) != 0) return;
  a.port = o.port;
  impl_->host = enet_host_create(&a, kDedicatedMaxPlayers + kDedicatedMaxPendingPeers, 2, 0, 0);  // players and joins in progress
  host_ = impl_->host;
  if (!impl_->host) return;
  // A search's probe to our game port: answered here, before ENet reads it.
  impl_->host->intercept = [](ENetHost* h, ENetEvent*) -> int {
    if (!is_probe(h->receivedData, h->receivedDataLength)) return 0;
    Impl* m = nullptr;
    for (auto& [host, impl] : intercepts())
      if (host == h) m = impl;
    if (m && m->hosting && probe_ok(h->receivedDataLength) && m->limit.allow(h->receivedAddress)) {
      const std::vector<uint8_t> f = m->answer();
      ENetBuffer out{};
      out.data = const_cast<uint8_t*>(f.data()), out.dataLength = f.size();
      enet_socket_send(h->socket, &h->receivedAddress, &out, 1);
    }
    return 1;
  };
  intercepts().emplace_back(impl_->host, impl_.get());
}

EnetTransport::~EnetTransport() {
  close();
  stop_search();
  auto& ic = intercepts();
  ic.erase(std::remove_if(ic.begin(), ic.end(), [&](const auto& e) { return e.second == impl_.get(); }), ic.end());
  if (impl_->host) {
    enet_host_flush(impl_->host);
    enet_host_destroy(impl_->host);
  }
}

uint16_t EnetTransport::port() const {
  if (!impl_->host) return 0;
  ENetAddress a{};
  enet_socket_get_address(impl_->host->socket, &a);
  return a.port;
}

void EnetTransport::Impl::open_lan_socket() {
  // The LAN's search answered on the discovery port (a second host on the
  // same machine may not get it: then only probes to its game port reach it).
  if (o.discovery_port < 0) return;
  const ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  if (s == ENET_SOCKET_NULL) return;
  enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
  enet_socket_set_option(s, ENET_SOCKOPT_REUSEADDR, 1);
  ENetAddress a{};
  enet_address_set_host(&a, o.bind.c_str());
  a.port = static_cast<uint16_t>(o.discovery_port);
  if (enet_socket_bind(s, &a) == 0) lan = s;
  else enet_socket_destroy(s);
}

void EnetTransport::Impl::reset_client_session(bool keep_refusal) {
  const znet::RefusalReason saved_refusal =
      keep_refusal ? last_refusal : znet::RefusalReason::kNone;
  const bool wait_for_server_close = server_closing;
  opened = hosting = false;
  if (ENetPeer* peer = to_host) {
    // Finish the ENet disconnect handshake rather than calling enet_peer_reset:
    // resetting immediately lets the next enet_host_connect reuse this peer ID
    // while the server's in-flight DISCONNECT can still arrive in CONNECTING state.
    auto drain_disconnect = [&](uint32_t limit_ms) {
      const uint32_t until = now_ms() + limit_ms;
      while (to_host == peer && peer->state != ENET_PEER_STATE_DISCONNECTED &&
             static_cast<int32_t>(until - now_ms()) > 0) {
        wait();
      }
    };
    constexpr uint32_t kDisconnectDrainMs = 250;
    if (wait_for_server_close && peer->state != ENET_PEER_STATE_DISCONNECTED) {
      drain_disconnect(kDisconnectDrainMs);
    }
    if (peer->state != ENET_PEER_STATE_DISCONNECTED) {
      enet_peer_disconnect(peer, 0);
      if (host) enet_host_flush(host);
      if (!wait_for_server_close && peer->state != ENET_PEER_STATE_DISCONNECTED) {
        drain_disconnect(kDisconnectDrainMs);
      }
    }
  }
  clear_client_state();
  last_refusal = saved_refusal;
}

void EnetTransport::Impl::clear_client_state() {
  to_host = nullptr;
  players.clear();
  groups.clear();
  inbox.clear();
  desc = znet::SessionDesc{};
  opened = hosting = false;
  welcomed = refused = server_closing = false;
  local_id = host_id = given_id = 0;
  match_query_sent = false;
  match_availability = znet::MatchAvailability{};
  rounds = RoundLink{};
  session_mode = znet::SessionMode::kLegacyPeerHost;
  last_refusal = znet::RefusalReason::kNone;
}

void EnetTransport::Impl::forget_way_back() {
  way_back = WayBack{};
  join_key = {};
  lost_running_round = false;
}

void EnetTransport::Impl::send_refusal(ENetPeer* peer, znet::RefusalReason reason, bool disconnect) {
  if (!peer) return;
  Writer w;
  w.u8(kRefused);
  w.u8(static_cast<uint8_t>(reason));
  put(peer, 0, w.b);
  if (disconnect) enet_peer_disconnect_later(peer, 0);
}

void EnetTransport::Impl::broadcast_dedicated_roster() {
  const std::vector<znet::Transport::Member> roster = dedicated.roster();
  Writer w;
  w.u8(kDedicatedRoster);
  w.u32(static_cast<uint32_t>(roster.size()));
  for (const znet::Transport::Member& member : roster) {
    w.u32(member.id);
    w.str(member.short_name);
    w.str(member.long_name);
  }
  for (void* raw_peer : dedicated.admitted_peers()) {
    put(static_cast<ENetPeer*>(raw_peer), 0, w.b);
  }
}

void EnetTransport::Impl::apply_dedicated_roster(
    const std::vector<znet::Transport::Member>& next_roster) {
  const uint32_t self_id = local_id ? local_id : given_id;
  std::map<uint32_t, Player> updated;
  for (const znet::Transport::Member& member : next_roster) {
    Player pl;
    pl.id = member.id;
    pl.short_name = member.short_name;
    pl.long_name = member.long_name;
    updated[member.id] = std::move(pl);
  }

  for (const auto& [old_id, old_pl] : players) {
    (void)old_pl;
    if (!updated.count(old_id)) {
      znet::SystemEvent e;
      e.kind = znet::kSysDestroyPlayerOrGroup;
      e.player_type = 1;
      e.id = old_id;
      event(e);
    }
  }
  for (const znet::Transport::Member& member : next_roster) {
    if (!players.count(member.id) && member.id != self_id) {
      znet::SystemEvent e;
      e.kind = znet::kSysCreatePlayerOrGroup;
      e.player_type = 1;
      e.id = member.id;
      e.short_name = member.short_name;
      e.long_name = member.long_name;
      event(e);
    }
  }
  players = std::move(updated);
}

bool EnetTransport::host(const znet::SessionDesc& d) {
  Impl& m = *impl_;
  if (!m.host || m.opened) return false;
  m.players.clear(), m.groups.clear(), m.inbox.clear();
  m.dedicated.close();
  m.session_mode = znet::SessionMode::kLegacyPeerHost;
  m.last_refusal = znet::RefusalReason::kNone;
  m.welcomed = m.refused = m.server_closing = false;
  m.local_id = m.host_id = m.given_id = 0;
  m.match_query_sent = false;
  m.match_availability = znet::MatchAvailability{};
  m.rounds = Impl::RoundLink{};
  m.to_host = nullptr;
  m.opened = m.hosting = true;
  m.desc = d;
  m.next_id = 1;
  m.open_lan_socket();
  return true;
}

bool EnetTransport::host_dedicated(const znet::SessionDesc& d) {
  Impl& m = *impl_;
  if (!m.host || m.opened) return false;
  m.players.clear(), m.groups.clear(), m.inbox.clear();
  m.dedicated.close();
  m.last_refusal = znet::RefusalReason::kNone;
  m.welcomed = m.refused = m.server_closing = false;
  m.local_id = m.host_id = m.given_id = 0;
  m.match_query_sent = false;
  m.match_availability = znet::MatchAvailability{};
  m.rounds = Impl::RoundLink{};
  m.to_host = nullptr;
  if (!m.dedicated.open(d, m.o.dedicated_pending_timeout_ms, m.o.dedicated_place_hold_ms,
                        m.o.dedicated_late_join)) {
    return false;
  }
  // ENet's own limits let every peer, even one not admitted, fill 64 MB of memory. No
  // message to a dedicated server is longer than this.
  constexpr size_t kMostWaitingBytes = 256 * 1024;  // of one peer
  m.host->maximumPacketSize = kDedicatedMaxPacketBytes;
  m.host->maximumWaitingData = kMostWaitingBytes;
  m.opened = m.hosting = true;
  m.session_mode = znet::SessionMode::kDedicatedServer;
  m.desc = m.dedicated.desc();
  m.open_lan_socket();
  return true;
}

bool EnetTransport::join(const std::string& address) {
  Impl& m = *impl_;
  if (!m.host || m.opened) return false;
  m.way_back = Impl::WayBack{};
  m.lost_running_round = false;
  m.reset_client_session(false);
  ENetAddress a{};
  if (!parse_address(address, kDefaultPort, &a)) return false;
  m.to_host = enet_host_connect(m.host, &a, 2, 0);
  if (!m.to_host) return false;
  const uint32_t until = now_ms() + 5000;
  while (!m.welcomed && !m.refused && m.to_host && static_cast<int32_t>(until - now_ms()) > 0) m.wait();
  if (!m.welcomed) {
    if (m.last_refusal == znet::RefusalReason::kNone) {
      m.last_refusal = m.to_host ? znet::RefusalReason::kTimeout : znet::RefusalReason::kDisconnected;
    }
    m.reset_client_session(true);
    return false;
  }
  m.opened = true;
  return true;
}

bool EnetTransport::rejoin(const std::string& address,
                           const znet::DedicatedReturnKey& return_key) {
  impl_->join_key = return_key;
  const bool has_joined = join(address);
  impl_->join_key = {};
  return has_joined;
}

bool EnetTransport::start_return(const znet::DedicatedReturnTicket& ticket) {
  Impl& m = *impl_;
  const bool has_key = ticket.key != znet::DedicatedReturnKey{};
  if (!m.host || m.opened || !m.lost_running_round || !has_key) return false;
  ENetAddress server{};
  if (!parse_address(ticket.address, kDefaultPort, &server)) return false;
  m.forget_way_back();
  m.clear_client_state();
  m.way_back.state = znet::DedicatedReturnState::kTrying;
  m.way_back.ticket = ticket;
  m.way_back.server = server;
  m.way_back.next_attempt_at_ms = now_ms();
  m.join_key = ticket.key;
  return true;
}

znet::DedicatedReturnState EnetTransport::return_state() const { return impl_->way_back.state; }

uint32_t EnetTransport::local_player_id() const { return impl_->local_id; }

namespace {
// Trying again would not change these answers.
bool is_final_refusal(znet::RefusalReason reason) {
  switch (reason) {
    case znet::RefusalReason::kNone:
    case znet::RefusalReason::kInvalidState:
    case znet::RefusalReason::kTimeout:
    case znet::RefusalReason::kDisconnected:
      return false;
    default:
      return true;
  }
}
}  // namespace

void EnetTransport::Impl::begin_return_attempt() {
  last_refusal = znet::RefusalReason::kNone;
  way_back.has_registered = way_back.is_admitted = false;
  way_back.attempt_began_ms = now_ms();
  way_back.has_attempt = true;
  to_host = enet_host_connect(host, &way_back.server, 2, 0);
}

void EnetTransport::Impl::give_up_return_attempt() {
  if (to_host != nullptr) {
    forget_connection(to_host, 0);
    enet_peer_disconnect_now(to_host, 0);
  }
  clear_client_state();
  way_back.has_attempt = false;
  way_back.next_attempt_at_ms = now_ms() + o.dedicated_return_pause_ms;
}

// One look at the attempt under way, after the socket has been read. join() and
// create_player() take the same steps, but wait for each answer.
void EnetTransport::Impl::continue_way_back() {
  if (way_back.state != znet::DedicatedReturnState::kTrying) return;
  if (!way_back.has_attempt) {
    const bool is_due = static_cast<int32_t>(now_ms() - way_back.next_attempt_at_ms) >= 0;
    if (is_due) begin_return_attempt();
    return;
  }

  const bool is_other_game = welcomed && !is_dedicated_client();
  if (is_other_game) last_refusal = znet::RefusalReason::kRejected;
  if (is_final_refusal(last_refusal)) {
    const znet::RefusalReason reason = last_refusal;
    give_up_return_attempt();
    way_back.state = znet::DedicatedReturnState::kRefused;
    last_refusal = reason;
    join_key = {};
    return;
  }
  const uint32_t attempt_ms = now_ms() - way_back.attempt_began_ms;
  const bool is_late = !way_back.is_admitted && attempt_ms >= o.dedicated_return_attempt_ms;
  if (to_host == nullptr || refused || is_late) {
    give_up_return_attempt();
    return;
  }

  if (welcomed && !way_back.has_registered) {
    send_registration(way_back.ticket.pilot_name, way_back.ticket.pilot_name);
    way_back.has_registered = true;
  }
  if (local_id == 0 && given_id != 0) {
    local_id = given_id;
    opened = true;
    send_match_query();
  }
  if (!match_availability.answered) return;
  if (!way_back.is_admitted) {
    way_back.is_admitted = true;
    way_back.admitted_at_ms = now_ms();
  }

  const bool has_round = rounds.status.phase != znet::DedicatedRoundPhase::kNone;
  const bool may_get_round =
      match_availability.supported_protocol == kDedicatedRoundProtocolVersion &&
      now_ms() - way_back.admitted_at_ms < kReturnLoadWaitMs;
  if (!has_round && may_get_round) return;
  // A restarted server numbers its rounds from 1 again, and its pilots too.
  // Only the key tells that this is still the same round.
  const bool is_same_round = has_round && rounds.status.load.return_key == way_back.ticket.key;
  way_back.state = is_same_round ? znet::DedicatedReturnState::kReturned
                                 : znet::DedicatedReturnState::kNewcomer;
  join_key = {};
}

void EnetTransport::Impl::send_registration(const std::string& short_name,
                                            const std::string& long_name) {
  Writer w;
  w.u8(kCreate), w.str(short_name), w.str(long_name);
  put(to_host, 0, w.b);
}

void EnetTransport::Impl::send_mech_choice() {
  if (!o.dedicated_rounds || !own_mech_choice.has_value()) return;
  Writer w;
  w.u8(kDedicatedMechChoice), w.u8(kRoundMessageVersion);
  znet::write_loadout(&w, *own_mech_choice);
  put(to_host, 0, w.b);
}

void EnetTransport::Impl::send_match_query() {
  send_mech_choice();  // first: the answer can put this pilot into a running round
  match_query_sent = true;
  match_availability = znet::MatchAvailability{};
  Writer query;
  query.u8(kDedicatedMatchQuery);
  query.u8(kDedicatedMatchQueryVersion);
  query.u8(o.dedicated_rounds ? kDedicatedRoundProtocolVersion : kDedicatedMatchProtocolVersion);
  put(to_host, 0, query.b);
  enet_host_flush(host);
}

uint32_t EnetTransport::create_player(const std::string& s, const std::string& l) {
  Impl& m = *impl_;
  if (!m.opened || m.local_id) return 0;
  if (m.is_dedicated_host()) return 0;  // dedicated hosting forbids creating a local player
  if (m.hosting) {
    m.local_id = m.next_id++;
    if (!m.host_id) m.host_id = m.local_id;
  } else {
    if (!m.to_host || m.refused) {
      if (m.last_refusal == znet::RefusalReason::kNone) {
        m.last_refusal = znet::RefusalReason::kDisconnected;
      }
      if (m.is_dedicated_client() || m.refused || !m.to_host) {
        m.reset_client_session(true);
      }
      return 0;
    }
    m.given_id = 0;
    m.refused = false;
    m.server_closing = false;
    m.last_refusal = znet::RefusalReason::kNone;
    m.send_registration(s, l);
    const uint32_t until = now_ms() + 5000;
    while (!m.given_id && !m.refused && m.to_host && static_cast<int32_t>(until - now_ms()) > 0) m.wait();
    if (!m.given_id) {
      if (m.last_refusal == znet::RefusalReason::kNone) {
        m.last_refusal = m.to_host ? znet::RefusalReason::kTimeout : znet::RefusalReason::kDisconnected;
      }
      if (m.is_dedicated_client() || m.refused || !m.to_host) {
        m.reset_client_session(true);
      }
      return 0;
    }
    m.local_id = m.given_id;
    // Linked to each other player in legacy mesh mode; dedicated clients never form a mesh
    // and send one post-admission match availability query on reliable channel 0.
    if (m.is_dedicated_client()) {
      m.send_match_query();
    } else {
      for (auto& [id, pl] : m.players)
        if (id != m.local_id && !pl.link) pl.link = enet_host_connect(m.host, &pl.address, 2, 0);
    }
  }
  if (!m.is_dedicated_client() || !m.players.count(m.local_id)) {
    Impl::Player& me = m.players[m.local_id];
    me.id = m.local_id, me.short_name = s, me.long_name = l;
  }
  return m.local_id;
}

znet::SessionDesc EnetTransport::session_desc() const { return impl_->desc; }

bool EnetTransport::is_host(uint32_t id) const {
  if (impl_->session_mode == znet::SessionMode::kDedicatedServer) return false;
  return id && id == impl_->host_id;
}

znet::SessionMode EnetTransport::session_mode() const { return impl_->session_mode; }

znet::RefusalReason EnetTransport::last_refusal() const { return impl_->last_refusal; }

znet::MatchAvailability EnetTransport::match_availability() const {
  return impl_->is_dedicated_client() ? impl_->match_availability : znet::MatchAvailability{};
}

bool EnetTransport::all_players_support_rounds() const {
  return impl_->is_dedicated_host() && impl_->dedicated.all_members_support_rounds();
}

bool EnetTransport::load_result_owed() const { return impl_->dedicated.load_result_owed(); }

std::vector<uint32_t> EnetTransport::Impl::disconnect_pilots(const std::vector<void*>& peers) {
  std::vector<uint32_t> pilot_ids;
  for (void* raw_peer : peers) {
    ENetPeer* peer = static_cast<ENetPeer*>(raw_peer);
    pilot_ids.push_back(dedicated.peer_player_id(peer));
    enet_peer_disconnect_now(peer, 0);  // makes no event, so tell the session here
    on_disconnect(peer, 0);
  }
  return pilot_ids;
}

std::vector<uint32_t> EnetTransport::pilots_without_rounds() const {
  std::vector<uint32_t> pilot_ids;
  for (void* peer : impl_->dedicated.peers_without_rounds()) {
    pilot_ids.push_back(impl_->dedicated.peer_player_id(peer));
  }
  return pilot_ids;
}

std::vector<uint32_t> EnetTransport::disconnect_pilots_without_rounds(
    std::chrono::milliseconds stay) {
  const uint32_t stay_ms = static_cast<uint32_t>(stay.count());
  return impl_->disconnect_pilots(impl_->dedicated.peers_without_rounds_for(stay_ms, now_ms()));
}

std::vector<uint32_t> EnetTransport::disconnect_owing_pilots() {
  return impl_->disconnect_pilots(impl_->dedicated.peers_owing_load_results());
}

bool EnetTransport::send_pilot_away(uint32_t pilot_id) {
  if (!impl_->is_dedicated_host() || pilot_id == 0) return false;
  for (void* raw_peer : impl_->dedicated.admitted_peers()) {
    if (impl_->dedicated.peer_player_id(raw_peer) != pilot_id) continue;
    ENetPeer* const peer = static_cast<ENetPeer*>(raw_peer);
    // After this word a game does not try to return. It needs no newer version for it. ENet
    // repeats it until the game has confirmed it: a game that missed it would come back.
    enet_peer_disconnect(peer, kServerClosed);
    // For the session it is as if the player had quit, so that the place becomes free.
    impl_->on_disconnect(peer, kPlayerQuit);
    return true;
  }
  return impl_->dedicated.free_held_place(pilot_id);
}

bool EnetTransport::send_round_load(const znet::DedicatedRoundLoad& load) {
  Impl& m = *impl_;
  if (!m.is_dedicated_host() || !m.dedicated.begin_round_load(load)) return false;
  for (void* raw_peer : m.dedicated.round_peers(load.generation)) {
    m.send_round_load_to(static_cast<ENetPeer*>(raw_peer));
  }
  enet_host_flush(m.host);
  return true;
}

void EnetTransport::Impl::send_round_load_to(ENetPeer* peer) {
  const znet::DedicatedRoundLoad load = dedicated.round_load_for(peer);
  Writer w;
  w.u8(kDedicatedRoundLoad), w.u8(kRoundMessageVersion);
  w.u64(load.generation), w.u32(load.map_key);
  znet::write_pilot_ids(&w, load.pilot_ids);
  w.return_key(load.return_key);
  znet::write_rules(&w, load.rules);
  watch_for_silence(peer);
  put(peer, 0, w.b);
}

bool EnetTransport::receive_place_change(znet::DedicatedPlaceChange* out) {
  return impl_->dedicated.receive_place_change(out);
}

void EnetTransport::send_round_active(uint64_t generation) {
  impl_->send_round_state(generation, kRoundStateActive, znet::DedicatedRoundEnd::kNone, {});
  impl_->dedicated.note_round_begun(generation);
}

void EnetTransport::send_round_ended(uint64_t generation, znet::DedicatedRoundEnd reason,
                                     const znet::DedicatedFinalScores& final_scores) {
  impl_->send_round_state(generation, kRoundStateEnded, reason, final_scores);
  impl_->dedicated.end_round(generation);
}

void EnetTransport::Impl::send_round_state(uint64_t generation, uint8_t state,
                                           znet::DedicatedRoundEnd reason,
                                           const znet::DedicatedFinalScores& final_scores) {
  if (!is_dedicated_host()) return;
  Writer w;
  w.u8(kDedicatedRoundState), w.u8(kRoundMessageVersion);
  w.u64(generation), w.u8(state), w.u8(static_cast<uint8_t>(reason));
  znet::write_final_scores(&w, final_scores);
  for (void* raw_peer : dedicated.round_peers(generation)) {
    put(static_cast<ENetPeer*>(raw_peer), 0, w.b);
  }
  enet_host_flush(host);
}

bool EnetTransport::receive_load_result(znet::DedicatedLoadResult* out) {
  std::deque<znet::DedicatedLoadResult>& results = impl_->rounds.results;
  if (results.empty()) return false;
  *out = results.front();
  results.pop_front();
  return true;
}

bool EnetTransport::receive_controls(znet::DedicatedPilotControls* out) {
  std::deque<znet::DedicatedPilotControls>& controls = impl_->rounds.controls;
  if (controls.empty()) return false;
  *out = controls.front();
  controls.pop_front();
  return true;
}

void EnetTransport::send_world_state(uint64_t generation, const znet::DedicatedWorldState& state) {
  Impl& m = *impl_;
  if (!m.is_dedicated_host()) return;
  for (void* raw_peer : m.dedicated.round_peers(generation)) {
    if (!m.dedicated.may_steer(raw_peer, generation)) continue;
    Writer w;
    w.u8(kDedicatedWorldState), w.u8(kRoundMessageVersion), w.u64(generation);
    const uint32_t pilot_id = m.dedicated.peer_player_id(raw_peer);
    // Not for a pilot whose place this state still shows with the last pilot.
    if (!znet::write_pilot_view(&w, state, pilot_id)) continue;
    m.put_unreliably(static_cast<ENetPeer*>(raw_peer), 1, w.b);
  }
  enet_host_flush(m.host);
}

void EnetTransport::send_new_craters(uint64_t generation,
                                     const std::vector<znet::DedicatedCrater>& craters) {
  Impl& m = *impl_;
  if (!m.is_dedicated_host()) return;
  for (void* raw_peer : m.dedicated.round_peers(generation)) {
    if (!m.dedicated.may_steer(raw_peer, generation)) continue;
    size_t next = m.dedicated.note_craters_sent(raw_peer, craters.size());
    while (next < craters.size()) {
      const size_t count = std::min(craters.size() - next, kMaxCratersPerMessage);
      Writer w;
      w.u8(kDedicatedCraters), w.u8(kRoundMessageVersion), w.u64(generation);
      w.u16(static_cast<uint16_t>(next)), w.u8(static_cast<uint8_t>(count));
      for (size_t i = 0; i < count; ++i) znet::write_crater(&w, craters[next + i]);
      m.put(static_cast<ENetPeer*>(raw_peer), 0, w.b);
      next += count;
    }
  }
}

uint32_t EnetTransport::send_controls(const znet::DedicatedControls& controls) {
  Impl& m = *impl_;
  const znet::DedicatedRoundStatus& status = m.rounds.status;
  const bool is_active = m.is_dedicated_client() && m.to_host &&
                         status.phase == znet::DedicatedRoundPhase::kActive;
  if (!is_active) return 0;

  znet::DedicatedPilotControls& sent = m.rounds.sent_controls;
  std::rotate(sent.steps.begin(), sent.steps.end() - 1, sent.steps.end());
  sent.steps[0] = controls;
  sent.count = std::min(sent.count + 1, sent.steps.size());
  ++sent.newest_step;
  if (sent.newest_step == 1) m.rounds.followed_at_ms = now_ms();

  Writer w;
  w.u8(kDedicatedControls), w.u8(kRoundMessageVersion), w.u64(status.load.generation);
  w.u32(sent.newest_step), w.u8(static_cast<uint8_t>(sent.count));
  for (size_t i = 0; i < sent.count; ++i) znet::write_controls(&w, sent.steps[i]);
  m.put(m.to_host, 1, w.b);
  enet_host_flush(m.host);
  return sent.newest_step;
}

bool EnetTransport::receive_world_state(znet::DedicatedWorldState* out) {
  Impl::RoundLink& rounds = impl_->rounds;
  if (!rounds.has_new_world_state) return false;
  *out = rounds.world_state;
  rounds.has_new_world_state = false;
  return true;
}

bool EnetTransport::receive_crater(znet::DedicatedCrater* out) {
  Impl::RoundLink& rounds = impl_->rounds;
  if (rounds.craters_taken >= rounds.craters.size()) return false;
  *out = rounds.craters[rounds.craters_taken++];
  return true;
}

// By the clock and not by steps: after standing still for a moment, the game
// makes many steps before the next answer can be here.
bool EnetTransport::is_following_controls() const {
  constexpr uint32_t kLimitMs =
      1000 * znet::kDedicatedMaxStepsWithoutNews / znet::kDedicatedStepsPerSecond;
  return now_ms() - impl_->rounds.followed_at_ms <= kLimitMs;
}

znet::DedicatedRoundStatus EnetTransport::round_status() const {
  return impl_->is_dedicated_client() ? impl_->rounds.status : znet::DedicatedRoundStatus{};
}

bool EnetTransport::send_load_result(uint64_t generation, znet::DedicatedLoadOutcome outcome) {
  Impl& m = *impl_;
  znet::DedicatedRoundStatus& status = m.rounds.status;
  const bool is_answerable = m.is_dedicated_client() && m.to_host &&
                             status.phase != znet::DedicatedRoundPhase::kNone &&
                             status.load.generation == generation &&
                             status.result == znet::DedicatedLoadOutcome::kNone;
  if (!is_answerable || outcome == znet::DedicatedLoadOutcome::kNone) return false;
  Writer w;
  w.u8(kDedicatedLoadResult), w.u8(kRoundMessageVersion);
  w.u64(generation), w.u8(static_cast<uint8_t>(outcome));
  m.put(m.to_host, 0, w.b);
  enet_host_flush(m.host);
  status.result = outcome;
  return true;
}

znet::DedicatedLoadoutChoice EnetTransport::mech_choice(uint32_t pilot_id) const {
  return impl_->dedicated.mech_choice(pilot_id);
}

void EnetTransport::send_place_mech(uint64_t generation, uint8_t place,
                                    const znet::DedicatedPlaceMech& mech) {
  Impl& m = *impl_;
  if (!m.is_dedicated_host() || place >= znet::kDedicatedPlaces) return;
  Writer w;
  w.u8(kDedicatedPlaceMech), w.u8(kRoundMessageVersion), w.u64(generation), w.u8(place);
  znet::write_place_mech(&w, mech);
  for (void* raw_peer : m.dedicated.round_peers(generation)) {
    if (!m.dedicated.note_mech_sent(raw_peer, place, mech.pilot_id)) continue;
    m.put(static_cast<ENetPeer*>(raw_peer), 0, w.b);
  }
}

void EnetTransport::set_mech_choice(const znet::DedicatedLoadoutChoice& choice) {
  Impl& m = *impl_;
  m.own_mech_choice = choice;
  // Else it goes out with the match query.
  if (m.is_dedicated_client() && m.to_host && m.match_query_sent) m.send_mech_choice();
}

std::optional<znet::DedicatedMechRules> EnetTransport::mech_rules() const {
  const bool has_rounds = impl_->is_dedicated_client() && impl_->match_availability.answered &&
                          impl_->match_availability.supported_protocol != 0;
  return has_rounds ? impl_->rounds.mech_rules : std::nullopt;
}

std::optional<znet::DedicatedPlaceMech> EnetTransport::place_mech(size_t place) const {
  const auto& mechs = impl_->rounds.place_mechs;
  return place < mechs.size() ? mechs[place] : std::nullopt;
}

std::vector<znet::DedicatedLobbyPlayer> EnetTransport::lobby_players() const {
  return impl_->is_dedicated_host() ? impl_->dedicated.lobby_players()
                                    : std::vector<znet::DedicatedLobbyPlayer>{};
}

void EnetTransport::clear_ready() { impl_->dedicated.clear_ready(); }

void EnetTransport::send_lobby_state(const znet::DedicatedLobbyState& state) {
  Impl& m = *impl_;
  if (!m.is_dedicated_host()) return;
  Writer w;
  w.u8(kDedicatedLobbyState), w.u8(kRoundMessageVersion);
  znet::write_lobby_state(&w, state);
  for (void* raw_peer : m.dedicated.peers_in_lobby()) {
    m.put(static_cast<ENetPeer*>(raw_peer), 0, w.b);
  }
  enet_host_flush(m.host);
}

bool EnetTransport::receive_load_progress(znet::DedicatedLoadProgress* out) {
  auto& progress = impl_->rounds.progress;
  if (progress.empty()) return false;
  *out = progress.begin()->second;
  progress.erase(progress.begin());
  return true;
}

void EnetTransport::send_pilot_loads(uint64_t generation,
                                     const std::vector<znet::DedicatedPilotLoad>& loads) {
  Impl& m = *impl_;
  if (!m.is_dedicated_host()) return;
  Writer w;
  w.u8(kDedicatedPilotLoads), w.u8(kRoundMessageVersion), w.u64(generation);
  znet::write_pilot_loads(&w, loads);
  for (void* raw_peer : m.dedicated.round_peers(generation)) {
    m.put(static_cast<ENetPeer*>(raw_peer), 0, w.b);
  }
  enet_host_flush(m.host);
}

znet::DedicatedLobbyState EnetTransport::lobby_state() const {
  if (!impl_->is_dedicated_client()) return {};
  znet::DedicatedLobbyState state = impl_->rounds.lobby;
  const uint32_t ms_since = now_ms() - impl_->rounds.lobby_heard_at_ms;
  state.ms_left = state.ms_left > ms_since ? state.ms_left - ms_since : 0;
  return state;
}

bool EnetTransport::set_ready(bool is_ready) {
  using Activity = znet::DedicatedLobbyActivity;
  return impl_->send_activity(is_ready ? Activity::kReady : Activity::kNotReady);
}

bool EnetTransport::set_in_mech_lab(bool is_there) {
  using Activity = znet::DedicatedLobbyActivity;
  return impl_->send_activity(is_there ? Activity::kInMechLab : Activity::kNotReady);
}

bool EnetTransport::Impl::send_activity(znet::DedicatedLobbyActivity activity) {
  Impl& m = *this;
  const bool agreed = m.match_availability.supported_protocol == kDedicatedRoundProtocolVersion;
  const znet::DedicatedRoundPhase phase = m.rounds.status.phase;
  const bool is_in_round = phase == znet::DedicatedRoundPhase::kLoading ||
                           phase == znet::DedicatedRoundPhase::kActive;
  if (!m.is_dedicated_client() || !m.to_host || !agreed || is_in_round) return false;
  Writer w;
  w.u8(kDedicatedReady), w.u8(kRoundMessageVersion), w.u8(static_cast<uint8_t>(activity));
  m.put(m.to_host, 0, w.b);
  enet_host_flush(m.host);
  return true;
}

void EnetTransport::answer_while_loading_round(int percent) {
  // The round itself may be over already: this client loads until it answers.
  const znet::DedicatedRoundStatus status = round_status();
  const bool owes_result = status.phase != znet::DedicatedRoundPhase::kNone &&
                           status.result == znet::DedicatedLoadOutcome::kNone;
  if (!owes_result) return;

  Impl& m = *impl_;
  const bool is_time_to_send = !m.rounds.has_sent_progress ||
                               now_ms() - m.rounds.progress_sent_at_ms >= kLoadProgressIntervalMs;
  if (m.to_host && is_time_to_send) {
    Writer w;
    w.u8(kDedicatedLoadProgress), w.u8(kRoundMessageVersion), w.u64(status.load.generation);
    w.u8(static_cast<uint8_t>(std::clamp(percent, 0, 100)));
    m.put(m.to_host, 0, w.b);
    m.rounds.has_sent_progress = true;
    m.rounds.progress_sent_at_ms = now_ms();
  }
  m.service(0);
}

void EnetTransport::Impl::watch_for_silence(ENetPeer* peer) {
  const auto is_peer = [peer](const WatchedPeer& watched) { return watched.peer == peer; };
  if (std::any_of(rounds.watched.begin(), rounds.watched.end(), is_peer)) return;
  enet_peer_timeout(peer, 0, kRoundEnetTimeoutMs, kRoundEnetTimeoutMs);
  peer->incomingDataTotal = 0;  // see drop_silent_peers
  rounds.watched.push_back({peer, now_ms()});
}

// Runs after the socket has been read: an end that was itself stuck for a while
// first gets to see what the other sent meanwhile.
void EnetTransport::Impl::drop_silent_peers() {
  const uint32_t now = now_ms();
  std::vector<ENetPeer*> silent;
  for (WatchedPeer& watched : rounds.watched) {
    // ENet's count of received bytes. ENet itself only ever clears it, about once a
    // second, so it is cleared here too: any other number is news since the last look.
    // Comparing with the last number instead would miss a client that sends equal pings.
    const bool has_heard = watched.peer->incomingDataTotal != 0;
    watched.peer->incomingDataTotal = 0;
    if (has_heard) {
      watched.heard_at_ms = now;
    } else if (now - watched.heard_at_ms >= o.dedicated_silence_timeout_ms) {
      silent.push_back(watched.peer);
    }
  }
  for (ENetPeer* peer : silent) {
    enet_peer_disconnect_now(peer, 0);  // makes no event, so tell the session here
    on_disconnect(peer, 0);
  }
}

void EnetTransport::close() {
  Impl& m = *impl_;
  if (!m.host) return;
  // The disconnect sent now (DirectPlay's Close told the others at once): a
  // _later one waits for a service that never comes, as the host is freed
  // next, and the others only timed the player out (playtest W46).
  uint32_t reason = 0;
  if (m.is_dedicated_client()) reason = kPlayerQuit;
  if (m.is_dedicated_host()) reason = kServerClosed;
  for (ENetPeer* p = m.host->peers; p < &m.host->peers[m.host->peerCount]; ++p)
    if (p->state != ENET_PEER_STATE_DISCONNECTED) enet_peer_disconnect(p, reason);
  enet_host_flush(m.host);
  m.forget_way_back();
  m.dedicated.close();
  m.players.clear(), m.groups.clear(), m.inbox.clear();
  m.desc = znet::SessionDesc{};
  m.opened = m.hosting = false;
  m.welcomed = m.refused = m.server_closing = false;
  m.session_mode = znet::SessionMode::kLegacyPeerHost;
  m.last_refusal = znet::RefusalReason::kNone;
  m.local_id = m.host_id = m.given_id = 0;
  m.match_query_sent = false;
  m.match_availability = znet::MatchAvailability{};
  m.rounds = Impl::RoundLink{};
  m.to_host = nullptr;
  if (m.lan != ENET_SOCKET_NULL) enet_socket_destroy(m.lan);
  m.lan = ENET_SOCKET_NULL;
}

uint16_t EnetTransport::discovery_port() const {
  ENetAddress a{};
  if (impl_->lan == ENET_SOCKET_NULL || enet_socket_get_address(impl_->lan, &a) != 0) return 0;
  return a.port;
}

void EnetTransport::Impl::drain(ENetSocket s, bool answer_probes, bool keep_answers) {
  for (size_t count = 0; count < kDedicatedMaxEventsPerService; ++count) {
    uint8_t buf[512];
    ENetBuffer b{};
    b.data = buf, b.dataLength = sizeof buf;
    ENetAddress from{};
    const int n = enet_socket_receive(s, &from, &b, 1);
    if (n <= 0) return;
    if (is_probe(buf, static_cast<size_t>(n))) {
      if (!answer_probes || !probe_ok(static_cast<size_t>(n)) || !limit.allow(from)) continue;
      const std::vector<uint8_t> f = answer();
      ENetBuffer out{};
      out.data = const_cast<uint8_t*>(f.data()), out.dataLength = f.size();
      enet_socket_send(s, &from, &out, 1);
      continue;
    }
    znet::FoundGame g;
    if (!keep_answers || !parse_answer(buf, static_cast<size_t>(n), from, &g)) continue;
    auto same = std::find_if(found.begin(), found.end(), [&](const znet::FoundGame& x) { return x.address == g.address; });
    if (same != found.end()) *same = g;
    else found.push_back(g);
  }
}

// The game list's search (ours, for 0x00587140).
int32_t EnetTransport::find_sessions(const std::string& address, std::vector<znet::FoundGame>* out) {
  Impl& m = *impl_;
  if (m.search == ENET_SOCKET_NULL || address != m.search_for) {
    stop_search();
    const ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (s == ENET_SOCKET_NULL) {
      out->clear();
      return znet::kErrGeneric;
    }
    enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
    enet_socket_set_option(s, ENET_SOCKOPT_BROADCAST, 1);
    m.search = s, m.search_for = address, m.search_sent = 0, m.found.clear();
  }
  if (m.search_sent == 0 || static_cast<int32_t>(now_ms() - m.search_sent) >= 1000) {
    ENetAddress to{};
    bool ok;
    if (address.empty() && lan_address.empty()) to.host = ENET_HOST_BROADCAST, to.port = search_port, ok = true;
    else if (address.empty()) ok = parse_address(lan_address, search_port, &to);
    else ok = parse_address(address, kDefaultPort, &to);
    if (!ok) {
      out->clear();
      return znet::kErrNoConnection;  // not an address
    }
    ENetBuffer ask{};
    ask.data = const_cast<uint8_t*>(ask_frame()), ask.dataLength = kAskSize;
    enet_socket_send(m.search, &to, &ask, 1);
    m.search_sent = now_ms() | 1;
  }
  m.drain(m.search, false, true);
  *out = m.found;
  return znet::kOk;
}

void EnetTransport::stop_search() {
  Impl& m = *impl_;
  if (m.search != ENET_SOCKET_NULL) enet_socket_destroy(m.search);
  m.search = ENET_SOCKET_NULL;
  m.search_for.clear();
  m.found.clear();
}

bool EnetTransport::send(uint32_t to, const void* data, size_t size, bool guaranteed, uint32_t* id) {
  Impl& m = *impl_;
  if (!m.opened || !m.local_id) return false;
  if (m.session_mode == znet::SessionMode::kDedicatedServer) return false;  // membership-only step: no gameplay traffic
  Writer w;
  w.u8(kGame), w.u32(m.local_id), w.u32(to);
  w.b.insert(w.b.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
  const uint8_t ch = guaranteed ? 0 : 1;
  if (to == 0) {
    m.to_everyone(ch, w.b);
  } else if (Impl::Group* g = m.group(to)) {  // a team (team chat)
    for (uint32_t pid : g->members)
      if (pid != m.local_id && m.players.count(pid)) m.to_player(m.players[pid], ch, w.b);
  } else if (m.players.count(to) && to != m.local_id) {
    m.to_player(m.players[to], ch, w.b);
  } else {
    return false;
  }
  if (id) {  // ENet queues at once: the send is done now (its time for 0xe's latency)
    *id = m.next_msg++;
    znet::SystemEvent e;
    e.kind = znet::kSysSendComplete, e.id = m.local_id, e.msg_id = *id, e.send_time = now_ms();
    m.event(e);
  }
  return true;
}

bool EnetTransport::receive(znet::Packet* out) {
  Impl& m = *impl_;
  m.service(0);
  if (m.inbox.empty() || static_cast<int32_t>(m.inbox.front().due - now_ms()) > 0) return false;
  *out = std::move(m.inbox.front().p);
  m.inbox.pop_front();
  return true;
}

void EnetTransport::service(uint32_t ms) { impl_->service(ms); }

void EnetTransport::Impl::service(uint32_t ms) {
  if (!host) return;
  if (lan != ENET_SOCKET_NULL) drain(lan, hosting, false);
  ENetEvent ev;
  bool first = true;
  size_t processed = 0;
  while (processed < kDedicatedMaxEventsPerService &&
         enet_host_service(host, &ev, first ? ms : 0) > 0) {
    first = false;
    ++processed;
    switch (ev.type) {
      case ENET_EVENT_TYPE_CONNECT: {
        if (is_dedicated_host()) {
          if (!dedicated.on_connect(ev.peer, now_ms())) {
            enet_peer_disconnect_now(ev.peer, 0);
          }
        } else if (ev.peer == to_host) {  // our join's link to the host
          Writer w;
          w.u8(kHello), w.u32(kProtocol);
          if (o.dedicated_client) {
            w.u32(kDedicatedCapabilityMagic);
            w.u32(kDedicatedProtocolVersion);
            const bool has_key = join_key != znet::DedicatedReturnKey{};
            if (has_key) w.return_key(join_key);
          }
          put(ev.peer, 0, w.b);
        } else if (is_dedicated_client()) {
          enet_peer_disconnect_now(ev.peer, 0);
        } else {
          if (Player* pl = by_link(ev.peer)) {  // our link to another player, as a new one
            Writer w;
            w.u8(kMesh), w.u32(local_id);
            put(ev.peer, 0, w.b);
            for (auto& [ch, f] : pl->pending) put(ev.peer, ch, f);
            pl->pending.clear();
          }
        }
        break;
      }
      case ENET_EVENT_TYPE_RECEIVE:
        on_frame(ev.peer, ev.channelID, ev.packet->data, ev.packet->dataLength);
        enet_packet_destroy(ev.packet);
        break;
      case ENET_EVENT_TYPE_DISCONNECT:
        on_disconnect(ev.peer, ev.data);
        break;
      default:
        break;
    }
  }
  if (is_dedicated_host()) {
    for (void* raw_peer : dedicated.collect_expired_pending(now_ms())) {
      send_refusal(static_cast<ENetPeer*>(raw_peer), znet::RefusalReason::kTimeout, true);
    }
    dedicated.free_expired_places(now_ms());
  }
  drop_silent_peers();
  continue_way_back();
  enet_host_flush(host);
}

void EnetTransport::Impl::on_dedicated_host_frame(ENetPeer* from, uint8_t channel,
                                                  const uint8_t* d, size_t n) {
  if (!from || n < 1 || n > kDedicatedMaxPacketBytes) return;
  if (channel == 1) {  // nothing else goes unreliably
    if (d[0] == kDedicatedControls) on_controls(from, d, n);
    return;
  }
  if (channel != 0) return;
  Reader r(d, n);
  const uint8_t kind = r.u8();
  if (kind == kHello) {
    const uint32_t base_protocol = r.u32();
    bool has_dedicated_cap = false;
    uint32_t dedicated_version = 0;
    znet::DedicatedReturnKey return_key = {};
    constexpr size_t kCapabilityBytes = 8;
    const bool has_return_key = r.remaining() == kCapabilityBytes + return_key.size();
    if (r.remaining() == kCapabilityBytes || has_return_key) {
      const uint32_t magic = r.u32();
      dedicated_version = r.u32();
      has_dedicated_cap = magic == kDedicatedCapabilityMagic;
      if (has_return_key) return_key = r.return_key();
    } else if (r.remaining() != 0) {
      r.bad = true;
    }
    if (r.bad) {
      if (!dedicated.is_admitted_peer(from)) {
        dedicated.on_disconnect(from, DedicatedSession::PeerExit::kLost, now_ms());
        send_refusal(from, znet::RefusalReason::kIncompatibleProtocol, true);
      }
      return;
    }
    const znet::RefusalReason refusal =
        dedicated.on_hello(from, base_protocol, has_dedicated_cap, dedicated_version, return_key);
    if (refusal != znet::RefusalReason::kNone) {
      if (!dedicated.is_admitted_peer(from)) {
        dedicated.on_disconnect(from, DedicatedSession::PeerExit::kLost, now_ms());
        send_refusal(from, refusal, true);
      } else {
        send_refusal(from, refusal, false);
      }
      return;
    }
    const std::vector<znet::Transport::Member> roster = dedicated.roster();
    Writer w;
    w.u8(kDedicatedWelcome);
    w.u32(kDedicatedProtocolVersion);
    w.str(desc.name);
    w.u32(desc.max_players);
    for (uint32_t u : desc.user) w.u32(u);
    w.u32(static_cast<uint32_t>(roster.size()));
    for (const znet::Transport::Member& member : roster) {
      w.u32(member.id);
      w.str(member.short_name);
      w.str(member.long_name);
    }
    put(from, 0, w.b);
    return;
  }
  if (kind == kCreate) {
    const std::string short_name = r.str();
    const std::string long_name = r.str();
    if (r.bad || r.remaining() != 0) {
      if (!dedicated.is_admitted_peer(from)) {
        dedicated.on_disconnect(from, DedicatedSession::PeerExit::kLost, now_ms());
        send_refusal(from, znet::RefusalReason::kInvalidState, true);
      } else {
        send_refusal(from, znet::RefusalReason::kInvalidState, false);
      }
      return;
    }
    const DedicatedSession::RegisterResult res = dedicated.on_register(from, short_name, long_name);
    if (res.refusal != znet::RefusalReason::kNone) {
      if (res.refusal == znet::RefusalReason::kAlreadyRegistered) {
        send_refusal(from, res.refusal, false);
      } else {
        dedicated.on_disconnect(from, DedicatedSession::PeerExit::kLost, now_ms());
        send_refusal(from, res.refusal, true);
      }
      return;
    }
    if (res.replaced_peer != nullptr) {
      ENetPeer* old_peer = static_cast<ENetPeer*>(res.replaced_peer);
      forget_connection(old_peer, res.member.id);
      // A game restarted on the same port cannot tell its dead predecessor's
      // disconnect from its own: ENet numbers both connections alike. Nobody
      // is left at the old one, so it ends without a word.
      const bool has_same_address = old_peer->address.host == from->address.host &&
                                    old_peer->address.port == from->address.port;
      if (has_same_address) {
        enet_peer_reset(old_peer);
      } else {
        enet_peer_disconnect_now(old_peer, kPlaceTakenOver);
      }
      player_gone(res.member.id);
    }
    Writer id_frame;
    id_frame.u8(kId);
    id_frame.u32(res.member.id);
    id_frame.u32(0);  // no mesh peers in dedicated mode
    put(from, 0, id_frame.b);
    broadcast_dedicated_roster();
    znet::SystemEvent e;
    e.kind = znet::kSysCreatePlayerOrGroup;
    e.player_type = 1;
    e.id = res.member.id;
    e.short_name = res.member.short_name;
    e.long_name = res.member.long_name;
    event(e);
    return;
  }
  if (kind == kDedicatedMatchQuery) {
    if (n != 3) return;
    const uint8_t version = r.u8();
    const uint8_t requested_protocol = r.u8();
    if (r.bad || r.remaining() != 0) return;
    if (version != kDedicatedMatchQueryVersion) return;
    const bool accepts_rounds =
        o.dedicated_rounds && requested_protocol == kDedicatedRoundProtocolVersion;
    const uint8_t agreed_protocol = accepts_rounds ? kDedicatedRoundProtocolVersion : 0;
    if (!dedicated.on_match_query(from, agreed_protocol)) return;
    znet::MatchAvailabilityReason answer_reason = znet::MatchAvailabilityReason::kUnknown;
    if (!accepts_rounds) {
      answer_reason = (requested_protocol != kDedicatedMatchProtocolVersion)
                          ? znet::MatchAvailabilityReason::kIncompatibleProtocol
                          : sanitize_host_match_reason(o.dedicated_match_reason);
    }
    if (accepts_rounds) {
      Writer rules;
      rules.u8(kDedicatedMechRules), rules.u8(kRoundMessageVersion);
      znet::write_mech_rules(&rules, o.dedicated_mech_rules);
      put(from, 0, rules.b);
    }
    Writer w;
    w.u8(kDedicatedMatchAnswer);
    w.u8(kDedicatedMatchQueryVersion);
    w.u8(agreed_protocol);  // supported match protocol: 0 means unsupported
    w.u8(static_cast<uint8_t>(answer_reason));
    put(from, 0, w.b);
    if (dedicated.join_round(from)) send_round_load_to(from);
    return;
  }
  if (kind == kDedicatedLoadResult) on_load_result(from, d, n);
  if (kind == kDedicatedLoadProgress) on_load_progress(from, d, n);
  if (kind == kDedicatedReady) {
    const bool is_valid =
        n == kReadyBytes && d[1] == kRoundMessageVersion && znet::is_known_activity(d[2]);
    if (is_valid) dedicated.set_activity(from, static_cast<znet::DedicatedLobbyActivity>(d[2]));
  }
  if (kind == kDedicatedMechChoice && o.dedicated_rounds) {
    // Only its form is checked here. The world knows whether there can be such a mech.
    znet::DedicatedLoadout choice;
    const bool is_valid = r.u8() == kRoundMessageVersion && znet::read_loadout(&r, &choice) &&
                          r.remaining() == 0;
    if (is_valid) dedicated.set_mech_choice(from, choice);
  }
}

void EnetTransport::Impl::on_load_progress(ENetPeer* from, const uint8_t* d, size_t n) {
  if (n != kLoadProgressBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  znet::DedicatedLoadProgress message;
  message.generation = r.u64();
  message.percent = r.u8();
  if (message.percent > 100 || !dedicated.owes_load_result(from, message.generation)) return;
  message.pilot_id = dedicated.peer_player_id(from);
  rounds.progress[message.pilot_id] = message;
}

void EnetTransport::Impl::on_load_result(ENetPeer* from, const uint8_t* d, size_t n) {
  if (n != kLoadResultBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  znet::DedicatedLoadResult result;
  result.generation = r.u64();
  if (!parse_load_outcome(r.u8(), &result.outcome)) return;
  // Only a pilot that was sent this generation and has not answered owes one.
  const bool has_loaded = result.outcome == znet::DedicatedLoadOutcome::kLoaded;
  if (!dedicated.accept_load_result(from, result.generation, has_loaded)) return;
  result.pilot_id = dedicated.peer_player_id(from);
  rounds.results.push_back(result);
}

void EnetTransport::Impl::on_controls(ENetPeer* from, const uint8_t* d, size_t n) {
  if (n < kControlsHeaderBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  znet::DedicatedPilotControls message;
  message.generation = r.u64();
  message.newest_step = r.u32();
  message.count = r.u8();
  const bool count_is_possible = message.count >= 1 && message.count <= message.steps.size() &&
                                 message.count <= message.newest_step;
  if (!count_is_possible || r.remaining() != message.count * znet::kDedicatedControlsBytes) return;
  for (size_t i = 0; i < message.count; ++i) {
    if (!znet::read_controls(&r, &message.steps[i])) return;
  }
  if (!dedicated.may_steer(from, message.generation)) return;

  message.pilot_id = dedicated.peer_player_id(from);
  // Each pilot has its own share, so that nobody can crowd out the other.
  std::deque<znet::DedicatedPilotControls>& waiting = rounds.controls;
  const auto is_same_pilot = [&](const znet::DedicatedPilotControls& other) {
    return other.pilot_id == message.pilot_id;
  };
  const auto waiting_count = std::count_if(waiting.begin(), waiting.end(), is_same_pilot);
  if (waiting_count >= kMaxWaitingControls) {
    waiting.erase(std::find_if(waiting.begin(), waiting.end(), is_same_pilot));
  }
  waiting.push_back(message);
}

void EnetTransport::Impl::on_world_state(const uint8_t* d, size_t n) {
  if (n < kRoundHeaderBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  const uint64_t generation = r.u64();
  znet::DedicatedWorldState state;
  if (!znet::read_pilot_view(&r, local_id, &state) || r.remaining() != 0) return;
  const bool is_current = rounds.status.phase == znet::DedicatedRoundPhase::kActive &&
                          rounds.status.load.generation == generation;
  // Unreliable messages can overtake each other.
  if (!is_current || state.step <= rounds.world_state.step) return;
  rounds.world_state = state;
  rounds.has_new_world_state = true;
  for (const znet::DedicatedMechState& mech : state.mechs) {
    if (mech.pilot_id == local_id && mech.controls_step != 0) rounds.followed_at_ms = now_ms();
  }
}

void EnetTransport::Impl::on_craters(const uint8_t* d, size_t n) {
  if (n < kCratersHeaderBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  const uint64_t generation = r.u64();
  const size_t first = r.u16();
  const size_t count = r.u8();
  const znet::DedicatedRoundPhase phase = rounds.status.phase;
  const bool is_current = (phase == znet::DedicatedRoundPhase::kLoading ||
                           phase == znet::DedicatedRoundPhase::kActive) &&
                          rounds.status.load.generation == generation;
  const bool is_next = first == rounds.craters.size() && count >= 1 &&
                       first + count <= znet::kDedicatedMaxCraters;
  if (!is_current || !is_next || r.remaining() != count * znet::kDedicatedCraterBytes) return;
  std::vector<znet::DedicatedCrater> received(count);
  for (znet::DedicatedCrater& crater : received) {
    if (!znet::read_crater(&r, &crater)) return;
  }
  rounds.craters.insert(rounds.craters.end(), received.begin(), received.end());
}

void EnetTransport::Impl::on_mech_rules(const uint8_t* d, size_t n) {
  const bool is_awaited = o.dedicated_rounds && match_query_sent && !match_availability.answered;
  if (!is_awaited || n < 2 || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  znet::DedicatedMechRules rules;
  if (znet::read_mech_rules(&r, &rules) && r.remaining() == 0) rounds.mech_rules = rules;
}

void EnetTransport::Impl::on_place_mech(const uint8_t* d, size_t n) {
  if (n != kPlaceMechFrameBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  const uint64_t generation = r.u64();
  const size_t place = r.u8();
  const znet::DedicatedRoundPhase phase = rounds.status.phase;
  const bool is_current = (phase == znet::DedicatedRoundPhase::kLoading ||
                           phase == znet::DedicatedRoundPhase::kActive) &&
                          rounds.status.load.generation == generation;
  znet::DedicatedPlaceMech mech;
  if (!is_current || place >= rounds.place_mechs.size()) return;
  if (znet::read_place_mech(&r, &mech)) rounds.place_mechs[place] = mech;
}

void EnetTransport::Impl::on_pilot_loads(const uint8_t* d, size_t n) {
  if (n < kRoundHeaderBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  const uint64_t generation = r.u64();
  std::vector<znet::DedicatedPilotLoad> loads;
  const bool is_current = rounds.status.phase == znet::DedicatedRoundPhase::kLoading &&
                          rounds.status.load.generation == generation;
  if (is_current && znet::read_pilot_loads(&r, &loads)) rounds.status.pilot_loads = loads;
}

void EnetTransport::Impl::on_lobby_state(const uint8_t* d, size_t n) {
  if (n < 2 || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  znet::DedicatedLobbyState state;
  if (!znet::read_lobby_state(&r, &state)) return;
  rounds.lobby = state;
  rounds.lobby_heard_at_ms = now_ms();
}

void EnetTransport::Impl::on_round_load(const uint8_t* d, size_t n) {
  if (n < kRoundHeaderBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  znet::DedicatedRoundLoad load;
  load.generation = r.u64();
  load.map_key = r.u32();
  if (!znet::read_pilot_ids(&r, &load.pilot_ids)) return;
  load.return_key = r.return_key();
  if (!znet::read_rules(&r, &load.rules) || r.bad || r.remaining() != 0) return;

  const znet::DedicatedRoundStatus& last = rounds.status;
  const bool agreed = match_availability.supported_protocol == kDedicatedRoundProtocolVersion;
  const bool still_owes_result = last.phase != znet::DedicatedRoundPhase::kNone &&
                                 last.result == znet::DedicatedLoadOutcome::kNone;
  const bool is_newer = load.generation > last.load.generation;
  const auto own_id = std::find(load.pilot_ids.begin(), load.pilot_ids.end(), local_id);
  const bool has_own_place = own_id != load.pilot_ids.end();
  const bool has_return_key = load.return_key != znet::DedicatedReturnKey{};
  if (!agreed || still_owes_result || !is_newer || !has_own_place || !has_return_key) return;

  rounds.status = znet::DedicatedRoundStatus{};
  rounds.status.phase = znet::DedicatedRoundPhase::kLoading;
  rounds.status.load = load;
  rounds.sent_controls = znet::DedicatedPilotControls{};
  rounds.world_state = znet::DedicatedWorldState{};
  rounds.has_new_world_state = false;
  rounds.craters.clear();
  rounds.craters_taken = 0;
  rounds.place_mechs = {};
  rounds.has_sent_progress = false;
  rounds.lobby = znet::DedicatedLobbyState{};  // the round takes the lobby's place
  watch_for_silence(to_host);
}

void EnetTransport::Impl::on_round_state(const uint8_t* d, size_t n) {
  if (n < kRoundHeaderBytes || d[1] != kRoundMessageVersion) return;
  Reader r(d + 2, n - 2);
  const uint64_t generation = r.u64();
  const uint8_t state = r.u8();
  const uint8_t reason_byte = r.u8();
  znet::DedicatedFinalScores final_scores;
  if (!znet::read_final_scores(&r, &final_scores) || r.remaining() != 0) return;

  znet::DedicatedRoundStatus& status = rounds.status;
  const bool is_loading = status.phase == znet::DedicatedRoundPhase::kLoading;
  const bool is_active = status.phase == znet::DedicatedRoundPhase::kActive;
  if ((!is_loading && !is_active) || generation != status.load.generation) return;

  if (state == kRoundStateActive) {
    if (reason_byte != 0) return;
    status.has_begun = true;
    const bool has_loaded = status.result == znet::DedicatedLoadOutcome::kLoaded;
    if (is_loading && has_loaded) status.phase = znet::DedicatedRoundPhase::kActive;
    return;
  }
  znet::DedicatedRoundEnd reason = znet::DedicatedRoundEnd::kNone;
  if (state != kRoundStateEnded || !parse_round_end(reason_byte, &reason)) return;
  status.phase = znet::DedicatedRoundPhase::kEnded;
  status.end_reason = reason;
  status.final_scores = final_scores;
}

void EnetTransport::Impl::on_dedicated_client_frame(ENetPeer* from, uint8_t channel,
                                                    const uint8_t* d, size_t n) {
  if (from != to_host) {
    if (from) enet_peer_disconnect_later(from, 0);
    return;
  }
  if (n < 1 || n > kDedicatedMaxPacketBytes) return;
  if (channel == 1) {  // nothing else comes unreliably
    if (d[0] == kDedicatedWorldState) on_world_state(d, n);
    return;
  }
  if (channel != 0) return;
  Reader r(d, n);
  const uint8_t kind = r.u8();
  switch (kind) {
    case kRefused: {
      const bool has_reason = r.remaining() >= 1;
      last_refusal = has_reason ? parse_refusal_reason(r.u8()) : znet::RefusalReason::kRejected;
      refused = true;
      server_closing = has_reason;
      return;
    }
    case kId: {
      if (local_id != 0 || given_id != 0) return;
      const uint32_t id = r.u32();
      const uint32_t extra = r.u32();
      if (r.bad || id == 0 || extra != 0 || r.remaining() != 0) return;
      given_id = id;
      return;
    }
    case kDedicatedRoster: {
      const uint32_t count = r.u32();
      if (r.bad || count > desc.max_players || count > kDedicatedMaxPlayers) return;
      std::vector<znet::Transport::Member> next_roster;
      next_roster.reserve(count);
      for (uint32_t i = 0; i < count && !r.bad; ++i) {
        znet::Transport::Member member;
        member.id = r.u32();
        member.short_name = r.str();
        member.long_name = r.str();
        next_roster.push_back(std::move(member));
      }
      if (r.bad || r.remaining() != 0) return;
      if (!validate_dedicated_roster(next_roster, desc.max_players)) return;
      apply_dedicated_roster(next_roster);
      return;
    }
    case kDedicatedMatchAnswer: {
      if (local_id == 0 || !match_query_sent || match_availability.answered) return;
      if (n != 4) return;
      const uint8_t version = r.u8();
      const uint8_t supported_protocol = r.u8();
      const uint8_t reason_byte = r.u8();
      if (r.bad || r.remaining() != 0) return;
      if (version != kDedicatedMatchQueryVersion) return;
      znet::MatchAvailabilityReason reason = znet::MatchAvailabilityReason::kUnknown;
      if (supported_protocol == 0) {
        if (!parse_match_availability_reason(reason_byte, &reason)) return;
      } else {
        const bool is_requested =
            o.dedicated_rounds && supported_protocol == kDedicatedRoundProtocolVersion;
        if (!is_requested || reason_byte != 0) return;
      }
      match_availability.answered = true;
      match_availability.supported_protocol = supported_protocol;
      match_availability.reason = reason;
      return;
    }
    case kDedicatedRoundLoad:
      on_round_load(d, n);
      return;
    case kDedicatedRoundState:
      on_round_state(d, n);
      return;
    case kDedicatedCraters:
      on_craters(d, n);
      return;
    case kDedicatedMechRules:
      on_mech_rules(d, n);
      return;
    case kDedicatedPlaceMech:
      on_place_mech(d, n);
      return;
    case kDedicatedPilotLoads:
      on_pilot_loads(d, n);
      return;
    case kDedicatedLobbyState:
      on_lobby_state(d, n);
      return;
    default:
      return;
  }
}

void EnetTransport::Impl::on_frame(ENetPeer* from, uint8_t channel, const uint8_t* d, size_t n) {
  if (n < 1) return;
  // The shim: unreliable messages lost.
  if (channel == 1 && o.loss > 0 && std::uniform_real_distribution<double>(0, 1)(rng) < o.loss) return;
  if (is_dedicated_host()) {
    on_dedicated_host_frame(from, channel, d, n);
    return;
  }
  if (is_dedicated_client()) {
    on_dedicated_client_frame(from, channel, d, n);
    return;
  }
  Reader r(d, n);
  const uint8_t kind = r.u8();
  switch (kind) {
    case kGame: {
      znet::Packet p;
      p.from = r.u32(), p.to = r.u32();
      if (r.bad || !players.count(p.from)) return;
      p.data.assign(d + r.at, d + n);
      hold(std::move(p));
      return;
    }
    case kHello: {  // a joiner, at the host
      if (!hosting) return;
      // Ours (piece 11b): a locked game (its fourth word 3) is shut at the
      // door; the exe's connection screen only greyed JOIN for it.
      if (r.u32() != kProtocol || players.size() >= desc.max_players || desc.user[3] == 3) {
        Writer w;
        w.u8(kRefused);
        put(from, 0, w.b);
        return;
      }
      Writer w;
      w.u8(kWelcome), w.str(desc.name), w.u32(desc.max_players);
      for (uint32_t u : desc.user) w.u32(u);
      w.u32(host_id);
      w.u32(static_cast<uint32_t>(players.size()));
      for (auto& [id, pl] : players) {
        const ENetAddress a = pl.link ? pl.link->address : ENetAddress{};
        w.u32(id), w.str(pl.short_name), w.str(pl.long_name), w.u32(a.host), w.u16(a.port), w.bytes(pl.data.data(), pl.data.size());
      }
      w.u32(static_cast<uint32_t>(groups.size()));
      for (const Group& g : groups) {
        w.u32(g.id), w.str(g.name), w.bytes(g.data.data(), g.data.size());
        w.u32(static_cast<uint32_t>(g.members.size()));
        for (uint32_t m : g.members) w.u32(m);
      }
      put(from, 0, w.b);
      return;
    }
    case kWelcome: {  // the host's answer, at the joiner
      if (from != to_host) return;
      desc.name = r.str(), desc.max_players = r.u32();
      for (uint32_t& u : desc.user) u = r.u32();
      host_id = r.u32();
      const uint32_t np = r.u32();
      for (uint32_t i = 0; i < np && !r.bad; ++i) {
        Player pl;
        pl.id = r.u32(), pl.short_name = r.str(), pl.long_name = r.str();
        pl.address.host = r.u32(), pl.address.port = r.u16();
        pl.data = r.bytes();
        if (pl.id == host_id) pl.link = to_host;
        players[pl.id] = pl;
      }
      const uint32_t ng = r.u32();
      for (uint32_t i = 0; i < ng && !r.bad; ++i) {
        Group g;
        g.id = r.u32(), g.name = r.str(), g.data = r.bytes();
        const uint32_t k = r.u32();
        for (uint32_t j = 0; j < k && !r.bad; ++j) g.members.push_back(r.u32());
        groups.push_back(g);
      }
      welcomed = !r.bad;
      return;
    }
    case kDedicatedWelcome: {  // a dedicated host's answer, at an opted-in joiner
      if (hosting || !o.dedicated_client || from != to_host || channel != 0 || welcomed) return;
      if (n > kDedicatedMaxPacketBytes) {
        last_refusal = znet::RefusalReason::kInvalidState;
        refused = true;
        return;
      }
      const uint32_t dedicated_version = r.u32();
      znet::SessionDesc d;
      d.name = r.str();
      d.max_players = r.u32();
      for (uint32_t& u : d.user) u = r.u32();
      const uint32_t count = r.u32();
      if (r.bad || !validate_dedicated_name(d.name, nullptr) ||
          dedicated_version != kDedicatedProtocolVersion || d.max_players == 0 ||
          d.max_players > kDedicatedMaxPlayers || count > d.max_players) {
        last_refusal = znet::RefusalReason::kInvalidState;
        refused = true;
        return;
      }
      std::vector<znet::Transport::Member> roster;
      roster.reserve(count);
      for (uint32_t i = 0; i < count && !r.bad; ++i) {
        znet::Transport::Member member;
        member.id = r.u32();
        member.short_name = r.str();
        member.long_name = r.str();
        roster.push_back(std::move(member));
      }
      if (r.bad || r.remaining() != 0 || !validate_dedicated_roster(roster, d.max_players)) {
        last_refusal = znet::RefusalReason::kInvalidState;
        refused = true;
        return;
      }
      session_mode = znet::SessionMode::kDedicatedServer;
      // A peer may have connected before the welcome settled the session mode.
      for (ENetPeer* p = host->peers; p < host->peers + host->peerCount; ++p) {
        if (p != to_host && p->state == ENET_PEER_STATE_CONNECTED) enet_peer_disconnect_now(p, 0);
      }
      desc = d;
      host_id = 0;
      players.clear();
      groups.clear();
      for (const znet::Transport::Member& member : roster) {
        Player pl;
        pl.id = member.id;
        pl.short_name = member.short_name;
        pl.long_name = member.long_name;
        players[member.id] = std::move(pl);
      }
      welcomed = true;
      return;
    }
    case kRefused:
      if (from == to_host && channel == 0) {
        const bool has_reason = r.remaining() >= 1;
        last_refusal = has_reason ? parse_refusal_reason(r.u8()) : znet::RefusalReason::kRejected;
        refused = true;
        server_closing = has_reason;
      }
      return;
    case kCreate: {  // at the host: a joiner's player
      if (!hosting) return;
      Player pl;
      pl.id = next_id++, pl.short_name = r.str(), pl.long_name = r.str();
      pl.link = from, pl.address = from->address;
      if (r.bad) return;
      players[pl.id] = pl;
      // Its id, and the players made since its welcome (two joining at once:
      // the other's was not in it).
      Writer id;
      id.u8(kId), id.u32(pl.id), id.u32(static_cast<uint32_t>(players.size() - 1));
      for (auto& [oid, op] : players) {
        if (oid == pl.id) continue;
        const ENetAddress oa = op.link ? op.link->address : ENetAddress{};
        id.u32(oid), id.str(op.short_name), id.str(op.long_name), id.u32(oa.host), id.u16(oa.port);
      }
      put(from, 0, id.b);
      Writer told;
      told.u8(kPlayer), told.u32(pl.id), told.str(pl.short_name), told.str(pl.long_name), told.u32(from->address.host),
          told.u16(from->address.port);
      for (auto& [oid, op] : players)
        if (oid != local_id && oid != pl.id) to_player(op, 0, told.b);
      znet::SystemEvent e;
      e.kind = znet::kSysCreatePlayerOrGroup, e.player_type = 1, e.id = pl.id, e.short_name = pl.short_name,
      e.long_name = pl.long_name;
      event(e);
      return;
    }
    case kId: {
      if (from != to_host) return;
      const uint32_t id = r.u32(), n = r.u32();
      for (uint32_t i = 0; i < n && !r.bad; ++i) {
        Player pl;
        pl.id = r.u32(), pl.short_name = r.str(), pl.long_name = r.str();
        pl.address.host = r.u32(), pl.address.port = r.u16();
        if (r.bad || players.count(pl.id)) continue;
        players[pl.id] = pl;  // linked to by create_player, as the welcome's
        znet::SystemEvent e;
        e.kind = znet::kSysCreatePlayerOrGroup, e.player_type = 1, e.id = pl.id, e.short_name = pl.short_name,
        e.long_name = pl.long_name;
        event(e);
      }
      given_id = id;
      return;
    }
    case kPlayer: {  // a new player, told by the host; it links to us
      Player pl;
      pl.id = r.u32(), pl.short_name = r.str(), pl.long_name = r.str();
      pl.address.host = r.u32(), pl.address.port = r.u16();
      if (r.bad) return;
      if (players.count(pl.id)) {  // its link came first: now its names, and its event
        Player& was = players[pl.id];
        if (was.announced) return;
        was.short_name = pl.short_name, was.long_name = pl.long_name, was.address = pl.address, was.announced = true;
      } else {
        players[pl.id] = pl;
      }
      znet::SystemEvent e;
      e.kind = znet::kSysCreatePlayerOrGroup, e.player_type = 1, e.id = pl.id, e.short_name = pl.short_name,
      e.long_name = pl.long_name;
      event(e);
      return;
    }
    case kMesh: {  // a new player's link to us
      const uint32_t id = r.u32();
      if (r.bad || !id) return;
      if (!players.count(id)) {  // before the host's word of it: held until then
        Player ph;
        ph.id = id, ph.announced = false;
        players[id] = ph;
      }
      Player& pl = players[id];
      pl.link = from;
      for (auto& [ch, f] : pl.pending) put(from, ch, f);
      pl.pending.clear();
      return;
    }
    case kGroupMade: {
      Group g;
      g.id = r.u32(), g.name = r.str();
      if (r.bad || group(g.id)) return;
      groups.push_back(g);
      znet::SystemEvent e;
      e.kind = znet::kSysCreatePlayerOrGroup, e.player_type = 0, e.id = g.id, e.short_name = e.long_name = g.name;
      event(e);
      return;
    }
    case kGroupGone: {
      const uint32_t id = r.u32();
      groups.erase(std::remove_if(groups.begin(), groups.end(), [&](const Group& g) { return g.id == id; }), groups.end());
      znet::SystemEvent e;
      e.kind = znet::kSysDestroyPlayerOrGroup, e.player_type = 0, e.id = id;
      event(e);
      return;
    }
    case kGroupAdd:
    case kGroupDel: {
      const uint32_t gid = r.u32(), pid = r.u32();
      Group* g = group(gid);
      if (r.bad || !g) return;
      auto it = std::find(g->members.begin(), g->members.end(), pid);
      if (kind == kGroupAdd && it == g->members.end()) g->members.push_back(pid);
      if (kind == kGroupDel && it != g->members.end()) g->members.erase(it);
      znet::SystemEvent e;
      e.kind = kind == kGroupAdd ? znet::kSysAddPlayerToGroup : znet::kSysDeletePlayerFromGroup, e.group = gid, e.id = pid;
      event(e);
      return;
    }
    case kData: {
      const bool is_group = r.u8() != 0;
      const uint32_t id = r.u32();
      std::vector<uint8_t> v = r.bytes();
      if (r.bad) return;
      if (is_group) {
        if (Group* g = group(id)) g->data = std::move(v);
      } else if (players.count(id)) {
        players[id].data = std::move(v);
      }
      znet::SystemEvent e;
      e.kind = znet::kSysSetPlayerOrGroupData, e.player_type = is_group ? 0 : 1, e.id = id;
      event(e);
      return;
    }
    case kDesc: {  // the host's new description
      if (from != to_host) return;
      znet::SessionDesc d;
      d.name = r.str(), d.max_players = r.u32();
      for (uint32_t& u : d.user) u = r.u32();
      if (r.bad || d.max_players == 0 || d.max_players > kPlayersMax) return;
      desc = d;
      znet::SystemEvent e;
      e.kind = znet::kSysSetSessionDesc, e.desc = d;
      event(e);
      return;
    }
    case kKick: {  // we are out: our own end, then the links go
      znet::SystemEvent e;
      e.kind = znet::kSysDestroyPlayerOrGroup, e.player_type = 1, e.id = local_id;
      const uint32_t was = local_id;
      for (ENetPeer* p = host->peers; p < &host->peers[host->peerCount]; ++p)
        if (p->state != ENET_PEER_STATE_DISCONNECTED) enet_peer_disconnect_later(p, 0);
      players.clear(), groups.clear();
      opened = hosting = false;
      local_id = host_id = 0;
      to_host = nullptr;
      e.id = was;
      event(e);
      return;
    }
    default:
      return;
  }
}

// Tells the dedicated server's own loop, which counts its players this way.
void EnetTransport::Impl::player_gone(uint32_t player_id) {
  znet::SystemEvent e;
  e.kind = znet::kSysDestroyPlayerOrGroup;
  e.player_type = 1;
  e.id = player_id;
  event(e);
}

// Nothing about a connection may outlast it. Its load results would otherwise
// count for the same pilot's next connection, which has loaded nothing yet.
void EnetTransport::Impl::forget_connection(ENetPeer* peer, uint32_t player_id) {
  const auto is_peer = [peer](const WatchedPeer& watched) { return watched.peer == peer; };
  std::vector<WatchedPeer>& watched = rounds.watched;
  watched.erase(std::remove_if(watched.begin(), watched.end(), is_peer), watched.end());

  if (player_id == 0) return;
  const auto is_players = [player_id](const znet::DedicatedLoadResult& result) {
    return result.pilot_id == player_id;
  };
  std::deque<znet::DedicatedLoadResult>& results = rounds.results;
  results.erase(std::remove_if(results.begin(), results.end(), is_players), results.end());
  rounds.progress.erase(player_id);
  // The pilot's step numbers begin again on its next connection.
  const auto steers = [player_id](const znet::DedicatedPilotControls& controls) {
    return controls.pilot_id == player_id;
  };
  std::deque<znet::DedicatedPilotControls>& controls = rounds.controls;
  controls.erase(std::remove_if(controls.begin(), controls.end(), steers), controls.end());
}

// A player's link gone: it left (or was kicked, or lost). Its end for all;
// the host gone, the lowest id left takes over (DPSYS_HOST to it).
void EnetTransport::Impl::on_disconnect(ENetPeer* p, uint32_t data) {
  if (is_dedicated_host()) {
    using PeerExit = DedicatedSession::PeerExit;
    const PeerExit exit = data == kPlayerQuit ? PeerExit::kQuit : PeerExit::kLost;
    const uint32_t gone = dedicated.on_disconnect(p, exit, now_ms());
    forget_connection(p, gone);
    if (gone != 0) {
      broadcast_dedicated_roster();
      player_gone(gone);
    }
    return;
  }
  forget_connection(p, 0);
  if (is_dedicated_client()) {
    if (p != to_host) return;
    to_host = nullptr;
    if (last_refusal == znet::RefusalReason::kNone) {
      last_refusal = znet::RefusalReason::kDisconnected;
    }
    if (way_back.state == znet::DedicatedReturnState::kTrying) {
      // Only this attempt has failed. The session was reported lost before.
      reset_client_session(true);
      return;
    }
    way_back = WayBack{};
    const bool is_taken_over = data == kPlaceTakenOver;
    if (is_taken_over) last_refusal = znet::RefusalReason::kPlaceTakenOver;
    const bool had_running_round = rounds.status.phase == znet::DedicatedRoundPhase::kLoading ||
                                   rounds.status.phase == znet::DedicatedRoundPhase::kActive;
    const bool can_return = !is_taken_over && data != kServerClosed;
    lost_running_round = had_running_round && can_return;
    if (!local_id) {
      // The server can disappear between welcome and registration.
      const bool notify = opened;
      reset_client_session(true);
      if (!notify) return;
    } else {
      reset_client_session(true);
    }
    znet::SystemEvent e;
    e.kind = znet::kSysSessionLost;
    event(e);
    return;
  }
  if (p == to_host && !welcomed) {
    to_host = nullptr;
    if (last_refusal == znet::RefusalReason::kNone) {
      last_refusal = znet::RefusalReason::kDisconnected;
    }
    return;
  }
  Player* pl = by_link(p);
  if (!pl) return;
  const uint32_t gone = pl->id;
  players.erase(gone);
  for (Group& g : groups) g.members.erase(std::remove(g.members.begin(), g.members.end(), gone), g.members.end());
  if (p == to_host) to_host = nullptr;
  znet::SystemEvent e;
  e.kind = znet::kSysDestroyPlayerOrGroup, e.player_type = 1, e.id = gone;
  event(e);
  if (gone == host_id && opened) {
    uint32_t lowest = local_id;
    for (auto& [id, q] : players) lowest = std::min(lowest, id);
    host_id = lowest;
    if (lowest == local_id) {
      hosting = true;
      next_id = 1;
      for (auto& [id, q] : players) next_id = std::max(next_id, id + 1);
      znet::SystemEvent h;
      h.kind = znet::kSysHost;
      event(h);
    }
  }
}

uint32_t EnetTransport::create_group(const std::string& name) {
  Impl& m = *impl_;
  if (!m.local_id || m.session_mode == znet::SessionMode::kDedicatedServer) return 0;
  Impl::Group g;
  g.id = 0x10000u * m.local_id + ++m.groups_made;  // unique without asking the host
  g.name = name;
  m.groups.push_back(g);
  Writer w;
  w.u8(kGroupMade), w.u32(g.id), w.str(name);
  m.to_everyone(0, w.b);
  return g.id;  // DirectPlay does not tell its maker
}

bool EnetTransport::destroy_group(uint32_t gid) {
  Impl& m = *impl_;
  if (!m.local_id || m.session_mode == znet::SessionMode::kDedicatedServer || !m.group(gid)) return false;
  Writer w;
  w.u8(kGroupGone), w.u32(gid);
  m.to_everyone(0, w.b);
  m.on_frame(nullptr, 0, w.b.data(), w.b.size());  // ours as the others': its event to us too
  return true;
}

bool EnetTransport::add_to_group(uint32_t gid, uint32_t pid) {
  Impl& m = *impl_;
  if (!m.local_id || m.session_mode == znet::SessionMode::kDedicatedServer || !m.group(gid) || !m.players.count(pid))
    return false;
  Writer w;
  w.u8(kGroupAdd), w.u32(gid), w.u32(pid);
  m.to_everyone(0, w.b);
  m.on_frame(nullptr, 0, w.b.data(), w.b.size());
  return true;
}

bool EnetTransport::delete_from_group(uint32_t gid, uint32_t pid) {
  Impl& m = *impl_;
  Impl::Group* g = m.group(gid);
  if (!m.local_id || m.session_mode == znet::SessionMode::kDedicatedServer || !g ||
      std::find(g->members.begin(), g->members.end(), pid) == g->members.end())
    return false;
  Writer w;
  w.u8(kGroupDel), w.u32(gid), w.u32(pid);
  m.to_everyone(0, w.b);
  m.on_frame(nullptr, 0, w.b.data(), w.b.size());
  return true;
}

bool EnetTransport::destroy_player(uint32_t pid) {
  Impl& m = *impl_;
  if (!m.local_id) return false;
  if (pid == m.local_id) {
    close();
    return true;
  }
  if (m.session_mode == znet::SessionMode::kDedicatedServer) return false;
  if (!m.players.count(pid) || !m.players[pid].link) return false;
  Writer w;
  w.u8(kKick);
  m.put(m.players[pid].link, 0, w.b);  // it leaves; everyone sees its link go
  return true;
}

bool EnetTransport::players(std::vector<Member>* out) {
  if (impl_->is_dedicated_host()) {
    *out = impl_->dedicated.roster();
    return impl_->opened;
  }
  out->clear();
  for (auto& [id, pl] : impl_->players) out->push_back(Member{id, pl.short_name, pl.long_name});
  return impl_->opened;
}

bool EnetTransport::groups(std::vector<Member>* out) {
  out->clear();
  for (const Impl::Group& g : impl_->groups) out->push_back(Member{g.id, g.name, g.name});
  return impl_->opened;
}

bool EnetTransport::group_players(uint32_t gid, std::vector<uint32_t>* out) {
  out->clear();
  const Impl::Group* g = impl_->group(gid);
  if (!g) return false;
  *out = g->members;
  return true;
}

bool EnetTransport::set_data(bool is_group, uint32_t id, const void* data, uint32_t size) {
  Impl& m = *impl_;
  std::vector<uint8_t>* into = nullptr;
  if (is_group) {
    if (Impl::Group* g = m.group(id)) into = &g->data;
  } else if (m.players.count(id)) {
    into = &m.players[id].data;
  }
  if (!m.local_id || !into || m.session_mode == znet::SessionMode::kDedicatedServer) return false;
  Writer w;
  w.u8(kData), w.u8(is_group ? 1 : 0), w.u32(id), w.bytes(data, size);
  m.to_everyone(0, w.b);
  // The setter hears it too, as with the teams' changes: the lobby's own
  // READY refreshes its lines by it (0x00499600 on 9; multiplayer-port.md 11c).
  m.on_frame(nullptr, 0, w.b.data(), w.b.size());
  return true;
}

// The host's (DirectPlay's SetSessionDesc): kept, and the others told; the
// search's answers carry it from now on.
bool EnetTransport::set_session_desc(const znet::SessionDesc& d) {
  Impl& m = *impl_;
  if (!m.hosting || !m.local_id || m.session_mode == znet::SessionMode::kDedicatedServer) return false;
  m.desc.name = d.name.substr(0, kNameMax), m.desc.max_players = d.max_players;
  for (int i = 0; i < 4; ++i) m.desc.user[i] = d.user[i];
  Writer w;
  w.u8(kDesc), w.str(m.desc.name), w.u32(m.desc.max_players);
  for (uint32_t u : m.desc.user) w.u32(u);
  m.to_everyone(0, w.b);
  return true;
}

bool EnetTransport::get_data(bool is_group, uint32_t id, void* data, uint32_t* size) {
  Impl& m = *impl_;
  const std::vector<uint8_t>* from = nullptr;
  if (is_group) {
    if (Impl::Group* g = m.group(id)) from = &g->data;
  } else if (m.players.count(id)) {
    from = &m.players[id].data;
  }
  if (!from) {
    *size = 0;
    return false;
  }
  const uint32_t have = *size;
  *size = static_cast<uint32_t>(from->size());
  if (!data || have < from->size()) return false;
  std::memcpy(data, from->data(), from->size());
  return true;
}

// ---------------------------------------------------------------------------
// LAN discovery: "MW3R?" asks, "MW3R!" answers with the session.

DiscoveryAnswer::DiscoveryAnswer(uint16_t port, const std::string& bind) {
  static const bool up = enet_initialize() == 0;
  if (!up) return;
  const ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  if (s == ENET_SOCKET_NULL) return;
  enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
  enet_socket_set_option(s, ENET_SOCKOPT_REUSEADDR, 1);
  ENetAddress a{};
  enet_address_set_host(&a, bind.c_str());
  a.port = port;
  if (enet_socket_bind(s, &a) != 0) {
    enet_socket_destroy(s);
    return;
  }
  enet_socket_get_address(s, &a);
  socket_ = static_cast<intptr_t>(s);
  port_ = a.port;
  limit_ = std::make_shared<AnswerLimit>();
}

DiscoveryAnswer::~DiscoveryAnswer() {
  if (socket_ >= 0) enet_socket_destroy(static_cast<ENetSocket>(socket_));
}

void DiscoveryAnswer::poll(const znet::SessionDesc& desc, uint32_t players, uint16_t game_port) {
  if (socket_ < 0) return;
  for (;;) {
    uint8_t buf[256];
    ENetBuffer b{};
    b.data = buf, b.dataLength = sizeof buf;
    ENetAddress from{};
    const int n = enet_socket_receive(static_cast<ENetSocket>(socket_), &from, &b, 1);
    if (n <= 0) return;
    if (!is_probe(buf, static_cast<size_t>(n)) || !probe_ok(static_cast<size_t>(n)) || !limit_->allow(from)) continue;
    const std::vector<uint8_t> f = answer_frame(desc, players, game_port);
    ENetBuffer out{};
    out.data = const_cast<uint8_t*>(f.data()), out.dataLength = f.size();
    enet_socket_send(static_cast<ENetSocket>(socket_), &from, &out, 1);
  }
}

std::vector<FoundSession> browse(uint32_t ms, uint16_t port, const std::vector<std::string>& direct) {
  std::vector<FoundSession> found;
  static const bool up = enet_initialize() == 0;
  if (!up) return found;
  const ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  if (s == ENET_SOCKET_NULL) return found;
  enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
  enet_socket_set_option(s, ENET_SOCKOPT_BROADCAST, 1);
  ENetBuffer ask{};
  ask.data = const_cast<uint8_t*>(ask_frame()), ask.dataLength = kAskSize;
  if (direct.empty()) {
    ENetAddress all{};
    all.host = ENET_HOST_BROADCAST, all.port = port;
    enet_socket_send(s, &all, &ask, 1);
  }
  for (const std::string& d : direct) {
    ENetAddress a{};
    if (parse_address(d, port, &a)) enet_socket_send(s, &a, &ask, 1);
  }
  const uint32_t until = now_ms() + ms;
  while (static_cast<int32_t>(until - now_ms()) > 0) {
    enet_uint32 wait = ENET_SOCKET_WAIT_RECEIVE;
    if (enet_socket_wait(s, &wait, 10) != 0 || !(wait & ENET_SOCKET_WAIT_RECEIVE)) continue;
    uint8_t buf[512];
    ENetBuffer b{};
    b.data = buf, b.dataLength = sizeof buf;
    ENetAddress from{};
    const int n = enet_socket_receive(s, &from, &b, 1);
    znet::FoundGame g;
    if (n <= 0 || !parse_answer(buf, static_cast<size_t>(n), from, &g)) continue;
    FoundSession f;
    f.name = g.desc.name, f.address = g.address, f.players = g.players, f.max_players = g.desc.max_players;
    for (int i = 0; i < 4; ++i) f.user[i] = g.desc.user[i];
    if (std::none_of(found.begin(), found.end(), [&](const FoundSession& x) { return x.address == f.address; }))
      found.push_back(f);
  }
  enet_socket_destroy(s);
  return found;
}

}  // namespace sdlfe
