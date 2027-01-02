// The ENet transport in one process (docs/multiplayer-port.md, piece 4):
// three machines on 127.0.0.1, each on a port the system picks (parallel
// runs never meet; loopback only, no firewall prompt), pumped in turn.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <functional>
#include <string>
#include <vector>

// enet.h brings in <windows.h> on Windows: without NOMINMAX its max macro
// breaks std::max (as net_enet.cpp).
#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <enet/enet.h>

#include "check.h"
#include "frontend/sdl/dedicated_session.h"
#include "frontend/sdl/net_enet.h"
#include "gamez/znetwork/znet_dplay.h"
#include "mech3/mp_version.h"

namespace {
using sdlfe::EnetTransport;
using sdlfe::NetOptions;
constexpr uint8_t kRounds = sdlfe::kDedicatedRoundProtocolVersion;

NetOptions loopback() {
  NetOptions o;
  o.bind = "127.0.0.1";
  o.discovery_port = 0;  // a port the system picks: parallel runs never meet
  return o;
}
std::string at(const EnetTransport& t) { return "127.0.0.1:" + std::to_string(t.port()); }

// Each machine's packets as they come, kept by machine.
struct Machine {
  std::unique_ptr<EnetTransport> t;
  std::vector<znet::Packet> got;
  explicit Machine(NetOptions o = loopback()) : t(std::make_unique<EnetTransport>(o)) {}
  void drain() {
    znet::Packet p;
    while (t->receive(&p)) got.push_back(std::move(p));
  }
  bool has_event(uint32_t kind, uint32_t id) const {
    for (const znet::Packet& p : got)
      if (p.from == 0 && p.sys.kind == kind && p.sys.id == id) return true;
    return false;
  }
  int messages_from(uint32_t from, uint8_t type) const {
    int n = 0;
    for (const znet::Packet& p : got)
      if (p.from == from && !p.data.empty() && p.data[0] == type) ++n;
    return n;
  }
};
// Pumps every machine until `done` or 3 s.
bool pump(std::vector<Machine*> ms, const std::function<bool()>& done) {
  for (int i = 0; i < 300; ++i) {
    for (Machine* m : ms) m->t->service(1), m->drain();
    if (done()) return true;
  }
  return false;
}
}  // namespace

TEST(net_enet_three_machines_join_talk_and_part) {
  Machine a;
  NetOptions o = loopback();
  o.while_waiting = [&] { a.t->service(1), a.drain(); };  // the host runs while the others wait on it
  Machine b(o), c(o);
  EXPECT(a.t->ok() && b.t->ok() && c.t->ok() && a.t->port() != 0 && a.t->port() != b.t->port());
  znet::SessionDesc d;
  d.name = "Loop";
  d.user[2] = 77;
  EXPECT(a.t->host(d) && a.t->create_player("Ann", "Ann the host") == 1 && a.t->is_host(1));
  // b joins: the session's description from the host, then its player.
  EXPECT(b.t->join(at(*a.t)));
  EXPECT(b.t->session_desc().name == "Loop" && b.t->session_desc().user[2] == 77);
  std::vector<znet::Transport::Member> ps;
  EXPECT(b.t->players(&ps) && ps.size() == 1 && ps[0].id == 1 && ps[0].short_name == "Ann");  // enumerated, before its player
  EXPECT(b.t->create_player("Bob", "Bob") == 2 && b.t->is_host(1) && !b.t->is_host(2));
  EXPECT(pump({&a, &b}, [&] { return a.has_event(znet::kSysCreatePlayerOrGroup, 2); }));
  // c joins: the others hear of it, and it links to b directly (the mesh).
  EXPECT(c.t->join(at(*a.t)) && c.t->create_player("Cy", "Cy") == 3);
  EXPECT(pump({&a, &b, &c}, [&] {
    return a.has_event(znet::kSysCreatePlayerOrGroup, 3) && b.has_event(znet::kSysCreatePlayerOrGroup, 3);
  }));
  const uint8_t hello[8] = {0x1f, 0, 8, 0, 'h', 'i', 0, 0};
  EXPECT(c.t->send(2, hello, 8, true, nullptr));  // to b alone
  const uint8_t all[4] = {0x14, 0, 4, 0};
  uint32_t id = 0;
  EXPECT(b.t->send(0, all, 4, true, &id) && id != 0);  // to everyone; the send done at once
  EXPECT(pump({&a, &b, &c}, [&] {
    return b.messages_from(3, 0x1f) == 1 && a.messages_from(2, 0x14) == 1 && c.messages_from(2, 0x14) == 1;
  }));
  EXPECT(b.has_event(znet::kSysSendComplete, 2) && a.messages_from(3, 0x1f) == 0);  // only b got c's
  // A team, made by b: the others hear of it; c joins it; data set on c.
  const uint32_t team = b.t->create_group("Red");
  EXPECT(team != 0 && b.t->add_to_group(team, 3));
  const uint8_t rec[3] = {7, 8, 9};
  EXPECT(c.t->set_data(false, 3, rec, 3));
  EXPECT(pump({&a, &b, &c}, [&] {
    return a.has_event(znet::kSysCreatePlayerOrGroup, team) && c.has_event(znet::kSysAddPlayerToGroup, 3) &&
           a.has_event(znet::kSysSetPlayerOrGroupData, 3);
  }));
  std::vector<uint32_t> members;
  EXPECT(a.t->group_players(team, &members) && members.size() == 1 && members[0] == 3);
  uint8_t got[4] = {};
  uint32_t size = 4;
  EXPECT(a.t->get_data(false, 3, got, &size) && size == 3 && got[2] == 9);
  EXPECT(c.has_event(znet::kSysSetPlayerOrGroupData, 3));  // told of its own too (the lobby's READY, piece 11c)
  // Team chat: to the team, only its members (c) get it.
  const uint8_t team_chat[4] = {0x1f, 0, 4, 0};
  EXPECT(a.t->send(team, team_chat, 4, true, nullptr));
  EXPECT(pump({&a, &b, &c}, [&] { return c.messages_from(1, 0x1f) == 1; }));
  EXPECT(b.messages_from(1, 0x1f) == 0);
  // The host kicks c: c hears its own end, a and b its going.
  EXPECT(a.t->destroy_player(3));
  EXPECT(pump({&a, &b, &c}, [&] {
    return c.has_event(znet::kSysDestroyPlayerOrGroup, 3) && a.has_event(znet::kSysDestroyPlayerOrGroup, 3) &&
           b.has_event(znet::kSysDestroyPlayerOrGroup, 3);
  }));
  // The host leaves: b, the lowest left, is the host now (DPSYS_HOST).
  a.t->close();
  EXPECT(pump({&a, &b}, [&] { return b.has_event(znet::kSysDestroyPlayerOrGroup, 1); }));
  bool told_host = false;
  for (const znet::Packet& p : b.got) told_host |= p.from == 0 && p.sys.kind == znet::kSysHost;
  EXPECT(told_host && b.t->is_host(2));
}

// Two joining at once (the soak test's find): both welcomed before either
// has its player, so the second's welcome lists no first. The host's answer
// to its player (kId) lists the players made since: it links to the first
// and hears of it, the first hears of it, and they talk directly.
// The host's session description (pieces 11a, 11b): its change reaches the
// players (DPSYS_SETSESSIONDESC) and is the host's alone; a locked game (its
// fourth word 3) turns a joiner away at the door.
TEST(net_enet_session_desc_and_the_locked_door) {
  Machine a;
  NetOptions o = loopback();
  o.while_waiting = [&] { a.t->service(1), a.drain(); };
  Machine b(o), c(o);
  znet::SessionDesc d;
  d.name = "Door", d.max_players = 8;
  EXPECT(a.t->host(d) && a.t->create_player("Ann", "Ann") == 1);
  EXPECT(b.t->join(at(*a.t)) && b.t->create_player("Bob", "Bob") == 2);
  d.user[3] = 1;
  EXPECT(a.t->set_session_desc(d) && !b.t->set_session_desc(d));
  EXPECT(pump({&a, &b}, [&] { return b.has_event(znet::kSysSetSessionDesc, 0); }));
  EXPECT(b.t->session_desc().user[3] == 1 && b.t->session_desc().name == "Door");
  d.user[3] = 3;
  EXPECT(a.t->set_session_desc(d));
  EXPECT(pump({&a, &b}, [&] { return b.t->session_desc().user[3] == 3; }));
  EXPECT(!c.t->join(at(*a.t)));  // locked
  d.user[3] = 1;
  EXPECT(a.t->set_session_desc(d));
  EXPECT(c.t->join(at(*a.t)) && c.t->create_player("Cy", "Cy") == 3);
}

TEST(net_enet_two_joining_at_once_meet) {
  Machine a;
  NetOptions o = loopback();
  o.while_waiting = [&] { a.t->service(1), a.drain(); };
  Machine b(o), c(o);
  znet::SessionDesc d;
  d.name = "Race";
  EXPECT(a.t->host(d) && a.t->create_player("Ann", "Ann") == 1);
  EXPECT(b.t->join(at(*a.t)) && c.t->join(at(*a.t)));  // both welcomed with Ann alone
  EXPECT(b.t->create_player("Bob", "Bob") == 2 && c.t->create_player("Cy", "Cy") == 3);
  EXPECT(pump({&a, &b, &c}, [&] {
    return b.has_event(znet::kSysCreatePlayerOrGroup, 3) && c.has_event(znet::kSysCreatePlayerOrGroup, 2);
  }));
  std::vector<znet::Transport::Member> ps;
  EXPECT(c.t->players(&ps) && ps.size() == 3);
  const uint8_t hi[4] = {0x1f, 0, 4, 0};
  EXPECT(c.t->send(2, hi, 4, true, nullptr) && b.t->send(3, hi, 4, true, nullptr));
  EXPECT(pump({&a, &b, &c}, [&] { return b.messages_from(3, 0x1f) == 1 && c.messages_from(2, 0x1f) == 1; }));
}

TEST(net_enet_lan_discovery_and_the_shim) {
  Machine a;
  znet::SessionDesc d;
  d.name = "Found me";
  d.max_players = 6;
  EXPECT(a.t->host(d) && a.t->create_player("Ann", "Ann") == 1);
  sdlfe::DiscoveryAnswer answer(0, "127.0.0.1");  // a port the system picks
  EXPECT(answer.ok() && answer.port() != 0);
  // The browser asks it directly (no broadcast in a test); the host answers
  // as it polls, here on a thread while the browser waits.
  std::atomic<bool> stop{false};
  std::thread host_side([&] {
    while (!stop) {
      answer.poll(d, 1, a.t->port());
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  });
  const std::vector<sdlfe::FoundSession> found =
      sdlfe::browse(500, answer.port(), {"127.0.0.1:" + std::to_string(answer.port())});
  stop = true;
  host_side.join();
  EXPECT(found.size() == 1 && found[0].name == "Found me" && found[0].players == 1 && found[0].max_players == 6 &&
         found[0].address == at(*a.t));
  // The shim: b drops every unreliable message, the guaranteed ones still come.
  NetOptions lossy = loopback();
  lossy.loss = 1.0;
  lossy.while_waiting = [&] { a.t->service(1), a.drain(); };
  Machine b(lossy);
  EXPECT(b.t->join(at(*a.t)) && b.t->create_player("Bob", "Bob") == 2);
  EXPECT(pump({&a, &b}, [&] { return a.has_event(znet::kSysCreatePlayerOrGroup, 2); }));
  const uint8_t state[4] = {0x0f, 0, 4, 0}, chat[4] = {0x1f, 0, 4, 0};
  for (int i = 0; i < 5; ++i) EXPECT(a.t->send(2, state, 4, false, nullptr));
  EXPECT(a.t->send(2, chat, 4, true, nullptr));
  EXPECT(pump({&a, &b}, [&] { return b.messages_from(1, 0x1f) == 1; }));
  EXPECT(b.messages_from(1, 0x0f) == 0);
}

// The game list's search (multiplayer-port.md, piece 9a): a host found on
// the LAN (the probe to its discovery port; here to loopback, as a socket
// bound there hears no broadcast, and to the port it bound) and
// by its address (a probe to its game port, answered before ENet reads
// it), with its name, players, limit and words; a silent address finds
// nothing, and the search never blocks.
TEST(net_enet_search_finds_a_host_on_the_lan_and_by_address) {
  Machine a;
  znet::SessionDesc d;
  d.name = "Lan game";
  d.max_players = 6;
  d.user[0] = 1, d.user[1] = 0x1234;
  EXPECT(a.t->host(d) && a.t->create_player("Ann", "Ann") == 1 && a.t->discovery_port() != 0);
  Machine b;
  b.t->search_port = a.t->discovery_port();
  b.t->lan_address = "127.0.0.1";  // the broadcast's place: a socket bound to loopback hears no broadcast
  std::vector<znet::FoundGame> lan, direct, silent;
  for (int i = 0; i < 200 && lan.empty(); ++i) {
    EXPECT(b.t->find_sessions("", &lan) == znet::kOk);
    a.t->service(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT(lan.size() == 1 && lan[0].desc.name == "Lan game" && lan[0].players == 1 && lan[0].desc.max_players == 6 &&
         lan[0].desc.user[1] == 0x1234 && lan[0].address == at(*a.t));
  for (int i = 0; i < 200 && direct.empty(); ++i) {
    EXPECT(b.t->find_sessions(at(*a.t), &direct) == znet::kOk);
    a.t->service(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT(direct.size() == 1 && direct[0].desc.name == "Lan game" && direct[0].address == at(*a.t));
  Machine quiet;  // a port with nothing hosting on it
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 30; ++i) {
    EXPECT(b.t->find_sessions(at(*quiet.t), &silent) == znet::kOk);
    quiet.t->service(1);
  }
  EXPECT(silent.empty());
  EXPECT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
  EXPECT(b.t->find_sessions("no such host:x", &silent) != znet::kOk);
  b.t->stop_search();
}

// A search's answers are a peer's packets, untrusted (piece 8c's rule): a
// fake host answers each probe with broken answers and one good one; only
// the good one is kept, its name cut at its NUL and its control characters
// shown as '?'.
TEST(net_enet_search_drops_broken_answers) {
  EXPECT(enet_initialize() == 0);
  const ENetSocket fake = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  EXPECT(fake != ENET_SOCKET_NULL);
  enet_socket_set_option(fake, ENET_SOCKOPT_NONBLOCK, 1);
  ENetAddress a{};
  enet_address_set_host(&a, "127.0.0.1");
  a.port = 0;
  EXPECT(enet_socket_bind(fake, &a) == 0);
  enet_socket_get_address(fake, &a);
  auto frame = [](uint32_t protocol, uint16_t port, const std::string& name, uint32_t players, uint32_t max, size_t cut) {
    std::vector<uint8_t> b = {'M', 'W', '3', 'R', '!'};
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    u32(protocol);
    b.push_back(static_cast<uint8_t>(port)), b.push_back(static_cast<uint8_t>(port >> 8));
    u32(static_cast<uint32_t>(name.size()));
    b.insert(b.end(), name.begin(), name.end());
    u32(players), u32(max);
    for (int i = 0; i < 4; ++i) u32(7);
    if (cut) b.resize(b.size() - cut);
    return b;
  };
  const std::string evil = std::string("Good\x01name", 9) + std::string(1, '\0') + std::string(300, 'X');
  const std::vector<std::vector<uint8_t>> answers = {
      frame(2, 40001, "Too many", 9, 8, 0),          // more players than its limit
      frame(2, 40002, "No limit", 0, 0, 0),          // a limit of 0
      frame(2, 40003, "Huge limit", 1, 1000, 0),     // past 64
      frame(1, 40004, "Old protocol", 1, 8, 0),      // another protocol
      frame(2, 40005, "Cut short", 1, 8, 6),         // truncated
      frame(2, 0, "No port", 1, 8, 0),               // port 0
      frame(2, 40007, evil, 2, 8, 0),                // the good one
  };
  Machine b;
  std::vector<znet::FoundGame> got;
  const std::string where = "127.0.0.1:" + std::to_string(a.port);
  for (int i = 0; i < 200; ++i) {
    b.t->find_sessions(where, &got);
    uint8_t buf[256];
    ENetBuffer in{};
    in.data = buf, in.dataLength = sizeof buf;
    ENetAddress from{};
    while (enet_socket_receive(fake, &from, &in, 1) > 0)
      for (const std::vector<uint8_t>& f : answers) {
        ENetBuffer out{};
        out.data = const_cast<uint8_t*>(f.data()), out.dataLength = f.size();
        enet_socket_send(fake, &from, &out, 1);
      }
    if (!got.empty()) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  for (int i = 0; i < 5; ++i) b.t->find_sessions(where, &got), std::this_thread::sleep_for(std::chrono::milliseconds(5));
  EXPECT(got.size() == 1);
  if (!got.empty()) {
    EXPECT(got[0].desc.name == "Good?name" && got[0].players == 2 && got[0].desc.max_players == 8);
    EXPECT(got[0].address == "127.0.0.1:40007");
  }
  b.t->stop_search();
  enet_socket_destroy(fake);
}

// zNetwork's side (0x00586ff0, 0x00586ea0, 0x00586fb0): the search through
// the connection's address, the game list's entry, and the join by its
// index, then the local player made.
TEST(net_enet_znet_finds_and_joins_a_game) {
  Machine a;
  znet::SessionDesc d;
  d.name = "Zgame";
  d.max_players = 4;
  d.user[1] = 77;
  EXPECT(a.t->host(d) && a.t->create_player("Ann", "Ann") == 1);
  NetOptions o = loopback();
  o.while_waiting = [&] { a.t->service(1), a.drain(); };
  Machine b(o);
  znet::session() = znet::Session{};
  znet::initialise(b.t.get());
  znet::session().address = at(*a.t);
  uint32_t count = 0;
  for (int i = 0; i < 200 && count == 0; ++i) {
    EXPECT(znet::find_games(&count) == znet::kOk);
    a.t->service(1), a.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  znet::GameInfo g;
  EXPECT(count == 1 && znet::game_info(0, &g) && g.name == "Zgame" && g.max_players == 4 && g.players == 1 &&
         g.user[1] == 77);
  EXPECT(!znet::game_info(1, &g) && !znet::game_info(-1, &g));  // no second entry, no session yet
  g.index = 0;
  EXPECT(znet::open_join(g) == znet::kOk && znet::create_player("Bob") == 2);
  znet::GameInfo now;
  EXPECT(znet::game_info(-1, &now) && now.name == "Zgame");
  znet::shutdown();
}

// The host answers probes from anywhere, so it must not amplify (the lead's
// review of 9a): a probe shorter than 128 bytes gets no answer, on the game
// port or the LAN's; a full one does, no larger than it; a burst from one
// address gets four answers a second, then the next second more.
TEST(net_enet_probes_are_padded_and_limited) {
  Machine a;
  znet::SessionDesc d;
  d.name = std::string(80, 'N');  // the longest name an answer carries
  EXPECT(a.t->host(d) && a.t->create_player("Ann", "Ann") == 1);
  EXPECT(enet_initialize() == 0);
  const ENetSocket s = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
  enet_socket_set_option(s, ENET_SOCKOPT_NONBLOCK, 1);
  ENetAddress game{}, lan{};
  enet_address_set_host(&game, "127.0.0.1"), enet_address_set_host(&lan, "127.0.0.1");
  game.port = a.t->port(), lan.port = a.t->discovery_port();
  auto probe = [&](const ENetAddress& to, size_t size) {
    std::vector<uint8_t> f(size, 0);
    std::memcpy(f.data(), "MW3R?", 5);
    ENetBuffer b{};
    b.data = f.data(), b.dataLength = f.size();
    enet_socket_send(s, &to, &b, 1);
  };
  auto answers = [&](int ms, size_t* largest) {
    int n = 0;
    for (int i = 0; i < ms; ++i) {
      a.t->service(1);
      uint8_t buf[512];
      ENetBuffer b{};
      b.data = buf, b.dataLength = sizeof buf;
      ENetAddress from{};
      int k;
      while ((k = enet_socket_receive(s, &from, &b, 1)) > 0) {
        ++n;
        if (largest) *largest = std::max(*largest, static_cast<size_t>(k));
      }
    }
    return n;
  };
  probe(game, 5), probe(lan, 5), probe(game, 127), probe(lan, 127);
  EXPECT(answers(150, nullptr) == 0);  // short probes: nothing
  size_t largest = 0;
  probe(game, 128), probe(lan, 128);
  EXPECT(answers(150, &largest) == 2 && largest <= 128);
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  for (int i = 0; i < 20; ++i) probe(game, 128);
  const int burst = answers(200, nullptr);
  std::printf("  a burst of 20 probes: %d answers\n", burst);
  EXPECT(burst == 4);
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  probe(game, 128);
  EXPECT(answers(150, nullptr) == 1);  // the next second: answered again
  enet_socket_destroy(s);
}

namespace {

NetOptions dedicated_client_options(Machine* server) {
  NetOptions o = loopback();
  o.dedicated_client = true;
  o.while_waiting = [server] { server->t->service(1), server->drain(); };
  return o;
}

bool same_roster(const std::vector<znet::Transport::Member>& a,
                 const std::vector<znet::Transport::Member>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].id != b[i].id || a[i].short_name != b[i].short_name ||
        a[i].long_name != b[i].long_name) {
      return false;
    }
  }
  return true;
}

struct WireBuilder {
  std::vector<uint8_t> bytes;
  void u8(uint8_t v) { bytes.push_back(v); }
  void u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  void str(const std::string& s) {
    u32(static_cast<uint32_t>(s.size()));
    bytes.insert(bytes.end(), s.begin(), s.end());
  }
};

// Lightweight raw ENet client for adversarial/protocol tests on loopback.
struct RawPeer {
  ENetHost* host = nullptr;
  ENetPeer* peer = nullptr;
  bool connected = false;
  bool disconnected = false;
  std::vector<std::vector<uint8_t>> received;

  RawPeer() {
    if (enet_initialize() != 0) return;
    ENetAddress bind{};
    enet_address_set_host(&bind, "127.0.0.1");
    bind.port = 0;
    host = enet_host_create(&bind, 4, 2, 0, 0);
  }
  ~RawPeer() {
    if (host) {
      if (peer) enet_peer_reset(peer);
      enet_host_destroy(host);
    }
  }
  bool connect(uint16_t port) {
    if (!host) return false;
    ENetAddress target{};
    enet_address_set_host(&target, "127.0.0.1");
    target.port = port;
    peer = enet_host_connect(host, &target, 2, 0);
    connected = false;
    disconnected = false;
    return peer != nullptr;
  }
  void send_reliable(const std::vector<uint8_t>& frame) {
    if (!peer) return;
    ENetPacket* pkt = enet_packet_create(frame.data(), frame.size(), ENET_PACKET_FLAG_RELIABLE);
    enet_peer_send(peer, 0, pkt);
    enet_host_flush(host);
  }
  void send_channel(uint8_t channel, const std::vector<uint8_t>& frame) {
    if (!peer) return;
    const enet_uint32 flags =
        channel == 0 ? ENET_PACKET_FLAG_RELIABLE : ENET_PACKET_FLAG_UNSEQUENCED;
    ENetPacket* pkt = enet_packet_create(frame.data(), frame.size(), flags);
    enet_peer_send(peer, channel, pkt);
    enet_host_flush(host);
  }
  void service_once() {
    if (!host) return;
    ENetEvent ev;
    while (enet_host_service(host, &ev, 1) > 0) {
      if (ev.type == ENET_EVENT_TYPE_CONNECT) {
        connected = true;
      } else if (ev.type == ENET_EVENT_TYPE_RECEIVE) {
        received.emplace_back(ev.packet->data, ev.packet->data + ev.packet->dataLength);
        enet_packet_destroy(ev.packet);
      } else if (ev.type == ENET_EVENT_TYPE_DISCONNECT) {
        disconnected = true;
        peer = nullptr;
      }
    }
    enet_host_flush(host);
  }
};

}  // namespace

TEST(net_enet_dedicated_zero_occupancy_and_discovery) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "Dedicated Zero";
  desc.max_players = 2;
  desc.user[0] = 1;
  EXPECT(server.t->host_dedicated(desc));
  EXPECT(server.t->session_mode() == znet::SessionMode::kDedicatedServer);
  EXPECT(server.t->session_desc().user[1] == mech3::kGameVersion);
  EXPECT(server.t->create_player("HostPilot", "HostPilot") == 0);
  EXPECT(!server.t->is_host(1));

  std::vector<znet::Transport::Member> roster;
  EXPECT(server.t->players(&roster) && roster.empty());

  Machine browser;
  browser.t->search_port = server.t->discovery_port();
  browser.t->lan_address = "127.0.0.1";
  std::vector<znet::FoundGame> lan;
  for (int i = 0; i < 200 && lan.empty(); ++i) {
    EXPECT(browser.t->find_sessions("", &lan) == znet::kOk);
    server.t->service(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT(lan.size() == 1 && lan[0].desc.name == "Dedicated Zero" && lan[0].players == 0 &&
         lan[0].desc.max_players == 2 && lan[0].desc.user[1] == mech3::kGameVersion &&
         lan[0].address == at(*server.t));

  // A welcomed-but-unregistered peer must not be counted by discovery.
  Machine pending(dedicated_client_options(&server));
  EXPECT(pending.t->join(at(*server.t)));
  EXPECT(pending.t->session_mode() == znet::SessionMode::kDedicatedServer);
  browser.t->stop_search();
  std::vector<znet::FoundGame> direct;
  for (int i = 0; i < 200 && direct.empty(); ++i) {
    EXPECT(browser.t->find_sessions(at(*server.t), &direct) == znet::kOk);
    server.t->service(1);
    pending.t->service(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  EXPECT(direct.size() == 1 && direct[0].players == 0 && direct[0].desc.max_players == 2);
  browser.t->stop_search();
}

TEST(net_enet_dedicated_welcome_name) {
  const std::vector<std::string> names = {"", "   ", "X\nY", std::string("A\0B", 3),
                                          std::string(64, 'x'), std::string(63, 'y')};
  for (const std::string& name : names) {
    RawPeer server;
    EXPECT(server.host != nullptr);
    if (!server.host) return;
    NetOptions opts = loopback();
    opts.dedicated_client = true;
    bool sent = false;
    opts.while_waiting = [&] {
      server.service_once();
      if (sent || server.received.empty()) return;
      sent = true;
      server.peer = &server.host->peers[0];
      WireBuilder w;
      w.u8(16);  // kDedicatedWelcome
      w.u32(sdlfe::kDedicatedProtocolVersion);
      w.str(name);
      w.u32(2);
      for (int i = 0; i < 5; ++i) w.u32(0);  // four user words and empty roster
      server.send_reliable(w.bytes);
    };
    Machine client(opts);
    const bool joined = client.t->join("127.0.0.1:" + std::to_string(server.host->address.port));
    EXPECT(sent && joined == (name.size() == 63));
    if (!joined) EXPECT(client.t->last_refusal() == znet::RefusalReason::kInvalidState);
  }
  Machine host;
  znet::SessionDesc desc;
  desc.name = "   ";
  desc.max_players = 2;
  EXPECT(host.t->host_dedicated(desc) && host.t->session_desc().name == "MW3 Dedicated Lobby");
}

TEST(net_enet_dedicated_full_at_transport_limit) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "Capacity";
  desc.max_players = sdlfe::kDedicatedMaxPlayers;
  EXPECT(server.t->host_dedicated(desc));
  std::vector<std::unique_ptr<Machine>> clients;
  for (uint32_t i = 0; i < desc.max_players; ++i) {
    clients.push_back(std::make_unique<Machine>(dedicated_client_options(&server)));
    EXPECT(clients.back()->t->join(at(*server.t)));
    const std::string name = "Pilot" + std::to_string(i);
    EXPECT(clients.back()->t->create_player(name, name) != 0);
    for (const auto& client : clients) client->t->service(0);
  }
  Machine extra(dedicated_client_options(&server));
  EXPECT(!extra.t->join(at(*server.t)));
  EXPECT(extra.t->last_refusal() == znet::RefusalReason::kFull);
}

TEST(net_enet_dedicated_two_clients_roster_full_retry_and_reuse) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "Dedicated Arena";
  desc.max_players = 2;
  EXPECT(server.t->host_dedicated(desc));

  Machine a(dedicated_client_options(&server));
  Machine b(dedicated_client_options(&server));
  Machine c(dedicated_client_options(&server));

  // A dedicated client only needs its server, even if a silent peer arrived before welcome.
  RawPeer early;
  EXPECT(early.connect(a.t->port()));
  EXPECT(pump({&a}, [&] {
    early.service_once();
    return early.connected;
  }));
  EXPECT(a.t->join(at(*server.t)));
  const uint32_t a_id = a.t->create_player("Alpha", "Alpha");
  EXPECT(a_id != 0 && a.t->session_mode() == znet::SessionMode::kDedicatedServer);
  EXPECT(pump({&server, &a}, [&] {
    early.service_once();
    return early.disconnected;
  }));

  RawPeer silent;
  EXPECT(silent.connect(a.t->port()));
  EXPECT(pump({&server, &a}, [&] {
    silent.service_once();
    return silent.disconnected;
  }));
  EXPECT(silent.connected && !a.has_event(znet::kSysSessionLost, 0));

  EXPECT(b.t->join(at(*server.t)));
  const uint32_t b_id = b.t->create_player("Beta", "Beta");
  EXPECT(b_id != 0 && b_id != a_id && b.t->session_mode() == znet::SessionMode::kDedicatedServer);

  std::vector<znet::Transport::Member> ra, rb, rs;
  EXPECT(pump({&server, &a, &b}, [&] {
    a.t->players(&ra);
    b.t->players(&rb);
    server.t->players(&rs);
    return ra.size() == 2 && rb.size() == 2 && rs.size() == 2 &&
           a.has_event(znet::kSysCreatePlayerOrGroup, b_id);
  }));
  EXPECT(same_roster(ra, rb) && same_roster(ra, rs));
  EXPECT(!a.t->is_host(a_id) && !a.t->is_host(b_id));
  EXPECT(!b.t->is_host(a_id) && !b.t->is_host(b_id));

  // Client host/game/roster commands are forbidden in dedicated membership mode.
  const uint8_t payload[4] = {0x1f, 0, 4, 0};
  EXPECT(!a.t->send(0, payload, sizeof(payload), true, nullptr));
  EXPECT(a.t->create_group("Red") == 0);
  EXPECT(!a.t->set_session_desc(desc));
  EXPECT(!a.t->destroy_player(b_id));

  // Third client is refused promptly as full.
  EXPECT(!c.t->join(at(*server.t)));
  EXPECT(c.t->last_refusal() == znet::RefusalReason::kFull);

  // Alpha departs; Beta sees the departure; Charlie retries and is admitted.
  a.t->close();
  EXPECT(pump({&server, &a, &b}, [&] {
    b.t->players(&rb);
    server.t->players(&rs);
    return b.has_event(znet::kSysDestroyPlayerOrGroup, a_id) && rb.size() == 1 && rs.size() == 1;
  }));

  EXPECT(c.t->join(at(*server.t)));
  const uint32_t c_id = c.t->create_player("Charlie", "Charlie");
  EXPECT(c_id != 0 && c_id != b_id);
  std::vector<znet::Transport::Member> rc;
  EXPECT(pump({&server, &b, &c}, [&] {
    b.t->players(&rb);
    c.t->players(&rc);
    return rb.size() == 2 && rc.size() == 2 && b.has_event(znet::kSysCreatePlayerOrGroup, c_id);
  }));
  EXPECT(same_roster(rb, rc));

  // Empty reuse: both remaining pilots leave, occupancy returns to 0, then Alpha rejoins.
  b.t->close();
  c.t->close();
  EXPECT(pump({&server, &b, &c}, [&] {
    server.t->players(&rs);
    return rs.empty();
  }));

  EXPECT(a.t->join(at(*server.t)));
  const uint32_t a_rejoin_id = a.t->create_player("Alpha", "Alpha");
  EXPECT(a_rejoin_id != 0);
  EXPECT(pump({&server, &a}, [&] {
    server.t->players(&rs);
    a.t->players(&ra);
    return rs.size() == 1 && ra.size() == 1 && ra[0].short_name == "Alpha";
  }));
}

TEST(net_enet_dedicated_non_opted_client_refused) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "OptIn Only";
  desc.max_players = 4;
  EXPECT(server.t->host_dedicated(desc));

  NetOptions legacy_opts = loopback();
  legacy_opts.while_waiting = [&] { server.t->service(1), server.drain(); };
  EXPECT(!legacy_opts.dedicated_client);  // default is false
  Machine legacy(legacy_opts);

  EXPECT(!legacy.t->join(at(*server.t)));
  EXPECT(legacy.t->last_refusal() == znet::RefusalReason::kIncompatibleProtocol);

  std::vector<znet::Transport::Member> rs;
  EXPECT(server.t->players(&rs) && rs.empty());
}

TEST(net_enet_dedicated_simultaneous_welcomes_last_slot_both_orders) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "Last Slot";
  desc.max_players = 2;
  EXPECT(server.t->host_dedicated(desc));

  Machine a(dedicated_client_options(&server));
  Machine b(dedicated_client_options(&server));
  Machine c(dedicated_client_options(&server));

  EXPECT(a.t->join(at(*server.t)) && a.t->create_player("Alpha", "Alpha") != 0);

  // Order 1: both b and c are welcomed for the last slot; b registers first, c is refused.
  EXPECT(b.t->join(at(*server.t)));
  EXPECT(c.t->join(at(*server.t)));
  const uint32_t b_id = b.t->create_player("Beta", "Beta");
  EXPECT(b_id != 0);
  EXPECT(c.t->create_player("Charlie", "Charlie") == 0);
  EXPECT(c.t->last_refusal() == znet::RefusalReason::kFull);

  std::vector<znet::Transport::Member> rs;
  EXPECT(pump({&server, &a, &b, &c}, [&] {
    server.t->players(&rs);
    return rs.size() == 2;
  }));

  // Free the slot, then verify Order 2: c registers first, b is refused.
  b.t->close();
  EXPECT(pump({&server, &a, &b}, [&] {
    server.t->players(&rs);
    return rs.size() == 1;
  }));

  EXPECT(b.t->join(at(*server.t)));
  EXPECT(c.t->join(at(*server.t)));
  const uint32_t c_id = c.t->create_player("Charlie", "Charlie");
  EXPECT(c_id != 0);
  EXPECT(b.t->create_player("Beta", "Beta") == 0);
  EXPECT(b.t->last_refusal() == znet::RefusalReason::kFull);

  EXPECT(pump({&server, &a, &b, &c}, [&] {
    server.t->players(&rs);
    return rs.size() == 2 && rs[1].id == c_id && rs[1].short_name == "Charlie";
  }));
}

TEST(net_enet_dedicated_duplicate_registration_and_invalid_negotiation) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "Strict Room";
  desc.max_players = 4;
  EXPECT(server.t->host_dedicated(desc));

  Machine a(dedicated_client_options(&server));
  Machine b(dedicated_client_options(&server));
  EXPECT(a.t->join(at(*server.t)) && a.t->create_player("Alpha", "Alpha") != 0);

  // Invalid and duplicate pilot names are refused and leave the client reusable.
  EXPECT(b.t->join(at(*server.t)));
  EXPECT(b.t->create_player("   ", "   ") == 0);
  EXPECT(b.t->last_refusal() == znet::RefusalReason::kInvalidName);

  EXPECT(b.t->join(at(*server.t)));
  EXPECT(b.t->create_player("alpha", "alpha") == 0);
  EXPECT(b.t->last_refusal() == znet::RefusalReason::kDuplicateName);

  // Out-of-order kCreate before kHello is refused.
  {
    RawPeer bad_order;
    EXPECT(bad_order.connect(server.t->port()));
    for (int i = 0; i < 200 && !bad_order.connected; ++i) {
      server.t->service(1);
      bad_order.service_once();
    }
    EXPECT(bad_order.connected);
    WireBuilder create;
    create.u8(4);  // kCreate
    create.str("Early");
    create.str("Early");
    bad_order.send_reliable(create.bytes);
    for (int i = 0; i < 200 && !bad_order.disconnected; ++i) {
      server.t->service(1);
      bad_order.service_once();
    }
    EXPECT(!bad_order.received.empty() && bad_order.received[0].size() == 2 &&
           bad_order.received[0][0] == 14 &&
           bad_order.received[0][1] == static_cast<uint8_t>(znet::RefusalReason::kInvalidState));
  }

  // Wrong dedicated protocol version in kHello is refused.
  {
    RawPeer bad_ver;
    EXPECT(bad_ver.connect(server.t->port()));
    for (int i = 0; i < 200 && !bad_ver.connected; ++i) {
      server.t->service(1);
      bad_ver.service_once();
    }
    EXPECT(bad_ver.connected);
    WireBuilder hello;
    hello.u8(2);  // kHello
    hello.u32(sdlfe::kDedicatedBaseProtocol);
    hello.u32(sdlfe::kDedicatedCapabilityMagic);
    hello.u32(sdlfe::kDedicatedProtocolVersion + 99);
    bad_ver.send_reliable(hello.bytes);
    for (int i = 0; i < 200 && !bad_ver.disconnected; ++i) {
      server.t->service(1);
      bad_ver.service_once();
    }
    EXPECT(!bad_ver.received.empty() && bad_ver.received[0].size() == 2 &&
           bad_ver.received[0][0] == 14 &&
           bad_ver.received[0][1] ==
               static_cast<uint8_t>(znet::RefusalReason::kIncompatibleProtocol));
  }

  // Second kCreate on the same connection is rejected with kAlreadyRegistered.
  {
    RawPeer dup_reg;
    EXPECT(dup_reg.connect(server.t->port()));
    for (int i = 0; i < 200 && !dup_reg.connected; ++i) {
      server.t->service(1);
      dup_reg.service_once();
    }
    EXPECT(dup_reg.connected);
    WireBuilder hello;
    hello.u8(2);  // kHello
    hello.u32(sdlfe::kDedicatedBaseProtocol);
    hello.u32(sdlfe::kDedicatedCapabilityMagic);
    hello.u32(sdlfe::kDedicatedProtocolVersion);
    dup_reg.send_reliable(hello.bytes);
    for (int i = 0; i < 200 && dup_reg.received.empty(); ++i) {
      server.t->service(1);
      dup_reg.service_once();
    }
    EXPECT(!dup_reg.received.empty() && dup_reg.received[0][0] == 16);  // kDedicatedWelcome

    WireBuilder first_create;
    first_create.u8(4);
    first_create.str("RawOne");
    first_create.str("RawOne");
    dup_reg.send_reliable(first_create.bytes);
    for (int i = 0; i < 200 && dup_reg.received.size() < 3; ++i) {
      server.t->service(1);
      dup_reg.service_once();
    }
    std::vector<znet::Transport::Member> rs;
    EXPECT(server.t->players(&rs) && rs.size() == 2);

    const size_t before_dup = dup_reg.received.size();
    WireBuilder second_create;
    second_create.u8(4);
    second_create.str("RawTwo");
    second_create.str("RawTwo");
    dup_reg.send_reliable(second_create.bytes);
    for (int i = 0; i < 200 && dup_reg.received.size() == before_dup; ++i) {
      server.t->service(1);
      dup_reg.service_once();
    }
    EXPECT(dup_reg.received.size() > before_dup && dup_reg.received.back().size() == 2 &&
           dup_reg.received.back()[0] == 14 &&
           dup_reg.received.back()[1] ==
               static_cast<uint8_t>(znet::RefusalReason::kAlreadyRegistered));
    EXPECT(server.t->players(&rs) && rs.size() == 2);

    // Cleanly disconnect RawOne so occupancy returns to Alpha alone before the spoof check.
    if (dup_reg.peer) {
      enet_peer_disconnect(dup_reg.peer, 0);
      enet_host_flush(dup_reg.host);
    }
    for (int i = 0; i < 200 && !dup_reg.disconnected; ++i) {
      server.t->service(1), server.drain();
      dup_reg.service_once();
    }
  }

  // Client refuses a spoofed kDedicatedRoster from any peer other than the server.
  {
    std::vector<znet::Transport::Member> before_spoof;
    EXPECT(pump({&server, &a}, [&] {
      a.t->players(&before_spoof);
      return before_spoof.size() == 1;
    }));
    const size_t events_before = a.got.size();

    RawPeer spoofer;
    EXPECT(spoofer.connect(a.t->port()));
    for (int i = 0; i < 200 && !spoofer.connected; ++i) {
      a.t->service(1), a.drain();
      spoofer.service_once();
    }
    if (spoofer.connected) {
      WireBuilder spoof;
      spoof.u8(17);  // kDedicatedRoster
      spoof.u32(1);
      spoof.u32(99);
      spoof.str("Spoofed");
      spoof.str("Spoofed");
      spoofer.send_reliable(spoof.bytes);
      for (int i = 0; i < 50; ++i) {
        a.t->service(1), a.drain();
        spoofer.service_once();
      }
    }
    std::vector<znet::Transport::Member> after_spoof;
    EXPECT(a.t->players(&after_spoof) && same_roster(before_spoof, after_spoof));
    EXPECT(a.got.size() == events_before);
  }
}

TEST(net_enet_dedicated_pending_timeout) {
  EXPECT(NetOptions{}.dedicated_pending_timeout_ms == sdlfe::kDedicatedPendingTimeoutMs);
  sdlfe::DedicatedSession session;
  znet::SessionDesc limits;
  limits.max_players = 2;
  int peer = 0;
  constexpr uint32_t start = 0xfffffff0u;
  constexpr uint32_t timeout = 0x80000000u;
  EXPECT(session.open(limits, timeout) && session.on_connect(&peer, start));
  EXPECT(session.collect_expired_pending(start + 1u).empty());
  EXPECT(session.collect_expired_pending(start + timeout - 1u).empty());
  EXPECT(session.collect_expired_pending(start + timeout).size() == 1);

  NetOptions server_opts = loopback();
  server_opts.dedicated_pending_timeout_ms = 150;
  Machine server(server_opts);
  znet::SessionDesc desc;
  desc.name = "Timeout Room";
  desc.max_players = 4;
  EXPECT(server.t->host_dedicated(desc));

  // Welcomed client that never registers expires and is disconnected.
  Machine staller(dedicated_client_options(&server));
  EXPECT(staller.t->join(at(*server.t)));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
  while (std::chrono::steady_clock::now() < deadline) {
    server.t->service(5), server.drain();
    staller.t->service(5), staller.drain();
  }
  EXPECT(staller.t->create_player("Late", "Late") == 0);
  EXPECT(staller.t->last_refusal() == znet::RefusalReason::kTimeout ||
         staller.t->last_refusal() == znet::RefusalReason::kDisconnected);

  // After cleanup, the client can rejoin and register normally.
  EXPECT(staller.t->join(at(*server.t)));
  EXPECT(staller.t->create_player("OnTime", "OnTime") != 0);

  // Silent raw peer that never even sends kHello also expires from connect time.
  RawPeer silent;
  EXPECT(silent.connect(server.t->port()));
  for (int i = 0; i < 200 && !silent.connected; ++i) {
    server.t->service(1);
    silent.service_once();
  }
  EXPECT(silent.connected);
  const auto silent_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
  while (!silent.disconnected && std::chrono::steady_clock::now() < silent_deadline) {
    server.t->service(5);
    silent.service_once();
  }
  EXPECT(silent.disconnected);
}

TEST(net_enet_dedicated_server_loss_no_migration) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "Drop Room";
  desc.max_players = 4;
  EXPECT(server.t->host_dedicated(desc));

  Machine a(dedicated_client_options(&server));
  Machine b(dedicated_client_options(&server));
  const uint32_t a_id = a.t->join(at(*server.t)) ? a.t->create_player("Alpha", "Alpha") : 0;
  const uint32_t b_id = b.t->join(at(*server.t)) ? b.t->create_player("Beta", "Beta") : 0;
  EXPECT(a_id != 0 && b_id != 0);

  server.t->close();
  EXPECT(pump({&server, &a, &b}, [&] {
    return a.has_event(znet::kSysSessionLost, 0) && b.has_event(znet::kSysSessionLost, 0);
  }));

  auto has_host_event = [](const Machine& m) {
    for (const znet::Packet& p : m.got) {
      if (p.from == 0 && p.sys.kind == znet::kSysHost) return true;
    }
    return false;
  };
  EXPECT(!has_host_event(a) && !has_host_event(b));
  EXPECT(!a.t->is_host(a_id) && !b.t->is_host(b_id));
  EXPECT(a.t->session_desc().name.empty());
  EXPECT(b.t->session_desc().name.empty());
  EXPECT(a.t->last_refusal() == znet::RefusalReason::kDisconnected);
  EXPECT(b.t->last_refusal() == znet::RefusalReason::kDisconnected);
  std::vector<znet::Transport::Member> ra, rb;
  EXPECT(!a.t->players(&ra) && ra.empty());
  EXPECT(!b.t->players(&rb) && rb.empty());
  EXPECT(server.t->host_dedicated(desc));
  EXPECT(a.t->join(at(*server.t)) && a.t->create_player("Alpha", "Alpha") != 0);
  EXPECT(b.t->join(at(*server.t)));
  EXPECT(b.t->players(&rb) && rb.size() == 1);
  b.got.clear();
  server.t->close();
  EXPECT(pump({&server, &a, &b}, [&] { return b.has_event(znet::kSysSessionLost, 0); }));
  EXPECT(!b.t->players(&rb) && rb.empty());
  EXPECT(b.t->session_mode() == znet::SessionMode::kLegacyPeerHost);
  EXPECT(b.t->last_refusal() == znet::RefusalReason::kDisconnected);
  EXPECT(server.t->host_dedicated(desc));
  EXPECT(b.t->join(at(*server.t)) && b.t->create_player("Beta", "Beta") != 0);
  EXPECT(b.t->last_refusal() == znet::RefusalReason::kNone);
}

TEST(net_enet_dedicated_opt_in_client_joins_legacy_host) {
  Machine legacy_host;
  znet::SessionDesc desc;
  desc.name = "Legacy Room";
  desc.max_players = 4;
  EXPECT(legacy_host.t->host(desc) && legacy_host.t->create_player("Ann", "Ann") == 1);

  Machine client(dedicated_client_options(&legacy_host));
  EXPECT(client.t->join(at(*legacy_host.t)));
  EXPECT(client.t->session_mode() == znet::SessionMode::kLegacyPeerHost);
  EXPECT(client.t->create_player("Bob", "Bob") == 2);
  EXPECT(client.t->is_host(1) && !client.t->is_host(2));

  const uint8_t msg[4] = {0x1f, 0, 4, 0};
  EXPECT(client.t->send(1, msg, sizeof(msg), true, nullptr));
  EXPECT(pump({&legacy_host, &client}, [&] {
    return legacy_host.has_event(znet::kSysCreatePlayerOrGroup, 2) &&
           legacy_host.messages_from(2, 0x1f) == 1;
  }));
}

TEST(net_enet_dedicated_znet_join_roster_and_loss) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "Dedicated ZNet";
  desc.max_players = 2;
  EXPECT(server.t->host_dedicated(desc));

  Machine a(dedicated_client_options(&server));
  Machine b(dedicated_client_options(&server));

  znet::session() = znet::Session{};
  znet::initialise(a.t.get());
  znet::session().address = at(*server.t);
  uint32_t count = 0;
  for (int i = 0; i < 200 && count == 0; ++i) {
    EXPECT(znet::find_games(&count) == znet::kOk);
    server.t->service(1), server.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  znet::GameInfo g;
  EXPECT(count == 1 && znet::game_info(0, &g) && g.name == "Dedicated ZNet" && g.players == 0);
  g.index = 0;
  EXPECT(znet::open_join(g) == znet::kOk);
  EXPECT(znet::session_mode() == znet::SessionMode::kDedicatedServer && znet::is_dedicated_session());
  const uint32_t a_id = znet::create_player("Alpha");
  EXPECT(a_id != 0 && !znet::is_host() && znet::session().host_id == 0);
  EXPECT(znet::lists().players.size() == 1 && znet::player_name(a_id) != nullptr &&
         std::string(znet::player_name(a_id)) == "Alpha");

  // Second pilot arrives and departs: znet roster stays coherent with no host.
  EXPECT(b.t->join(at(*server.t)));
  const uint32_t b_id = b.t->create_player("Beta", "Beta");
  EXPECT(b_id != 0);
  bool saw_both = false;
  for (int i = 0; i < 300 && !saw_both; ++i) {
    server.t->service(1), server.drain();
    b.t->service(1), b.drain();
    znet::poll(-1);
    saw_both = znet::lists().players.size() == 2;
  }
  EXPECT(saw_both && znet::enum_players() == 2 && znet::session().host_id == 0);
  for (const auto& r : znet::lists().players) EXPECT(r && r->is_host == 0);

  b.t->close();
  bool saw_leave = false;
  for (int i = 0; i < 300 && !saw_leave; ++i) {
    server.t->service(1), server.drain();
    b.t->service(1), b.drain();
    znet::poll(-1);
    saw_leave = znet::lists().players.size() == 1;
  }
  EXPECT(saw_leave && znet::enum_players() == 1);

  // Server disconnect sets session_lost while znet keeps dedicated mode until close_session().
  server.t->close();
  for (int i = 0; i < 300 && !znet::session().session_lost; ++i) {
    server.t->service(1), server.drain();
    znet::poll(-1);
  }
  EXPECT(znet::session().session_lost);
  EXPECT(znet::session_mode() == znet::SessionMode::kDedicatedServer);
  EXPECT(znet::last_refusal() == znet::RefusalReason::kDisconnected);
  EXPECT(a.t->session_mode() == znet::SessionMode::kLegacyPeerHost);

  znet::close_session();
  EXPECT(!znet::session().open && !znet::session().session_lost);
  EXPECT(znet::session().initialised && znet::session_mode() == znet::SessionMode::kLegacyPeerHost);
  EXPECT(znet::lists().players.empty());
  znet::shutdown();
  znet::session() = znet::Session{};
}

TEST(net_enet_dedicated_znet_refusal_preserves_reason_and_rejoin) {
  Machine server;
  znet::SessionDesc desc;
  desc.name = "Dedicated Gate";
  desc.max_players = 2;
  EXPECT(server.t->host_dedicated(desc));

  Machine a(dedicated_client_options(&server));
  Machine b(dedicated_client_options(&server));
  Machine c(dedicated_client_options(&server));
  EXPECT(a.t->join(at(*server.t)) && a.t->create_player("Alpha", "Alpha") != 0);
  EXPECT(b.t->join(at(*server.t)) && b.t->create_player("Beta", "Beta") != 0);

  znet::session() = znet::Session{};
  znet::initialise(c.t.get());
  znet::session().address = at(*server.t);
  uint32_t count = 0;
  for (int i = 0; i < 200 && count == 0; ++i) {
    EXPECT(znet::find_games(&count) == znet::kOk);
    server.t->service(1), server.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  znet::GameInfo g;
  EXPECT(count == 1 && znet::game_info(0, &g));
  g.index = 0;

  // Full server refuses open_join and preserves kFull.
  EXPECT(znet::open_join(g) < 0);
  EXPECT(znet::last_refusal() == znet::RefusalReason::kFull && !znet::session().open);

  // Free a slot; case-insensitive duplicate name fails create_player and preserves kDuplicateName across close_session.
  b.t->close();
  std::vector<znet::Transport::Member> rs;
  EXPECT(pump({&server, &a, &b}, [&] {
    server.t->players(&rs);
    return rs.size() == 1;
  }));

  EXPECT(znet::open_join(g) == znet::kOk && znet::is_dedicated_session());
  EXPECT(znet::create_player("alpha") == 0);
  EXPECT(znet::last_refusal() == znet::RefusalReason::kDuplicateName);
  znet::close_session();
  EXPECT(!znet::session().open && znet::session_mode() == znet::SessionMode::kLegacyPeerHost);
  EXPECT(znet::last_refusal() == znet::RefusalReason::kDuplicateName);

  // Immediate retry with a unique name succeeds.
  EXPECT(znet::open_join(g) == znet::kOk && znet::create_player("Charlie") != 0);
  EXPECT(znet::is_dedicated_session() && znet::last_refusal() == znet::RefusalReason::kNone);
  EXPECT(znet::enum_players() == 2);
  znet::shutdown();
  znet::session() = znet::Session{};
}

TEST(net_enet_dedicated_match_availability_reasons_and_slot_reuse) {
  auto verify_reason = [](znet::MatchAvailabilityReason configured,
                          znet::MatchAvailabilityReason expected) {
    NetOptions server_opts = loopback();
    server_opts.dedicated_match_reason = configured;
    Machine server(server_opts);
    znet::SessionDesc desc;
    desc.name = "Preflight Room";
    desc.max_players = 2;
    EXPECT(server.t->host_dedicated(desc));

    Machine a(dedicated_client_options(&server));
    EXPECT(a.t->join(at(*server.t)));
    EXPECT(!a.t->match_availability().answered);
    EXPECT(a.t->create_player("Alpha", "Alpha") != 0);
    EXPECT(pump({&server, &a}, [&] { return a.t->match_availability().answered; }));
    const znet::MatchAvailability avail = a.t->match_availability();
    EXPECT(avail.answered && avail.supported_protocol == 0 && avail.reason == expected);
  };

  // Safe default, all three closed wire reasons, and sanitization of kUnknown.
  verify_reason(NetOptions{}.dedicated_match_reason,
                znet::MatchAvailabilityReason::kSimulationUnavailable);
  verify_reason(znet::MatchAvailabilityReason::kMissingInputs,
                znet::MatchAvailabilityReason::kMissingInputs);
  verify_reason(znet::MatchAvailabilityReason::kIncompatibleProtocol,
                znet::MatchAvailabilityReason::kIncompatibleProtocol);
  verify_reason(znet::MatchAvailabilityReason::kSimulationUnavailable,
                znet::MatchAvailabilityReason::kSimulationUnavailable);
  verify_reason(znet::MatchAvailabilityReason::kUnknown,
                znet::MatchAvailabilityReason::kSimulationUnavailable);

  // Full lobby refusal and slot reuse deliver a fresh answer to the new occupant.
  NetOptions server_opts = loopback();
  server_opts.dedicated_match_reason = znet::MatchAvailabilityReason::kMissingInputs;
  Machine server(server_opts);
  znet::SessionDesc desc;
  desc.name = "Reuse Room";
  desc.max_players = 2;
  EXPECT(server.t->host_dedicated(desc));

  Machine a(dedicated_client_options(&server));
  Machine b(dedicated_client_options(&server));
  Machine c(dedicated_client_options(&server));
  EXPECT(a.t->join(at(*server.t)) && a.t->create_player("Alpha", "Alpha") != 0);
  EXPECT(b.t->join(at(*server.t)) && b.t->create_player("Beta", "Beta") != 0);
  EXPECT(pump({&server, &a, &b}, [&] {
    return a.t->match_availability().answered && b.t->match_availability().answered;
  }));

  EXPECT(!c.t->join(at(*server.t)));
  EXPECT(c.t->last_refusal() == znet::RefusalReason::kFull);
  EXPECT(!c.t->match_availability().answered);

  a.t->close();
  std::vector<znet::Transport::Member> rs;
  EXPECT(pump({&server, &a, &b}, [&] {
    server.t->players(&rs);
    return rs.size() == 1;
  }));

  EXPECT(c.t->join(at(*server.t)) && c.t->create_player("Charlie", "Charlie") != 0);
  EXPECT(pump({&server, &b, &c}, [&] { return c.t->match_availability().answered; }));
  EXPECT(c.t->match_availability().supported_protocol == 0 &&
         c.t->match_availability().reason == znet::MatchAvailabilityReason::kMissingInputs);
}

TEST(net_enet_dedicated_match_availability_validation_and_legacy) {
  // 1. Both legacy directions ignore kinds 18 and 19 without timeouts.
  {
    Machine legacy_host;
    znet::SessionDesc desc;
    desc.name = "Legacy Host";
    desc.max_players = 4;
    EXPECT(legacy_host.t->host(desc) && legacy_host.t->create_player("Host", "Host") == 1);

    Machine opted_in(dedicated_client_options(&legacy_host));
    EXPECT(opted_in.t->join(at(*legacy_host.t)) && opted_in.t->create_player("Guest", "Guest") == 2);
    EXPECT(!opted_in.t->match_availability().answered);
    EXPECT(!legacy_host.t->match_availability().answered);
  }

  // 2. Old dedicated server (ignores kind 18): client joins with no timeout and stays lobby-only.
  {
    RawPeer old_server;
    EXPECT(old_server.host != nullptr);
    if (!old_server.host) return;
    NetOptions opts = loopback();
    opts.dedicated_client = true;
    int stage = 0;
    bool saw_query = false;
    opts.while_waiting = [&] {
      old_server.service_once();
      while (!old_server.received.empty()) {
        const std::vector<uint8_t> frame = std::move(old_server.received.front());
        old_server.received.erase(old_server.received.begin());
        if (frame.empty()) continue;
        old_server.peer = &old_server.host->peers[0];
        if (frame[0] == 2 && stage == 0) {
          stage = 1;
          WireBuilder w;
          w.u8(16);  // kDedicatedWelcome
          w.u32(sdlfe::kDedicatedProtocolVersion);
          w.str("Legacy Dedicated");
          w.u32(2);
          for (int i = 0; i < 5; ++i) w.u32(0);
          old_server.send_reliable(w.bytes);
        } else if (frame[0] == 4 && stage == 1) {
          stage = 2;
          WireBuilder id;
          id.u8(5);
          id.u32(1);
          id.u32(0);
          old_server.send_reliable(id.bytes);
          WireBuilder roster;
          roster.u8(17);
          roster.u32(1);
          roster.u32(1);
          roster.str("Alpha");
          roster.str("Alpha");
          old_server.send_reliable(roster.bytes);
        } else if (frame[0] == 18) {
          saw_query = true;  // old server silently ignores kind 18
        }
      }
    };
    Machine client(opts);
    const std::string addr = "127.0.0.1:" + std::to_string(old_server.host->address.port);
    EXPECT(client.t->join(addr));
    EXPECT(client.t->create_player("Alpha", "Alpha") == 1);
    for (int i = 0; i < 40; ++i) {
      client.t->service(1);
      opts.while_waiting();
    }
    EXPECT(saw_query);
    EXPECT(client.t->session_mode() == znet::SessionMode::kDedicatedServer);
    EXPECT(!client.t->match_availability().answered);
    EXPECT(client.t->match_availability().reason == znet::MatchAvailabilityReason::kUnknown);
  }

  // 3. Server-side guards: pre-admission, malformed, wrong channel, wrong direction, repeated query,
  // and incompatible requested match protocol.
  {
    Machine server;
    znet::SessionDesc desc;
    desc.name = "Guard Room";
    desc.max_players = 2;
    EXPECT(server.t->host_dedicated(desc));

    RawPeer peer;
    EXPECT(peer.connect(server.t->port()));
    for (int i = 0; i < 200 && !peer.connected; ++i) {
      server.t->service(1);
      peer.service_once();
    }
    EXPECT(peer.connected);

    // Pre-admission before kHello: ignored, no answer, no slot allocated.
    peer.send_reliable({18, 1, 1});
    for (int i = 0; i < 30; ++i) {
      server.t->service(1);
      peer.service_once();
    }
    EXPECT(peer.received.empty());
    std::vector<znet::Transport::Member> rs;
    EXPECT(server.t->players(&rs) && rs.empty());

    // Send kHello, then pre-admission query before kCreate: still ignored.
    WireBuilder hello;
    hello.u8(2);
    hello.u32(sdlfe::kDedicatedBaseProtocol);
    hello.u32(sdlfe::kDedicatedCapabilityMagic);
    hello.u32(sdlfe::kDedicatedProtocolVersion);
    peer.send_reliable(hello.bytes);
    for (int i = 0; i < 200 && peer.received.empty(); ++i) {
      server.t->service(1);
      peer.service_once();
    }
    EXPECT(peer.received.size() == 1 && peer.received[0][0] == 16);

    peer.send_reliable({18, 1, 1});
    for (int i = 0; i < 30; ++i) {
      server.t->service(1);
      peer.service_once();
    }
    EXPECT(peer.received.size() == 1);

    // Admit peer via kCreate.
    WireBuilder create;
    create.u8(4);
    create.str("RawPeer");
    create.str("RawPeer");
    peer.send_reliable(create.bytes);
    for (int i = 0; i < 200 && peer.received.size() < 3; ++i) {
      server.t->service(1);
      peer.service_once();
    }
    EXPECT(peer.received.size() == 3);

    // Malformed, wrong-channel, and wrong-direction frames after admission: all ignored.
    peer.send_reliable({18, 1});           // too short
    peer.send_reliable({18, 1, 1, 0});     // too long
    peer.send_reliable({18, 2, 1});        // unknown version
    peer.send_channel(1, {18, 1, 1});      // wrong channel
    peer.send_reliable({19, 1, 0, 3});     // wrong direction
    for (int i = 0; i < 40; ++i) {
      server.t->service(1);
      peer.service_once();
    }
    EXPECT(peer.received.size() == 3);

    // Different requested protocol -> exactly one answer with reason 2 (kIncompatibleProtocol).
    peer.send_reliable({18, 1, 2});
    for (int i = 0; i < 200 && peer.received.size() < 4; ++i) {
      server.t->service(1);
      peer.service_once();
    }
    EXPECT(peer.received.size() == 4);
    if (peer.received.size() == 4) {
      const std::vector<uint8_t>& ans = peer.received[3];
      EXPECT(ans.size() == 4 && ans[0] == 19 && ans[1] == 1 && ans[2] == 0 && ans[3] == 2);
    }

    // Repeated query on same connection -> ignored, no second answer.
    peer.send_reliable({18, 1, 1});
    for (int i = 0; i < 40; ++i) {
      server.t->service(1);
      peer.service_once();
    }
    EXPECT(peer.received.size() == 4);
  }

  // 4. Client-side guards: unsolicited, malformed, positive start flag, wrong channel, and replay.
  {
    RawPeer fake_server;
    EXPECT(fake_server.host != nullptr);
    if (!fake_server.host) return;
    NetOptions opts = loopback();
    opts.dedicated_client = true;
    int stage = 0;
    opts.while_waiting = [&] {
      fake_server.service_once();
      while (!fake_server.received.empty()) {
        const std::vector<uint8_t> frame = std::move(fake_server.received.front());
        fake_server.received.erase(fake_server.received.begin());
        if (frame.empty()) continue;
        fake_server.peer = &fake_server.host->peers[0];
        if (frame[0] == 2 && stage == 0) {
          stage = 1;
          WireBuilder w;
          w.u8(16);
          w.u32(sdlfe::kDedicatedProtocolVersion);
          w.str("Fake Ded");
          w.u32(2);
          for (int i = 0; i < 5; ++i) w.u32(0);
          fake_server.send_reliable(w.bytes);
          // Unsolicited answer before kId must be ignored.
          fake_server.send_reliable({19, 1, 0, 1});
        } else if (frame[0] == 4 && stage == 1) {
          stage = 2;
          WireBuilder id;
          id.u8(5);
          id.u32(1);
          id.u32(0);
          fake_server.send_reliable(id.bytes);
        } else if (frame[0] == 18 && stage == 2) {
          stage = 3;
          // Malformed, wrong-channel, positive protocol, invalid reason, wrong-direction: all ignored.
          fake_server.send_reliable({19, 1, 0});        // too short
          fake_server.send_reliable({19, 1, 0, 1, 0});  // too long
          fake_server.send_reliable({19, 2, 0, 1});     // unknown version
          fake_server.send_reliable({19, 1, 1, 1});     // positive supported protocol rejected
          fake_server.send_reliable({19, 1, 0, 0});     // reason 0 rejected
          fake_server.send_reliable({19, 1, 0, 4});     // out-of-range reason rejected
          fake_server.send_channel(1, {19, 1, 0, 3});   // wrong channel rejected
          fake_server.send_reliable({18, 1, 1});        // wrong direction rejected
          // First valid answer accepted; replayed answer with different reason ignored.
          fake_server.send_reliable({19, 1, 0, 1});
          fake_server.send_reliable({19, 1, 0, 3});
        }
      }
    };
    Machine client(opts);
    const std::string addr = "127.0.0.1:" + std::to_string(fake_server.host->address.port);
    EXPECT(client.t->join(addr));
    EXPECT(!client.t->match_availability().answered);
    EXPECT(client.t->create_player("Alpha", "Alpha") == 1);
    for (int i = 0; i < 100 && !client.t->match_availability().answered; ++i) {
      client.t->service(1);
      opts.while_waiting();
    }
    for (int i = 0; i < 30; ++i) {
      client.t->service(1);
      opts.while_waiting();
    }
    EXPECT(client.t->match_availability().answered);
    EXPECT(client.t->match_availability().supported_protocol == 0);
    EXPECT(client.t->match_availability().reason == znet::MatchAvailabilityReason::kMissingInputs);
  }
}

TEST(net_enet_dedicated_match_availability_stale_close_loss_and_reconnect) {
  NetOptions opts_a = loopback();
  opts_a.dedicated_match_reason = znet::MatchAvailabilityReason::kSimulationUnavailable;
  Machine server_a(opts_a);
  znet::SessionDesc desc;
  desc.name = "Server A";
  desc.max_players = 2;
  EXPECT(server_a.t->host_dedicated(desc));

  Machine* serving = &server_a;
  NetOptions options = dedicated_client_options(serving);
  options.while_waiting = [&serving] { serving->t->service(1), serving->drain(); };
  Machine client(options);
  znet::session() = znet::Session{};
  znet::initialise(client.t.get());
  znet::session().address = at(*server_a.t);
  uint32_t count = 0;
  for (int i = 0; i < 200 && count == 0; ++i) {
    EXPECT(znet::find_games(&count) == znet::kOk);
    server_a.t->service(1), server_a.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  znet::GameInfo g;
  EXPECT(count == 1 && znet::game_info(0, &g));
  g.index = 0;
  EXPECT(znet::open_join(g) == znet::kOk && znet::create_player("Alpha") != 0);
  for (int i = 0; i < 200 && !znet::dedicated_match_availability().answered; ++i) {
    server_a.t->service(1), server_a.drain();
    znet::poll(-1);
  }
  EXPECT(znet::dedicated_match_availability().answered);
  EXPECT(znet::dedicated_match_availability().reason ==
         znet::MatchAvailabilityReason::kSimulationUnavailable);

  // Close clears client and znet state.
  znet::close_session();
  EXPECT(!znet::dedicated_match_availability().answered);
  EXPECT(!client.t->match_availability().answered);

  // Rejoin then lose server: client state clears immediately.
  EXPECT(znet::open_join(g) == znet::kOk && znet::create_player("Alpha") != 0);
  for (int i = 0; i < 200 && !znet::dedicated_match_availability().answered; ++i) {
    server_a.t->service(1), server_a.drain();
    znet::poll(-1);
  }
  EXPECT(znet::dedicated_match_availability().answered);
  server_a.t->close();
  for (int i = 0; i < 300 && !znet::session().session_lost; ++i) {
    server_a.t->service(1), server_a.drain();
    znet::poll(-1);
  }
  EXPECT(znet::session().session_lost);
  EXPECT(!client.t->match_availability().answered);
  EXPECT(!znet::dedicated_match_availability().answered);
  znet::close_session();

  // Failed open keeps state cleared.
  EXPECT(znet::open_join(g) < 0);
  EXPECT(!client.t->match_availability().answered);
  EXPECT(!znet::dedicated_match_availability().answered);

  // Reconnect to a server with a different reason receives the fresh reason.
  NetOptions opts_b = loopback();
  opts_b.dedicated_match_reason = znet::MatchAvailabilityReason::kMissingInputs;
  Machine server_b(opts_b);
  desc.name = "Server B";
  EXPECT(server_b.t->host_dedicated(desc));

  serving = &server_b;
  EXPECT(client.t->join(at(*server_b.t)) && client.t->create_player("Beta", "Beta") != 0);
  EXPECT(pump({&server_b, &client}, [&] { return client.t->match_availability().answered; }));
  EXPECT(client.t->match_availability().reason == znet::MatchAvailabilityReason::kMissingInputs);

  znet::shutdown();
  znet::session() = znet::Session{};
}

namespace {

using LoadOutcome = znet::DedicatedLoadOutcome;
using RoundEnd = znet::DedicatedRoundEnd;
using ReturnState = znet::DedicatedReturnState;
using RoundPhase = znet::DedicatedRoundPhase;

constexpr uint32_t kRoundMapKey = 0x100;

NetOptions round_client_options(Machine* server) {
  NetOptions o = dedicated_client_options(server);
  o.dedicated_rounds = true;
  return o;
}

NetOptions round_host_options() {
  NetOptions o = loopback();
  o.dedicated_rounds = true;
  return o;
}

znet::SessionDesc round_desc() {
  znet::SessionDesc desc;
  desc.name = "Round Room";
  desc.max_players = 2;
  return desc;
}

// One round message on the wire: kind, version, generation, then its fields.
std::vector<uint8_t> round_frame(uint8_t kind, uint8_t version, uint64_t generation,
                                 const std::vector<uint8_t>& fields) {
  std::vector<uint8_t> frame = {kind, version};
  for (int i = 0; i < 8; ++i) frame.push_back(static_cast<uint8_t>(generation >> (8 * i)));
  frame.insert(frame.end(), fields.begin(), fields.end());
  return frame;
}

std::vector<uint8_t> load_frame(uint64_t generation, uint32_t first_pilot, uint32_t second_pilot) {
  WireBuilder fields;
  fields.u32(kRoundMapKey);
  fields.u8(3);  // the first two places have a pilot
  fields.u8(0);
  fields.u32(first_pilot);
  fields.u32(second_pilot);
  for (uint8_t i = 1; i <= 16; ++i) fields.u8(i);  // the return key
  for (uint8_t value : {5, 10, 1}) fields.u8(value);  // the rules
  return round_frame(20, 1, generation, fields.bytes);
}

// The state, the reason of an end, and the scores of nobody.
std::vector<uint8_t> state_frame(uint8_t version, uint64_t generation, uint8_t state,
                                 uint8_t reason) {
  std::vector<uint8_t> fields = {state, reason};
  fields.push_back(0);
  return round_frame(22, version, generation, fields);
}

void pump_raw(Machine* server, RawPeer* raw, const std::function<bool()>& done) {
  for (int i = 0; i < 200 && !done(); ++i) {
    server->t->service(1);
    raw->service_once();
  }
}

// Joins a raw peer as a pilot that asks for `protocol`; its id, 0 on failure.
uint32_t admit_raw_pilot(Machine* server, RawPeer* raw, uint8_t protocol,
                         const std::string& name = "RawPilot") {
  if (!raw->connect(server->t->port())) return 0;
  pump_raw(server, raw, [&] { return raw->connected; });
  WireBuilder hello;
  hello.u8(2);
  hello.u32(sdlfe::kDedicatedBaseProtocol);
  hello.u32(sdlfe::kDedicatedCapabilityMagic);
  hello.u32(sdlfe::kDedicatedProtocolVersion);
  raw->send_reliable(hello.bytes);
  WireBuilder create;
  create.u8(4);
  create.str(name);
  create.str(name);
  raw->send_reliable(create.bytes);
  raw->send_reliable({18, 1, protocol});
  const auto is_answered = [&] {
    return !raw->received.empty() && raw->received.back()[0] == 19;
  };
  pump_raw(server, raw, is_answered);
  if (!is_answered()) return 0;
  for (const std::vector<uint8_t>& frame : raw->received) {
    if (frame[0] == 5) return frame[1];  // kId, little-endian; ids are small here
  }
  return 0;
}

// A scripted server that admits one client as pilot 1 and records what it
// sends. The test answers its match query itself.
struct ScriptedRoundServer {
  RawPeer link;
  uint8_t requested_protocol = 0;
  std::vector<std::vector<uint8_t>> results;
  int progress_count = 0;

  void answer() {
    link.service_once();
    for (const std::vector<uint8_t>& frame : link.received) {
      link.peer = &link.host->peers[0];
      if (frame[0] == 2) {
        WireBuilder welcome;
        welcome.u8(16);
        welcome.u32(sdlfe::kDedicatedProtocolVersion);
        welcome.str("Fake Ded");
        welcome.u32(2);
        for (int i = 0; i < 5; ++i) welcome.u32(0);
        link.send_reliable(welcome.bytes);
      } else if (frame[0] == 4) {
        link.send_reliable({5, 1, 0, 0, 0, 0, 0, 0, 0});
      } else if (frame[0] == 18) {
        requested_protocol = frame[2];
      } else if (frame[0] == 21) {
        results.push_back(frame);
      } else if (frame[0] == 26) {
        ++progress_count;
      }
    }
    link.received.clear();
  }
  // Its client must not outlive this server.
  NetOptions client_options() {
    NetOptions options = loopback();
    options.dedicated_client = true;
    options.dedicated_rounds = true;
    options.while_waiting = [this] { answer(); };
    return options;
  }
  bool admit(Machine* client) {
    return client->t->join("127.0.0.1:" + std::to_string(link.host->address.port)) &&
           client->t->create_player("Alpha", "Alpha") == 1;
  }
  void settle(Machine* client) {
    for (int i = 0; i < 20; ++i) client->t->service(1), client->drain(), answer();
  }
};

// Instead of the usual 15 seconds. ENet's pings are half a second apart.
constexpr uint32_t kTestSilenceMs = 1500;

// Runs the client while its server says nothing, not even an acknowledgment.
// True if the client gives the session up within `limit`.
bool gives_up_on_silent_server(Machine* client, std::chrono::milliseconds limit) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    client->t->service(10);
    client->drain();
    if (client->has_event(znet::kSysSessionLost, 0)) return true;
  }
  return false;
}

}  // namespace

TEST(net_enet_dedicated_rounds_need_the_option_at_both_ends) {
  struct Case {
    bool host_offers, client_offers;
  };
  const Case cases[] = {{false, false}, {false, true}, {true, false}, {true, true}};
  for (const Case& c : cases) {
    NetOptions host_options = loopback();
    host_options.dedicated_rounds = c.host_offers;
    Machine server(host_options);
    EXPECT(server.t->host_dedicated(round_desc()));
    EXPECT(server.t->all_players_support_rounds());  // nobody is there to object

    NetOptions client_options = dedicated_client_options(&server);
    client_options.dedicated_rounds = c.client_offers;
    Machine a(client_options), b(client_options);
    EXPECT(a.t->join(at(*server.t)) && b.t->join(at(*server.t)));
    const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
    const uint32_t id_b = b.t->create_player("Beta", "Beta");
    EXPECT(pump({&server, &a, &b}, [&] {
      return a.t->match_availability().answered && b.t->match_availability().answered;
    }));

    const bool supported = c.host_offers && c.client_offers;
    EXPECT(a.t->match_availability().supported_protocol == (supported ? kRounds : 0));
    EXPECT(server.t->all_players_support_rounds() == supported);
    EXPECT(server.t->send_round_load({7, kRoundMapKey, {id_a, id_b}}) == supported);
    EXPECT(server.t->load_result_owed() == supported);
    pump({&server, &a, &b}, [&] { return a.t->round_status().phase == RoundPhase::kLoading; });
    const RoundPhase expected = supported ? RoundPhase::kLoading : RoundPhase::kNone;
    EXPECT(a.t->round_status().phase == expected);
    EXPECT(a.t->send_load_result(7, LoadOutcome::kLoaded) == supported);
  }
}

TEST(net_enet_dedicated_rounds_load_activate_end_and_repeat) {
  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  Machine a(round_client_options(&server)), b(round_client_options(&server));
  EXPECT(a.t->join(at(*server.t)) && b.t->join(at(*server.t)));
  const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
  const uint32_t id_b = b.t->create_player("Beta", "Beta");
  const std::vector<Machine*> all = {&server, &a, &b};
  EXPECT(pump(all, [&] {
    return a.t->match_availability().answered && b.t->match_availability().answered;
  }));
  const auto both_in = [&](RoundPhase phase) {
    return pump(all, [&] {
      return a.t->round_status().phase == phase && b.t->round_status().phase == phase;
    });
  };

  // Loads that name nobody, a stranger or one pilot twice reach no one.
  EXPECT(!server.t->send_round_load({1, kRoundMapKey, {id_a, id_a}}));
  EXPECT(!server.t->send_round_load({1, kRoundMapKey, {id_a, id_b + 5}}));
  EXPECT(!server.t->send_round_load({0, kRoundMapKey, {id_a, id_b}}));
  EXPECT(!server.t->load_result_owed());

  // The generation uses all 64 bits.
  const uint64_t first = 0x1122334455667788u;
  EXPECT(server.t->send_round_load({first, kRoundMapKey, {id_a, id_b}}));
  EXPECT(!server.t->send_round_load({first + 1, kRoundMapKey, {id_a, id_b}}));  // both still owe
  EXPECT(both_in(RoundPhase::kLoading));
  const znet::DedicatedRoundStatus loading = a.t->round_status();
  EXPECT(loading.load.generation == first && loading.load.map_key == kRoundMapKey);
  EXPECT(loading.load.pilot_ids[0] == id_a && loading.load.pilot_ids[1] == id_b);

  // Each result is told apart by its connection, and is given once.
  EXPECT(!a.t->send_load_result(first + 1, LoadOutcome::kLoaded));
  EXPECT(!a.t->send_load_result(first, LoadOutcome::kNone));
  EXPECT(a.t->send_load_result(first, LoadOutcome::kLoaded));
  EXPECT(!a.t->send_load_result(first, LoadOutcome::kLoaded));
  znet::DedicatedLoadResult result;
  EXPECT(pump(all, [&] { return server.t->receive_load_result(&result); }));
  EXPECT(result.pilot_id == id_a && result.generation == first);
  EXPECT(result.outcome == LoadOutcome::kLoaded && server.t->load_result_owed());
  EXPECT(b.t->send_load_result(first, LoadOutcome::kLoaded));
  EXPECT(pump(all, [&] { return server.t->receive_load_result(&result); }));
  EXPECT(result.pilot_id == id_b && !server.t->load_result_owed());

  server.t->send_round_active(first);
  EXPECT(both_in(RoundPhase::kActive));
  server.t->send_round_ended(first, RoundEnd::kOperator);
  EXPECT(both_in(RoundPhase::kEnded));
  EXPECT(a.t->round_status().end_reason == RoundEnd::kOperator);

  // A round that ends while b is still loading: its late result only clears
  // the way for the next load.
  const uint64_t second = first + 1;
  EXPECT(server.t->send_round_load({second, kRoundMapKey, {id_a, id_b}}));
  EXPECT(both_in(RoundPhase::kLoading));
  EXPECT(a.t->send_load_result(second, LoadOutcome::kLoadFailed));
  EXPECT(pump(all, [&] { return server.t->receive_load_result(&result); }));
  EXPECT(result.outcome == LoadOutcome::kLoadFailed);
  server.t->send_round_ended(second, RoundEnd::kPilotLoadFailed);
  EXPECT(both_in(RoundPhase::kEnded));
  const uint64_t third = second + 1;
  EXPECT(!server.t->send_round_load({third, kRoundMapKey, {id_a, id_b}}));
  EXPECT(b.t->send_load_result(second, LoadOutcome::kLoaded));
  EXPECT(pump(all, [&] { return server.t->receive_load_result(&result); }));
  EXPECT(result.pilot_id == id_b && result.generation == second);
  EXPECT(b.t->round_status().phase == RoundPhase::kEnded);
  EXPECT(server.t->send_round_load({third, kRoundMapKey, {id_a, id_b}}));
  EXPECT(both_in(RoundPhase::kLoading));

  // A pilot that leaves owes nothing; a closed client forgets its round.
  EXPECT(a.t->send_load_result(third, LoadOutcome::kLoaded));
  b.t->close();
  EXPECT(b.t->round_status().phase == RoundPhase::kNone);
  EXPECT(pump({&server, &a}, [&] { return !server.t->load_result_owed(); }));
}

TEST(net_enet_dedicated_rounds_carry_choices_rules_and_mechs) {
  const auto a_loadout = [](uint8_t roster) {
    znet::DedicatedLoadout loadout;
    loadout.roster = roster;
    loadout.items.resize(3);
    for (znet::DedicatedLoadoutItem& item : loadout.items) item.place = 1;
    return loadout;
  };
  const auto bytes_of = [](const znet::DedicatedLoadout& loadout) {
    znet::WireWriter out;
    znet::write_loadout(&out, loadout);
    return out.b;
  };
  NetOptions host_options = round_host_options();
  host_options.dedicated_mech_rules.max_tons = 75;
  host_options.dedicated_mech_rules.stock_variants = {{9, 0}};
  Machine server(host_options);
  EXPECT(server.t->host_dedicated(round_desc()));
  Machine a(round_client_options(&server));
  a.t->set_mech_choice(a_loadout(9));  // before it joins
  EXPECT(!a.t->mech_rules());
  EXPECT(a.t->join(at(*server.t)));
  const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
  EXPECT(pump({&server, &a}, [&] { return a.t->match_availability().answered; }));
  EXPECT(server.t->mech_choice(id_a) == a_loadout(9));
  EXPECT(a.t->mech_rules() == host_options.dedicated_mech_rules);

  RawPeer raw;
  const uint32_t id_raw = admit_raw_pilot(&server, &raw, kRounds);
  EXPECT(id_raw != 0 && !server.t->mech_choice(id_raw) && !server.t->mech_choice(99));
  const auto send_choice = [&](std::vector<uint8_t> frame, uint8_t version, uint8_t channel) {
    frame.insert(frame.begin(), {30, version});
    ENetPacket* packet = enet_packet_create(frame.data(), frame.size(), ENET_PACKET_FLAG_RELIABLE);
    enet_peer_send(raw.peer, channel, packet);
    pump_raw(&server, &raw, [&] { return false; });
  };
  std::vector<uint8_t> cut_off = bytes_of(a_loadout(3));
  cut_off.pop_back();
  std::vector<uint8_t> too_long = bytes_of(a_loadout(3));
  too_long.push_back(0);
  send_choice(cut_off, 1, 0);
  send_choice(too_long, 1, 0);
  send_choice(bytes_of(a_loadout(3)), 2, 0);
  send_choice(bytes_of(a_loadout(3)), 1, 1);
  send_choice({}, 1, 0);
  EXPECT(!server.t->mech_choice(id_raw));
  send_choice(bytes_of(a_loadout(3)), 1, 0);
  EXPECT(server.t->mech_choice(id_raw) == a_loadout(3));
  a.t->set_mech_choice(a_loadout(17));  // another one, in the lobby
  EXPECT(pump({&server, &a}, [&] { return server.t->mech_choice(id_a) == a_loadout(17); }));

  // The round's mechs come once to each pilot, and only for the place's present pilot.
  constexpr uint8_t kLastPlace = znet::kDedicatedPlaces - 1;
  znet::DedicatedPilotIds pilots = {id_a};
  pilots[kLastPlace] = id_raw;
  EXPECT(server.t->send_round_load({7, kRoundMapKey, pilots}));
  EXPECT(!a.t->place_mech(0));
  raw.received.clear();
  const auto mechs_heard_by_raw = [&] {
    return std::count_if(raw.received.begin(), raw.received.end(),
                         [](const std::vector<uint8_t>& frame) { return frame[0] == 31; });
  };
  for (int i = 0; i < 3; ++i) {
    server.t->send_place_mech(7, 0, {id_a, true, a_loadout(17)});
    server.t->send_place_mech(7, kLastPlace, {id_raw + 5, true, a_loadout(4)});
    server.t->send_place_mech(7, 2, {id_raw, true, a_loadout(4)});
    server.t->send_place_mech(8, kLastPlace, {id_raw, true, a_loadout(4)});
  }
  EXPECT(pump({&server, &a}, [&] { return a.t->place_mech(0).has_value(); }));
  pump_raw(&server, &raw, [&] { return false; });
  EXPECT(mechs_heard_by_raw() == 1 && !a.t->place_mech(kLastPlace) && !a.t->place_mech(2));
  EXPECT(a.t->place_mech(0)->pilot_id == id_a && a.t->place_mech(0)->is_own_choice);
  EXPECT(a.t->place_mech(0)->loadout == a_loadout(17));
  server.t->send_place_mech(7, kLastPlace, {id_raw, false, a_loadout(4)});
  EXPECT(pump({&server, &a}, [&] { return a.t->place_mech(kLastPlace).has_value(); }));
  EXPECT(!a.t->place_mech(kLastPlace)->is_own_choice);

  // The next round has its own.
  EXPECT(a.t->send_load_result(7, LoadOutcome::kLoaded));
  raw.send_reliable(round_frame(21, 1, 7, {1}));
  pump_raw(&server, &raw, [&] { return false; });
  server.t->send_round_ended(7, RoundEnd::kOperator);
  EXPECT(pump({&server, &a}, [&] { return !server.t->load_result_owed(); }));
  EXPECT(server.t->send_round_load({8, kRoundMapKey, {id_a, id_raw}}));
  EXPECT(pump({&server, &a}, [&] { return a.t->round_status().load.generation == 8; }));
  EXPECT(!a.t->place_mech(0) && !a.t->place_mech(kLastPlace));
  EXPECT(server.t->mech_choice(id_a) == a_loadout(17));  // it holds for every round
}

// The server can be busy when a new pilot comes and goes. The pilot may still return to the
// place, and then has to find the own mech in it.
TEST(net_enet_dedicated_new_pilots_choice_outlives_the_connection) {
  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  Machine a(round_client_options(&server)), b(round_client_options(&server));
  EXPECT(a.t->join(at(*server.t)) && b.t->join(at(*server.t)));
  const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
  const uint32_t id_b = b.t->create_player("Beta", "Beta");
  EXPECT(pump({&server, &a, &b}, [&] {
    return a.t->match_availability().answered && b.t->match_availability().answered;
  }));
  EXPECT(server.t->send_round_load({5, kRoundMapKey, {id_a, id_b}}));
  a.t->close();  // for good
  znet::DedicatedPlaceChange change;
  EXPECT(pump({&server, &b}, [&] {
    return server.t->receive_place_change(&change) &&
           change.event == znet::DedicatedPlaceEvent::kPilotLeft;
  }));
  EXPECT(!change.mech_choice);

  znet::DedicatedLoadout own_mech;
  own_mech.roster = 17;
  uint32_t id_c = 0;
  {
    Machine c(round_client_options(&server));
    c.t->set_mech_choice(own_mech);
    EXPECT(c.t->join(at(*server.t)));
    id_c = c.t->create_player("Gamma", "Gamma");
    EXPECT(pump({&server, &b, &c}, [&] {
      return c.t->round_status().phase == RoundPhase::kLoading;
    }));
    c.t->close();
  }
  EXPECT(pump({&server, &b}, [&] { return !server.t->mech_choice(id_c); }));
  EXPECT(server.t->receive_place_change(&change));
  EXPECT(change.event == znet::DedicatedPlaceEvent::kPilotJoined && change.pilot_id == id_c);
  EXPECT(change.place == 0 && change.mech_choice == own_mech);
}

TEST(net_enet_dedicated_rounds_host_ignores_bad_results) {
  const uint64_t generation = 9;
  const uint8_t loaded = 1;
  struct BadFrame {
    const char* what;
    uint8_t channel;
    std::vector<uint8_t> frame;
  };
  const std::vector<BadFrame> bad_frames = {
      {"too short", 0, round_frame(21, 1, generation, {})},
      {"too long", 0, round_frame(21, 1, generation, {loaded, 0})},
      {"unknown version", 0, round_frame(21, 2, generation, {loaded})},
      {"outcome 0", 0, round_frame(21, 1, generation, {0})},
      {"unknown outcome", 0, round_frame(21, 1, generation, {5})},
      {"earlier generation", 0, round_frame(21, 1, generation - 1, {loaded})},
      {"later generation", 0, round_frame(21, 1, generation + 1, {loaded})},
      {"unreliable channel", 1, round_frame(21, 1, generation, {loaded})},
      {"wrong direction", 0, state_frame(1, generation, 1, 0)},
  };

  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  Machine a(round_client_options(&server));
  EXPECT(a.t->join(at(*server.t)));
  const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
  RawPeer raw;
  const uint32_t id_raw = admit_raw_pilot(&server, &raw, kRounds);
  EXPECT(id_a != 0 && id_raw != 0);
  EXPECT(pump({&server, &a}, [&] { return a.t->match_availability().answered; }));

  znet::DedicatedLoadResult result;
  const auto got_result = [&] { return server.t->receive_load_result(&result); };

  // Nothing is owed before a load.
  raw.send_reliable(round_frame(21, 1, generation, {loaded}));
  pump_raw(&server, &raw, [] { return false; });
  EXPECT(!got_result());

  EXPECT(server.t->send_round_load({generation, kRoundMapKey, {id_a, id_raw}}));
  for (const BadFrame& bad : bad_frames) {
    raw.send_channel(bad.channel, bad.frame);
    for (int i = 0; i < 20; ++i) server.t->service(1), raw.service_once();
    const bool ignored = !got_result() && server.t->load_result_owed();
    if (!ignored) std::printf("  accepted: %s\n", bad.what);
    EXPECT(ignored);
  }

  // The right one counts once, for the sender's own id.
  raw.send_reliable(round_frame(21, 1, generation, {loaded}));
  raw.send_reliable(round_frame(21, 1, generation, {loaded}));
  bool received = false;
  pump_raw(&server, &raw, [&] { return received = got_result(); });
  EXPECT(received && result.pilot_id == id_raw && result.generation == generation);
  pump_raw(&server, &raw, [] { return false; });
  EXPECT(!got_result());

  // One pilot on an earlier protocol blocks the load for both. Its result is ignored,
  // and so is one from a peer that was never admitted.
  Machine old_server(round_host_options());
  EXPECT(old_server.t->host_dedicated(round_desc()));
  RawPeer new_pilot, old_pilot, stranger;
  const uint32_t id_new = admit_raw_pilot(&old_server, &new_pilot, kRounds);
  EXPECT(id_new != 0 && old_server.t->all_players_support_rounds());
  const uint32_t id_old = admit_raw_pilot(&old_server, &old_pilot, 2, "OldPilot");
  EXPECT(id_old != 0 && !old_server.t->all_players_support_rounds());
  EXPECT(!old_server.t->send_round_load({generation, kRoundMapKey, {id_new, id_old}}));
  EXPECT(!old_server.t->load_result_owed());
  EXPECT(stranger.connect(old_server.t->port()));
  pump_raw(&old_server, &stranger, [&] { return stranger.connected; });
  old_pilot.send_reliable(round_frame(21, 1, generation, {loaded}));
  stranger.send_reliable(round_frame(21, 1, generation, {loaded}));
  pump_raw(&old_server, &stranger, [] { return false; });
  EXPECT(!old_server.t->receive_load_result(&result));
}

TEST(net_enet_dedicated_lobby_shows_who_is_ready_and_the_time_left) {
  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  Machine a(round_client_options(&server)), b(round_client_options(&server));
  EXPECT(!a.t->set_ready(true));  // no server yet
  EXPECT(a.t->join(at(*server.t)) && b.t->join(at(*server.t)));
  const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
  const uint32_t id_b = b.t->create_player("Beta", "Beta");
  const std::vector<Machine*> all = {&server, &a, &b};
  EXPECT(pump(all, [&] {
    return a.t->match_availability().answered && b.t->match_availability().answered;
  }));
  using Players = std::vector<znet::DedicatedLobbyPlayer>;
  constexpr auto kNot = znet::DedicatedLobbyActivity::kNotReady;
  constexpr auto kReady = znet::DedicatedLobbyActivity::kReady;
  constexpr auto kInLab = znet::DedicatedLobbyActivity::kInMechLab;
  EXPECT((server.t->lobby_players() == Players{{id_a, kNot}, {id_b, kNot}}));
  EXPECT(a.t->lobby_state().min_players == 0);

  EXPECT(b.t->set_in_mech_lab(true));
  EXPECT(pump(all, [&] {
    return server.t->lobby_players() == Players{{id_a, kNot}, {id_b, kInLab}};
  }));
  server.t->clear_ready();  // which is not about the MechLab
  EXPECT((server.t->lobby_players() == Players{{id_a, kNot}, {id_b, kInLab}}));
  EXPECT(b.t->set_ready(true));
  EXPECT(pump(all, [&] {
    return server.t->lobby_players() == Players{{id_a, kNot}, {id_b, kReady}};
  }));
  znet::DedicatedLobbyState state;
  state.min_players = 2;
  state.is_timer_running = true;
  state.ms_left = 200;
  state.next_map_key = 0x302;
  state.players = server.t->lobby_players();
  server.t->send_lobby_state(state);
  EXPECT(pump(all, [&] { return a.t->lobby_state().min_players == 2; }));
  const znet::DedicatedLobbyState heard = a.t->lobby_state();
  EXPECT(heard.is_timer_running && heard.ms_left <= 200 && heard.players == state.players);
  EXPECT(heard.next_map_key == 0x302);
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  EXPECT(a.t->lobby_state().ms_left == 0);  // it counts by itself, and not below 0

  // A round takes READY back and accepts none until it is over.
  EXPECT(server.t->send_round_load({1, kRoundMapKey, {id_a, id_b}}));
  EXPECT(pump(all, [&] { return a.t->round_status().phase == RoundPhase::kLoading; }));
  EXPECT(a.t->lobby_state().min_players == 0);
  EXPECT(!a.t->set_ready(true));
  EXPECT((server.t->lobby_players() == Players{{id_a, kNot}, {id_b, kNot}}));
  server.t->send_round_ended(1, RoundEnd::kOperator);
  EXPECT(pump(all, [&] { return a.t->round_status().phase == RoundPhase::kEnded; }));
  a.t->set_ready(true);
  EXPECT(pump(all, [&] {
    return server.t->lobby_players() == Players{{id_a, kReady}, {id_b, kNot}};
  }));
}

TEST(net_enet_dedicated_loads_are_reported_to_every_pilot) {
  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  Machine a(round_client_options(&server)), b(round_client_options(&server));
  EXPECT(a.t->join(at(*server.t)) && b.t->join(at(*server.t)));
  const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
  const uint32_t id_b = b.t->create_player("Beta", "Beta");
  const std::vector<Machine*> all = {&server, &a, &b};
  EXPECT(pump(all, [&] {
    return a.t->match_availability().answered && b.t->match_availability().answered;
  }));
  a.t->answer_while_loading_round(10);  // no load yet
  EXPECT(server.t->send_round_load({1, kRoundMapKey, {id_a, id_b}}));
  EXPECT(pump(all, [&] {
    return a.t->round_status().phase == RoundPhase::kLoading &&
           b.t->round_status().phase == RoundPhase::kLoading;
  }));

  znet::DedicatedLoadProgress progress;
  EXPECT(!server.t->receive_load_progress(&progress));
  a.t->answer_while_loading_round(-1);  // not known: 0
  EXPECT(pump({&server}, [&] { return server.t->receive_load_progress(&progress); }));
  EXPECT(progress.pilot_id == id_a && progress.generation == 1 && progress.percent == 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  a.t->answer_while_loading_round(70);
  EXPECT(pump({&server}, [&] { return server.t->receive_load_progress(&progress); }));
  EXPECT(progress.percent == 70);
  EXPECT(!server.t->receive_load_progress(&progress));

  using znet::DedicatedLoadStage;
  const std::vector<znet::DedicatedPilotLoad> loads = {
      {id_a, DedicatedLoadStage::kLoading, 70}, {id_b, DedicatedLoadStage::kNotAwaited, 0}};
  server.t->send_pilot_loads(1, loads);
  EXPECT(pump(all, [&] { return b.t->round_status().pilot_loads == loads; }));

  // Nothing after the result.
  EXPECT(a.t->send_load_result(1, LoadOutcome::kLoaded));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  a.t->answer_while_loading_round(90);
  pump(all, [] { return false; });
  EXPECT(!server.t->receive_load_progress(&progress));
}

TEST(net_enet_dedicated_lobby_server_ignores_bad_messages) {
  const auto is_player_ready = [](const Machine& machine, size_t index) {
    const std::vector<znet::DedicatedLobbyPlayer> players = machine.t->lobby_players();
    return index < players.size() && players[index].is_ready();
  };
  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  RawPeer raw, other, old_pilot;
  const uint32_t id_raw = admit_raw_pilot(&server, &raw, kRounds);
  EXPECT(id_raw != 0);
  const auto settle = [&] { pump_raw(&server, &raw, [] { return false; }); };
  const auto is_ready = [&] { return is_player_ready(server, 0); };
  const std::vector<std::vector<uint8_t>> bad_readies = {
      {28}, {28, 1}, {28, 2, 1}, {28, 1, 2}, {28, 1, 1, 0}, {29, 1, 1}};
  for (const std::vector<uint8_t>& frame : bad_readies) raw.send_reliable(frame);
  raw.send_channel(1, {28, 1, 1});
  settle();
  EXPECT(!is_ready());
  raw.send_reliable({28, 1, 1});
  settle();
  EXPECT(is_ready());

  // The first pilot must keep answering beside the next one: on a busy PC a
  // step takes long enough for the server to drop who says nothing for 5 seconds.
  const auto keep_first_connected = [&] {
    raw.service_once();
    return false;
  };

  // One that agreed to no rounds.
  EXPECT(admit_raw_pilot(&server, &old_pilot, 2, "OldPilot") != 0);
  old_pilot.send_reliable({28, 1, 1});
  pump_raw(&server, &old_pilot, keep_first_connected);
  EXPECT(server.t->lobby_players().size() == 2 && !is_player_ready(server, 1));

  Machine rounds(round_host_options());
  EXPECT(rounds.t->host_dedicated(round_desc()));
  const uint32_t id_first = admit_raw_pilot(&rounds, &raw, kRounds);
  const uint32_t id_second = admit_raw_pilot(&rounds, &other, kRounds, "Other");
  EXPECT(id_first != 0 && id_second != 0);
  const auto settle_rounds = [&] { pump_raw(&rounds, &other, keep_first_connected); };
  znet::DedicatedLoadProgress progress;
  other.send_reliable(round_frame(26, 1, 5, {50}));  // before any load
  settle_rounds();
  EXPECT(!rounds.t->receive_load_progress(&progress));
  EXPECT(rounds.t->send_round_load({5, kRoundMapKey, {id_first, id_second}}));
  other.send_reliable({28, 1, 1});  // no READY during a round
  other.send_reliable(round_frame(26, 1, 4, {50}));
  other.send_reliable(round_frame(26, 1, 6, {50}));
  other.send_reliable(round_frame(26, 2, 5, {50}));
  other.send_reliable(round_frame(26, 1, 5, {101}));
  other.send_reliable(round_frame(26, 1, 5, {}));
  other.send_reliable(round_frame(26, 1, 5, {50, 0}));
  other.send_channel(1, round_frame(26, 1, 5, {50}));
  settle_rounds();
  EXPECT(!rounds.t->receive_load_progress(&progress));
  other.send_reliable(round_frame(26, 1, 5, {100}));
  settle_rounds();
  EXPECT(rounds.t->receive_load_progress(&progress));
  EXPECT(progress.pilot_id == id_second && progress.percent == 100);
  EXPECT(rounds.t->lobby_players().size() == 2 && !is_player_ready(rounds, 1));

  // Whoever never answers can be put out once the round is over.
  rounds.t->send_round_ended(5, RoundEnd::kOperator);
  EXPECT(rounds.t->load_result_owed());
  EXPECT((rounds.t->disconnect_owing_pilots() == std::vector<uint32_t>{id_first, id_second}));
  EXPECT(!rounds.t->load_result_owed() && rounds.t->lobby_players().empty());
}

TEST(net_enet_dedicated_lobby_client_ignores_bad_messages) {
  ScriptedRoundServer server;
  EXPECT(server.link.host != nullptr);
  if (!server.link.host) return;
  Machine client(server.client_options());
  EXPECT(server.admit(&client));
  server.settle(&client);
  server.link.send_reliable({19, 1, kRounds, 0});
  server.settle(&client);

  // The next map is 0x100. One player: number 1, ready.
  const std::vector<uint8_t> good = {29, 1,    2, 1, 0, 0x88, 0x13, 0, 0, 0,
                                     1,  0, 0, 1, 1, 0,    0,    0, 1};
  const auto with = [&](size_t at, uint8_t value) {
    std::vector<uint8_t> frame = good;
    frame[at] = value;
    return frame;
  };
  std::vector<uint8_t> too_long = good;
  too_long.push_back(0);
  std::vector<uint8_t> too_many = good;
  too_many[13] = 65;
  for (int i = 1; i < 65; ++i) too_many.insert(too_many.end(), good.end() - 5, good.end());
  const std::vector<std::vector<uint8_t>> bad_states = {
      {29}, {29, 1}, {good.begin(), good.end() - 1}, too_long,
      with(1, 2),    // version
      with(3, 2),    // timer running
      with(4, 2),    // round running
      with(13, 2),   // more players than there are
      with(13, 0),   // fewer
      too_many,      // each of them complete
      with(14, 0),   // pilot 0
      with(18, 3),   // no known activity
  };
  for (const std::vector<uint8_t>& frame : bad_states) {
    server.link.send_reliable(frame);
    server.settle(&client);
    EXPECT(client.t->lobby_state().min_players == 0);
  }
  server.link.send_reliable(good);
  server.settle(&client);
  EXPECT(client.t->lobby_state().players.size() == 1 && client.t->lobby_state().ms_left > 4000);

  server.link.send_reliable(load_frame(3, 1, 2));
  server.settle(&client);
  const std::vector<std::vector<uint8_t>> bad_loads = {
      round_frame(27, 1, 4, {1, 1, 0, 0, 0, 0, 50}),  // another round
      round_frame(27, 2, 3, {1, 1, 0, 0, 0, 0, 50}),
      round_frame(27, 1, 3, {}),
      round_frame(27, 1, 3, {2, 1, 0, 0, 0, 0, 50}),
      round_frame(27, 1, 3, {0, 1, 0, 0, 0, 0, 50}),
      round_frame(27, 1, 3, {1, 0, 0, 0, 0, 0, 50}),   // pilot 0
      round_frame(27, 1, 3, {1, 1, 0, 0, 0, 3, 50}),   // unknown stage
      round_frame(27, 1, 3, {1, 1, 0, 0, 0, 0, 101}),
  };
  for (const std::vector<uint8_t>& frame : bad_loads) {
    server.link.send_reliable(frame);
    server.settle(&client);
    EXPECT(client.t->round_status().pilot_loads.empty());
  }
  server.link.send_reliable(round_frame(27, 1, 3, {1, 1, 0, 0, 0, 0, 50}));
  server.settle(&client);
  EXPECT(client.t->round_status().pilot_loads.size() == 1);

  // The client itself does not send a message for each step of its load.
  for (int i = 0; i < 50; ++i) client.t->answer_while_loading_round(40);
  server.settle(&client);
  EXPECT(server.progress_count == 1);
}

TEST(net_enet_dedicated_rounds_client_ignores_bad_messages) {
  ScriptedRoundServer server;
  EXPECT(server.link.host != nullptr);
  if (!server.link.host) return;
  RawPeer& fake_server = server.link;
  Machine client(server.client_options());
  EXPECT(server.admit(&client));
  const auto settle = [&] { server.settle(&client); };
  settle();
  EXPECT(server.requested_protocol == kRounds);

  // Before the server agrees to rounds, and for answers it never asked for.
  fake_server.send_reliable(load_frame(3, 1, 2));
  fake_server.send_reliable({19, 1, 1, 0});
  fake_server.send_reliable({19, 1, 2, 0});
  fake_server.send_reliable({19, 1, 3, 0});
  fake_server.send_reliable({19, 1, kRounds, 1});
  settle();
  EXPECT(client.t->round_status().phase == RoundPhase::kNone);
  EXPECT(!client.t->match_availability().answered);
  fake_server.send_reliable({19, 1, kRounds, 0});
  settle();
  EXPECT(client.t->match_availability().supported_protocol == kRounds);

  struct BadFrame {
    const char* what;
    uint8_t channel;
    std::vector<uint8_t> frame;
  };
  std::vector<uint8_t> short_load = load_frame(3, 1, 2);
  short_load.pop_back();
  std::vector<uint8_t> long_load = load_frame(3, 1, 2);
  long_load.push_back(0);
  std::vector<uint8_t> long_state = state_frame(1, 3, 2, 1);
  long_state.push_back(0);
  std::vector<uint8_t> other_version = load_frame(3, 1, 2);
  other_version[1] = 2;
  std::vector<uint8_t> no_key = load_frame(3, 1, 2);
  std::fill(no_key.end() - 16, no_key.end(), uint8_t{0});
  const auto expect_ignored = [&](const std::vector<BadFrame>& frames, RoundPhase phase,
                                  uint64_t generation) {
    for (const BadFrame& bad : frames) {
      fake_server.send_channel(bad.channel, bad.frame);
      settle();
      const znet::DedicatedRoundStatus status = client.t->round_status();
      const bool ignored = status.phase == phase && status.load.generation == generation;
      if (!ignored) std::printf("  accepted: %s\n", bad.what);
      EXPECT(ignored);
    }
  };

  expect_ignored({{"short load", 0, short_load},
                  {"long load", 0, long_load},
                  {"load version", 0, other_version},
                  {"load without a return key", 0, no_key},
                  {"load generation 0", 0, load_frame(0, 1, 2)},
                  {"load without this client", 0, load_frame(3, 2, 3)},
                  {"load with one pilot twice", 0, load_frame(3, 1, 1)},
                  {"load with pilot 0", 0, load_frame(3, 1, 0)},
                  {"unreliable load", 1, load_frame(3, 1, 2)},
                  {"active without a load", 0, state_frame(1, 3, 1, 0)}},
                 RoundPhase::kNone, 0);

  fake_server.send_reliable(load_frame(3, 1, 2));
  settle();
  expect_ignored({{"second load while owing", 0, load_frame(4, 1, 2)},
                  {"active before the result", 0, state_frame(1, 3, 1, 0)},
                  {"end of another round", 0, state_frame(1, 2, 2, 1)},
                  {"end without a reason", 0, state_frame(1, 3, 2, 0)},
                  {"end with an unknown reason", 0, state_frame(1, 3, 2, 9)},
                  {"unknown state", 0, state_frame(1, 3, 3, 1)},
                  {"short state", 0, round_frame(22, 1, 3, {2})},
                  {"long state", 0, long_state},
                  {"state version", 0, state_frame(2, 3, 2, 1)}},
                 RoundPhase::kLoading, 3);

  // "Active" also needs this client's own success.
  EXPECT(client.t->send_load_result(3, LoadOutcome::kWrongMap));
  settle();
  EXPECT(server.results.size() == 1 && server.results[0] == round_frame(21, 1, 3, {3}));
  expect_ignored({{"active after a failure", 0, state_frame(1, 3, 1, 0)}},
                 RoundPhase::kLoading, 3);
  EXPECT(client.t->round_status().has_begun);  // for the others

  fake_server.send_reliable(load_frame(4, 2, 1));
  settle();
  EXPECT(client.t->send_load_result(4, LoadOutcome::kLoaded));
  expect_ignored({{"active with a reason", 0, state_frame(1, 4, 1, 1)},
                  {"repeated load", 0, load_frame(4, 1, 2)}},
                 RoundPhase::kLoading, 4);
  EXPECT(!client.t->round_status().has_begun);
  fake_server.send_reliable(state_frame(1, 4, 1, 0));
  settle();
  EXPECT(client.t->round_status().phase == RoundPhase::kActive);
}

// In the lobby ENet's own limits hold, which are 5 seconds or more.
TEST(net_enet_dedicated_rounds_client_gives_up_a_silent_server) {
  for (const RoundPhase phase : {RoundPhase::kNone, RoundPhase::kLoading, RoundPhase::kActive}) {
    ScriptedRoundServer server;
    EXPECT(server.link.host != nullptr);
    if (!server.link.host) return;
    NetOptions options = server.client_options();
    options.dedicated_silence_timeout_ms = kTestSilenceMs;
    Machine client(options);
    EXPECT(server.admit(&client));
    server.settle(&client);
    server.link.send_reliable({19, 1, kRounds, 0});
    server.settle(&client);
    if (phase != RoundPhase::kNone) server.link.send_reliable(load_frame(3, 1, 2));
    server.settle(&client);
    if (phase == RoundPhase::kActive) {
      EXPECT(client.t->send_load_result(3, LoadOutcome::kLoaded));
      server.settle(&client);
      server.link.send_reliable(state_frame(1, 3, 1, 0));
      server.settle(&client);
    }
    EXPECT(client.t->round_status().phase == phase);

    using std::chrono::milliseconds;
    EXPECT(!gives_up_on_silent_server(&client, milliseconds(kTestSilenceMs * 2 / 3)));
    const bool gives_up = gives_up_on_silent_server(&client, milliseconds(kTestSilenceMs * 2));
    EXPECT(gives_up == (phase != RoundPhase::kNone));
  }
}

// A loading client may send nothing but equal pings, and ENet clears its count of
// received bytes about once a second. When the two fall together, the server finds the
// same count at every look and must still know that the client is there.
TEST(net_enet_dedicated_rounds_server_hears_a_client_that_only_pings) {
  constexpr int kLooks = 4;
  constexpr auto kTimeBetweenLooks = std::chrono::milliseconds(1010);
  NetOptions host_options = round_host_options();
  host_options.dedicated_silence_timeout_ms = kTestSilenceMs;
  Machine server(host_options);
  EXPECT(server.t->host_dedicated(round_desc()));
  RawPeer a, b;
  const uint32_t id_a = admit_raw_pilot(&server, &a, kRounds, "Alpha");
  const uint32_t id_b = admit_raw_pilot(&server, &b, kRounds, "Beta");
  EXPECT(id_a != 0 && id_b != 0);
  EXPECT(server.t->send_round_load({1, kRoundMapKey, {id_a, id_b}}));

  // Instead of pings, whose size also depends on what has to be confirmed: a message
  // the server ignores, always in a packet of the same size.
  const std::vector<uint8_t> sign_of_life = {21};
  for (int look = 0; look < kLooks; ++look) {
    std::this_thread::sleep_for(kTimeBetweenLooks);
    a.send_channel(1, sign_of_life);
    b.send_channel(1, sign_of_life);
    server.t->service(0);
    server.drain();
  }
  EXPECT(!server.has_event(znet::kSysDestroyPlayerOrGroup, id_a));
  EXPECT(!server.has_event(znet::kSysDestroyPlayerOrGroup, id_b));
}

// Beta's game dies while loading, or right after a load that kept both busy.
TEST(net_enet_dedicated_rounds_server_drops_only_the_silent_client) {
  for (const bool dies_while_loading : {true, false}) {
    NetOptions host_options = round_host_options();
    host_options.dedicated_silence_timeout_ms = kTestSilenceMs;
    Machine server(host_options);
    EXPECT(server.t->host_dedicated(round_desc()));
    Machine a(round_client_options(&server)), b(round_client_options(&server));
    EXPECT(a.t->join(at(*server.t)) && b.t->join(at(*server.t)));
    const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
    const uint32_t id_b = b.t->create_player("Beta", "Beta");
    const std::vector<Machine*> all = {&server, &a, &b};
    EXPECT(pump(all, [&] {
      return a.t->match_availability().answered && b.t->match_availability().answered;
    }));
    const auto run_server_for = [&](uint32_t duration_ms, const std::function<void()>& also) {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::milliseconds(duration_ms);
      while (std::chrono::steady_clock::now() < deadline) {
        server.t->service(5);
        server.drain();
        also();
      }
      return server.has_event(znet::kSysDestroyPlayerOrGroup, id_b);
    };
    const auto nothing = [] {};

    // No round yet: the silence limit does not hold in the lobby.
    EXPECT(!run_server_for(kTestSilenceMs * 3 / 2, nothing));
    EXPECT(server.t->send_round_load({1, kRoundMapKey, {id_a, id_b}}));
    EXPECT(pump({&a, &b}, [&] {
      return a.t->round_status().phase == RoundPhase::kLoading &&
             b.t->round_status().phase == RoundPhase::kLoading;
    }));
    const auto alpha_loads = [&] { a.t->answer_while_loading_round(50); };
    const auto alpha_plays = [&] { a.t->service(0), a.drain(); };
    if (!dies_while_loading) {
      EXPECT(!run_server_for(kTestSilenceMs * 2 / 3, nothing));  // both too busy to answer
      EXPECT(a.t->send_load_result(1, LoadOutcome::kLoaded));
      EXPECT(b.t->send_load_result(1, LoadOutcome::kLoaded));
      EXPECT(pump(all, [&] { return !server.t->load_result_owed(); }));
      server.t->send_round_active(1);
      EXPECT(pump(all, [&] { return b.t->round_status().phase == RoundPhase::kActive; }));
    }

    const std::function<void()> alpha = dies_while_loading ? std::function<void()>(alpha_loads)
                                                           : std::function<void()>(alpha_plays);
    EXPECT(!run_server_for(kTestSilenceMs * 2 / 3, alpha));
    EXPECT(run_server_for(kTestSilenceMs * 2, alpha));
    // Alpha stays, although it has been loading for longer than the limit.
    run_server_for(kTestSilenceMs, alpha);
    EXPECT(!server.has_event(znet::kSysDestroyPlayerOrGroup, id_a));

    // After the round, a newcomer in Beta's place has had no round. Its silence is allowed.
    server.t->send_round_ended(1, RoundEnd::kOperator);
    Machine newcomer(round_client_options(&server));
    EXPECT(newcomer.t->join(at(*server.t)));
    const uint32_t newcomer_id = newcomer.t->create_player("Gamma", "Gamma");
    EXPECT(newcomer_id != 0);
    run_server_for(kTestSilenceMs * 3 / 2, alpha);
    EXPECT(!server.has_event(znet::kSysDestroyPlayerOrGroup, newcomer_id));
  }
}

// The connection of a pilot ends in every way it can, and the round goes on.
TEST(net_enet_dedicated_rounds_take_lost_pilots_back_and_let_new_ones_in) {
  NetOptions host_options = round_host_options();
  host_options.dedicated_silence_timeout_ms = kTestSilenceMs;
  host_options.dedicated_place_hold_ms = kTestSilenceMs * 2;
  Machine server(host_options);
  EXPECT(server.t->host_dedicated(round_desc()));
  const std::string address = at(*server.t);
  Machine a(round_client_options(&server));
  EXPECT(a.t->join(address));
  const uint32_t id_a = a.t->create_player("Alpha", "Alpha");
  auto b = std::make_unique<Machine>(round_client_options(&server));
  EXPECT(b->t->join(address));
  const uint32_t id_b = b->t->create_player("Beta", "Beta");
  const auto run = [&](Machine* pilot, const std::function<bool()>& done) {
    return pilot != nullptr ? pump({&server, &a, pilot}, done) : pump({&server, &a}, done);
  };
  const auto is_loading = [](Machine* pilot) {
    return pilot->t->round_status().phase == RoundPhase::kLoading;
  };
  EXPECT(run(b.get(), [&] {
    return a.t->match_availability().answered && b->t->match_availability().answered;
  }));
  EXPECT(server.t->send_round_load({5, kRoundMapKey, {id_a, id_b}}));
  EXPECT(run(b.get(), [&] { return is_loading(&a) && is_loading(b.get()); }));
  const znet::DedicatedReturnKey beta_key = b->t->round_status().load.return_key;
  EXPECT(beta_key != a.t->round_status().load.return_key);
  EXPECT(a.t->send_load_result(5, LoadOutcome::kLoaded));

  using PlaceEvent = znet::DedicatedPlaceEvent;
  const auto next_change_is = [&](Machine* pilot, PlaceEvent event, uint32_t pilot_id) {
    znet::DedicatedPlaceChange change;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kTestSilenceMs * 3);
    bool has_change = false;
    while (!has_change && std::chrono::steady_clock::now() < deadline) {
      run(pilot, [&] { return has_change = server.t->receive_place_change(&change); });
    }
    return has_change && change.event == event && change.generation == 5 &&
           change.pilot_id == pilot_id && change.place == 1;
  };
  const auto beta_returns = [&] {
    auto returned = std::make_unique<Machine>(round_client_options(&server));
    EXPECT(returned->t->rejoin(address, beta_key));
    EXPECT(returned->t->create_player("Beta", "Beta") == id_b);
    return returned;
  };

  // Beta has loaded, and its answer waits here when its connection is replaced:
  // the answer must not count for the new one.
  EXPECT(b->t->send_load_result(5, LoadOutcome::kLoaded));
  EXPECT(run(b.get(), [&] { return !server.t->load_result_owed(); }));
  auto second_b = beta_returns();
  EXPECT(next_change_is(second_b.get(), PlaceEvent::kPilotAway, id_b));
  EXPECT(next_change_is(second_b.get(), PlaceEvent::kPilotReturned, id_b));
  EXPECT(run(second_b.get(), [&] { return is_loading(second_b.get()); }));
  EXPECT(second_b->t->round_status().load.generation == 5);
  EXPECT(second_b->t->round_status().load.return_key == beta_key);
  znet::DedicatedLoadResult result;
  EXPECT(server.t->receive_load_result(&result) && result.pilot_id == id_a);
  EXPECT(!server.t->receive_load_result(&result));
  EXPECT(pump({b.get()}, [&] { return b->has_event(znet::kSysSessionLost, 0); }));

  // The active round reaches it once it has loaded.
  server.t->send_round_active(5);
  EXPECT(run(second_b.get(), [&] {
    return a.t->round_status().phase == RoundPhase::kActive;
  }));
  EXPECT(is_loading(second_b.get()));
  EXPECT(second_b->t->send_load_result(5, LoadOutcome::kLoaded));
  EXPECT(run(second_b.get(), [&] { return server.t->receive_load_result(&result); }));
  server.t->send_round_active(5);
  EXPECT(run(second_b.get(), [&] {
    return second_b->t->round_status().phase == RoundPhase::kActive;
  }));

  // It falls silent. Its place is held, so nobody else gets in, and it returns.
  EXPECT(next_change_is(nullptr, PlaceEvent::kPilotAway, id_b));
  EXPECT(a.t->round_status().phase == RoundPhase::kActive);
  Machine stranger(round_client_options(&server));
  EXPECT(!stranger.t->join(address));
  EXPECT(stranger.t->last_refusal() == znet::RefusalReason::kFull);
  auto third_b = beta_returns();
  EXPECT(next_change_is(third_b.get(), PlaceEvent::kPilotReturned, id_b));

  // It quits, and a stranger takes the place, but not the identity.
  third_b->t->close();
  EXPECT(next_change_is(nullptr, PlaceEvent::kPilotAway, id_b));
  EXPECT(next_change_is(nullptr, PlaceEvent::kPilotLeft, id_b));
  EXPECT(stranger.t->join(address));
  const uint32_t id_c = stranger.t->create_player("Gamma", "Gamma");
  EXPECT(id_c != 0 && id_c != id_a && id_c != id_b);
  EXPECT(next_change_is(&stranger, PlaceEvent::kPilotJoined, id_c));
  EXPECT(run(&stranger, [&] { return is_loading(&stranger); }));
  const znet::DedicatedRoundLoad load = stranger.t->round_status().load;
  EXPECT(load.pilot_ids[0] == id_a && load.pilot_ids[1] == id_c && load.return_key != beta_key);

  // It is lost and stays away, so the server frees the place by itself.
  EXPECT(next_change_is(nullptr, PlaceEvent::kPilotAway, id_c));
  EXPECT(next_change_is(nullptr, PlaceEvent::kPilotLeft, id_c));
  EXPECT(a.t->round_status().phase == RoundPhase::kActive);
}

// A client in an active round, whose way back never blocks. The server and the
// client run only when a test says so: a server that does not run is a network
// that is down.
struct ReturningClient {
  Machine server;
  std::unique_ptr<Machine> client;
  std::string address;
  uint32_t client_id = 0;
  znet::DedicatedReturnTicket ticket;
  std::chrono::steady_clock::duration longest_call{};

  static NetOptions host_options() {
    NetOptions options = round_host_options();
    options.dedicated_silence_timeout_ms = kTestSilenceMs;
    options.dedicated_place_hold_ms = 60000;
    return options;
  }
  static NetOptions client_options(Machine* server) {
    NetOptions options = round_client_options(server);
    options.dedicated_silence_timeout_ms = kTestSilenceMs;
    options.dedicated_return_attempt_ms = 600;
    options.dedicated_return_pause_ms = 200;
    return options;
  }

  // The other pilot leaves at once: its place is of no interest here.
  ReturningClient() : server(host_options()) {
    EXPECT(server.t->host_dedicated(round_desc()));
    address = at(*server.t);
    client = std::make_unique<Machine>(client_options(&server));
    EXPECT(client->t->join(address));
    client_id = client->t->create_player("Alpha", "Alpha");
    begin_round(1);
    ticket = {address, client->t->round_status().load.return_key, "Alpha"};
  }
  void begin_round(uint64_t generation) {
    Machine other(client_options(&server));
    EXPECT(other.t->join(address));
    const uint32_t other_id = other.t->create_player("Beta", "Beta");
    EXPECT(pump({&server, client.get(), &other}, [&] {
      return client->t->match_availability().answered && other.t->match_availability().answered;
    }));
    EXPECT(server.t->send_round_load({generation, kRoundMapKey, {client->t->local_player_id(),
                                                                 other_id}}));
    EXPECT(pump({&server, client.get(), &other}, [&] {
      return client->t->round_status().load.generation == generation;
    }));
    EXPECT(client->t->send_load_result(generation, LoadOutcome::kLoaded));
  }
  void lose_connection() {
    client->got.clear();
    EXPECT(gives_up_on_silent_server(client.get(), std::chrono::milliseconds(kTestSilenceMs * 2)));
  }
  ReturnState run(std::chrono::milliseconds limit, bool is_network_up) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (client->t->return_state() == ReturnState::kTrying &&
           std::chrono::steady_clock::now() < deadline) {
      const auto began = std::chrono::steady_clock::now();
      client->drain();
      longest_call = std::max(longest_call, std::chrono::steady_clock::now() - began);
      if (is_network_up) server.t->service(1), server.drain();
    }
    return client->t->return_state();
  }
};

// The operator removes a pilot. Its game must not start its way back by itself, and the
// key for that is worth nothing. This also works while the connection is lost.
TEST(net_enet_dedicated_operator_sends_a_pilot_away) {
  ReturningClient round;
  EnetTransport& client = *round.client->t;
  EnetTransport& server = *round.server.t;
  EXPECT(!server.send_pilot_away(0) && !server.send_pilot_away(round.client_id + 100));
  EXPECT(server.send_pilot_away(round.client_id));
  EXPECT(!server.send_pilot_away(round.client_id));
  EXPECT(pump({&round.server, round.client.get()}, [&] {
    return round.client->has_event(znet::kSysSessionLost, 0);
  }));
  EXPECT(client.round_status().phase == RoundPhase::kNone);
  EXPECT(!client.start_return(round.ticket));

  ReturningClient lost_round;
  lost_round.lose_connection();
  std::vector<znet::Transport::Member> members;
  EXPECT(pump({&lost_round.server}, [&] {
    members.clear();
    lost_round.server.t->players(&members);
    return members.empty();
  }));
  EXPECT(lost_round.server.t->send_pilot_away(lost_round.client_id));
  EXPECT(!lost_round.server.t->send_pilot_away(lost_round.client_id));
}

TEST(net_enet_dedicated_client_returns_to_its_round_without_waiting) {
  using std::chrono::milliseconds;
  ReturningClient round;
  EnetTransport& client = *round.client->t;
  EXPECT(!client.start_return(round.ticket));  // nothing has been lost
  round.lose_connection();
  EXPECT(client.round_status().phase == RoundPhase::kNone);
  EXPECT(client.start_return(round.ticket) && client.return_state() == ReturnState::kTrying);

  // The network stays down for several attempts. The game keeps its frames.
  EXPECT(round.run(milliseconds(2000), false) == ReturnState::kTrying);
  // The loss was told once; the failed attempts are not told at all.
  EXPECT(round.client->got.size() == 1 && round.client->has_event(znet::kSysSessionLost, 0));
  EXPECT(round.run(milliseconds(5000), true) == ReturnState::kReturned);
  // A blocking join waits for up to 5 s, and ENet's reset for 250 ms.
  EXPECT(round.longest_call < milliseconds(200));

  EXPECT(client.local_player_id() == round.client_id);
  EXPECT(client.session_mode() == znet::SessionMode::kDedicatedServer);
  const znet::DedicatedRoundStatus status = client.round_status();
  EXPECT(status.load.generation == 1 && status.load.return_key == round.ticket.key);
  EXPECT(client.send_load_result(1, LoadOutcome::kLoaded));
  round.server.t->send_round_active(1);
  EXPECT(pump({&round.server, round.client.get()}, [&] {
    return client.round_status().phase == RoundPhase::kActive;
  }));

  // And a second time. The silence of the lost connection does not count for the
  // new one, which numbers the steps from 1 again.
  EXPECT(client.send_controls({}) == 1 && client.is_following_controls());
  round.lose_connection();
  std::this_thread::sleep_for(milliseconds(600));
  EXPECT(!client.is_following_controls());
  EXPECT(client.start_return(round.ticket));
  EXPECT(round.run(milliseconds(5000), true) == ReturnState::kReturned);
  EXPECT(client.send_load_result(1, LoadOutcome::kLoaded));
  round.server.t->send_round_active(1);
  EXPECT(pump({&round.server, round.client.get()}, [&] {
    return client.round_status().phase == RoundPhase::kActive;
  }));
  EXPECT(client.send_controls({}) == 1 && client.is_following_controls());
}

// Two games of one player hold the same key, for example because they share a
// folder. The later one gets the place, and the earlier one must not take it back.
TEST(net_enet_dedicated_client_does_not_fight_over_its_place) {
  ReturningClient round;
  Machine second_game(ReturningClient::client_options(&round.server));
  EXPECT(second_game.t->rejoin(round.address, round.ticket.key));
  EXPECT(second_game.t->create_player("Alpha", "Alpha") == round.client_id);
  round.client->got.clear();
  EXPECT(pump({&round.server, round.client.get(), &second_game}, [&] {
    return round.client->has_event(znet::kSysSessionLost, 0);
  }));
  EXPECT(round.client->t->last_refusal() == znet::RefusalReason::kPlaceTakenOver);
  EXPECT(!round.client->t->start_return(round.ticket));
  EXPECT(second_game.t->local_player_id() == round.client_id);
}

// A game crashes and is started again before the server has missed it. Games use
// a fixed port, so the new one has the old one's address.
TEST(net_enet_dedicated_client_restarted_on_its_port_gets_its_place) {
  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  auto crashing = std::make_unique<RawPeer>();
  // On Linux, ENet numbers its connections from the clock's seconds and the
  // host's place in memory. Both can be the same for the two games of this one
  // process, and the server ignores a second connection with the same number.
  // Two real games are two processes, so here the first gets its own numbers.
  crashing->host->randomSeed ^= 0x5a5a5a5au;
  const uint32_t pilot_id = admit_raw_pilot(&server, crashing.get(), kRounds);
  Machine other(round_client_options(&server));
  EXPECT(other.t->join(at(*server.t)));
  const uint32_t other_id = other.t->create_player("Other", "Other");
  EXPECT(pump({&server, &other}, [&] { return other.t->match_availability().answered; }));
  EXPECT(pilot_id != 0 && server.t->send_round_load({1, kRoundMapKey, {pilot_id, other_id}}));
  const auto has_load = [&] {
    return !crashing->received.empty() && crashing->received.back()[0] == 20;
  };
  pump_raw(&server, crashing.get(), has_load);
  EXPECT(has_load());
  if (!has_load()) return;
  const std::vector<uint8_t> load = crashing->received.back();
  znet::DedicatedReturnKey key;
  const auto key_end = load.end() - znet::kDedicatedRulesBytes;  // the last field
  std::copy(key_end - key.size(), key_end, key.begin());

  ENetAddress old_address{};
  EXPECT(enet_socket_get_address(crashing->host->socket, &old_address) == 0);
  crashing.reset();  // says nothing to the server
  NetOptions options = round_client_options(&server);
  options.port = old_address.port;
  Machine restarted(options);
  EXPECT(restarted.t->port() == old_address.port);
  EXPECT(restarted.t->rejoin(at(*server.t), key));
  EXPECT(restarted.t->create_player("RawPilot", "RawPilot") == pilot_id);
  EXPECT(pump({&server, &other, &restarted}, [&] {
    return restarted.t->round_status().phase == RoundPhase::kLoading;
  }));
  EXPECT(restarted.t->round_status().load.return_key == key);
}

TEST(net_enet_dedicated_client_is_a_newcomer_after_its_round) {
  using std::chrono::milliseconds;
  {
    // The round ended meanwhile: the client is in the lobby, without a round.
    ReturningClient round;
    round.lose_connection();
    round.server.t->send_round_ended(1, RoundEnd::kOperator);
    EXPECT(round.client->t->start_return(round.ticket));
    EXPECT(round.run(milliseconds(8000), true) == ReturnState::kNewcomer);
    EXPECT(round.client->t->round_status().phase == RoundPhase::kNone);
    EXPECT(round.client->t->match_availability().supported_protocol == kRounds);
  }
  {
    // The server was restarted. Its new round has the old one's number, and
    // the client gets the free place in it, with the old one's pilot number.
    ReturningClient round;
    round.lose_connection();
    round.server.t->close();
    EXPECT(round.server.t->host_dedicated(round_desc()));
    Machine first(ReturningClient::client_options(&round.server));
    Machine second(ReturningClient::client_options(&round.server));
    EXPECT(first.t->join(round.address) && first.t->create_player("First", "First") == 1);
    EXPECT(second.t->join(round.address) && second.t->create_player("Second", "Second") == 2);
    EXPECT(pump({&round.server, &first, &second}, [&] {
      return round.server.t->all_players_support_rounds() &&
             second.t->match_availability().answered;
    }));
    EXPECT(round.server.t->send_round_load({1, kRoundMapKey, {1, 2}}));
    first.t->close();
    znet::DedicatedPlaceChange change;
    EXPECT(pump({&round.server, &second}, [&] {
      return round.server.t->receive_place_change(&change) &&
             change.event == znet::DedicatedPlaceEvent::kPilotLeft;
    }));
    EXPECT(round.client->t->start_return(round.ticket));
    EXPECT(round.run(milliseconds(5000), true) == ReturnState::kNewcomer);
    const znet::DedicatedRoundStatus status = round.client->t->round_status();
    EXPECT(status.phase == RoundPhase::kLoading && status.load.generation == 1);
    EXPECT(status.load.return_key != round.ticket.key);
  }
}

TEST(net_enet_dedicated_client_stops_trying_when_that_is_of_no_use) {
  using std::chrono::milliseconds;
  {
    // Two others have the places now.
    ReturningClient round;
    round.lose_connection();
    round.server.t->close();
    EXPECT(round.server.t->host_dedicated(round_desc()));
    Machine first(ReturningClient::client_options(&round.server));
    Machine second(ReturningClient::client_options(&round.server));
    EXPECT(first.t->join(round.address) && first.t->create_player("First", "First") != 0);
    EXPECT(second.t->join(round.address) && second.t->create_player("Second", "Second") != 0);
    EXPECT(round.client->t->start_return(round.ticket));
    EXPECT(round.run(milliseconds(5000), true) == ReturnState::kRefused);
    EXPECT(round.client->t->last_refusal() == znet::RefusalReason::kFull);
  }
  {
    // The server said that the round is over before it went away.
    ReturningClient round;
    round.server.t->send_round_ended(1, RoundEnd::kServerStopping);
    EXPECT(pump({&round.server, round.client.get()}, [&] {
      return round.client->t->round_status().phase == RoundPhase::kEnded;
    }));
    round.server.t->close();
    EXPECT(pump({round.client.get()}, [&] {
      return round.client->has_event(znet::kSysSessionLost, 0);
    }));
    EXPECT(!round.client->t->start_return(round.ticket));
  }
  {
    // The server closed while the client was busy. The disconnect arrives
    // together with the message about the round's end, which ENet then drops.
    ReturningClient round;
    round.server.t->send_round_ended(1, RoundEnd::kServerStopping);
    round.server.t->close();
    std::this_thread::sleep_for(milliseconds(50));
    EXPECT(pump({round.client.get()}, [&] {
      return round.client->has_event(znet::kSysSessionLost, 0);
    }));
    EXPECT(!round.client->t->start_return(round.ticket));
  }
  {
    // The player leaves while the client is trying.
    ReturningClient round;
    round.lose_connection();
    EXPECT(round.client->t->start_return(round.ticket));
    round.run(milliseconds(300), false);
    round.client->t->close();
    EXPECT(round.client->t->return_state() == ReturnState::kNone);
    // The server stood still. Let it deal with the given-up attempts first:
    // its answer to one of them would end the next join.
    pump({&round.server, round.client.get()}, [] { return false; });
    EXPECT(round.client->t->join(round.address));  // an ordinary join works again
  }
}

// The game reads its round through znet, never through the transport itself.
TEST(net_enet_dedicated_rounds_reach_the_game_through_znet) {
  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  Machine game(round_client_options(&server)), other(round_client_options(&server));
  znet::session() = znet::Session{};
  znet::initialise(game.t.get());
  EXPECT(znet::join_session(at(*server.t), "Alpha"));
  EXPECT(other.t->join(at(*server.t)));
  const uint32_t other_id = other.t->create_player("Beta", "Beta");
  EXPECT(pump({&server, &game, &other}, [&] {
    return znet::dedicated_match_availability().answered &&
           other.t->match_availability().answered;
  }));
  EXPECT(znet::dedicated_round_status().phase == RoundPhase::kNone);
  EXPECT(!znet::send_dedicated_load_result(7, LoadOutcome::kLoaded));

  const auto phase_is = [&](RoundPhase phase) {
    return pump({&server, &game, &other},
                [&] { return znet::dedicated_round_status().phase == phase; });
  };
  EXPECT(server.t->send_round_load({7, kRoundMapKey, {znet::local_id(), other_id}}));
  EXPECT(phase_is(RoundPhase::kLoading));
  EXPECT(znet::send_dedicated_load_result(7, LoadOutcome::kLoaded));
  znet::DedicatedLoadResult result;
  EXPECT(pump({&server, &game}, [&] { return server.t->receive_load_result(&result); }));
  EXPECT(result.pilot_id == znet::local_id() && result.outcome == LoadOutcome::kLoaded);
  server.t->send_round_active(7);
  EXPECT(phase_is(RoundPhase::kActive));
  server.t->send_round_ended(7, RoundEnd::kOperator);
  EXPECT(phase_is(RoundPhase::kEnded));

  // In the middle of a load the game only answers the network, and only then.
  const auto answer_only = [&](const std::function<bool()>& done) {
    for (int i = 0; i < 200 && !done(); ++i) {
      server.t->service(1);
      znet::answer_while_loading_dedicated_round(50);
    }
    return done();
  };
  EXPECT(other.t->send_load_result(7, LoadOutcome::kLoaded));
  EXPECT(pump({&server, &game, &other}, [&] { return !server.t->load_result_owed(); }));
  EXPECT(server.t->send_round_load({8, kRoundMapKey, {znet::local_id(), other_id}}));
  EXPECT(!answer_only([&] { return znet::dedicated_round_status().load.generation == 8; }));
  EXPECT(phase_is(RoundPhase::kLoading));
  server.t->send_round_ended(8, RoundEnd::kPilotLeft);
  EXPECT(answer_only([&] { return znet::dedicated_round_status().phase == RoundPhase::kEnded; }));
  znet::close_session();
  EXPECT(znet::dedicated_round_status().phase == RoundPhase::kNone);
  znet::shutdown();

  // A player-hosted session has no server rounds, whatever its transport says.
  struct ClaimsRound : znet::Transport {
    bool host(const znet::SessionDesc&) override { return true; }
    bool join(const std::string&) override { return true; }
    uint32_t create_player(const std::string&, const std::string&) override { return 1; }
    void close() override {}
    bool send(uint32_t, const void*, size_t, bool, uint32_t*) override { return true; }
    bool receive(znet::Packet*) override { return false; }
    znet::DedicatedRoundStatus round_status() const override {
      znet::DedicatedRoundStatus status;
      status.phase = RoundPhase::kLoading;
      return status;
    }
    bool send_load_result(uint64_t, LoadOutcome) override { return true; }
  } claims_round;
  znet::session() = znet::Session{};
  znet::initialise(&claims_round);
  EXPECT(znet::host_session(round_desc(), "Ann") && !znet::is_dedicated_session());
  EXPECT(znet::dedicated_round_status().phase == RoundPhase::kNone);
  EXPECT(!znet::send_dedicated_load_result(1, LoadOutcome::kLoaded));
  znet::shutdown();
  znet::session() = znet::Session{};
}

namespace {

// Two pilots in an active round.
struct ActiveRound {
  static constexpr uint64_t kGeneration = 5;
  Machine server;
  std::unique_ptr<Machine> a, b;
  uint32_t id_a = 0, id_b = 0;

  explicit ActiveRound(double loss = 0.0) : server(host_options(loss)) {
    EXPECT(server.t->host_dedicated(round_desc()));
    a = std::make_unique<Machine>(round_client_options(&server));
    b = std::make_unique<Machine>(round_client_options(&server));
    EXPECT(a->t->join(at(*server.t)) && b->t->join(at(*server.t)));
    id_a = a->t->create_player("Alpha", "Alpha");
    id_b = b->t->create_player("Beta", "Beta");
    run([&] { return a->t->match_availability().answered && b->t->match_availability().answered; });
    EXPECT(server.t->send_round_load({kGeneration, kRoundMapKey, {id_a, id_b}}));
    run([&] { return is_in(a.get(), RoundPhase::kLoading) && is_in(b.get(), RoundPhase::kLoading); });
  }
  static NetOptions host_options(double loss) {
    NetOptions options = round_host_options();
    options.loss = loss;
    return options;
  }
  static bool is_in(Machine* pilot, RoundPhase phase) {
    return pilot->t->round_status().phase == phase;
  }
  bool run(const std::function<bool()>& done) { return pump({&server, a.get(), b.get()}, done); }
  void settle() { run([] { return false; }); }
  void load(Machine* pilot) {
    EXPECT(pilot->t->send_load_result(kGeneration, LoadOutcome::kLoaded));
    znet::DedicatedLoadResult result;
    EXPECT(run([&] { return server.t->receive_load_result(&result); }));
  }
  void activate() {
    load(a.get());
    load(b.get());
    server.t->send_round_active(kGeneration);
    EXPECT(run([&] {
      return is_in(a.get(), RoundPhase::kActive) && is_in(b.get(), RoundPhase::kActive);
    }));
  }
};

znet::DedicatedControls throttle_of(int value) {
  znet::DedicatedControls controls;
  controls.throttle = static_cast<int16_t>(value);
  return controls;
}

znet::DedicatedWorldState world_state(uint32_t step) {
  znet::DedicatedWorldState state;
  state.step = step;
  state.mechs[0].pilot_id = 1;
  state.mechs[1].pilot_id = 2;
  state.mechs[1].position = {static_cast<float>(step), -2.5f, 3.0f};
  state.cockpits[0].heat = 1.5f;
  state.cockpits[1].heat = 0.5f;
  return state;
}

}  // namespace

TEST(net_enet_dedicated_controls_and_states_cross_the_network) {
  ActiveRound round;
  EXPECT(round.a->t->send_controls(throttle_of(1)) == 0);  // not while loading
  round.activate();

  for (int i = 1; i <= 6; ++i) {
    EXPECT(round.a->t->send_controls(throttle_of(i)) == static_cast<uint32_t>(i));
  }
  std::vector<znet::DedicatedPilotControls> received;
  round.run([&] {
    znet::DedicatedPilotControls message;
    while (round.server.t->receive_controls(&message)) received.push_back(message);
    return received.size() == 6;
  });
  EXPECT(received.size() == 6);
  if (received.size() != 6) return;
  const znet::DedicatedPilotControls& last = received.back();
  EXPECT(last.pilot_id == round.id_a && last.generation == ActiveRound::kGeneration);
  EXPECT(received.front().newest_step == 1 && received.front().count == 1);
  EXPECT(last.newest_step == 6 && last.count == znet::kDedicatedStepsPerMessage);
  for (int i = 0; i < 4; ++i) EXPECT(last.steps[i].throttle == 6 - i);

  round.server.t->send_world_state(ActiveRound::kGeneration, world_state(10));
  round.server.t->send_world_state(ActiveRound::kGeneration + 1, world_state(11));
  round.settle();
  for (Machine* pilot : {round.a.get(), round.b.get()}) {
    znet::DedicatedWorldState state;
    EXPECT(pilot->t->receive_world_state(&state));
    EXPECT(state.step == 10 && state.mechs[1].position == world_state(10).mechs[1].position);
    const bool is_pilot_1 = pilot == round.a.get();
    EXPECT(state.cockpits[0].heat == (is_pilot_1 ? 1.5f : 0.0f));  // never the other's
    EXPECT(state.cockpits[1].heat == (is_pilot_1 ? 0.0f : 0.5f));
    EXPECT(!pilot->t->receive_world_state(&state));
  }
  // With a mech in every place it takes more than one datagram.
  znet::DedicatedWorldState full = world_state(12);
  for (size_t place = 2; place < full.mechs.size(); ++place) {
    full.mechs[place] = full.mechs[1];
    full.mechs[place].pilot_id = 1000 + static_cast<uint32_t>(place);
  }
  round.server.t->send_world_state(ActiveRound::kGeneration, full);
  round.settle();
  for (Machine* pilot : {round.a.get(), round.b.get()}) {
    znet::DedicatedWorldState received_state;
    EXPECT(pilot->t->receive_world_state(&received_state) && received_state.step == 12);
    EXPECT(received_state.mechs[15].pilot_id == 1015);
  }
  // One that was overtaken on its way
  round.server.t->send_world_state(ActiveRound::kGeneration, world_state(9));
  round.settle();
  znet::DedicatedWorldState state;
  EXPECT(!round.a->t->receive_world_state(&state));
}

TEST(net_enet_dedicated_craters_reach_every_pilot_once_and_in_order) {
  ActiveRound round(0.2);  // they must survive lost messages
  round.load(round.a.get());
  std::vector<znet::DedicatedCrater> craters;
  const auto make_craters = [&](size_t count) {
    for (size_t i = 0; i < count; ++i) {
      const float number = static_cast<float>(craters.size());
      craters.push_back({static_cast<uint32_t>(craters.size()), {number, 1.0f, -number}, 20.0f});
    }
    round.server.t->send_new_craters(ActiveRound::kGeneration, craters);
  };
  std::vector<znet::DedicatedCrater> seen_by_a, seen_by_b;
  const auto have_all = [&] {
    znet::DedicatedCrater crater;
    while (round.a->t->receive_crater(&crater)) seen_by_a.push_back(crater);
    while (round.b->t->receive_crater(&crater)) seen_by_b.push_back(crater);
    return seen_by_a.size() == craters.size() && seen_by_b.size() == craters.size();
  };
  make_craters(3);  // only the first pilot has loaded
  EXPECT(round.run([&] { return have_all() || seen_by_a.size() == 3; }));
  EXPECT(seen_by_b.empty());

  round.load(round.b.get());
  make_craters(70);  // more than one message
  EXPECT(round.run(have_all));
  make_craters(0);  // nothing new
  make_craters(1);
  EXPECT(round.run(have_all));
  for (const auto* seen : {&seen_by_a, &seen_by_b}) {
    for (size_t i = 0; i < seen->size(); ++i) EXPECT((*seen)[i].material == i);
  }
}

// The states go on, but say that the server hears no controls from this pilot.
TEST(net_enet_dedicated_client_knows_when_its_controls_are_not_followed) {
  ActiveRound round;
  round.activate();
  EXPECT(round.a->t->send_controls(throttle_of(1)) == 1);
  EXPECT(round.a->t->is_following_controls());
  uint32_t world_step = 0;
  const auto send_states = [&](uint32_t controls_step, std::chrono::milliseconds duration) {
    const auto end = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < end) {
      znet::DedicatedWorldState state = world_state(++world_step);
      state.mechs[0].pilot_id = round.id_a;
      state.mechs[1].pilot_id = round.id_b;
      state.mechs[0].controls_step = controls_step;
      state.mechs[1].controls_step = 1;  // the other pilot's do not count
      round.server.t->send_world_state(ActiveRound::kGeneration, state);
      pump({&round.server, round.a.get(), round.b.get()}, [&] {
        znet::DedicatedWorldState received;
        return round.a->t->receive_world_state(&received);
      });
    }
  };
  send_states(1, std::chrono::milliseconds(700));
  EXPECT(round.a->t->is_following_controls());
  send_states(0, std::chrono::milliseconds(700));
  EXPECT(!round.a->t->is_following_controls());
  send_states(2, std::chrono::milliseconds(50));
  EXPECT(round.a->t->is_following_controls());
}

TEST(net_enet_dedicated_controls_survive_lost_messages) {
  ActiveRound round(0.3);
  round.activate();
  constexpr uint32_t kSteps = 300;
  std::vector<bool> has_step(kSteps + 1, false);
  for (uint32_t i = 1; i <= kSteps; ++i) {
    round.a->t->send_controls(throttle_of(static_cast<int>(i)));
    round.server.t->service(1);
    round.a->t->service(0);
    znet::DedicatedPilotControls message;
    while (round.server.t->receive_controls(&message)) {
      for (size_t k = 0; k < message.count; ++k) {
        has_step[message.newest_step - k] = true;
        EXPECT(message.steps[k].throttle == static_cast<int>(message.newest_step - k));
      }
    }
  }
  const auto arrived = std::count(has_step.begin(), has_step.end(), true);
  EXPECT(arrived > 280);  // 0.3 to the 4th power is under 1 percent
}

TEST(net_enet_dedicated_host_ignores_bad_controls) {
  Machine server(round_host_options());
  EXPECT(server.t->host_dedicated(round_desc()));
  RawPeer raw;
  const uint32_t raw_id = admit_raw_pilot(&server, &raw, kRounds);
  Machine other(round_client_options(&server));
  EXPECT(other.t->join(at(*server.t)));
  const uint32_t other_id = other.t->create_player("Other", "Other");
  EXPECT(pump({&server, &other}, [&] { return other.t->match_availability().answered; }));
  EXPECT(raw_id != 0 && server.t->send_round_load({5, kRoundMapKey, {raw_id, other_id}}));

  // Three zero steps, newest number 9
  std::vector<uint8_t> fields = {9, 0, 0, 0, 3};
  fields.resize(fields.size() + 3 * znet::kDedicatedControlsBytes, 0);
  const std::vector<uint8_t> good = round_frame(23, 1, 5, fields);
  const auto arrives = [&](uint8_t channel, const std::vector<uint8_t>& frame) {
    raw.send_channel(channel, frame);
    for (int i = 0; i < 20; ++i) server.t->service(1), raw.service_once();
    znet::DedicatedPilotControls message;
    const bool has_message = server.t->receive_controls(&message);
    if (has_message) EXPECT(message.pilot_id == raw_id && message.newest_step == 9);
    return has_message;
  };
  EXPECT(!arrives(1, good));  // has not answered its load
  raw.send_reliable(round_frame(21, 1, 5, {1}));
  pump_raw(&server, &raw, [&] {
    znet::DedicatedLoadResult result;
    return server.t->receive_load_result(&result);
  });
  EXPECT(arrives(1, good));
  EXPECT(!arrives(0, good));  // the wrong channel

  EXPECT(!arrives(1, round_frame(23, 2, 5, fields)));  // version
  EXPECT(!arrives(1, round_frame(23, 1, 6, fields)));  // generation
  EXPECT(!arrives(1, round_frame(24, 1, 5, fields)));  // a kind only servers send
  const auto changed = [&](size_t at, uint8_t value) {
    std::vector<uint8_t> frame = good;
    frame[at] = value;
    return frame;
  };
  EXPECT(!arrives(1, changed(14, 0)));      // no steps
  EXPECT(!arrives(1, changed(14, 2)));      // fewer than there are
  EXPECT(!arrives(1, changed(14, 5)));      // more than allowed
  EXPECT(!arrives(1, changed(14, 255)));
  EXPECT(!arrives(1, changed(10, 2)));      // steps from before the first
  EXPECT(!arrives(1, changed(16, 0x80)));   // a throttle below -1
  EXPECT(!arrives(1, changed(20, 0xff)));   // a negative jump
  EXPECT(!arrives(1, changed(15 + 14, 0xff)));  // unknown flags
  for (size_t size = 1; size < good.size(); ++size) {
    EXPECT(!arrives(1, std::vector<uint8_t>(good.begin(), good.begin() + size)));
  }
  std::vector<uint8_t> longer = good;
  longer.push_back(0);
  EXPECT(!arrives(1, longer));

  // A flood does not pile up.
  for (int i = 0; i < 1000; ++i) raw.send_channel(1, good);
  for (int i = 0; i < 200; ++i) server.t->service(1), raw.service_once();
  int waiting = 0;
  znet::DedicatedPilotControls message;
  while (server.t->receive_controls(&message)) ++waiting;
  EXPECT(waiting > 0 && waiting <= 32);
}

TEST(net_enet_dedicated_flood_leaves_room_for_the_other_pilot) {
  ActiveRound round;
  round.activate();
  round.b->t->send_controls(throttle_of(7));
  for (int i = 0; i < 200; ++i) round.a->t->send_controls(throttle_of(i));
  round.settle();
  bool has_other_pilots = false;
  znet::DedicatedPilotControls message;
  while (round.server.t->receive_controls(&message)) {
    has_other_pilots = has_other_pilots || message.pilot_id == round.id_b;
  }
  EXPECT(has_other_pilots);
}

TEST(net_enet_dedicated_pilot_that_failed_to_load_gets_no_states) {
  ActiveRound round;
  round.load(round.a.get());
  EXPECT(round.b->t->send_load_result(ActiveRound::kGeneration, LoadOutcome::kLoadFailed));
  znet::DedicatedLoadResult result;
  EXPECT(round.run([&] { return round.server.t->receive_load_result(&result); }));
  round.server.t->send_round_active(ActiveRound::kGeneration);
  round.server.t->send_world_state(ActiveRound::kGeneration, world_state(3));
  EXPECT(round.run([&] {
    return ActiveRound::is_in(round.a.get(), RoundPhase::kActive);
  }));
  round.server.t->send_world_state(ActiveRound::kGeneration, world_state(4));
  round.settle();
  znet::DedicatedWorldState state;
  EXPECT(round.a->t->receive_world_state(&state) && state.step == 4);
  EXPECT(!round.b->t->receive_world_state(&state));
}
