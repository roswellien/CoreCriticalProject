#include "server/round_world.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/interp.h"
#include "gamez/zsound/zsnd.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zutil/zutl_path.h"
#include "mech3/app.h"
#include "mech3/app_engine.h"
#include "mech3/app_mech.h"
#include "mech3/app_states.h"
#include "mech3/app_turret.h"
#include "mech3/app_vehicle.h"
#include "mech3/mech_control.h"
#include "mech3/mission.h"
#include "mech3/options.h"
#include "mech3/pilot.h"
#include "mech3/zainet_region.h"
#include "platform/platform.h"
#include "platform/silent_sound.h"
#include "server/round_rules.h"
#include "server/round_world_mech.h"
#include "server/round_world_weapons.h"

namespace mw3server {

namespace {

// mw3core holds process-wide engine/world globals, so only one RoundWorld may
// be active in a process at a time.
RoundWorld* g_active_world = nullptr;

struct HeadlessWindow final : platform::Window {
  uint32_t create(const std::string&, int, int) override { return 0x1234; }
  void set_title(const std::string&) override {}
  void show() override {}
  void client_size(int* width, int* height) override {
    *width = 640;
    *height = 480;
  }
};

struct HeadlessAlert final : platform::Alert {
  bool aborted = false;
  std::string last_message;
  void reset() {
    aborted = false;
    last_message.clear();
  }
  void abort_message(const std::string& message) override {
    aborted = true;
    last_message = message;
  }
  int32_t message_box(const std::string& text, const std::string& caption, uint32_t) override {
    aborted = true;
    last_message = caption + ": " + text;
    return 0;
  }
};

struct HeadlessClock final : platform::Clock {
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  uint32_t ticks_ms() override {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    return static_cast<uint32_t>(elapsed.count());
  }
  uint64_t ticks_ns() override {
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start);
    return static_cast<uint64_t>(elapsed.count());
  }
};

struct HeadlessScreen final : platform::Screen2D {
  void present_16(const uint16_t*, int, int, int, bool) override {}
};

bool ascii_iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const auto ca = static_cast<unsigned char>(a[i]);
    const auto cb = static_cast<unsigned char>(b[i]);
    const int la = (ca >= 'A' && ca <= 'Z') ? (ca - 'A' + 'a') : ca;
    const int lb = (cb >= 'A' && cb <= 'Z') ? (cb - 'A' + 'a') : cb;
    if (la != lb) return false;
  }
  return true;
}

bool path_component_equal(const std::filesystem::path& a, const std::filesystem::path& b) {
#if defined(_WIN32)
  const std::wstring wa = a.native();
  const std::wstring wb = b.native();
  if (wa.size() != wb.size()) return false;
  for (size_t i = 0; i < wa.size(); ++i) {
    if (std::towlower(static_cast<wint_t>(wa[i])) != std::towlower(static_cast<wint_t>(wb[i]))) {
      return false;
    }
  }
  return true;
#else
  return a == b;
#endif
}

bool has_nonempty_game_file(const std::filesystem::path& root,
                            std::initializer_list<const char*> components) {
  std::filesystem::path current = root;
  for (const char* part : components) {
    std::error_code ec;
    const std::filesystem::path direct = current / part;
    if (std::filesystem::exists(direct, ec) && !ec) {
      current = direct;
      continue;
    }
    bool found = false;
    for (std::filesystem::directory_iterator it(current, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (ascii_iequals(it->path().filename().u8string(), part)) {
        current = it->path();
        found = true;
        break;
      }
    }
    if (!found || ec) return false;
  }
  std::error_code ec;
  if (!std::filesystem::is_regular_file(current, ec) || ec) return false;
  const uintmax_t size = std::filesystem::file_size(current, ec);
  return !ec && size > 0;
}

bool is_same_or_inside(const std::filesystem::path& candidate,
                       const std::filesystem::path& root) {
  std::error_code ec;
  const std::filesystem::path candidate_canon = std::filesystem::weakly_canonical(candidate, ec);
  if (ec) return true;
  const std::filesystem::path root_canon = std::filesystem::weakly_canonical(root, ec);
  if (ec) return true;

  // Check every existing ancestor against root via filesystem::equivalent so
  // case aliases, junctions, symlinks, and 8.3 names cannot alias game_dir.
  for (std::filesystem::path cur = candidate_canon; !cur.empty();) {
    std::error_code exist_ec;
    if (std::filesystem::exists(cur, exist_ec) && !exist_ec) {
      std::error_code eq_ec;
      if (std::filesystem::equivalent(cur, root_canon, eq_ec) && !eq_ec) {
        return true;
      }
    }
    const std::filesystem::path parent = cur.parent_path();
    if (parent == cur) break;
    cur = parent;
  }

  auto root_it = root_canon.begin();
  auto cand_it = candidate_canon.begin();
  for (; root_it != root_canon.end(); ++root_it) {
    if (root_it->empty()) continue;
    while (cand_it != candidate_canon.end() && cand_it->empty()) ++cand_it;
    if (cand_it == candidate_canon.end()) return false;
    if (!path_component_equal(*root_it, *cand_it)) return false;
    ++cand_it;
  }
  return true;
}

bool positions_distinct(const float a[3], const float b[3]) {
  const float dx = a[0] - b[0];
  const float dy = a[1] - b[1];
  const float dz = a[2] - b[2];
  return (dx * dx + dy * dy + dz * dz) > 1e-4f;
}

// Free-for-all team/enemy masks so all mechs are independent opponents.
bool make_opponent_of_all(mech3::Mech* mech, uint32_t place) {
  const uint32_t team_bit = 1u << place;
  return mech3::mech_set_mask(mech, 0xc0, team_bit) && mech3::mech_set_mask(mech, 0xc4, team_bit) &&
         mech3::mech_set_mask(mech, 0xc8, ~team_bit);
}

std::string name_of_mech(uint32_t pilot_id) { return "pilot_" + std::to_string(pilot_id); }

// No two mechs share a place on the map or the object that steers them.
bool are_mechs_distinct(const std::vector<SpawnedPilot>& pilots) {
  for (size_t i = 0; i < pilots.size(); ++i) {
    if (pilots[i].mech == nullptr) continue;
    const mech3::MechControls* controls = mech3::mech_controls(pilots[i].mech);
    if (controls == nullptr) return false;
    for (size_t j = 0; j < i; ++j) {
      if (pilots[j].mech == nullptr) continue;
      const bool is_apart =
          positions_distinct(pilots[i].spawn_position.data(), pilots[j].spawn_position.data());
      if (!is_apart || controls == mech3::mech_controls(pilots[j].mech)) return false;
    }
  }
  return true;
}

bool valid_roster(const std::vector<uint32_t>& pilot_ids) {
  std::unordered_set<uint32_t> known_ids;
  for (uint32_t pilot_id : pilot_ids) {
    const bool is_empty_place = pilot_id == 0;
    if (!is_empty_place && !known_ids.insert(pilot_id).second) return false;
  }
  return pilot_ids.size() <= znet::kDedicatedPlaces && !known_ids.empty();
}

}  // namespace

struct RoundWorld::Impl {
  bool loaded = false;
  bool owns_active_slot = false;
  bool mounts_saved = false;
  bool app_installed = false;
  bool app_initialized = false;
  bool game_started = false;
  bool load_state_entered = false;

  zutl::Mounts saved_mounts;
  HeadlessWindow window;
  HeadlessAlert alert;
  HeadlessClock clock;
  HeadlessScreen screen;
  platform::SilentSoundOutput sound;
  mech3::MountFiles files;

  std::unique_ptr<mech3::GameEngine> engine;
  std::unique_ptr<mech3::Mech3App> app;
  std::unique_ptr<mech3::MultiplayerGame> multi_game;

  // MechControls::release() returns false, so RoundWorld owns and deletes each
  // controller after missions().cleanup(true) frees the mechs.
  std::vector<mech3::MechControls*> owned_controls;
  std::vector<SpawnedPilot> pilots;
  // Whose pilots have left, and whose mechs have not come to rest yet.
  std::array<bool, znet::kDedicatedPlaces> is_leaving = {};
  std::array<uint32_t, znet::kDedicatedPlaces> steps_leaving = {};
  // What each place's present mech is made of, and what its next one will be made of.
  std::array<detail::PreparedMech, znet::kDedicatedPlaces> mechs;
  std::array<detail::PreparedMech, znet::kDedicatedPlaces> next_mechs;
  znet::DedicatedMechRules mech_rules;
  mech3::ai::Region* arena = nullptr;  // the game's, for as long as the map is loaded
  std::string last_error;

  uint32_t steps_done = 0;
  double clock_at_load = 0.0;  // the game's clock in seconds
};

RoundWorld::RoundWorld() : impl_(std::make_unique<Impl>()) {}

RoundWorld::~RoundWorld() { unload(); }

WorldResult RoundWorld::load(const RoundWorldConfig& config) {
  impl_->last_error.clear();

  if (impl_->loaded || g_active_world != nullptr || mech3::app_if_any() != nullptr ||
      zsnd::state().open || zsnd::state().queue != nullptr) {
    impl_->last_error = "a dedicated round world or engine app is already active";
    return WorldResult::kAlreadyLoaded;
  }

  if (!valid_roster(config.pilot_ids)) {
    impl_->last_error = "roster must contain distinct pilot IDs, and not more than there are places";
    return WorldResult::kInvalidRoster;
  }

  std::error_code ec;
  if (config.game_dir.empty() || !std::filesystem::is_directory(config.game_dir, ec) || ec) {
    impl_->last_error = "game directory does not exist";
    return WorldResult::kInvalidGameDir;
  }

  if (config.scratch_dir.empty() || is_same_or_inside(config.scratch_dir, config.game_dir) ||
      is_same_or_inside(config.game_dir, config.scratch_dir)) {
    impl_->last_error = "scratch directory must be non-empty and disjoint from game_dir";
    return WorldResult::kInvalidScratchDir;
  }

  const mech3::StockMpMap& map = config.map->map;
  if (!has_nonempty_game_file(config.game_dir, {"Mech3Msg.dll"}) ||
      !has_nonempty_game_file(config.game_dir, {"zbd", "reader.zbd"}) ||
      !has_nonempty_game_file(config.game_dir, {"zbd", map.folder, "reader.zbd"}) ||
      !has_nonempty_game_file(config.game_dir, {"zbd", map.folder, map.reader_file})) {
    impl_->last_error =
        std::string("game directory is missing or has empty required content of ") + map.id;
    return WorldResult::kMissingContent;
  }

  std::filesystem::create_directories(config.scratch_dir, ec);
  if (ec) {
    impl_->last_error = "failed to create private scratch directory";
    return WorldResult::kInvalidScratchDir;
  }

  auto fail = [this](WorldResult result, std::string message) {
    unload();
    impl_->last_error = std::move(message);
    return result;
  };

  auto aborted = [this]() {
    return impl_->alert.aborted || !impl_->alert.last_message.empty();
  };

  g_active_world = this;
  impl_->owns_active_slot = true;
  impl_->saved_mounts = zutl::mounts();
  impl_->mounts_saved = true;
  impl_->alert.reset();

  zutl::mounts() = zutl::Mounts{};
  zutl::mount(config.game_dir.u8string());
  zutl::set_write_dir(config.scratch_dir.u8string());

  mech3::reset_states();
  mech3::missions() = mech3::Missions{};
  mech3::mech_types_forget();
  mech3::player_controls_instance() = nullptr;
  mech3::options() = mech3::Options{};
  detail::reset_mech_globals_and_hooks();

  mech3::Platform platform;
  platform.window = &impl_->window;
  platform.alert = &impl_->alert;
  platform.clock = &impl_->clock;
  platform.movie_clock = &impl_->clock;
  platform.screen = &impl_->screen;
  platform.sound = &impl_->sound;
  platform.files = &impl_->files;

  // The native shutdown frees the queue but leaves the initialized flag set.
  // Start a closed sound system as a fresh process would.
  zsnd::state() = zsnd::State{};
  impl_->engine = std::make_unique<mech3::GameEngine>(platform, "mech3.exe -nofmv");
  impl_->engine->quiet = true;
  impl_->engine->may_ask = false;

  impl_->app = std::make_unique<mech3::Mech3App>(impl_->engine.get());
  mech3::set_app(impl_->app.get());
  impl_->app_installed = true;

  if (aborted()) {
    return fail(WorldResult::kEngineInitFailed,
                "engine aborted during startup: " + impl_->alert.last_message);
  }

  // init_instance calls start_game and owns rollback if startup fails.
  impl_->app_initialized = impl_->app->init_instance();
  impl_->game_started = impl_->app_initialized;
  if (!impl_->app_initialized || aborted() || !zsnd::state().queue) {
    return fail(WorldResult::kEngineInitFailed,
                aborted() ? "Mech3App::init_instance aborted: " + impl_->alert.last_message
                          : "Mech3App::init_instance failed");
  }

  impl_->multi_game = std::make_unique<mech3::MultiplayerGame>(nullptr);
  impl_->multi_game->x70 = 0x7fffffff;  // Unlimited kills, as in the stock lobby.

  mech3::GameEngine::Launch launch;
  launch.index = map.folder_index;
  launch.number = map.map_number;
  launch.type = 3;  // multiplayer stock free-for-all
  launch.multi = impl_->multi_game.get();
  launch.auto_launch = false;
  impl_->engine->set_launch(launch);

  impl_->load_state_entered = mech3::states().load.enter();
  if (!impl_->load_state_entered || aborted()) {
    return fail(WorldResult::kMissionLoadFailed,
                aborted() ? "LoadState::enter aborted: " + impl_->alert.last_message
                          : "LoadState::enter failed");
  }

  // Runs GameEngine::missions_start synchronously without entering App::run.
  mech3::states().load.update();
  mech3::states().load.leave();
  impl_->load_state_entered = false;

  if (aborted() || mech3::missions().failed || !mech3::missions().loaded) {
    return fail(WorldResult::kMissionLoadFailed,
                std::string(map.id) + (aborted() ? " load aborted: " + impl_->alert.last_message
                                                 : std::string(" load failed")));
  }

  if (!detail::verify_no_local_player_mech() || mech3::program_net_running()) {
    return fail(WorldResult::kInvariantViolation,
                "unexpected local player mech or active network wire after load");
  }

  // Who leaves it is destroyed. The original finds it through the map's scripts
  // (objectives.zrd's mp1 and the player's orders in aiv.zrd), which know only one
  // player and do not run here.
  impl_->arena = mech3::ai::region_find(config.map->outer_region);
  if (impl_->arena == nullptr) {
    return fail(WorldResult::kMissingContent, "the arena has no boundary");
  }

  if (config.wishes) impl_->mech_rules = config.wishes->rules;
  impl_->pilots.resize(znet::kDedicatedPlaces);
  int32_t mechs_spawned = 0;
  for (size_t place = 0; place < config.pilot_ids.size(); ++place) {
    if (config.pilot_ids[place] == 0) continue;
    detail::PreparedMech& mech = impl_->next_mechs[place];
    const bool is_prepared =
        config.wishes
            ? detail::prepare_chosen_mech(config.wishes->choices[place], impl_->mech_rules, &mech)
            : detail::prepare_stock_mech(config.stock_mechs[place], &mech);
    if (!is_prepared) return fail(WorldResult::kInvalidMechData, "the game has no such mech");

    float position[3] = {};
    float yaw = 0;
    const std::string start_point = "remote_" + std::to_string(place);
    if (!detail::read_stock_spawn_point(start_point.c_str(), position, &yaw)) {
      return fail(WorldResult::kSpawnPointMissing, "failed to resolve stock spawn point");
    }
    impl_->pilots[place].pilot_id = config.pilot_ids[place];
    const WorldResult spawned = spawn_mech(place, position, yaw);
    if (spawned != WorldResult::kOk) return fail(spawned, impl_->last_error);

    ++mechs_spawned;
    if (mechs_spawned == 1 && config.after_first_spawn_hook && !config.after_first_spawn_hook()) {
      return fail(WorldResult::kMechSpawnFailed, "aborted after first spawn by test hook");
    }
  }

  if (aborted() || !are_mechs_distinct(impl_->pilots) || !detail::verify_no_local_player_mech() ||
      mech3::program_net_running() || mech3::mechs_alive() != mechs_spawned) {
    return fail(WorldResult::kInvariantViolation,
                aborted() ? "engine aborted during mech spawn: " + impl_->alert.last_message
                          : "post-spawn dedicated world invariants failed");
  }

  std::array<mech3::Mech*, znet::kDedicatedPlaces> mechs = {};
  for (size_t place = 0; place < mechs.size(); ++place) mechs[place] = impl_->pilots[place].mech;
  detail::begin_weapons(mechs);
  impl_->steps_done = 0;
  impl_->clock_at_load = ztimer::state().total_scaled;
  impl_->loaded = true;
  return WorldResult::kOk;
}

// Makes the place's first mech, of what is in next_mechs.
WorldResult RoundWorld::spawn_mech(size_t place, const float position[3], float yaw) {
  SpawnedPilot& pilot = impl_->pilots[place];
  detail::PreparedMech& prepared = impl_->mechs[place];
  prepared = impl_->next_mechs[place];
  const std::string name = name_of_mech(pilot.pilot_id);
  const detail::SpawnOutcome spawned =
      detail::spawn_local_mech(prepared, name.c_str(), position, yaw);
  if (spawned.controls != nullptr) impl_->owned_controls.push_back(spawned.controls);
  if (!spawned.ok || spawned.mech == nullptr) {
    impl_->last_error = "failed to spawn local colliding mech";
    return WorldResult::kMechSpawnFailed;
  }
  if (!make_opponent_of_all(spawned.mech, static_cast<uint32_t>(place))) {
    impl_->last_error = "failed to assign FFA opponent masks";
    return WorldResult::kInvariantViolation;
  }
  float actual[3] = {};
  const bool is_in_the_world = mech3::mech_world_position(spawned.mech, actual) &&
                               std::isfinite(actual[0]) && std::isfinite(actual[1]) &&
                               std::isfinite(actual[2]);
  if (!is_in_the_world) {
    impl_->last_error = "spawned mech has invalid world coordinates";
    return WorldResult::kInvariantViolation;
  }
  pilot.loadout = prepared.loadout;
  pilot.is_own_choice = prepared.is_own_choice;
  pilot.spawn_position = {actual[0], actual[1], actual[2]};
  pilot.spawn_yaw = yaw;
  pilot.mech = spawned.mech;
  return WorldResult::kOk;
}

void RoundWorld::unload() {
  if (!impl_) return;

  if (impl_->load_state_entered) {
    mech3::states().load.leave();
    impl_->load_state_entered = false;
  }

  if (impl_->loaded) detail::end_weapons();
  if (impl_->game_started) {
    mech3::missions().cleanup(true);
  }

  impl_->pilots.clear();
  for (mech3::MechControls* controls : impl_->owned_controls) {
    delete controls;
  }
  impl_->owned_controls.clear();
  impl_->mechs = {};
  impl_->next_mechs = {};
  impl_->is_leaving = {};
  impl_->mech_rules = {};

  if (impl_->game_started) {
    impl_->app->stop_game();
    impl_->game_started = false;
  }

  if (impl_->app_initialized) {
    impl_->app->exit_instance();
    impl_->app_initialized = false;
  }

  if (impl_->app_installed) {
    mech3::set_app(nullptr);
    impl_->app_installed = false;
  }

  if (impl_->engine) {
    // The desktop destructor also saves the player's options. Release only
    // the headless services here, while their engine and mounts still exist.
    if (zsnd::hooks().output == &impl_->sound) {
      if (zsnd::state().queue || zsnd::state().open) impl_->engine->sound_shutdown();
      zsnd::hooks() = zsnd::Hooks{};
      zsnd::state() = zsnd::State{};
    }
    impl_->engine->input_maps_free();
    impl_->engine->reader_shutdown();
    impl_->engine->settings_free();
    // These subsystems keep independent copies of the engine callbacks.
    mech3::wire_vehicles(nullptr);
    mech3::wire_turrets(nullptr);
  }
  impl_->app.reset();
  impl_->engine.reset();
  impl_->multi_game.reset();

  if (impl_->owns_active_slot) {
    mech3::wire_mission_hooks(nullptr);
    mech3::wire_mech_build(nullptr);
    detail::reset_mech_globals_and_hooks();
    mech3::reset_states();
    mech3::missions() = mech3::Missions{};
    mech3::mech_types_forget();
    mech3::player_controls_instance() = nullptr;
    mech3::options() = mech3::Options{};
  }

  if (impl_->mounts_saved) {
    zutl::mounts() = impl_->saved_mounts;
    impl_->mounts_saved = false;
  }

  impl_->loaded = false;
  if (impl_->owns_active_slot) {
    if (g_active_world == this) g_active_world = nullptr;
    impl_->owns_active_slot = false;
  }
}

bool RoundWorld::is_loaded() const { return impl_ && impl_->loaded; }

const std::vector<SpawnedPilot>& RoundWorld::pilots() const { return impl_->pilots; }

// The headless part of the game's own fixed step (CoreState::run_fixed_steps).
// Left out are the player's input, camera, HUD and mission scripts.
void RoundWorld::step(
    const std::array<znet::DedicatedControls, znet::kDedicatedPlaces>& controls) {
  if (!is_loaded()) return;
  for (size_t i = 0; i < controls.size(); ++i) {
    if (impl_->pilots[i].mech == nullptr) continue;
    detail::apply_controls(impl_->pilots[i].mech, controls[i]);
    detail::apply_weapon_controls(i, controls[i]);
  }

  ++impl_->steps_done;
  constexpr float kStepSeconds = 1.0f / static_cast<float>(znet::kDedicatedStepsPerSecond);
  // Counted, not added up: a float would lose the small steps in a long round.
  const double seconds = static_cast<double>(impl_->steps_done) / znet::kDedicatedStepsPerSecond;
  const float clock = static_cast<float>(impl_->clock_at_load + seconds);
  ztimer::State& timer = ztimer::state();
  timer.dt = timer.raw_dt = kStepSeconds;
  timer.total_scaled = timer.total_raw = clock;
  mech3::sync_frame_step(kStepSeconds, clock);

  ++zcls::frames().step;
  impl_->engine->lists_update();
  // Mechs keep a distance to those that their sensors have found near them.
  impl_->engine->sensors_update();
  // From Missions::update, which is otherwise about objectives and voices. The mechs
  // time their shutdowns, warnings and missile volleys by it.
  mech3::missions().time = static_cast<float>(seconds);
  mech3::mech_set_game_time(mech3::missions().time);
  for (const SpawnedPilot& pilot : impl_->pilots) {
    if (pilot.pilot_id == 0) continue;
    float position[3] = {};
    const bool is_known = mech3::mech_world_position(pilot.mech, position);
    if (is_known && !impl_->arena->inside(position)) detail::destroy_mech(pilot.mech);
  }
  zcls::interp::settle_world_caches();
  detail::finish_weapon_step();
  for (size_t place = 0; place < impl_->pilots.size(); ++place) {
    if (!impl_->is_leaving[place]) continue;
    // Some wrecks never come to rest (RoundRules::kMostStepsUntilRespawn).
    const bool has_waited_long =
        ++impl_->steps_leaving[place] >= RoundRules::kMostStepsUntilRespawn;
    if (!is_wreck_at_rest(place) && !has_waited_long) continue;
    // Else the empty place could keep a mech that stands in the others' way, unseen.
    detail::destroy_mech(impl_->pilots[place].mech);
    impl_->is_leaving[place] = false;
    impl_->pilots[place].pilot_id = 0;
  }
}

znet::DedicatedWorldState RoundWorld::state() const {
  znet::DedicatedWorldState state;
  if (!is_loaded()) return state;
  state.step = impl_->steps_done;
  for (size_t i = 0; i < state.mechs.size(); ++i) {
    const SpawnedPilot& pilot = impl_->pilots[i];
    if (pilot.pilot_id == 0) continue;
    state.mechs[i] = detail::read_mech_state(*pilot.mech);
    state.mechs[i].pilot_id = pilot.pilot_id;
    mech3::mech_world_position(pilot.mech, state.mechs[i].position.data());
    detail::read_weapons_and_damage(i, &state.mechs[i], &state.cockpits[i]);
  }
  return state;
}

void RoundWorld::set_pilot(size_t place, uint32_t pilot_id) {
  if (!is_loaded() || place >= impl_->pilots.size()) return;
  if (impl_->pilots[place].mech == nullptr) return;
  impl_->pilots[place].pilot_id = pilot_id;
  detail::forget_pilot_presses(place);
}

bool RoundWorld::respawn(size_t place) {
  if (!is_loaded() || place >= impl_->pilots.size()) return false;
  SpawnedPilot& pilot = impl_->pilots[place];
  if (pilot.mech == nullptr || pilot.pilot_id == 0) return false;
  float position[3] = {};
  return detail::find_respawn_place(detail::standing_opponents_of(place),
                                    static_cast<int32_t>(place), position, &pilot.spawn_yaw) &&
         remake_mech(place, position);
}

void RoundWorld::remove_pilot(size_t place) {
  if (!is_loaded() || place >= impl_->pilots.size()) return;
  if (impl_->pilots[place].pilot_id == 0) return;
  impl_->is_leaving[place] = true;
  impl_->steps_leaving[place] = 0;
  detail::forget_pilot_presses(place);
  detail::take_out(place);
}

bool RoundWorld::set_new_pilot(size_t place, uint32_t pilot_id,
                               const std::optional<znet::DedicatedLoadout>& choice,
                               bool is_round_begun) {
  if (!is_loaded() || place >= impl_->pilots.size()) return false;
  SpawnedPilot& pilot = impl_->pilots[place];
  if (!detail::prepare_chosen_mech(choice, impl_->mech_rules, &impl_->next_mechs[place])) {
    return false;
  }
  const bool is_empty_place = pilot.pilot_id == 0;
  pilot.pilot_id = pilot_id;
  pilot.loadout = impl_->next_mechs[place].loadout;
  pilot.is_own_choice = impl_->next_mechs[place].is_own_choice;
  impl_->is_leaving[place] = false;

  if (pilot.mech == nullptr) {
    float position[3] = {};
    float yaw = 0;
    const bool is_made =
        detail::find_respawn_place(detail::standing_opponents_of(place),
                                   static_cast<int32_t>(place), position, &yaw) &&
        spawn_mech(place, position, yaw) == WorldResult::kOk;
    if (is_made) detail::add_mech(place, pilot.mech);
    return is_made;
  }
  detail::forget_pilot_presses(place);
  // The wreck of the place's last pilot has been at rest for an unknown time, and its
  // last effects must be over (RoundRules::kStepsUntilRespawn). The rules wait for that.
  if (is_round_begun) {
    if (!is_empty_place) detail::take_out(place);
    return true;
  }
  const std::array<float, 3> spawn_position = pilot.spawn_position;
  return remake_mech(place, spawn_position.data());
}

bool RoundWorld::remake_mech(size_t place, const float position[3]) {
  SpawnedPilot& pilot = impl_->pilots[place];
  const std::string name = name_of_mech(pilot.pilot_id);
  const bool is_made =
      detail::remake_local_mech(pilot.mech, impl_->next_mechs[place], name.c_str(), position,
                                pilot.spawn_yaw) &&
      make_opponent_of_all(pilot.mech, static_cast<uint32_t>(place)) &&
      mech3::mech_world_position(pilot.mech, pilot.spawn_position.data());
  // Not sooner: the old mech needed what it was made of until now.
  impl_->mechs[place] = impl_->next_mechs[place];
  detail::begin_new_life(place);
  return is_made;
}

bool RoundWorld::is_wreck_at_rest(size_t place) const {
  return is_loaded() && place < impl_->pilots.size() && impl_->pilots[place].mech != nullptr &&
         detail::is_wreck_at_rest(*impl_->pilots[place].mech);
}

const std::vector<znet::DedicatedCrater>& RoundWorld::craters() const {
  return detail::craters_made();
}

const std::string& RoundWorld::last_error() const { return impl_->last_error; }

}  // namespace mw3server
