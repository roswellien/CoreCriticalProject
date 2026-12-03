#include <cmath>
#include <cstring>
#include <list>
#include <stdexcept>
#include <string>
#include <vector>

#include "check.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zsound/zsnd.h"
#include "gamez/zsound/zsnd_cd.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/app.h"
#include "mech3/app_engine.h"
#include "mech3/app_mech.h"
#include "mech3/app_states.h"
#include "mech3/app_view.h"
#include "mech3/fixed_step.h"
#include "mech3/player_view.h"

// Ours (#781): exercise the real lifecycle/timer and sound ownership with an
// explicitly advanced wall clock. No frontend, original media or sleep is used.
namespace {
bool near(float actual, float expected) { return std::fabs(actual - expected) < 0.00001f; }

struct FakeClock : platform::Clock {
    uint32_t milliseconds = 1000;
    uint32_t samples = 0;
    uint32_t ticks_ms() override {
        ++samples;
        return milliseconds;
    }
};

struct RecordingMusic : platform::MusicOutput {
    int pauses = 0;
    int resumes = 0;
    int plays = 0;
    int stops = 0;
    bool play(const std::string &) override {
        ++plays;
        return true;
    }
    void stop() override { ++stops; }
    void pause() override { ++pauses; }
    void resume() override { ++resumes; }
    void set_volume(uint16_t, uint16_t) override {}
};

struct RecordingEngine : mech3::GameEngine {
    std::vector<std::string> calls;
    bool fail_snapshot = false;
    bool fail_after_stop = false;
    bool fail_after_groups = false;
    mech3::Handle snapshot_handle = 0;
    mech3::Handle groups_handle = 0;

    explicit RecordingEngine(const mech3::Platform &platform) : GameEngine(platform, "") {
        quiet = true;
    }
    // Mech3App's constructor requests these unrelated startup imports. The
    // fixture supplies neither original messages nor scripts; returning absent
    // handles keeps these lifecycle tests asset-free without replacing the
    // real timer, sound snapshot, group ownership or CD implementations.
    uint32_t message_dll_load(const char *) override { return 0; }
    mech3::Handle script_new() override { return 0; }
    mech3::Handle sound_listener() override {
        calls.emplace_back("snapshot");
        if (fail_snapshot)
            return 0;
        snapshot_handle = GameEngine::sound_listener();
        return snapshot_handle;
    }
    void sound_stop_all(mech3::Handle sounds) override {
        calls.emplace_back("stop");
        GameEngine::sound_stop_all(sounds);
        if (fail_after_stop)
            throw std::runtime_error("partial sound stop");
    }
    mech3::Handle sound_take_playing() override {
        calls.emplace_back("take");
        if (fail_after_groups)
            throw std::runtime_error("group acquisition failed");
        groups_handle = GameEngine::sound_take_playing();
        return groups_handle;
    }
    void sound_resume_all(mech3::Handle sounds) override {
        calls.emplace_back("resume");
        GameEngine::sound_resume_all(sounds);
    }
    void sound_release_all(mech3::Handle sounds) override {
        calls.emplace_back("release");
        GameEngine::sound_release_all(sounds);
    }
    void sound_restore_playing(mech3::Handle groups) override {
        calls.emplace_back("restore");
        GameEngine::sound_restore_playing(groups);
    }
    void sound_free_playing(mech3::Handle groups) override {
        calls.emplace_back("free");
        GameEngine::sound_free_playing(groups);
    }
};

struct Fixture {
    ztimer::State saved_timer = ztimer::state();
    zsnd_cd::State saved_cd = zsnd_cd::state();
    mech3::FixedStep saved_fixed_step = mech3::mission_fixed_step();
    zcls::Frames saved_frames = zcls::frames();
    mech3::Mech3App *previous_app = mech3::app_if_any();
    mech3::Handle saved_script = mech3::globals().script;
    std::list<zsnd::GroupVoice *> *saved_groups = zsnd::state().playing;
    FakeClock clock;
    RecordingMusic music;
    RecordingEngine engine;
    mech3::Mech3App application;
    mech3::CoreState mission;

    static mech3::Platform platform(FakeClock &clock, RecordingMusic &music) {
        mech3::Platform parts;
        parts.clock = &clock;
        parts.music = &music;
        return parts;
    }
    Fixture() : engine(platform(clock, music)), application(&engine) {
        mech3::set_app(&application);
        application.activate();
        ztimer::state() = ztimer::State{};
        ztimer::state().total_scaled = 12.0f;
        ztimer::state().total_raw = 23.0f;
        ztimer::state().scale = 0.5f;
        ztimer::state().max_dt = 0.08f;
        ztimer::state().clamp_enabled = 0;
        ztimer::state().prev_s = 1.0f;
        ztimer::state().now_s = 1.0f;
        mission.step_total_scaled_ = 11.9f;
        mission.step_total_raw_ = 22.9f;
        mission.elapsed_ = 3.0f;
        zcls::frames().step = 317;
        mech3::mission_fixed_step().reset();
        mech3::mission_fixed_step().feed(0.0125);
        zsnd::state().playing = new std::list<zsnd::GroupVoice *>;
        zsnd_cd::state() = zsnd_cd::State{};
    }
    ~Fixture() {
        mission.photo_mode.teardown();
        delete zsnd::state().playing;
        zsnd::state().playing = saved_groups;
        mech3::set_app(previous_app);
        mech3::globals().script = saved_script;
        ztimer::set_clock(nullptr);
        ztimer::state() = saved_timer;
        mech3::sync_frame_step(saved_timer.dt, saved_timer.total_scaled);
        zsnd_cd::state() = saved_cd;
        mech3::mission_fixed_step() = saved_fixed_step;
        zcls::frames() = saved_frames;
    }
};

void expect_held(const Fixture &fixture) {
    const ztimer::State &timer = ztimer::state();
    EXPECT(timer.dt == 0 && timer.raw_dt == 0);
    EXPECT(timer.total_scaled == 12.0f && timer.total_raw == 23.0f);
    EXPECT(timer.scale == 0.5f && timer.max_dt == 0.08f && timer.clamp_enabled == 0);
    EXPECT(zcls::frames().step == 317);
    EXPECT(fixture.mission.step_total_scaled_ == 11.9f);
    EXPECT(fixture.mission.step_total_raw_ == 22.9f);
    EXPECT(fixture.mission.elapsed_ == 3.0f);
}
} // namespace

TEST(photo_mode_inactive_keeps_the_original_timer_path) {
    Fixture fixture;
    const uint32_t samples = fixture.clock.samples;
    EXPECT(!fixture.mission.photo_mode.update_clock());
    fixture.mission.photo_mode.exit();
    fixture.mission.photo_mode.teardown();
    EXPECT(fixture.clock.samples == samples);
    EXPECT(fixture.engine.calls.empty());
    fixture.engine.movie_cd_pending_ = &fixture.mission;
    fixture.clock.milliseconds += 20;
    fixture.engine.timer_update();
    EXPECT(fixture.clock.samples == samples + 1);
    EXPECT(near(ztimer::state().raw_dt, 0.020f));
    EXPECT(near(ztimer::state().dt, 0.010f));
    EXPECT(near(ztimer::state().total_raw, 23.020f));
    EXPECT(near(ztimer::state().total_scaled, 12.010f));
    EXPECT(fixture.engine.movie_cd_pending_ == nullptr);
}

TEST(photo_mode_holds_sixty_wall_seconds_and_bypasses_pending_movie_music) {
    Fixture fixture;
    EXPECT(fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
    EXPECT(fixture.engine.photo_mode() == &fixture.mission.photo_mode);
    // The movie/CD step would clear this pointer when the current state differs.
    fixture.engine.movie_cd_pending_ = &fixture.mission;
    for (int second = 0; second < 60; ++second) {
        fixture.clock.milliseconds += 1000;
        fixture.engine.timer_update();
        expect_held(fixture);
        EXPECT(
            near(ztimer::state().now_s, static_cast<float>(fixture.clock.milliseconds) * 0.001f));
        EXPECT(ztimer::state().prev_s == ztimer::state().now_s);
    }
    EXPECT(fixture.clock.samples >= 61);
    EXPECT(fixture.engine.movie_cd_pending_ == &fixture.mission);
    fixture.engine.movie_cd_pending_ = nullptr;
}

TEST(photo_mode_preserves_remainder_alpha_interpolation_and_original_view) {
    Fixture fixture;
    zcls::interp::clear();
    zcls::Node *object = zcls::object3d_create();
    zcls::Node *camera = zcls::camera_create();
    EXPECT(object && camera);
    if (!object || !camera)
        return;
    float transform[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    zcls::object3d_set_matrix(object, transform);
    zcls::interp::record();
    transform[9] = 2.0f;
    zcls::object3d_set_matrix(object, transform);
    zcls::interp::record();
    fixture.engine.set_mission_view(123, fixture.engine.handle_of(camera));
    mech3::program_view_make(camera);
    mech3::PlayerView *view = mech3::program_view();
    mech3::CameraMode original_mode(4);
    view->mode = &original_mode;
    // The lifecycle only copies this borrowed identity; it must never invoke
    // target callbacks as a gameplay camera-mode switch would do.
    view->target = reinterpret_cast<mech3::Vehicle *>(static_cast<uintptr_t>(0x781));
    view->speed = 8.0f;
    view->pos[0] = 14.0f;
    view->look_q[2] = 0.25f;
    view->last_mode = 4;
    auto *camera_data = static_cast<zcls::Camera *>(camera->data);
    const zcls::Camera original_camera = *camera_data;
    const float entry_alpha = mech3::mission_fixed_step().alpha();
    EXPECT(entry_alpha > 0 && entry_alpha < 1);
    EXPECT(fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
    EXPECT(fixture.mission.photo_mode.entry_alpha() == entry_alpha);
    EXPECT(fixture.mission.photo_mode.entry_step() == 317);
    fixture.clock.milliseconds += 60000;
    fixture.engine.timer_update();
    // A later photo draw may borrow these values; lifecycle restoration itself
    // must not call the gameplay mode switch or discard interpolation history.
    view->speed = 99.0f;
    view->pos[0] = -5.0f;
    view->look_q[2] = -1.0f;
    view->last_mode = 2;
    view->mode = nullptr;
    view->target = nullptr;
    camera_data->put<float>(0x14, 999.0f);
    fixture.mission.photo_mode.exit();
    EXPECT(view->speed == 8.0f && view->pos[0] == 14.0f);
    EXPECT(view->look_q[2] == 0.25f && view->last_mode == 4);
    EXPECT(view->mode == &original_mode);
    EXPECT(view->target == reinterpret_cast<mech3::Vehicle *>(static_cast<uintptr_t>(0x781)));
    EXPECT(std::memcmp(camera_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);
    EXPECT(mech3::mission_fixed_step().alpha() == entry_alpha);
    expect_held(fixture);
    fixture.engine.timer_update();
    zcls::interp::apply(entry_alpha);
    const auto *data = static_cast<zcls::Object3d *>(object->data);
    EXPECT(near(data->get<float>(0x30 + 9 * 4), 2.0f * entry_alpha));
    zcls::interp::restore();
    EXPECT(mech3::mission_fixed_step().feed(0.0208) == 0);
    EXPECT(mech3::mission_fixed_step().feed(0.0001) == 1);
    fixture.mission.photo_mode.teardown();
    mech3::program_view_free();
    fixture.engine.set_mission_view(0, 0);
    zcls::interp::clear();
    zcls::node_delete(object);
    zcls::node_delete(camera);
}

TEST(photo_mode_exit_rebases_and_keeps_one_zero_delta_transition) {
    Fixture fixture;
    EXPECT(fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
    fixture.clock.milliseconds += 70000;
    fixture.mission.photo_mode.exit();
    EXPECT(fixture.mission.photo_mode.state() == mech3::PhotoMode::State::kResumeTransition);
    EXPECT(near(ztimer::state().prev_s, 71.0f));
    fixture.clock.milliseconds += 5000;
    fixture.engine.timer_update();
    expect_held(fixture);
    EXPECT(fixture.mission.photo_mode.state() == mech3::PhotoMode::State::kResumeTransition);
    fixture.clock.milliseconds += 20;
    fixture.engine.timer_update();
    EXPECT(fixture.mission.photo_mode.state() == mech3::PhotoMode::State::kInactive);
    EXPECT(fixture.engine.photo_mode() == nullptr);
    // The one-frame scale was preserved until this ordinary timer update.
    EXPECT(near(ztimer::state().raw_dt, 0.020f));
    EXPECT(near(ztimer::state().dt, 0.010f));
    fixture.clock.milliseconds += 20;
    fixture.engine.timer_update();
    EXPECT(near(ztimer::state().dt, 0.020f));
}

TEST(photo_mode_focus_absence_never_becomes_catch_up_time) {
    Fixture fixture;
    EXPECT(fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
    fixture.application.deactivate();
    fixture.clock.milliseconds += 60000; // no timer samples while unfocused
    fixture.mission.photo_mode.exit();
    fixture.engine.timer_update();
    fixture.clock.milliseconds += 60000;
    fixture.engine.timer_update();
    expect_held(fixture);
    fixture.application.activate();
    fixture.clock.milliseconds += 60000;
    fixture.engine.timer_update();
    expect_held(fixture);
    fixture.clock.milliseconds += 20;
    fixture.engine.timer_update();
    EXPECT(near(ztimer::state().raw_dt, 0.020f));
}

TEST(photo_mode_restores_sound_and_only_its_own_cd_pause_once) {
    const int modes[] = {zsnd_cd::Stopped, zsnd_cd::Paused, zsnd_cd::Once, 3,
                         zsnd_cd::Loop,    zsnd_cd::Restart};
    for (const int mode : modes) {
        Fixture fixture;
        zsnd_cd::state().flags = 2;
        zsnd_cd::state().mode = mode;
        zsnd_cd::state().track = 3;
        zsnd_cd::state().last_track = 3;
        zsnd_cd::state().end_track = 4;
        const bool playing = mode >= zsnd_cd::Once;
        EXPECT(fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
        EXPECT(fixture.engine.calls == std::vector<std::string>({"snapshot", "stop", "take"}));
        EXPECT(zsnd::state().playing == nullptr);
        EXPECT(fixture.music.pauses == (playing ? 1 : 0));
        EXPECT(zsnd_cd::state().mode == (playing ? zsnd_cd::Paused : mode));
        fixture.mission.photo_mode.exit();
        fixture.mission.photo_mode.exit();
        fixture.mission.photo_mode.teardown();
        EXPECT(fixture.engine.calls == std::vector<std::string>({"snapshot", "stop", "take",
                                                                 "resume", "release", "restore"}));
        EXPECT(fixture.engine.object_of(fixture.engine.snapshot_handle) == nullptr);
        EXPECT(fixture.engine.object_of(fixture.engine.groups_handle) == nullptr);
        EXPECT(zsnd::state().playing != nullptr);
        EXPECT(fixture.music.resumes == (playing ? 1 : 0));
        EXPECT(fixture.music.plays == 0 && fixture.music.stops == 0);
        EXPECT(zsnd_cd::state().mode == mode);
        EXPECT(zsnd_cd::state().track == 3 && zsnd_cd::state().last_track == 3);
        EXPECT(zsnd_cd::state().end_track == 4);
    }
}

TEST(photo_mode_teardown_and_failed_partial_entry_release_owned_resources) {
    {
        Fixture fixture;
        zsnd_cd::state().flags = 2;
        zsnd_cd::state().mode = zsnd_cd::Loop;
        EXPECT(fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
        fixture.mission.photo_mode.teardown();
        fixture.mission.photo_mode.teardown();
        EXPECT(fixture.engine.calls ==
               std::vector<std::string>({"snapshot", "stop", "take", "release", "free"}));
        EXPECT(fixture.engine.photo_mode() == nullptr);
        EXPECT(fixture.engine.object_of(fixture.engine.snapshot_handle) == nullptr);
        EXPECT(fixture.engine.object_of(fixture.engine.groups_handle) == nullptr);
        EXPECT(fixture.music.resumes == 0);
    }
    {
        Fixture fixture;
        EXPECT(fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
        fixture.mission.leave();
        EXPECT(fixture.mission.photo_mode.state() == mech3::PhotoMode::State::kInactive);
        EXPECT(fixture.engine.calls.size() >= 5);
        EXPECT(fixture.engine.calls[3] == "release" && fixture.engine.calls[4] == "free");
    }
    for (int failure = 0; failure < 4; ++failure) {
        Fixture fixture;
        fixture.engine.fail_snapshot = failure == 0;
        fixture.engine.fail_after_stop = failure == 1;
        fixture.engine.fail_after_groups = failure == 2;
        if (failure == 3)
            zsnd_cd::state().mode = zsnd_cd::Loop; // closed: CD pause fails
        EXPECT(!fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
        EXPECT(fixture.mission.photo_mode.state() == mech3::PhotoMode::State::kInactive);
        EXPECT(fixture.engine.photo_mode() == nullptr);
        EXPECT(fixture.engine.object_of(fixture.engine.snapshot_handle) == nullptr);
        EXPECT(zsnd::state().playing != nullptr);
        const size_t calls = fixture.engine.calls.size();
        fixture.mission.photo_mode.teardown();
        EXPECT(fixture.engine.calls.size() == calls);
        if (failure > 0) {
            EXPECT(fixture.engine.calls[fixture.engine.calls.size() - (failure == 3 ? 3 : 2)] ==
                   "resume");
        }
    }
    {
        Fixture fixture;
        delete zsnd::state().playing;
        zsnd::state().playing = nullptr; // no group list is a valid empty acquisition
        EXPECT(fixture.mission.photo_mode.enter(fixture.engine, fixture.mission));
        fixture.mission.photo_mode.exit();
        EXPECT(fixture.engine.calls ==
               std::vector<std::string>({"snapshot", "stop", "take", "resume", "release"}));
    }
}
