#include "mech3/photo_mode.h"

#include <optional>

#include "gamez/zclass/cls_data.h"
#include "gamez/zsound/zsnd_cd.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/app.h"
#include "mech3/app_engine.h"
#include "mech3/app_mech.h"
#include "mech3/app_states.h"
#include "mech3/app_view.h"
#include "mech3/fixed_step.h"
#include "mech3/player_view.h"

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
    Handle sounds = 0;
    Handle groups = 0;
    int cd_mode = zsnd_cd::Stopped;
    bool cd_paused = false;
    bool sounds_stopped = false;
};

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
    return true;
}

void PhotoMode::hold_clock() {
    ztimer::State &timer = ztimer::state();
    // Match zTimer's seconds conversion, but do not call update(): it consumes
    // the one-frame scale and advances totals even when its result is discarded.
    const double wall_seconds =
        static_cast<double>(ztimer::ticks_ms()) * static_cast<double>(0.001f);
    timer.prev_s = timer.now_s = static_cast<float>(wall_seconds);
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
    restore_view();
    release_audio(true);
    state_ = State::kResumeTransition;
    resume_sampled_ = false;
    // Rebase immediately as well as on the transition timer pass: no interval
    // between the last frozen update and this exit belongs to simulation time.
    hold_clock();
}

void PhotoMode::teardown() {
    if (!snapshot_)
        return;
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

} // namespace mech3
