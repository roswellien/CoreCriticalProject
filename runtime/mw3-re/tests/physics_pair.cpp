#include "check.h"
#include "crt/msvc_rand.h"
#include "gamez/zweapon/zweapon.h"
#include "mech3/fixed_step.h"
#include "physics_scheduler_pair.h"
#include "physics_shots_pair.h"

#include <cfenv>
#include <cinttypes>
#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale>
#include <memory>
#include <optional>
#include <string>

namespace {

constexpr const char* kReferenceCase = "mw3_pair_reference";
constexpr const char* kCandidateCase = "mw3_pair_candidate";
constexpr const char* kSchemaVersion = "mw3_physics_pair_v1";
constexpr uint32_t kExpectedSeed = 1u;
constexpr float kFixedDt = static_cast<float>(1.0 / 30.0);
constexpr float kShotSpeed = 60.0f;
constexpr float kShotRange = 8192.0f;
constexpr uint32_t kExpectedFinalRngState = 3357800067u;

constexpr const char* kScenarioClock = "fixed_step_clock_v1";
constexpr const char* kScenarioPlate3x30 = "projectile_plate_3x30_v1";
constexpr const char* kScenarioPlate001 = "projectile_plate_0_01_v1";
constexpr const char* kScenarioWorkEmpty30 = "work_empty_30_v1";
constexpr const char* kScenarioWorkEmpty300 = "work_empty_300_v1";
constexpr const char* kScenarioWorkEmpty3000 = "work_empty_3000_v1";
constexpr const char* kScenarioWorkShot30 = "work_shot_30_v1";
constexpr const char* kScenarioWorkShot300 = "work_shot_300_v1";
constexpr const char* kScenarioWorkShot3000 = "work_shot_3000_v1";

bool ReadEnv(const char* name, std::string& out) {
#if defined(_MSC_VER)
  char* value = nullptr;
  size_t len = 0;
  if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) {
    return false;
  }
  out.assign(value);
  std::free(value);
  return true;
#else
  const char* value = std::getenv(name);
  if (value == nullptr) {
    return false;
  }
  out.assign(value);
  return true;
#endif
}

bool IsSafeAsciiToken(const std::string& value) {
  if (value.empty() || value.size() > 128) {
    return false;
  }
  for (unsigned char ch : value) {
    const bool ok =
      (ch >= '0' && ch <= '9') ||
      (ch >= 'A' && ch <= 'Z') ||
      (ch >= 'a' && ch <= 'z') ||
      ch == '_' || ch == '-' || ch == '.';
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool IsLowerHex(const std::string& value, size_t expected_len) {
  if (value.size() != expected_len) {
    return false;
  }
  for (unsigned char ch : value) {
    const bool ok =
      (ch >= '0' && ch <= '9') ||
      (ch >= 'a' && ch <= 'f');
    if (!ok) {
      return false;
    }
  }
  return true;
}

uint32_t Int32Bits(int value) {
  const int32_t narrowed = static_cast<int32_t>(value);
  uint32_t bits = 0;
  std::memcpy(&bits, &narrowed, sizeof(bits));
  return bits;
}

uint32_t FloatBits(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

uint64_t DoubleBits(double value) {
  uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

struct TraceEmitter {
  uint32_t record_count = 0;
  uint32_t sample_count = 0;

  void Header(const char* key, const char* value) const {
    std::printf("MW3_PAIR_HEADER %s %s\n", key, value);
  }

  void RecordU32(uint32_t sample,
                 const char* phase,
                 const char* object,
                 const char* field,
                 uint32_t bits) {
    std::printf("MW3_PAIR_RECORD %u %s %s %s %08" PRIx32 "\n",
                sample, phase, object, field, bits);
    ++record_count;
  }

  void RecordU64(uint32_t sample,
                 const char* phase,
                 const char* object,
                 const char* field,
                 uint64_t bits) {
    std::printf("MW3_PAIR_RECORD %u %s %s %s %016" PRIx64 "\n",
                sample, phase, object, field, bits);
    ++record_count;
  }

  void RecordVec3(uint32_t sample,
                  const char* phase,
                  const char* object,
                  const char* fx,
                  const char* fy,
                  const char* fz,
                  const zwep::Vec3f3& v) {
    RecordU32(sample, phase, object, fx, FloatBits(v.x));
    RecordU32(sample, phase, object, fy, FloatBits(v.y));
    RecordU32(sample, phase, object, fz, FloatBits(v.z));
  }

  void RecordFeed(uint32_t sample,
                  const char* phase,
                  const char* object,
                  double dt,
                  int admissions,
                  float alpha) {
    RecordU64(sample, phase, object, "dt_f64", DoubleBits(dt));
    RecordU32(sample, phase, object, "admissions_i32", Int32Bits(admissions));
    RecordU32(sample, phase, object, "alpha_f32", FloatBits(alpha));
    if (sample + 1 > sample_count) {
      sample_count = sample + 1;
    }
  }

  void RecordReset(uint32_t sample,
                   const char* phase,
                   const char* object,
                   float alpha) {
    RecordU32(sample, phase, object, "alpha_f32", FloatBits(alpha));
    if (sample + 1 > sample_count) {
      sample_count = sample + 1;
    }
  }

  void Footer() const {
    std::printf("MW3_PAIR_END records %u samples %u\n",
                record_count, sample_count);
    std::fflush(stdout);
  }
};

struct FixedSeedGuard {
  std::optional<uint32_t> previous;

  explicit FixedSeedGuard(uint32_t seed)
      : previous(crt::rand_fixed_seed()) {
    crt::rand_fixed_seed() = seed;
    crt::msvc_srand(seed);
  }

  ~FixedSeedGuard() {
    crt::rand_fixed_seed() = previous;
  }
};

struct ZwepFixture {
  int world_dummy = 0;
  int plate_node_dummy = 0;
  int plate_handler_dummy = 0;
  zwep::Effect impacts_a[zwep::kSoilCount] = {};
  zwep::Effect impacts_b[zwep::kSoilCount] = {};

  TraceEmitter* trace = nullptr;
  bool interaction_mode = false;
  uint32_t current_sample = 0;
  float plate_x = 3.0f;

  uint32_t tick_calls = 0;
  uint32_t segment_queries = 0;
  uint32_t damage_calls = 0;
  uint32_t b_queries = 0;

  zwep::WeaponDef* def_a = nullptr;
  zwep::WeaponDef* def_b = nullptr;
  zwep::Projectile* shot_a = nullptr;
  zwep::Projectile* shot_b = nullptr;
};

ZwepFixture* g_fixture = nullptr;

struct ZwepFixtureGuard {
  explicit ZwepFixtureGuard(ZwepFixture* fixture) {
    g_fixture = fixture;
  }

  ~ZwepFixtureGuard() {
    zwep::run_hooks() = {};
    zwep::hit_hooks() = {};
    zwep::init_hooks() = {};
    zwep::run_state() = {};
    zwep::hit_state() = {};
    zwep::fire_state() = {};
    zwep::state() = {};
    zwep::set_query_zone(0);
    g_fixture = nullptr;
  }
};

void ResetZwepRuntime(ZwepFixture* fixture) {
  zwep::state() = {};
  zwep::init_hooks() = {};
  zwep::run_state() = {};
  zwep::run_hooks() = {};
  zwep::hit_state() = {};
  zwep::hit_hooks() = {};
  zwep::fire_state() = {};
  zwep::set_query_zone(0);

  zwep::state().world = &fixture->world_dummy;
  zwep::hit_state().dt = kFixedDt;
  zwep::hit_state().splash_enabled = 0;
}

void InitWeaponDef(zwep::WeaponDef& def,
                   const char* key,
                   int32_t index,
                   float damage,
                   zwep::Effect* impacts) {
  def = {};
  def.key = key;
  def.name = key;
  def.index = index;
  def.range = kShotRange;
  def.range_sq = kShotRange * kShotRange;
  def.velocity = kShotSpeed;
  def.acceleration = 0.0f;
  def.damage = damage;
  def.gravity = 0.0f;
  def.flags = 0u;
  def.flyout_health = -1.0f;
  def.impacts = impacts;
  def.active = nullptr;
}

void InitProjectile(zwep::Projectile& p) {
  p = {};
  p.next = nullptr;
  p.owner = nullptr;
  p.zone = 4u;
  p.node = nullptr;
  p.state = 1;
  p.spawn_at = {0.0f, 0.0f, 0.0f};
  p.base_velocity = {0.0f, 0.0f, 0.0f};
  p.direction = {1.0f, 0.0f, 0.0f};
  p.position = {0.0f, 0.0f, 0.0f};
  p.next_position = {0.0f, 0.0f, 0.0f};
  p.velocity = {kShotSpeed, 0.0f, 0.0f};
  p.static_hits = 0;
  p.speed = kShotSpeed;
  p.max_speed = kShotSpeed;
  p.travelled = 0.0f;
  p.age = 0.0f;
  p.health = -1.0f;
  p.damage_scale = 1.0f;
  p.track_scale[0] = 1.0f;
  p.track_scale[1] = 1.0f;
  p.terrain_follow = 0;
}

uint32_t StableProjectileId(const ZwepFixture* fixture, const zwep::Projectile* p) {
  if (p == nullptr || fixture == nullptr) {
    return 0u;
  }
  if (p == fixture->shot_a) {
    return 1u;
  }
  if (p == fixture->shot_b) {
    return 2u;
  }
  return 0xffffffffu;
}

int32_t SegmentHook(const zwep::Vec3f3* from, const zwep::Vec3f3* to, zwep::HitList* out) {
  ZwepFixture* f = g_fixture;
  if (f == nullptr || from == nullptr || to == nullptr || out == nullptr) {
    EXPECT(false);
    return 1;
  }
  ++f->segment_queries;

  if (!f->interaction_mode) {
    return 1;
  }

  const bool is_a = (f->shot_a != nullptr && from == &f->shot_a->position);
  const bool is_b = (f->shot_b != nullptr && from == &f->shot_b->position);
  EXPECT(is_a || is_b);
  if (!is_a && !is_b) return 1;
  const char* obj = is_a ? "shot_a" : "shot_b";

  if (is_b) {
    ++f->b_queries;
    if (f->b_queries == 2u) {
      EXPECT(f->current_sample == 1u);
      EXPECT(f->def_a != nullptr && f->def_a->active == f->shot_a);
      EXPECT(f->shot_a != nullptr && f->shot_a->state == 0);
      EXPECT(f->plate_x == 5.0f);
    }
  }

  const bool hit = (from->x < f->plate_x && f->plate_x <= to->x);
  if (f->trace != nullptr) {
    f->trace->RecordVec3(f->current_sample, "seg_query", obj,
                         "from_x_f32", "from_y_f32", "from_z_f32", *from);
    f->trace->RecordVec3(f->current_sample, "seg_query", obj,
                         "to_x_f32", "to_y_f32", "to_z_f32", *to);
    f->trace->RecordU32(f->current_sample, "seg_query", obj,
                        "plate_x_f32", FloatBits(f->plate_x));
    f->trace->RecordU32(f->current_sample, "seg_query", obj,
                        "hit_i32", Int32Bits(hit ? 1 : 0));
    if (is_b && f->b_queries == 2u && f->def_a != nullptr && f->shot_a != nullptr) {
      f->trace->RecordU32(f->current_sample, "seg_query", obj,
                          "a_head_id_u32", StableProjectileId(f, f->def_a->active));
      f->trace->RecordU32(f->current_sample, "seg_query", obj,
                          "a_state_i32", Int32Bits(f->shot_a->state));
    }
  }

  if (!hit) {
    return 1;
  }

  out->count = 0;
  out->total = 1;
  out->rec[0] = {};
  out->rec[0].point = {f->plate_x, from->y, from->z};
  out->rec[0].node = &f->plate_node_dummy;
  return 0;
}

uintptr_t NodeHandlerHook(zwep::Handle node) {
  ZwepFixture* f = g_fixture;
  if (f == nullptr || node != &f->plate_node_dummy) {
    return 0u;
  }
  const uintptr_t handle = reinterpret_cast<uintptr_t>(&f->plate_handler_dummy);
  EXPECT(handle > 1u);
  return handle;
}

bool HandlerLiveHook(uintptr_t handler) {
  ZwepFixture* f = g_fixture;
  return f != nullptr && handler == reinterpret_cast<uintptr_t>(&f->plate_handler_dummy);
}

uint32_t CallHandlerHook(uintptr_t handler,
                         zwep::WeaponDef* def,
                         zwep::HitRecord* hit,
                         float damage) {
  ZwepFixture* f = g_fixture;
  if (f == nullptr || !f->interaction_mode || def == nullptr || hit == nullptr) {
    EXPECT(false);
    return 0u;
  }
  EXPECT(handler == reinterpret_cast<uintptr_t>(&f->plate_handler_dummy));
  EXPECT(hit->node == &f->plate_node_dummy);

  const bool is_a = (def == f->def_a);
  const bool is_b = (def == f->def_b);
  EXPECT(is_a || is_b);
  if (!is_a && !is_b) return 0u;
  const uint32_t def_id = is_a ? 0u : 1u;
  const char* obj = is_a ? "shot_a" : "shot_b";
  const uint32_t order = f->damage_calls++;

  if (f->trace != nullptr) {
    f->trace->RecordU32(f->current_sample, "damage_cb", obj, "order_u32", order);
    f->trace->RecordU32(f->current_sample, "damage_cb", obj, "def_id_u32", def_id);
    f->trace->RecordU32(f->current_sample, "damage_cb", obj, "node_id_u32", 1u);
    f->trace->RecordVec3(f->current_sample, "damage_cb", obj,
                         "hit_x_f32", "hit_y_f32", "hit_z_f32", hit->point);
    f->trace->RecordU32(f->current_sample, "damage_cb", obj,
                        "damage_f32", FloatBits(damage));
  }

  const int draw = crt::msvc_rand();
  const uint32_t rng_state = crt::msvc_rand_state();
  if (f->trace != nullptr) {
    f->trace->RecordU32(f->current_sample, "rng_draw", obj, "draw_i32", Int32Bits(draw));
    f->trace->RecordU32(f->current_sample, "rng_draw", obj, "state_u32", rng_state);
  }

  const float plate_before = f->plate_x;
  if (is_a) {
    EXPECT(order == 0u);
    EXPECT(damage == 4.0f);
    EXPECT(hit->point.x == 3.0f);
    EXPECT(draw == 41);
    f->plate_x = 5.0f;
  } else if (is_b) {
    EXPECT(order == 1u);
    EXPECT(damage == 8.0f);
    EXPECT(hit->point.x == 5.0f);
    EXPECT(draw == 18467);
  }

  if (f->trace != nullptr) {
    f->trace->RecordU32(f->current_sample, "effect", "plate", "order_u32", order);
    f->trace->RecordU32(f->current_sample, "effect", "plate",
                        "plate_before_f32", FloatBits(plate_before));
    f->trace->RecordU32(f->current_sample, "effect", "plate",
                        "plate_after_f32", FloatBits(f->plate_x));
  }
  return 0u;
}

int32_t SoilHook(zwep::Handle material) {
  EXPECT(material == nullptr);
  return 0;
}

void RecordListSnapshot(TraceEmitter& trace,
                        uint32_t sample,
                        const char* list_name,
                        const ZwepFixture* fixture,
                        const zwep::Projectile* head) {
  uint32_t ids[4] = {};
  uint32_t count = 0;
  for (const zwep::Projectile* p = head; p != nullptr && count < 4u; p = p->next) {
    ids[count++] = StableProjectileId(fixture, p);
  }
  trace.RecordU32(sample, "post_tick", list_name, "count_u32", count);
  for (uint32_t i = 0; i < count; ++i) {
    char field[32];
    std::snprintf(field, sizeof(field), "item_%u_id_u32", i);
    trace.RecordU32(sample, "post_tick", list_name, field, ids[i]);
  }
}

void RecordProjectileSnapshot(TraceEmitter& trace,
                              uint32_t sample,
                              const char* obj,
                              const zwep::Projectile& p) {
  trace.RecordU32(sample, "post_tick", obj, "state_i32", Int32Bits(p.state));
  trace.RecordVec3(sample, "post_tick", obj,
                   "pos_x_f32", "pos_y_f32", "pos_z_f32", p.position);
  trace.RecordVec3(sample, "post_tick", obj,
                   "vel_x_f32", "vel_y_f32", "vel_z_f32", p.velocity);
  trace.RecordU32(sample, "post_tick", obj, "age_f32", FloatBits(p.age));
  trace.RecordVec3(sample, "post_tick", obj,
                   "dir_x_f32", "dir_y_f32", "dir_z_f32", p.direction);
  trace.RecordU32(sample, "post_tick", obj, "dist_f32", FloatBits(p.travelled));
}

// Step 2 deterministic clock scenario.
void RunClockScenario(TraceEmitter& trace) {
  mech3::FixedStep main_clock;

  const double dt0 = 1.0 / 60.0;
  const int adm0 = main_clock.feed(dt0);
  EXPECT(adm0 == 0);
  trace.RecordFeed(0, "feed", "clock_main", dt0, adm0, main_clock.alpha());

  const double dt1 = 1.0 / 60.0;
  const int adm1 = main_clock.feed(dt1);
  EXPECT(adm1 == 1);
  trace.RecordFeed(1, "feed", "clock_main", dt1, adm1, main_clock.alpha());

  const double dt2 = 0.03;
  const int adm2 = main_clock.feed(dt2);
  EXPECT(adm2 == 0);
  trace.RecordFeed(2, "feed", "clock_main", dt2, adm2, main_clock.alpha());

  const double dt3 = 5.0;
  const int adm3 = main_clock.feed(dt3);
  EXPECT(adm3 == 4);
  trace.RecordFeed(3, "feed", "clock_main", dt3, adm3, main_clock.alpha());

  main_clock.reset();
  const float alpha_reset = main_clock.alpha();
  EXPECT(alpha_reset == 0.0f);
  trace.RecordReset(4, "reset", "clock_main", alpha_reset);

  const double dt5 = 1.0 / 30.0;
  const int adm5 = main_clock.feed(dt5);
  EXPECT(adm5 == 1);
  trace.RecordFeed(5, "feed", "clock_main", dt5, adm5, main_clock.alpha());

  mech3::FixedStep clock_below;
  const double dt_below = mech3::FixedStep::kStepSeconds - 2e-9;
  const int adm_below = clock_below.feed(dt_below);
  EXPECT(adm_below == 0);
  trace.RecordFeed(6, "allowance_below", "clock_below",
                   dt_below, adm_below, clock_below.alpha());

  mech3::FixedStep clock_above;
  const double dt_above = mech3::FixedStep::kStepSeconds - 0.5e-9;
  const int adm_above = clock_above.feed(dt_above);
  EXPECT(adm_above == 1);
  trace.RecordFeed(7, "allowance_above", "clock_above",
                   dt_above, adm_above, clock_above.alpha());
}

// Step 3 same-sample projectile interaction scenario.
void RunInteractionScenario(TraceEmitter& trace,
                            const double* frame_dts,
                            size_t frame_count) {
  auto fixture = std::make_unique<ZwepFixture>();
  ZwepFixtureGuard guard(fixture.get());
  ResetZwepRuntime(fixture.get());

  fixture->trace = &trace;
  fixture->interaction_mode = true;
  fixture->plate_x = 3.0f;

  // Size defs and pool ONCE before taking addresses.
  zwep::state().defs.resize(2);
  zwep::state().pool.resize(2);
  fixture->def_a = &zwep::state().defs[0];
  fixture->def_b = &zwep::state().defs[1];
  fixture->shot_a = &zwep::state().pool[0];
  fixture->shot_b = &zwep::state().pool[1];
  zwep::state().free_list = nullptr;

  InitWeaponDef(*fixture->def_a, "A", 0, 4.0f, fixture->impacts_a);
  InitWeaponDef(*fixture->def_b, "B", 1, 8.0f, fixture->impacts_b);
  InitProjectile(*fixture->shot_a);
  InitProjectile(*fixture->shot_b);
  fixture->def_a->active = fixture->shot_a;
  fixture->def_b->active = fixture->shot_b;

  zwep::run_hooks().segment = SegmentHook;
  zwep::hit_hooks().node_handler = NodeHandlerHook;
  zwep::hit_hooks().handler_live = HandlerLiveHook;
  zwep::hit_hooks().call_handler = CallHandlerHook;
  zwep::hit_hooks().soil = SoilHook;

  EXPECT(crt::msvc_rand_state() == kExpectedSeed);

  mech3::FixedStep clock;
  for (size_t f_idx = 0; f_idx < frame_count; ++f_idx) {
    const double dt = frame_dts[f_idx];
    const int admitted = clock.feed(dt);
    char frame_obj[24];
    std::snprintf(frame_obj, sizeof(frame_obj), "frame_%zu", f_idx);
    trace.RecordFeed(fixture->tick_calls, "clock_feed", frame_obj,
                     dt, admitted, clock.alpha());

    for (int a = 0; a < admitted; ++a) {
      const uint32_t s = fixture->tick_calls;
      fixture->current_sample = s;
      zwep::tick();
      ++fixture->tick_calls;

      if (s == 0u) {
        EXPECT(fixture->shot_a->position.x == 2.0f);
        EXPECT(fixture->shot_b->position.x == 2.0f);
        EXPECT(fixture->shot_a->state == 1);
        EXPECT(fixture->shot_b->state == 1);
        EXPECT(fixture->def_a->active == fixture->shot_a);
        EXPECT(fixture->def_b->active == fixture->shot_b);
        EXPECT(zwep::state().free_list == nullptr);
        EXPECT(fixture->plate_x == 3.0f);
        EXPECT(fixture->damage_calls == 0u);
        EXPECT(crt::msvc_rand_state() == kExpectedSeed);
      } else if (s == 1u) {
        EXPECT(fixture->def_a->active == nullptr);
        EXPECT(fixture->def_b->active == fixture->shot_b);
        EXPECT(fixture->shot_b->position.x == 4.0f);
        EXPECT(fixture->shot_b->state == 1);
        EXPECT(fixture->shot_a->state == 1);
        EXPECT(zwep::state().free_list == fixture->shot_a);
        EXPECT(fixture->shot_a->next == nullptr);
        EXPECT(fixture->plate_x == 5.0f);
        EXPECT(fixture->damage_calls == 1u);
      } else if (s == 2u) {
        EXPECT(fixture->def_a->active == nullptr);
        EXPECT(fixture->def_b->active == nullptr);
        EXPECT(fixture->shot_b->state == 1);
        EXPECT(zwep::state().free_list == fixture->shot_b);
        EXPECT(fixture->shot_b->next == fixture->shot_a);
        EXPECT(fixture->shot_a->next == nullptr);
        EXPECT(fixture->damage_calls == 2u);
        EXPECT(crt::msvc_rand_state() == kExpectedFinalRngState);
      }

      trace.RecordU32(s, "post_tick", "rng", "state_u32", crt::msvc_rand_state());
      trace.RecordU32(s, "post_tick", "plate", "x_f32", FloatBits(fixture->plate_x));
      RecordListSnapshot(trace, s, "list_active_a", fixture.get(), fixture->def_a->active);
      RecordListSnapshot(trace, s, "list_active_b", fixture.get(), fixture->def_b->active);
      RecordListSnapshot(trace, s, "list_free", fixture.get(), zwep::state().free_list);
      RecordProjectileSnapshot(trace, s, "shot_a", *fixture->shot_a);
      RecordProjectileSnapshot(trace, s, "shot_b", *fixture->shot_b);
      trace.sample_count = s + 1u;
    }
  }

  EXPECT(fixture->tick_calls == 3u);
  EXPECT(fixture->segment_queries == 5u);
  EXPECT(fixture->damage_calls == 2u);
  EXPECT(fixture->b_queries == 3u);
  EXPECT(crt::msvc_rand_state() == kExpectedFinalRngState);
  EXPECT(zwep::state().free_list == fixture->shot_b);
  EXPECT(fixture->shot_b->next == fixture->shot_a);
  EXPECT(fixture->shot_a->next == nullptr);
}

// Step 3 baseline work scenario (no plate, no intermediate traces).
void RunWorkScenario(TraceEmitter& trace, uint32_t sample_count, bool with_shot) {
  auto fixture = std::make_unique<ZwepFixture>();
  ZwepFixtureGuard guard(fixture.get());
  ResetZwepRuntime(fixture.get());

  fixture->trace = nullptr;
  fixture->interaction_mode = false;

  if (with_shot) {
    zwep::state().defs.resize(1);
    fixture->def_a = &zwep::state().defs[0];
    InitWeaponDef(*fixture->def_a, "A", 0, 4.0f, fixture->impacts_a);
    zwep::state().pool.resize(1);
    fixture->shot_a = &zwep::state().pool[0];
    InitProjectile(*fixture->shot_a);
    fixture->def_a->active = fixture->shot_a;
  }
  zwep::state().free_list = nullptr;

  zwep::run_hooks().segment = SegmentHook;
  zwep::hit_hooks().node_handler = NodeHandlerHook;
  zwep::hit_hooks().handler_live = HandlerLiveHook;
  zwep::hit_hooks().call_handler = CallHandlerHook;
  zwep::hit_hooks().soil = SoilHook;

  mech3::FixedStep clock;
  for (uint32_t i = 0; i < sample_count; ++i) {
    const int admitted = clock.feed(1.0 / 30.0);
    EXPECT(admitted == 1);
    for (int a = 0; a < admitted; ++a) {
      zwep::tick();
      ++fixture->tick_calls;
    }
  }

  EXPECT(fixture->tick_calls == sample_count);
  EXPECT(fixture->segment_queries == (with_shot ? sample_count : 0u));
  EXPECT(fixture->damage_calls == 0u);
  EXPECT(crt::msvc_rand_state() == kExpectedSeed);
  EXPECT(zwep::state().free_list == nullptr);
  EXPECT(zwep::state().defs.size() == (with_shot ? 1u : 0u));

  trace.RecordU32(0u, "work_final", "counts", "tick_calls_u32", fixture->tick_calls);
  trace.RecordU32(0u, "work_final", "counts", "segment_queries_u32", fixture->segment_queries);
  trace.RecordU32(0u, "work_final", "counts", "damage_calls_u32", fixture->damage_calls);
  trace.RecordU32(0u, "work_final", "rng", "state_u32", crt::msvc_rand_state());
  RecordListSnapshot(trace, 0u, "list_active_a", fixture.get(), with_shot ? fixture->def_a->active : nullptr);
  RecordListSnapshot(trace, 0u, "list_free", fixture.get(), zwep::state().free_list);

  if (with_shot) {
    EXPECT(fixture->def_a->active == fixture->shot_a);
    EXPECT(fixture->shot_a->state == 1);
    EXPECT(fixture->shot_a->position.x == static_cast<float>(2u * sample_count));
    RecordProjectileSnapshot(trace, 0u, "shot_a", *fixture->shot_a);
  } else {
    EXPECT(zwep::state().pool.empty());
  }
  trace.sample_count = 1u;
}

// The scheduler's and the weapons' scenarios write through a callback, so the
// trace format stays here.
bool RunRecordedScenario(TraceEmitter& trace, const std::string& scenario, const char* role) {
  const bool is_candidate = std::strcmp(role, "candidate") == 0;
  const auto record = [&trace](uint32_t observation, const char* phase, const char* object,
                               const char* field, uint32_t bits) {
    trace.RecordU32(observation, phase, object, field, bits);
    trace.sample_count = observation + 1u;
  };
  return physics_scheduler_pair::run_scenario(scenario, is_candidate, record) ||
         physics_shots_pair::run_paired(scenario, is_candidate, record);
}

void RunPairScenario(const char* role) {
  std::setlocale(LC_ALL, "C");
  std::locale::global(std::locale::classic());
  EXPECT(std::fesetround(FE_TONEAREST) == 0);
  EXPECT(std::fegetround() == FE_TONEAREST);

  std::string scenario;
  std::string nonce;
  std::string seed_str;
  std::string binary_sha256;
  std::string source_sha;
  EXPECT(ReadEnv("MW3_PAIR_SCENARIO", scenario));
  EXPECT(ReadEnv("MW3_PAIR_NONCE", nonce));
  EXPECT(ReadEnv("MW3_PAIR_SEED", seed_str));
  EXPECT(ReadEnv("MW3_PAIR_BINARY_SHA256", binary_sha256));
  EXPECT(ReadEnv("MW3_PAIR_SOURCE_SHA", source_sha));

  if (!IsSafeAsciiToken(scenario) || !IsSafeAsciiToken(nonce) ||
      seed_str != "1" || !IsLowerHex(binary_sha256, 64) ||
      !IsSafeAsciiToken(source_sha)) {
    EXPECT(false);
    return;
  }

  std::srand(kExpectedSeed);
  FixedSeedGuard seed_guard(kExpectedSeed);

  TraceEmitter trace;
  trace.Header("schema", kSchemaVersion);
  trace.Header("scenario", scenario.c_str());
  trace.Header("role", role);
  trace.Header("nonce", nonce.c_str());
  trace.Header("seed", "1");
  trace.Header("binary_sha256", binary_sha256.c_str());
  trace.Header("source_sha", source_sha.c_str());

  if (scenario == kScenarioClock) {
    RunClockScenario(trace);
  } else if (scenario == kScenarioPlate3x30) {
    const double frames[3] = {1.0 / 30.0, 1.0 / 30.0, 1.0 / 30.0};
    RunInteractionScenario(trace, frames, 3);
  } else if (scenario == kScenarioPlate001) {
    const double frames[2] = {0.0, 0.1};
    RunInteractionScenario(trace, frames, 2);
  } else if (scenario == kScenarioWorkEmpty30) {
    RunWorkScenario(trace, 30u, false);
  } else if (scenario == kScenarioWorkEmpty300) {
    RunWorkScenario(trace, 300u, false);
  } else if (scenario == kScenarioWorkEmpty3000) {
    RunWorkScenario(trace, 3000u, false);
  } else if (scenario == kScenarioWorkShot30) {
    RunWorkScenario(trace, 30u, true);
  } else if (scenario == kScenarioWorkShot300) {
    RunWorkScenario(trace, 300u, true);
  } else if (scenario == kScenarioWorkShot3000) {
    RunWorkScenario(trace, 3000u, true);
  } else if (!RunRecordedScenario(trace, scenario, role)) {
    EXPECT(false);
    return;
  }

  trace.Footer();
}

void RunReferencePairCase() {
  RunPairScenario("reference");
}

void RunCandidatePairCase() {
  RunPairScenario("candidate");
}

// Register only when MW3_TEST matches one of the pair cases exactly.
struct PairCaseRegistrar {
  PairCaseRegistrar() {
    std::string filter;
    if (!ReadEnv("MW3_TEST", filter)) {
      return;
    }
    if (filter == kReferenceCase) {
      check::Register(kReferenceCase, RunReferencePairCase);
    } else if (filter == kCandidateCase) {
      check::Register(kCandidateCase, RunCandidatePairCase);
    }
  }
};

const PairCaseRegistrar kPairCaseRegistrar;

}  // namespace
