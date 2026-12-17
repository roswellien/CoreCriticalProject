#include "mech3/photo_mode.h"

#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <optional>

#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/interp.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zsound/zsnd_cd.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/app.h"
#include "mech3/app_engine.h"
#include "mech3/app_mech.h"
#include "mech3/app_states.h"
#include "mech3/app_view.h"
#include "mech3/fixed_step.h"
#include "mech3/player_view.h"
#include "mech3/entity_classes.h"
#include "mech3/sensors.h"
#include "mech3/pilot.h"
#include "mech3/options.h"
#include "gamez/zclass/camera.h"

namespace mech3 {

// Ours (#781): pointers in the view and camera are borrowed until mission
// retirement. Value copies preserve mode, target, smoothing and camera data
// without invoking gameplay camera switching or changing reference counts.
struct PhotoMode::Snapshot {
    ztimer::State timer;
    uint32_t step = 0;
    float alpha = 0;
    float step_total_scaled = 0;
    float step_total_raw = 0;
    float elapsed = 0;
    PlayerView *view = nullptr;
    std::optional<PlayerView> view_state;
    zcls::Node *camera = nullptr;
    std::optional<zcls::Camera> camera_state;
    photo::Pose entry_pose;
    photo::Pose draw_pose;
    bool has_custom_pose = false;
    float draw_aspect = 0.0f;
    float entry_fov_h_rad = 0.0f;
    float entry_fov_v_rad = 0.0f;
    bool has_entry_fov = false;
    bool hud_shown = true;
    Handle sounds = 0;
    Handle groups = 0;
    int cd_mode = zsnd_cd::Stopped;
    bool cd_paused = false;
    bool sounds_stopped = false;
};

// Ours (#781): evaluate live facts on each entry/capture, never cached menu state.
bool photo_eligible(const PhotoEligibility &facts) {
    const bool single_player_kind = facts.game_type == kCampaign ||
        facts.game_type == kInstantAction || facts.game_type == kTraining;
    return facts.core_state && facts.mission && facts.player && facts.view && facts.camera &&
        single_player_kind && !facts.multiplayer && !facts.network_active &&
        !facts.session_open && !facts.excluded_launch;
}

bool photo_mission_eligible(GameEngine &engine) {
    const auto *running = app_if_any();
    PhotoEligibility facts;
    facts.core_state = running && running->current() == &states().core;
    if (!facts.core_state) return false;
    facts.mission = running->mission_started_ != 0;
    facts.player = mission_player_mech() != nullptr;
    facts.view = program_view() != nullptr;
    const auto *camera = static_cast<const zcls::Node *>(engine.object_of(engine.mission_camera()));
    facts.camera = camera && camera->data && camera->cls() == 1;
    facts.game_type = mission_game_type();
    facts.multiplayer = options().multiplayer || engine.photo_network_on();
    facts.network_active = znet::active();
    facts.session_open = znet::session().open;
    return photo_eligible(facts);
}

std::vector<PhotoTarget> photo_targets(GameEngine &engine) {
    // Centroid queries may rebuild node caches. Borrow the displayed transforms and
    // restore those caches and pending updates just as for the frozen world draw.
    zcls::interp::PhotoDrawScope scope(states().core.photo_mode.entry_alpha());
    return photo_target_snapshot(engine, engine.handle_of(mission_player_mech()), ai::entity_list());
}

std::vector<PhotoTarget> photo_target_snapshot(GameEngine &engine, uint32_t player,
                                              const std::vector<uint32_t> &objects) {
    std::vector<PhotoTarget> targets;
    std::vector<Handle> seen;
    const auto append = [&](Handle object) {
        if (!object || !engine.object_of(object) ||
            std::find(seen.begin(), seen.end(), object) != seen.end() || entity_hidden(object)) return;
        const auto kind = entity_facts().class_of(object);
        if (kind == EntityClass::none) return;
        PhotoTarget target;
        // entity_centre returns the ground position for mechs and vehicles. The
        // existing centroid query frames their body instead of their feet.
        entity_facts().target_centre(object, target.position.centre);
        for (float coordinate : target.position.centre) if (!std::isfinite(coordinate)) return;
        const char *name = entity_name(object);
        target.name = name && *name ? name : "Mission object";
        if (target.name.size() > 160) target.name.resize(160);
        seen.push_back(object);
        targets.push_back(std::move(target));
    };
    append(player);
    for (int group = 0; group < 3; ++group) {
        for (Handle object : objects) {
            const auto kind = entity_facts().class_of(object);
            const bool mech = kind == EntityClass::mech || kind == EntityClass::net_mech;
            const bool vehicle = kind == EntityClass::vehicle || kind == EntityClass::vehicle_base;
            if ((group == 0 && mech) || (group == 1 && vehicle) ||
                (group == 2 && !mech && !vehicle)) append(object);
        }
    }
    return targets;
}

PhotoMode::PhotoMode() = default;
PhotoMode::~PhotoMode() { teardown(); }

bool PhotoMode::enter(GameEngine &engine, CoreState &mission) {
    if (state_ != State::kInactive || engine.photo_mode_ || &mission.photo_mode != this)
        return false;
    // Allocate/copy before acquiring sound ownership, so allocation failure
    // cannot strand stopped voices or a detached group list.
    auto saved = std::make_unique<Snapshot>();
    saved->timer = ztimer::state();
    saved->step = zcls::frames().step;
    saved->alpha = mission_fixed_step().alpha();
    saved->step_total_scaled = mission.step_total_scaled_;
    saved->step_total_raw = mission.step_total_raw_;
    saved->elapsed = mission.elapsed_;
    saved->view = program_view();
    if (saved->view)
        saved->view_state = *saved->view;
    saved->camera = static_cast<zcls::Node *>(engine.object_of(engine.mission_camera()));
    if (saved->camera && saved->camera->data && saved->camera->cls() == 1) {
        saved->camera_state = *static_cast<zcls::Camera *>(saved->camera->data);
        // Capture the displayed (interpolated) entry camera pose at entry_alpha
        // inside a strictly restoring photo draw scope so simulation state stays untouched.
        zcls::interp::PhotoDrawScope displayed_scope(saved->alpha);
        const auto *displayed = static_cast<const zcls::Camera *>(saved->camera->data);
        constexpr float kPi = 3.14159265358979323846f;
        constexpr float kRadiansToDegrees = 180.0f / kPi;
        const uint32_t camera_flags = displayed->get<uint32_t>(0x10);
        // Ours (#781): cockpit shutdown/fall cameras are torso-local. Resolve their
        // displayed ancestry inside the restoring scope before publishing a world pose.
        const bool parented_pose = saved->camera->parent_count() > 0 &&
            saved->camera->parents[0] && saved->camera->parents[0]->cls() != 2;
        if (parented_pose || (camera_flags & 2u)) {
            zmth::Mat34 matrix_slot;
            zmth::push(&matrix_slot);
            zcls::camera_update(saved->camera);
            zmth::pop();
            saved->entry_pose.eye[0] = displayed->get<float>(0x2c);
            saved->entry_pose.eye[1] = displayed->get<float>(0x30);
            saved->entry_pose.eye[2] = displayed->get<float>(0x34);
            float euler[3] = {};
            zmth::Mat34 matrix;
            std::memcpy(matrix.m, displayed->raw + 0x44, sizeof matrix.m);
            zmth::matrix_to_euler(matrix, euler);
            saved->entry_pose.pitch = -euler[0];
            saved->entry_pose.yaw = euler[1] - kPi;
            saved->entry_pose.roll = euler[2];
        } else {
            saved->entry_pose.eye[0] = displayed->get<float>(0x14);
            saved->entry_pose.eye[1] = displayed->get<float>(0x18);
            saved->entry_pose.eye[2] = displayed->get<float>(0x1c);
            saved->entry_pose.pitch = -displayed->get<float>(0x20);
            saved->entry_pose.yaw = displayed->get<float>(0x24) - kPi;
            saved->entry_pose.roll = displayed->get<float>(0x28);
        }
        const float horizontal_fov_radians = displayed->get<float>(0xe8);
        const float vertical_fov_radians = displayed->get<float>(0xec);
        if (std::isfinite(horizontal_fov_radians) && std::isfinite(vertical_fov_radians) &&
            horizontal_fov_radians > 0.0f && vertical_fov_radians > 0.0f) {
            saved->entry_fov_h_rad = horizontal_fov_radians;
            saved->entry_fov_v_rad = vertical_fov_radians;
            saved->has_entry_fov = true;
            saved->entry_pose.vertical_fov_degrees = vertical_fov_radians * kRadiansToDegrees;
        }
        saved->draw_pose = saved->entry_pose;
    }
    saved->cd_mode = zsnd_cd::state().mode;
    engine_ = &engine;
    mission_ = &mission;
    snapshot_ = std::move(saved);
    try {
        snapshot_->sounds = engine.sound_listener();
        if (!snapshot_->sounds) {
            detach();
            return false;
        }
        // A backend exception may follow a partial stop; rollback must then give
        // the acquired snapshot back as well as releasing its ownership.
        snapshot_->sounds_stopped = true;
        engine.sound_stop_all(snapshot_->sounds);
        snapshot_->groups = engine.sound_take_playing();
        // A null list is valid: zSound has no playing groups to detach.
        if (snapshot_->cd_mode >= zsnd_cd::Once) {
            snapshot_->cd_paused = zsnd_cd::pause();
            if (!snapshot_->cd_paused) {
                release_audio(true);
                detach();
                return false;
            }
        }
    } catch (...) {
        release_audio(true);
        detach();
        return false;
    }
    engine.photo_mode_ = this;
    state_ = State::kFrozen;
    hold_clock();
    std::printf("mw3: photo enter step=%u total_scaled=%.9g total_raw=%.9g\n", snapshot_->step,
                snapshot_->timer.total_scaled, snapshot_->timer.total_raw);
    return true;
}

void PhotoMode::hold_clock() {
    ztimer::State &timer = ztimer::state();
    // Match zTimer's seconds conversion, but do not call update(): it consumes
    // the one-frame scale and advances totals even when its result is discarded.
    const double wall_seconds =
        static_cast<double>(ztimer::ticks_ms()) * static_cast<double>(0.001f);
    timer.prev_s = timer.now_s = static_cast<float>(wall_seconds);
    // Ours (#766): the nanosecond count too, or the first frame after photo mode would feed
    // the fixed step the whole time it was held (capped, three steps at once).
    ztimer::rebase_ns();
    timer.total_scaled = snapshot_->timer.total_scaled;
    timer.total_raw = snapshot_->timer.total_raw;
    timer.dt = timer.raw_dt = 0;
    timer.scale = snapshot_->timer.scale;
    timer.max_dt = snapshot_->timer.max_dt;
    timer.clamp_enabled = snapshot_->timer.clamp_enabled;
    sync_frame_step(0, timer.total_scaled);
}

bool PhotoMode::update_clock() {
    if (state_ == State::kInactive)
        return false;
    if (state_ == State::kResumeTransition) {
        const Mech3App *running = app_if_any();
        const bool application_active = !running || running->active();
        if (application_active && resume_sampled_) {
            detach();
            return false;
        }
        // Inactive message-pump passes must not consume the transition. The
        // first active pass still publishes zero, even after a long focus absence.
        resume_sampled_ = application_active;
    }
    hold_clock();
    return true;
}

void PhotoMode::restore_view() {
    if (snapshot_->view_state && program_view() == snapshot_->view) {
        *snapshot_->view = *snapshot_->view_state;
    }
    const auto *current_camera =
        static_cast<zcls::Node *>(engine_->object_of(engine_->mission_camera()));
    if (snapshot_->camera_state && current_camera == snapshot_->camera && current_camera->data &&
        current_camera->cls() == 1) {
        *static_cast<zcls::Camera *>(current_camera->data) = *snapshot_->camera_state;
    }
    mission_->step_total_scaled_ = snapshot_->step_total_scaled;
    mission_->step_total_raw_ = snapshot_->step_total_raw;
    mission_->elapsed_ = snapshot_->elapsed;
    zcls::frames().step = snapshot_->step;
    // The fixed-step accumulator and interpolation records were never touched;
    // restarting either here would lose the displayed entry blend and remainder.
}

void PhotoMode::release_audio(bool resume) {
    if (snapshot_->sounds) {
        if (resume && snapshot_->sounds_stopped)
            engine_->sound_resume_all(snapshot_->sounds);
        engine_->sound_release_all(snapshot_->sounds);
        snapshot_->sounds = 0;
    }
    if (snapshot_->groups) {
        if (resume)
            engine_->sound_restore_playing(snapshot_->groups);
        else
            engine_->sound_free_playing(snapshot_->groups);
        snapshot_->groups = 0;
    }
    if (snapshot_->cd_paused) {
        if (resume)
            zsnd_cd::resume(snapshot_->cd_mode);
        snapshot_->cd_paused = false;
    }
}

void PhotoMode::exit() {
    if (state_ != State::kFrozen)
        return;
    std::printf("mw3: photo leave step=%u total_scaled=%.9g total_raw=%.9g\n", zcls::frames().step,
                ztimer::state().total_scaled, ztimer::state().total_raw);
    restore_view();
    release_audio(true);
    if (snapshot_) {
        snapshot_->draw_pose = snapshot_->entry_pose;
        snapshot_->has_custom_pose = false;
        snapshot_->draw_aspect = 0.0f;
        snapshot_->hud_shown = true;
    }
    state_ = State::kResumeTransition;
    resume_sampled_ = false;
    // Rebase immediately as well as on the transition timer pass: no interval
    // between the last frozen update and this exit belongs to simulation time.
    hold_clock();
}

void PhotoMode::teardown() {
    if (!snapshot_)
        return;
    if (state_ == State::kFrozen)
        std::printf("mw3: photo leave step=%u total_scaled=%.9g total_raw=%.9g\n", zcls::frames().step,
                    ztimer::state().total_scaled, ztimer::state().total_raw);
    // Retirement happens before resources go away; replaying voices or music
    // now would start sounds whose mission is being destroyed.
    restore_view();
    hold_clock();
    release_audio(false);
    detach();
}

void PhotoMode::detach() {
    if (engine_ && engine_->photo_mode_ == this)
        engine_->photo_mode_ = nullptr;
    snapshot_.reset();
    engine_ = nullptr;
    mission_ = nullptr;
    state_ = State::kInactive;
    resume_sampled_ = false;
}

float PhotoMode::entry_alpha() const { return snapshot_ ? snapshot_->alpha : 0; }
uint32_t PhotoMode::entry_step() const { return snapshot_ ? snapshot_->step : 0; }

photo::Pose PhotoMode::entry_pose() const {
    return snapshot_ ? snapshot_->entry_pose : photo::Pose{};
}

photo::Pose PhotoMode::pose() const { return snapshot_ ? snapshot_->draw_pose : photo::Pose{}; }

void PhotoMode::set_pose(const photo::Pose &pose, float aspect) {
    if (!snapshot_)
        return;
    snapshot_->draw_pose = pose;
    snapshot_->draw_aspect = aspect;
    snapshot_->has_custom_pose = true;
}

bool PhotoMode::has_custom_pose() const { return snapshot_ && snapshot_->has_custom_pose; }

float PhotoMode::draw_aspect() const { return snapshot_ ? snapshot_->draw_aspect : 0.0f; }

bool PhotoMode::entry_fov_radians(float *horizontal_radians, float *vertical_radians) const {
    if (!snapshot_ || !snapshot_->has_entry_fov)
        return false;
    if (horizontal_radians)
        *horizontal_radians = snapshot_->entry_fov_h_rad;
    if (vertical_radians)
        *vertical_radians = snapshot_->entry_fov_v_rad;
    return true;
}

bool PhotoMode::hud_shown() const { return snapshot_ ? snapshot_->hud_shown : true; }

void PhotoMode::set_hud_shown(bool shown) {
    if (snapshot_)
        snapshot_->hud_shown = shown;
}

bool PhotoMode::toggle_hud_shown() {
    if (!snapshot_)
        return true;
    snapshot_->hud_shown = !snapshot_->hud_shown;
    return snapshot_->hud_shown;
}

} // namespace mech3
