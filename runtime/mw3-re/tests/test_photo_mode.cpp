#include <cmath>
#include <cstring>
#include <list>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "check.h"
#include "crt/msvc_rand.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/cls_node.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_light.h"
#include "gamez/zmodel/gmod_matl.h"
#include "gamez/zmodel/gmod_puff.h"
#include "gamez/zmodel/gmod_init.h"
#include "gamez/zreader/zreader.h"
#include "gamez/zsound/zsnd.h"
#include "gamez/zsound/zsnd_cd.h"
#include "gamez/ztwod/twod_weather.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "mech3/app.h"
#include "mech3/app_engine.h"
#include "mech3/app_mech.h"
#include "mech3/app_states.h"
#include "mech3/app_view.h"
#include "mech3/arena.h"
#include "mech3/fixed_step.h"
#include "mech3/hud.h"
#include "mech3/message_panel.h"
#include "mech3/mission.h"
#include "mech3/options.h"
#include "mech3/player_view.h"
#include "platform/silent_sound.h"
#include "program_harness.h"
#include "mech3/entity_classes.h"

// Ours (#781): exercise the real lifecycle/timer and sound ownership with an
// explicitly advanced wall clock. No frontend, original media or sleep is used.
namespace {
bool near(float actual, float expected) { return std::fabs(actual - expected) < 0.00001f; }

struct PhotoTestClock : platform::Clock {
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
    PhotoTestClock clock;
    RecordingMusic music;
    RecordingEngine engine;
    mech3::Mech3App application;
    mech3::CoreState mission;

    static mech3::Platform platform(PhotoTestClock &clock, RecordingMusic &music) {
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

namespace {

// Ours (#781): records frame-level simulation vs draw calls for frozen photo frames.
struct DrawRecordingEngine : RecordingEngine {
    int32_t saved_last_vmode = mech3::globals().last_vmode;
    std::vector<std::string> frame_calls;
    mech3::Handle fake_view = 0x300000;
    mech3::Handle fake_target = 0x301000;
    mech3::Handle fake_cam_mode = 0x302000;
    mech3::Handle fake_veh_node = 0x303000;
    mech3::Handle fake_cockpit_node = 0x304000;
    mech3::Handle fake_arm_node = 0x305000;
    mech3::Handle fake_msg_box = 0x306000;
    int32_t global_light = 1;
    bool observe_camera_in_world_draw = false;
    float observed_cam_pos[3] = {};
    float observed_cam_rot[3] = {};
    float observed_cam_fov[2] = {};
    float observed_actual_fov[2] = {};
    int32_t observed_forced_zone = -1;
    // Ours (#781): observe through the same world-matrix construction as render_world.
    bool observe_world_matrix = false;
    zmth::Mat34 observed_world_matrix{};
    bool observe_doubled_window = false;
    std::vector<int32_t> observed_window_widths;
    mech3::Handle fake_window_data = 0x307000;
    mech3::Handle fake_render_rectangle = 0x308000;
    mech3::Handle fake_window_rectangle = 0x309000;

    explicit DrawRecordingEngine(const mech3::Platform &platform) : RecordingEngine(platform) {
        // No screen-mode event occurred in this fixture. Keep update() from
        // replacing the renderer explicitly selected by the test after its first draw.
        mech3::globals().last_vmode = vmode();
        poke32(0x5f4c8c, fake_view);
        poke32(fake_view + 0x64, fake_target);
        poke32(fake_view + 0x58, fake_cam_mode);
        poke32(fake_cam_mode + 0x04, 1); // cockpit camera mode
        // Ours (#781): unequal render/window extents expose doubled-mode switching.
        poke32(fake_view + 0x8, fake_window_data);
        poke32(fake_render_rectangle + 0x8, 320);
        poke32(fake_render_rectangle + 0xc, 240);
        poke32(fake_window_rectangle + 0x8, 640);
        poke32(fake_window_rectangle + 0xc, 480);
    }

    ~DrawRecordingEngine() override { mech3::globals().last_vmode = saved_last_vmode; }

    // Skipped simulation/update hooks:
    void frame_keys_begin() override { frame_calls.emplace_back("frame_keys_begin"); }
    void input_poll(uint8_t) override { frame_calls.emplace_back("input_poll"); }
    void lists_update() override { frame_calls.emplace_back("lists_update"); }
    void sound_update(int32_t, int32_t) override { frame_calls.emplace_back("sound_update"); }
    void sensors_update() override { frame_calls.emplace_back("sensors_update"); }
    void missions_update(uint32_t, float) override { frame_calls.emplace_back("missions_update"); }
    void pilot_update(mech3::Handle, float) override { frame_calls.emplace_back("pilot_update"); }
    void camera_update() override { frame_calls.emplace_back("camera_update"); }
    void arena_tick() override { frame_calls.emplace_back("arena_tick"); }
    void hud_step() override { frame_calls.emplace_back("hud_step"); }
    void hud_update() override { frame_calls.emplace_back("hud_update"); }
    void hud_draw() override { frame_calls.emplace_back("hud_draw"); }
    void hud_static(mech3::Handle, float) override { frame_calls.emplace_back("hud_static"); }
    void hud_zoom_pass(mech3::Handle, float) override { frame_calls.emplace_back("hud_zoom_pass"); }
    void update_shadows() override { frame_calls.emplace_back("update_shadows"); }
    void weather_tick(float) override { frame_calls.emplace_back("weather_tick"); }

    // Kept draw/present hooks:
    void render_set_target(mech3::Handle, mech3::Handle, mech3::Handle, mech3::Handle) override {
        frame_calls.emplace_back("render_set_target");
    }
    void video_clear_b(mech3::Handle) override { frame_calls.emplace_back("video_clear_b"); }
    // Ours (#781): check both the applied and presented window, then the restored render window.
    mech3::Handle render_rect() override { return fake_render_rectangle; }
    mech3::Handle window_rect() override { return fake_window_rectangle; }
    void window_set_size(mech3::Handle, int32_t width, int32_t) override {
        if (observe_doubled_window) observed_window_widths.push_back(width);
    }
    void window_set_origin(mech3::Handle, int32_t, int32_t) override {}
    void window_apply(mech3::Handle) override {
        if (observe_doubled_window)
            observed_window_widths.push_back(field32(fake_window_data, 0x10));
    }
    void scene_present() override {
        if (observe_doubled_window)
            observed_window_widths.push_back(field32(fake_window_data, 0x10));
    }
    void scene_begin_3d() override { frame_calls.emplace_back("scene_begin_3d"); }
    mech3::Handle scene_begin() override {
        frame_calls.emplace_back("scene_begin");
        return 1;
    }
    void weather_rect(int32_t, mech3::Handle) override { frame_calls.emplace_back("weather_rect"); }
    void weather_draw_photo() override {
        frame_calls.emplace_back("weather_draw_photo");
        // Exercise RNG inside photo draw so removing PhotoFrameRandom is caught.
        (void)crt::msvc_rand();
    }
    void hud_draw_photo() override { frame_calls.emplace_back("hud_draw_photo"); }
    void hud_draw3d_photo() override { frame_calls.emplace_back("hud_draw3d_photo"); }
    void hud_zoom_photo() override { frame_calls.emplace_back("hud_zoom_photo"); }
    void video_begin_3d() override { frame_calls.emplace_back("video_begin_3d"); }
    void video_end_3d() override { frame_calls.emplace_back("video_end_3d"); }
    void video_begin_scene() override { frame_calls.emplace_back("video_begin_scene"); }
    void video_draw_3d() override { frame_calls.emplace_back("video_draw_3d"); }
    void video_end_scene() override { frame_calls.emplace_back("video_end_scene"); }
    void view_camera_refresh(mech3::Handle) override {
        frame_calls.emplace_back("view_camera_refresh");
    }
    void camera_draw_scene(mech3::Handle, mech3::Handle) override {
        frame_calls.emplace_back("camera_draw_scene");
    }
    void view_draw_node(mech3::Handle, mech3::Handle part, mech3::Handle) override {
        if (part == fake_cockpit_node)
            frame_calls.emplace_back("draw_cockpit_torso");
        else
            frame_calls.emplace_back("draw_cockpit_arm");
    }
    void video_flip(int32_t, int32_t, int32_t, int32_t) override {
        frame_calls.emplace_back("video_flip");
    }
    mech3::Handle vehicle_node(mech3::Handle) override { return fake_veh_node; }
    mech3::Handle cockpit_node(mech3::Handle) override { return fake_cockpit_node; }
    mech3::Handle arm_node(mech3::Handle, int32_t) override { return fake_arm_node; }
    void node_set_active(mech3::Handle node, int32_t on) override {
        if (node == fake_veh_node)
            frame_calls.emplace_back(on ? "exterior_active_1" : "exterior_active_0");
        else if (node == fake_cockpit_node)
            frame_calls.emplace_back(on ? "cockpit_active_1" : "cockpit_active_0");
    }
    void node_set_shadow(mech3::Handle, int32_t) override {}
    int32_t model_global_light() override { return global_light; }
    void model_set_global_light(int32_t on) override { global_light = on; }

    uint32_t vcall(mech3::Handle obj, uint32_t slot, std::initializer_list<mech3::Arg>) override {
        if (obj == fake_target && slot == 0x50)
            return fake_target;
        if (obj == fake_target && slot == 0xe4) {
            frame_calls.emplace_back("target_vt_e4");
            return 0;
        }
        if (obj == fake_msg_box && slot == 0x00) {
            frame_calls.emplace_back("message_box_update");
            return 0;
        }
        if (obj == fake_view && slot == 0x04) {
            frame_calls.emplace_back("world_draw");
            // Exercise RNG inside photo world draw so removing PhotoFrameRandom is caught.
            (void)crt::msvc_rand();
            if (observe_camera_in_world_draw) {
                zcls::Node *cam = photo_camera_node();
                if (cam && cam->data && cam->cls() == 1) {
                    const auto *d = static_cast<const zcls::Camera *>(cam->data);
                    for (int i = 0; i < 3; ++i) {
                        observed_cam_pos[i] = d->get<float>(0x14 + 4 * i);
                        observed_cam_rot[i] = d->get<float>(0x20 + 4 * i);
                    }
                    observed_cam_fov[0] = d->get<float>(0xe0);
                    observed_cam_fov[1] = d->get<float>(0xe4);
                    observed_actual_fov[0] = d->get<float>(0xe8);
                    observed_actual_fov[1] = d->get<float>(0xec);
                    observed_forced_zone = d->get<int32_t>(0x1e0);
                }
            }
            if (observe_world_matrix) {
                zcls::Node *camera = photo_camera_node();
                zmth::Mat34 matrix_slot;
                zmth::push(&matrix_slot);
                zcls::camera_update(camera);
                std::memcpy(observed_world_matrix.m,
                            static_cast<zcls::Camera *>(camera->data)->raw + 0x44,
                            sizeof observed_world_matrix.m);
                zmth::pop();
            }
            return 0;
        }
        return 0;
    }
};

bool has_call(const std::vector<std::string> &calls, const char *name) {
    for (const std::string &c : calls)
        if (c == name)
            return true;
    return false;
}

int call_index(const std::vector<std::string> &calls, const char *name) {
    for (size_t i = 0; i < calls.size(); ++i)
        if (calls[i] == name)
            return static_cast<int>(i);
    return -1;
}

} // namespace

// Ours (#781): frozen photo frames bypass all simulation/input/sound/shadow/HUD
// updates while preserving render target setup, world/weather/HUD drawing,
// present, RNG state, and borrowed camera restoration.
TEST(photo_mode_frame_bypasses_simulation_and_keeps_drawing_and_present) {
    ztimer::State saved_timer = ztimer::state();
    zsnd_cd::State saved_cd = zsnd_cd::state();
    mech3::FixedStep saved_fixed_step = mech3::mission_fixed_step();
    zcls::Frames saved_frames = zcls::frames();
    mech3::Mech3App *previous_app = mech3::app_if_any();
    mech3::Handle saved_script = mech3::globals().script;
    std::list<zsnd::GroupVoice *> *saved_groups = zsnd::state().playing;

    PhotoTestClock clock;
    RecordingMusic music;
    mech3::Platform parts;
    parts.clock = &clock;
    parts.music = &music;
    DrawRecordingEngine engine(parts);
    mech3::Mech3App application(&engine);
    mech3::CoreState mission;
    mech3::set_app(&application);
    application.activate();
    mission.renderer_ = mech3::CoreState::kHardware;
    mission.message_box_ = engine.fake_msg_box;
    zsnd::state().playing = new std::list<zsnd::GroupVoice *>;
    zsnd_cd::state() = zsnd_cd::State{};

    zcls::interp::clear();
    zcls::Node *camera = zcls::camera_create();
    EXPECT(camera != nullptr);
    if (!camera)
        return;
    // Set up two camera records to verify entry captures the displayed (interpolated) pose.
    zcls::camera_set_position(camera, 10.0f, 20.0f, 30.0f);
    zcls::camera_set_rotation(camera, 0.2f, 1.0f, 0.1f);
    zcls::camera_set_fov_angles(camera, 1.30f, 0.95f);
    zcls::interp::record();
    zcls::camera_set_position(camera, 14.0f, 24.0f, 34.0f);
    zcls::camera_set_rotation(camera, 0.4f, 1.4f, 0.3f);
    zcls::interp::record();
    auto *cam_data = static_cast<zcls::Camera *>(camera->data);
    cam_data->put<int32_t>(0x1e0, 1); // forced zone mode on before entry
    // Ours (#781): gameplay zoom divisors must not rescale an explicit photo FOV.
    zcls::camera_set_fov(camera, 2.0f, 2.0f);
    const zcls::Camera original_camera = *cam_data;

    engine.set_mission_view(engine.fake_view, engine.handle_of(camera));
    mech3::mission_fixed_step().reset();
    mech3::mission_fixed_step().feed(0.0166666667); // alpha == 0.5
    const float alpha = mech3::mission_fixed_step().alpha();
    EXPECT(near(alpha, 0.5f));

    crt::msvc_srand(42);
    (void)crt::msvc_rand();
    const uint32_t sim_rng_before = crt::msvc_rand_state();
    const uint32_t drawn_rng_before = crt::msvc_drawn_rand_state();

    EXPECT(mission.photo_mode.enter(engine, mission));
    // Default entry pose must come from the displayed (alpha=0.5 interpolated) camera.
    const mech3::photo::Pose entry = mission.photo_mode.entry_pose();
    EXPECT(near(entry.eye[0], 12.0f) && near(entry.eye[1], 22.0f) && near(entry.eye[2], 32.0f));
    EXPECT(near(entry.roll, 0.2f));
    EXPECT(near(entry.vertical_fov_degrees, 0.475f * 180.0f / 3.14159265f));
    // Exact simulation camera must remain restored immediately after enter().
    EXPECT(std::memcmp(cam_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);

    // Frame 1: default pose (no setter used), HUD shown.
    engine.observe_camera_in_world_draw = true;
    mission.world_tick_in_draw_ = true;
    EXPECT(!mission.update());
    EXPECT(!mission.world_tick_in_draw_);
    // Exact entry interpolated pose, FOV, and forced-zone mode (+0x1e0) preserved
    // when no pose setter was called.
    EXPECT(near(engine.observed_cam_pos[0], 12.0f) && near(engine.observed_cam_pos[1], 22.0f) &&
           near(engine.observed_cam_pos[2], 32.0f));
    EXPECT(near(engine.observed_cam_rot[0], 0.3f) && near(engine.observed_cam_rot[1], 1.2f) &&
           near(engine.observed_cam_rot[2], 0.2f));
    EXPECT(near(engine.observed_cam_fov[0], 1.30f) && near(engine.observed_cam_fov[1], 0.95f));
    EXPECT(engine.observed_forced_zone == 1);
    // Camera data and both RNG states strictly restored after frame.
    EXPECT(std::memcmp(cam_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);
    EXPECT(crt::msvc_rand_state() == sim_rng_before);
    EXPECT(crt::msvc_drawn_rand_state() == drawn_rng_before);

    // Assert every skipped simulation/update call is absent.
    for (const char *skipped :
         {"frame_keys_begin", "input_poll", "lists_update", "sound_update", "sensors_update",
          "missions_update", "pilot_update", "camera_update", "arena_tick", "hud_step",
          "hud_update", "hud_draw", "hud_static", "hud_zoom_pass", "update_shadows", "weather_tick",
          "target_vt_e4", "message_box_update"}) {
        EXPECT(!has_call(engine.frame_calls, skipped));
    }
    // Untouched cockpit entry matches live draw_hardware: exterior hidden for the
    // world pass, then re-enabled for the explicit cockpit subtree and arm passes.
    for (const char *kept :
         {"render_set_target", "scene_begin_3d", "scene_begin", "exterior_active_0", "world_draw",
          "hud_zoom_photo", "weather_draw_photo", "exterior_active_1", "draw_cockpit_torso",
          "draw_cockpit_arm", "hud_draw3d_photo", "hud_draw_photo", "video_flip"}) {
        EXPECT(has_call(engine.frame_calls, kept));
    }
    EXPECT(call_index(engine.frame_calls, "exterior_active_0") <
           call_index(engine.frame_calls, "world_draw"));
    EXPECT(call_index(engine.frame_calls, "world_draw") <
           call_index(engine.frame_calls, "exterior_active_1"));
    EXPECT(call_index(engine.frame_calls, "exterior_active_1") <
           call_index(engine.frame_calls, "draw_cockpit_torso"));
    EXPECT(!has_call(engine.frame_calls, "cockpit_active_0"));

    // Untouched cockpit with H off hides shell, arms and HUD while keeping exterior hidden.
    engine.frame_calls.clear();
    mission.photo_mode.set_hud_shown(false);
    EXPECT(!mission.update());
    EXPECT(has_call(engine.frame_calls, "exterior_active_0"));
    EXPECT(call_index(engine.frame_calls, "exterior_active_0") <
           call_index(engine.frame_calls, "world_draw"));
    EXPECT(!has_call(engine.frame_calls, "exterior_active_1"));
    EXPECT(!has_call(engine.frame_calls, "cockpit_active_0"));
    EXPECT(!has_call(engine.frame_calls, "draw_cockpit_torso"));
    EXPECT(!has_call(engine.frame_calls, "draw_cockpit_arm"));
    EXPECT(!has_call(engine.frame_calls, "hud_zoom_photo"));
    EXPECT(!has_call(engine.frame_calls, "hud_draw3d_photo"));
    EXPECT(!has_call(engine.frame_calls, "hud_draw_photo"));
    EXPECT(std::memcmp(cam_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);

    // Frame 2: custom pose + aspect and HUD hidden.
    engine.frame_calls.clear();
    mech3::photo::Pose moved;
    moved.eye[0] = 50.0f;
    moved.eye[1] = 60.0f;
    moved.eye[2] = 70.0f;
    moved.pitch = 0.25f;
    moved.yaw = 0.5f;
    moved.roll = -0.15f;
    moved.vertical_fov_degrees = 45.0f;
    mission.photo_mode.set_pose(moved, 16.0f / 9.0f);
    mission.photo_mode.set_hud_shown(false);
    EXPECT(!mission.photo_mode.hud_shown());
    EXPECT(!mission.update());
    EXPECT(near(engine.observed_cam_pos[0], 50.0f) && near(engine.observed_cam_pos[1], 60.0f) &&
           near(engine.observed_cam_pos[2], 70.0f));
    EXPECT(near(engine.observed_cam_rot[0], -0.25f));
    EXPECT(near(engine.observed_cam_rot[1], 0.5f + 3.14159265f));
    EXPECT(near(engine.observed_cam_rot[2], -0.15f));
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float expected_h_rad =
        mech3::photo::horizontal_fov_degrees(45.0f, 16.0f / 9.0f) * kDegToRad;
    EXPECT(near(engine.observed_cam_fov[0], expected_h_rad));
    EXPECT(near(engine.observed_cam_fov[1], 45.0f * kDegToRad));
    EXPECT(near(engine.observed_actual_fov[0], expected_h_rad));
    EXPECT(near(engine.observed_actual_fov[1], 45.0f * kDegToRad));
    EXPECT(engine.observed_forced_zone == 0);
    // Custom pose shows exterior, hides attached cockpit shell/dashboard, omits explicit
    // cockpit passes, and omits HUD when hidden.
    EXPECT(has_call(engine.frame_calls, "exterior_active_1"));
    EXPECT(has_call(engine.frame_calls, "cockpit_active_0"));
    EXPECT(call_index(engine.frame_calls, "exterior_active_1") <
           call_index(engine.frame_calls, "world_draw"));
    EXPECT(call_index(engine.frame_calls, "cockpit_active_0") <
           call_index(engine.frame_calls, "world_draw"));
    EXPECT(!has_call(engine.frame_calls, "exterior_active_0"));
    EXPECT(!has_call(engine.frame_calls, "hud_zoom_photo"));
    EXPECT(!has_call(engine.frame_calls, "hud_draw3d_photo"));
    EXPECT(!has_call(engine.frame_calls, "hud_draw_photo"));
    EXPECT(!has_call(engine.frame_calls, "draw_cockpit_torso"));
    EXPECT(!has_call(engine.frame_calls, "draw_cockpit_arm"));
    EXPECT(has_call(engine.frame_calls, "world_draw"));
    EXPECT(has_call(engine.frame_calls, "weather_draw_photo"));
    EXPECT(has_call(engine.frame_calls, "video_flip"));
    EXPECT(std::memcmp(cam_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);
    EXPECT(crt::msvc_rand_state() == sim_rng_before);
    EXPECT(crt::msvc_drawn_rand_state() == drawn_rng_before);

    // Custom pose with HUD on still hides cockpit shell/dashboard and draws HUD only.
    engine.frame_calls.clear();
    mission.photo_mode.set_hud_shown(true);
    EXPECT(!mission.update());
    EXPECT(has_call(engine.frame_calls, "exterior_active_1"));
    EXPECT(has_call(engine.frame_calls, "cockpit_active_0"));
    EXPECT(!has_call(engine.frame_calls, "exterior_active_0"));
    EXPECT(!has_call(engine.frame_calls, "draw_cockpit_torso"));
    EXPECT(!has_call(engine.frame_calls, "draw_cockpit_arm"));
    EXPECT(has_call(engine.frame_calls, "hud_zoom_photo"));
    EXPECT(has_call(engine.frame_calls, "hud_draw3d_photo"));
    EXPECT(has_call(engine.frame_calls, "hud_draw_photo"));
    EXPECT(std::memcmp(cam_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);

    // Ours (#781): the other presentation paths retain world/weather/present
    // submission with the same simulation bypass and strict camera restoration.
    for (const int renderer : {mech3::CoreState::kSoftware, mech3::CoreState::kDoubled}) {
        mission.photo_mode.set_hud_shown(true);
        mission.renderer_ = renderer;
        engine.observe_doubled_window = renderer == mech3::CoreState::kDoubled;
        engine.observed_window_widths.clear();
        engine.frame_calls.clear();
        EXPECT(!mission.update());
        EXPECT(has_call(engine.frame_calls, "exterior_active_1"));
        EXPECT(has_call(engine.frame_calls, "cockpit_active_0"));
        EXPECT(!has_call(engine.frame_calls, "exterior_active_0"));
        EXPECT(!has_call(engine.frame_calls, "draw_cockpit_torso"));
        EXPECT(!has_call(engine.frame_calls, "draw_cockpit_arm"));
        EXPECT(has_call(engine.frame_calls, "world_draw"));
        EXPECT(has_call(engine.frame_calls, "weather_draw_photo"));
        EXPECT(has_call(engine.frame_calls, "video_flip"));
        EXPECT(!has_call(engine.frame_calls, "frame_keys_begin"));
        EXPECT(!has_call(engine.frame_calls, "lists_update"));
        EXPECT(!has_call(engine.frame_calls, "arena_tick"));
        EXPECT(!has_call(engine.frame_calls, "hud_update"));
        EXPECT(has_call(engine.frame_calls, "hud_draw_photo"));
        if (renderer == mech3::CoreState::kDoubled) {
            EXPECT(engine.observed_window_widths == std::vector<int32_t>({640, 640, 640, 320}));
            EXPECT(engine.field32(engine.fake_window_data, 0x10) == 320);
        }
        EXPECT(std::memcmp(cam_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);
        EXPECT(crt::msvc_rand_state() == sim_rng_before);
        EXPECT(crt::msvc_drawn_rand_state() == drawn_rng_before);
    }
    mission.renderer_ = mech3::CoreState::kHardware;
    engine.observe_doubled_window = false;

    // Resume transition frame also goes through draw_photo_frame (no simulation yet)
    // and returns to the original cockpit visibility on the first frame.
    mission.photo_mode.exit();
    EXPECT(mission.photo_mode.state() == mech3::PhotoMode::State::kResumeTransition);
    EXPECT(mission.photo_mode.hud_shown());
    engine.frame_calls.clear();
    EXPECT(!mission.update());
    EXPECT(!has_call(engine.frame_calls, "frame_keys_begin"));
    EXPECT(!has_call(engine.frame_calls, "lists_update"));
    EXPECT(has_call(engine.frame_calls, "exterior_active_0"));
    EXPECT(call_index(engine.frame_calls, "exterior_active_0") <
           call_index(engine.frame_calls, "world_draw"));
    EXPECT(call_index(engine.frame_calls, "world_draw") <
           call_index(engine.frame_calls, "exterior_active_1"));
    EXPECT(call_index(engine.frame_calls, "exterior_active_1") <
           call_index(engine.frame_calls, "draw_cockpit_torso"));
    EXPECT(!has_call(engine.frame_calls, "cockpit_active_0"));
    EXPECT(has_call(engine.frame_calls, "world_draw"));
    EXPECT(has_call(engine.frame_calls, "hud_draw_photo"));
    EXPECT(has_call(engine.frame_calls, "video_flip"));

    mission.photo_mode.teardown();
    engine.set_mission_view(0, 0);
    zcls::interp::clear();
    zcls::node_delete(camera);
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

// Ours (#781): powered-down cockpit cameras have torso-local poses, including the entry blend.
TEST(photo_mode_parented_camera_uses_world_pose_and_restores_scene) {
    Fixture fixture;
    DrawRecordingEngine engine(Fixture::platform(fixture.clock, fixture.music));
    mech3::Mech3App application(&engine);
    mech3::set_app(&application);
    application.activate();
    auto &mission = fixture.mission;
    mission.renderer_ = mech3::CoreState::kHardware;
    zcls::interp::clear();
    zcls::Node *parent = zcls::object3d_create();
    zcls::Node *camera = zcls::camera_create();
    EXPECT(parent && camera);
    if (!parent || !camera) return;
    zcls::node_add_child(parent, camera);
    // Ours (#781): supply settled local matrices, as a live simulation step would.
    // Euler setters alone leave rotation dirty for an update hook this frozen fixture skips.
    const auto place_parent = [parent](const float position[3], const float rotation[3]) {
        zmth::Mat34 matrix;
        const float scale[3] = {1, 1, 1};
        zmth::push(&matrix);
        zmth::load_identity();
        zmth::euler(rotation, position, scale);
        zmth::pop();
        zcls::object3d_set_matrix(parent, matrix.m);
    };
    const float previous_position[3] = {100.0f, 30.0f, -80.0f};
    const float previous_rotation[3] = {0.4f, 0.8f, -0.3f};
    place_parent(previous_position, previous_rotation);
    zcls::camera_set_position(camera, 1.0f, 2.0f, 3.0f);
    zcls::camera_set_rotation(camera, 0.1f, -0.2f, 0.05f);
    zcls::camera_set_fov_angles(camera, 1.2f, 0.9f);
    zcls::interp::record();
    const float current_position[3] = {110.0f, 34.0f, -72.0f};
    const float current_rotation[3] = {0.6f, 1.0f, -0.1f};
    place_parent(current_position, current_rotation);
    zcls::camera_set_position(camera, 2.0f, 3.0f, 4.0f);
    zcls::interp::record();
    mech3::mission_fixed_step().reset();
    mech3::mission_fixed_step().feed(0.0166666667);
    auto *camera_data = static_cast<zcls::Camera *>(camera->data);
    const zcls::Camera original_camera = *camera_data;
    const zcls::Object3d original_parent = *static_cast<zcls::Object3d *>(parent->data);
    const zcls::Node original_camera_node = *camera;
    const zcls::Node original_parent_node = *parent;
    // Ours (#781): compare host fields as well as raw guest fields without copying string internals.
    uint8_t original_camera_bytes[sizeof(zcls::Node)];
    uint8_t original_parent_bytes[sizeof(zcls::Node)];
    std::memcpy(original_camera_bytes, camera, sizeof original_camera_bytes);
    std::memcpy(original_parent_bytes, parent, sizeof original_parent_bytes);
    const auto changed_nodes = [] {
        std::vector<zcls::ListItem *> items;
        for (auto *item = zcls::list_head(zcls::kChanged); item; item = item->next)
            items.push_back(item);
        return items;
    };
    const auto original_changed_nodes = changed_nodes();
    zmth::Mat34 displayed_world;
    {
        zcls::interp::PhotoDrawScope scope(mech3::mission_fixed_step().alpha());
        zmth::Mat34 matrix_slot;
        zmth::push(&matrix_slot);
        zcls::camera_update(camera);
        std::memcpy(displayed_world.m, camera_data->raw + 0x44, sizeof displayed_world.m);
        zmth::pop();
    }
    const auto expect_restored = [&] {
        EXPECT(std::memcmp(camera, original_camera_bytes, sizeof original_camera_bytes) == 0);
        EXPECT(std::memcmp(parent, original_parent_bytes, sizeof original_parent_bytes) == 0);
        EXPECT(std::memcmp(camera_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);
        EXPECT(std::memcmp(parent->data, &original_parent, sizeof original_parent) == 0);
        EXPECT(std::memcmp(camera->raw, original_camera_node.raw, sizeof camera->raw) == 0);
        EXPECT(std::memcmp(parent->raw, original_parent_node.raw, sizeof parent->raw) == 0);
        EXPECT(camera->parents == original_camera_node.parents && camera->parents[0] == parent);
        EXPECT(parent->children == original_parent_node.children && parent->children[0] == camera);
        EXPECT(camera->changed == original_camera_node.changed);
        EXPECT(parent->changed == original_parent_node.changed);
        EXPECT(changed_nodes() == original_changed_nodes);
    };
    engine.set_mission_view(engine.fake_view, engine.handle_of(camera));
    EXPECT(mission.photo_mode.enter(engine, mission));
    const auto entry = mission.photo_mode.entry_pose();
    for (int axis = 0; axis < 3; ++axis)
        EXPECT(near(entry.eye[axis], displayed_world.m[9 + axis]));
    float displayed_rotation[3];
    zmth::matrix_to_euler(displayed_world, displayed_rotation);
    EXPECT(std::fabs(displayed_rotation[0] - 0.1f) > 0.1f);
    EXPECT(near(entry.pitch, -displayed_rotation[0]));
    EXPECT(near(entry.yaw, displayed_rotation[1] - 3.14159265f));
    EXPECT(near(entry.roll, displayed_rotation[2]));
    expect_restored();
    engine.observe_world_matrix = true;
    EXPECT(!mission.update());
    EXPECT(std::memcmp(engine.observed_world_matrix.m, displayed_world.m, sizeof displayed_world.m) == 0);
    expect_restored();
    auto custom = entry;
    custom.eye[0] = -40.0f; custom.eye[1] = 70.0f; custom.eye[2] = 150.0f;
    custom.pitch = 0.2f; custom.yaw = -0.7f; custom.roll = 0.15f;
    mission.photo_mode.set_pose(custom, 4.0f / 3.0f);
    const float rotation[3] = {-custom.pitch, custom.yaw + 3.14159265f, custom.roll};
    const float scale[3] = {1, 1, 1};
    zmth::Mat34 expected_world;
    zmth::push(&expected_world);
    zmth::load_identity();
    zmth::euler(rotation, custom.eye, scale);
    expected_world = zmth::matrix_stack().matrix();
    zmth::pop();
    for (int frame = 0; frame < 3; ++frame) {
        EXPECT(!mission.update());
        for (int component = 0; component < 12; ++component)
            EXPECT(near(engine.observed_world_matrix.m[component], expected_world.m[component]));
        expect_restored();
    }
    mission.photo_mode.teardown();
    engine.set_mission_view(0, 0);
    zcls::interp::clear();
    zcls::node_delete(camera);
    zcls::node_delete(parent);
    mech3::set_app(&fixture.application);
}

// Ours (#781): weather_draw_photo, material_cycle and particle_draw keep all
// frozen buffers, clocks, texture cycles and particle cursors intact.
TEST(photo_mode_weather_material_and_particle_guards_preserve_frozen_state) {
    // 1. Weather draw-only guard.
    const ztwod::WeatherState saved_weather = ztwod::weather_state();
    ztwod::Rain rain(4);
    rain.show_for(2.0f);
    rain.flags |= ztwod::kDirty;
    ztwod::weather_layer().add(&rain);
    ztwod::Rect rect{0, 0, 640, 480};
    const ztwod::Rect *saved_rect0 = ztwod::weather_layer().rects[0];
    ztwod::weather_rect(0, &rect);
    const ztwod::WeatherClock clock_before = ztwod::weather_state().rain;
    const auto streaks_before = rain.streaks;
    const auto pos0_before = rain.pos[0];
    const auto pos1_before = rain.pos[1];
    const int32_t cur_before = rain.cur;
    const int32_t next_before = rain.next;
    const uint32_t flags_before = rain.flags;
    const float timer_before = rain.timer;
    const ztwod::Rect *obj_rect_before = rain.rect;

    ztwod::weather_draw_photo();

    EXPECT(std::memcmp(&ztwod::weather_state().rain, &clock_before, sizeof clock_before) == 0);
    EXPECT(std::memcmp(rain.streaks.data(), streaks_before.data(),
                       streaks_before.size() * sizeof(ztwod::WeatherStreak)) == 0);
    EXPECT(rain.pos[0] == pos0_before && rain.pos[1] == pos1_before);
    EXPECT(rain.cur == cur_before && rain.next == next_before);
    EXPECT(rain.flags == flags_before && rain.timer == timer_before);
    EXPECT(rain.rect == obj_rect_before);
    ztwod::weather_layer().remove(&rain);
    ztwod::weather_rect(0, saved_rect0);
    ztwod::weather_state() = saved_weather;

    // 2. Material cycle guard.
    zimg::TextureEntry tex0{};
    zimg::TextureEntry tex1{};
    zimg::TextureEntry *tex_list[2] = {&tex0, &tex1};
    zmod::Cycle cycle{};
    cycle.looping = 1;
    cycle.frame = 0;
    cycle.index = 0.0f;
    cycle.speed = 10.0f;
    cycle.texture_count = 2;
    cycle.textures = tex_list;
    zmod::Material mat{};
    mat.flags = 5;
    mat.texture = &tex0;
    mat.cycle = &cycle;
    const uint32_t saved_frame = zcls::frames().frame;
    zcls::frames().frame = 5;
    {
        zcls::interp::PhotoDrawScope scope(0.0f);
        zmod::material_cycle(mat);
    }
    EXPECT(mat.texture == &tex0);
    EXPECT(cycle.frame == 0 && cycle.index == 0.0f);
    zcls::frames().frame = saved_frame;

    // 3. Particle key-cursor guard.
    zmod::Particle particle{};
    particle.pos[0] = 0.0f;
    particle.pos[1] = 0.0f;
    particle.pos[2] = -10.0f;
    particle.size = 1.0f;
    particle.age = 0.8f;
    particle.life = 1.0f;
    particle.inv_life = 1.0f;
    particle.near_start = 0.0f;
    particle.near_end = 0.0f;
    particle.far_start = 1000.0f;
    particle.far_end = 1000.0f;
    particle.growth = {{0.0f, 1.0f}, {0.5f, 2.0f}, {1.0f, 3.0f}};
    particle.growth_at = 0;
    particle.colors = {{255.0f, 255.0f, 255.0f, 1.0f, 0.0f}, {255.0f, 255.0f, 255.0f, 0.5f, 0.5f}};
    particle.color_at = 0;
    particle.textures = {{0.0f, &tex0}, {0.5f, &tex1}};
    particle.texture_at = 0;
    const float camera_transform[12] = {1, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0};
    zcls::Node *particle_camera = zcls::camera_create();
    zcls::camera_set_clip(particle_camera, 1.0f, 100.0f);
    zcls::camera_set_fov_angles(particle_camera, 1.0f, 1.0f);
    const zmth::View previous_view = zmth::view();
    zcls::Camera *previous_cull_camera = zmod::walk_state().camera;
    zmth::Mat34 camera_matrix;
    zmth::push(&camera_matrix);
    zcls::camera_update(particle_camera);
    zmth::pop();
    zmod::walk_state().camera = static_cast<zcls::Camera *>(particle_camera->data);
    // The unguarded draw reaches all three later keys; the photo draw must undo them.
    zmod::particle_draw(particle, camera_transform, 1.0f, 100.0f);
    EXPECT(particle.growth_at == 1 && particle.color_at == 1 && particle.texture_at == 1);
    particle.growth_at = particle.color_at = particle.texture_at = 0;
    {
        zcls::interp::PhotoDrawScope scope(0.0f);
        zmod::particle_draw(particle, camera_transform, 1.0f, 100.0f);
    }
    zmth::view() = previous_view;
    zmod::walk_state().camera = previous_cull_camera;
    zcls::node_delete(particle_camera);
    EXPECT(particle.growth_at == 0);
    EXPECT(particle.color_at == 0);
    EXPECT(particle.texture_at == 0);
}

// Ours (#781): dirty text really renders, releases every acquired font, and leaves live resources alone.
TEST(photo_mode_lazy_text_keeps_borrowed_resources) {
    struct ResourceHost : ztwod::Host {
        int freed_images = 0;
        int added_fonts = 0;
        int released_fonts = 0;
        int created_fonts = 0;
        int deleted_fonts = 0;
        int rendered_texts = 0;
        int blits = 0;
        void blit(zimg::Texture *, int32_t, int32_t, int32_t, const ztwod::Rect *) override {
            ++blits;
        }
        uint32_t unported(const char *, std::initializer_list<zgame::Arg>) override { return 0; }
        void texture_free(zimg::Texture *image) override {
            ++freed_images;
            Host::texture_free(image);
        }
        void font_addref(ztwod::Handle) override { ++added_fonts; }
        void font_release(ztwod::Handle) override { ++released_fonts; }
        ztwod::NamedFont font_fields(ztwod::Handle) override {
            ztwod::NamedFont font{};
            font.hfont = 7;
            return font;
        }
        int32_t GetObjectA(ztwod::Handle) override { return 1; }
        ztwod::Handle CreateFontIndirectA(ztwod::Handle) override { ++created_fonts; return 8; }
        void DeleteObject(ztwod::Handle) override { ++deleted_fonts; }
        ztwod::Handle CreateCompatibleDC(ztwod::Handle) override { return 1; }
        ztwod::Handle image_dc(zimg::Texture *) override { return 2; }
        int32_t DrawTextA(ztwod::Handle, const char *text, int32_t, ztwod::Rect *rectangle,
                          uint32_t format) override {
            EXPECT(text[0] != '\0');
            if (format & 0x400) *rectangle = {0, 0, 24, 12};
            else ++rendered_texts;
            return 12;
        }
    } recording_host;
    ztwod::Host *previous_host = &ztwod::host();
    ztwod::set_host(&recording_host);
    {
        ztwod::FontText text(nullptr, 0, 0);
        zimg::Texture image{};
        text.image = &image;
        text.hfont = 7;
        text.named = 9;
        text.needs_render = 1;
        text.set_text_plain("Frozen HUD");
        for (const ztwod::Handle named_font : {9u, 0u}) {
            text.named = named_font;
            for (int frame = 0; frame < 8; ++frame) {
                const int before_blits = recording_host.blits;
                const int before_rendered = recording_host.rendered_texts;
                mech3::draw_frozen_hud_primitive(text);
                EXPECT(text.image == &image);
                EXPECT(text.hfont == 7 && text.named == named_font && text.needs_render == 1);
                EXPECT(recording_host.added_fonts == recording_host.released_fonts);
                EXPECT(recording_host.created_fonts == recording_host.deleted_fonts);
                EXPECT(recording_host.blits == before_blits + 1);
                EXPECT(recording_host.rendered_texts == before_rendered + 1);
            }
        }
        EXPECT(recording_host.added_fonts == 8 && recording_host.created_fonts == 8);
        EXPECT(recording_host.freed_images == 16);
        // The fixture borrows these sentinels; they are not real host resources.
        text.image = nullptr;
        text.hfont = text.named = 0;
    }
    {
        // Ours (#781): blinking objects retain their off/on phase and timer.
        zimg::Texture image{};
        ztwod::FlashImage blinking_image(0);
        blinking_image.image = &image;
        blinking_image.owned = 0;
        blinking_image.on = 1;
        blinking_image.mode = 1;
        blinking_image.phase = -1;
        blinking_image.timer = 0.125f;
        const int before_blits = recording_host.blits;
        mech3::draw_frozen_hud_primitive(blinking_image);
        EXPECT(recording_host.blits == before_blits);
        blinking_image.phase = 1;
        mech3::draw_frozen_hud_primitive(blinking_image);
        EXPECT(recording_host.blits == before_blits + 1);
        EXPECT(blinking_image.timer == 0.125f);
        blinking_image.image = nullptr;

        ztwod::Text blinking_text;
        blinking_text.image = &image;
        blinking_text.text[0] = 'x';
        blinking_text.text[1] = 0;
        blinking_text.needs_render = 0;
        blinking_text.flash_on = 1;
        blinking_text.flash_mode = 1;
        blinking_text.phase = -1;
        blinking_text.flash_timer = 0.125f;
        mech3::draw_frozen_hud_primitive(blinking_text);
        EXPECT(recording_host.blits == before_blits + 1);
        blinking_text.phase = 1;
        mech3::draw_frozen_hud_primitive(blinking_text);
        EXPECT(recording_host.blits == before_blits + 2);
        EXPECT(blinking_text.flash_timer == 0.125f);
        blinking_text.image = nullptr;
    }
    ztwod::set_host(previous_host);
}

// Ours (#781): Hud::draw_photo preserves lazy FontText (needs_render) and Image
// queued draws while invoking mode-3 armor bars, radar map/contacts, and message panel.
TEST(photo_mode_hud_frozen_producers_and_lazy_text_preserved) {
    struct FrozenHudTestHooks : mech3::HudHooks {
        int nav_photo_calls = 0;
        int map_photo_calls = 0;
        int blip_photo_calls = 0;
        int nav_update_calls = 0;
        int map_update_calls = 0;
        uint32_t unported(const char *, std::initializer_list<zgame::Arg>) override { return 0; }
        zrdr::Node *load_hud_zrd() override { return nullptr; }
        const char *message(int32_t) override { return ""; }
        void player_camera_clip(float *near_z, float *far_z) override {
            *near_z = 1.0f;
            *far_z = 800.0f;
        }
        int32_t saved_mfd_mode() override { return 3; }
        int32_t saved_target_mode() override { return 0; }
        uint32_t multiplayer_game() override { return 0; }
        bool title_flag() override { return false; }
        bool title_mp_off() override { return true; }
        bool mech_dead(mech3::Mech *) override { return false; }
        void nav_list_update(uint32_t, float) override { ++nav_update_calls; }
        void nav_list_draw_photo(uint32_t) override { ++nav_photo_calls; }
        void *radar_map() override { return reinterpret_cast<void *>(0x1234); }
        void map_update(void *, float) override { ++map_update_calls; }
        void map_draw_photo(void *) override { ++map_photo_calls; }
        const ztwod::Rect *map_rect(void *) override {
            static ztwod::Rect bounds{0, 0, 640, 480};
            return &bounds;
        }
        bool map_point(void *, const float[3], int32_t out[2]) override {
            out[0] = 100;
            out[1] = 100;
            return true;
        }
        float mech_sensor_range(mech3::Mech *) override { return 500.0f; }
        int32_t mech_contact_count(mech3::Mech *) override { return 1; }
        void *mech_contact(mech3::Mech *, int32_t) override {
            return reinterpret_cast<void *>(0x2000);
        }
        bool contact_on_radar(void *) override { return true; }
        void *slot_contact(void *) override { return reinterpret_cast<void *>(0x2000); }
        void *contact_vehicle(void *) override { return reinterpret_cast<void *>(0x2004); }
        void object_position(void *, float out[3]) override { out[0] = out[1] = out[2] = 0.0f; }
        uint32_t object_team(void *) override { return 1; }
        uint32_t mech_allies(mech3::Mech *) override { return 1; }
        uint32_t mech_enemies(mech3::Mech *) override { return 2; }
        void *object_blip(void *, int32_t) override { return reinterpret_cast<void *>(0x3000); }
        void blip_draw_photo(void *, int32_t, int32_t) override { ++blip_photo_calls; }
        void *network_marker() override { return nullptr; }
        bool radar_shot(int32_t, float[3], bool *) override { return false; }
        int32_t mine_count() override { return 0; }
    };

    // Ours (#781): this fixture tests producers and retained HUD state without a framebuffer.
    struct FrozenHudHost : ztwod::Host {
        uint32_t unported(const char *, std::initializer_list<zgame::Arg>) override { return 0; }
        int primitive_calls = 0;
        int triangle_calls = 0;
        void blit(zimg::Texture *, int32_t, int32_t, int32_t, const ztwod::Rect *) override {
            ++primitive_calls;
        }
        void line(int32_t, int32_t, int32_t, int32_t, uint32_t) override { ++primitive_calls; }
        void line_dashed(int32_t, int32_t, int32_t, int32_t, uint32_t, int32_t) override {
            ++primitive_calls;
        }
        void line_list(const int32_t *points, int32_t count, const ztwod::Rect *,
                       uint32_t) override {
            ++primitive_calls;
            if (count == 3 && points[0] != points[2])
                ++triangle_calls;
        }
        void circle(int32_t, int32_t, int32_t, uint32_t, const ztwod::Rect *) override {
            ++primitive_calls;
        }
        void circle_noisy(int32_t, int32_t, int32_t, uint32_t, float,
                          const ztwod::Rect *) override {
            ++primitive_calls;
        }
        void polygon(const float *, int32_t, uint32_t, int32_t) override { ++primitive_calls; }
    } test_host;
    ztwod::Host *previous_host = &ztwod::host();
    ztwod::set_host(&test_host);
    mech3::HudHooks *previous_hooks = &mech3::hud_hooks();
    FrozenHudTestHooks test_hooks;
    mech3::set_hud_hooks(&test_hooks);

    mech3::Hud hud(reinterpret_cast<mech3::Mech *>(0x1000));
    hud.active = 1;
    hud.mfd.mode = 3;
    hud.radar.flags &= ~ztwod::kHidden;
    hud.radar.active = 1;
    hud.radar.radius = 50;
    // Set lazy FontText::needs_render and Image::queued to verify neither is mutated.
    hud.timer.needs_render = 1;
    zimg::Texture *saved_timer_image = hud.timer.image;
    zimg::Texture dummy_tex{};
    hud.compass.flags &= ~ztwod::kHidden;
    hud.compass.frame.image = &dummy_tex;
    hud.compass.frame.owned = 0;
    hud.compass.frame.queued = 1;
    hud.compass.frame.queue[0] = {1, 10, 20, {0, 0, 8, 8}};

    hud.draw_photo();

    EXPECT(test_host.primitive_calls > 0);
    EXPECT(test_hooks.nav_photo_calls == 1);
    EXPECT(test_hooks.map_photo_calls == 1);
    EXPECT(test_hooks.blip_photo_calls == 1);
    EXPECT(test_hooks.nav_update_calls == 0);
    EXPECT(test_hooks.map_update_calls == 0);
    EXPECT(hud.timer.needs_render == 1);
    EXPECT(hud.timer.image == saved_timer_image);
    EXPECT(hud.compass.frame.queued == 1);
    EXPECT(hud.compass.frame.queue[0].count == 1);

    // Ours (#781): selected contacts must emit transformed triangle vertices.
    hud.target.target = reinterpret_cast<void *>(0x4000);
    hud.draw_photo();
    EXPECT(test_host.triangle_calls > 0);
    EXPECT(test_hooks.blip_photo_calls == 1);
    EXPECT(hud.compass.frame.queue[0].count == 1);
    hud.target.target = nullptr;

    hud.compass.frame.image = nullptr;
    ztwod::set_host(previous_host);
    mech3::set_hud_hooks(previous_hooks);
}

namespace {

struct NodeSnapshot {
    zcls::Node *node = nullptr;
    uint8_t raw[sizeof(zcls::Node::raw)] = {};
    uint8_t object3d_raw[sizeof(zcls::Object3d::raw)] = {};
};

struct MissionSnapshot {
    uint32_t step = 0;
    float total_scaled = 0.0f;
    float total_raw = 0.0f;
    float step_total_scaled = 0.0f;
    float step_total_raw = 0.0f;
    float elapsed = 0.0f;
    uint32_t sim_rng = 0;
    uint32_t drawn_rng = 0;
    int32_t zone_mode = 0;
    uint8_t zone_list[4] = {};
    bool has_camera = false;
    uint8_t camera_node_raw[sizeof(zcls::Node::raw)] = {};
    uint8_t camera_data_raw[sizeof(zcls::Camera::raw)] = {};
    std::vector<NodeSnapshot> nodes;
};

MissionSnapshot capture_mission_snapshot(mech3::GameEngine &engine,
                                         const mech3::CoreState &mission) {
    MissionSnapshot snap;
    snap.step = zcls::frames().step;
    snap.total_scaled = ztimer::state().total_scaled;
    snap.total_raw = ztimer::state().total_raw;
    snap.step_total_scaled = mission.step_total_scaled_;
    snap.step_total_raw = mission.step_total_raw_;
    snap.elapsed = mission.elapsed_;
    snap.sim_rng = crt::msvc_rand_state();
    snap.drawn_rng = crt::msvc_drawn_rand_state();
    snap.zone_mode = zmod::zones().mode;
    std::memcpy(snap.zone_list, zmod::zones().list, sizeof snap.zone_list);

    zcls::Node *cam = engine.photo_camera_node();
    if (cam && cam->data && cam->cls() == 1) {
        snap.has_camera = true;
        std::memcpy(snap.camera_node_raw, cam->raw, sizeof snap.camera_node_raw);
        std::memcpy(snap.camera_data_raw, static_cast<const zcls::Camera *>(cam->data)->raw,
                    sizeof snap.camera_data_raw);
    }

    // Sample up to 16 live Object3d nodes (transforms, flags, caches, bounds).
    for (zcls::ListItem *item = zcls::list_head(zcls::kAllNodes); item && snap.nodes.size() < 16;
         item = item->next) {
        zcls::Node *n = item->node;
        if (!n || n->cls() != 5 || !n->data)
            continue;
        NodeSnapshot &ns = snap.nodes.emplace_back();
        ns.node = n;
        std::memcpy(ns.raw, n->raw, sizeof ns.raw);
        std::memcpy(ns.object3d_raw, static_cast<const zcls::Object3d *>(n->data)->raw,
                    sizeof ns.object3d_raw);
    }
    return snap;
}

bool snapshots_bit_identical(const MissionSnapshot &a, const MissionSnapshot &b,
                             bool require_exact_wall_totals) {
    if (a.step != b.step)
        return false;
    if (std::memcmp(&a.step_total_scaled, &b.step_total_scaled, sizeof a.step_total_scaled) != 0)
        return false;
    if (std::memcmp(&a.step_total_raw, &b.step_total_raw, sizeof a.step_total_raw) != 0)
        return false;
    if (std::memcmp(&a.total_scaled, &b.total_scaled, sizeof a.total_scaled) != 0)
        return false;
    if (std::memcmp(&a.elapsed, &b.elapsed, sizeof a.elapsed) != 0)
        return false;
    if (require_exact_wall_totals &&
        std::memcmp(&a.total_raw, &b.total_raw, sizeof a.total_raw) != 0) {
        return false;
    }
    if (a.sim_rng != b.sim_rng || a.drawn_rng != b.drawn_rng)
        return false;
    if (a.zone_mode != b.zone_mode || std::memcmp(a.zone_list, b.zone_list, 4) != 0)
        return false;
    if (a.has_camera != b.has_camera)
        return false;
    if (a.has_camera) {
        if (std::memcmp(a.camera_node_raw, b.camera_node_raw, sizeof a.camera_node_raw) != 0)
            return false;
        if (std::memcmp(a.camera_data_raw, b.camera_data_raw, sizeof a.camera_data_raw) != 0)
            return false;
    }
    if (a.nodes.size() != b.nodes.size())
        return false;
    for (size_t i = 0; i < a.nodes.size(); ++i) {
        if (std::memcmp(a.nodes[i].raw, b.nodes[i].raw, sizeof a.nodes[i].raw) != 0)
            return false;
        if (std::memcmp(a.nodes[i].object3d_raw, b.nodes[i].object3d_raw,
                        sizeof a.nodes[i].object3d_raw) != 0)
            return false;
    }
    return true;
}

// Clock with a 250 ms tick so ztimer clamps every live frame to exact max_dt,
// eliminating float32 wall-clock ULP drift across two-run determinism comparisons.
struct SteppingClock : platform::Clock {
    uint32_t now = 0;
    uint32_t ticks_ms() override { return now += 250; }
};

struct FixedSeedGuard {
    std::optional<uint32_t> saved = crt::rand_fixed_seed();
    explicit FixedSeedGuard(uint32_t seed) {
        crt::rand_fixed_seed() = seed;
        crt::msvc_srand(seed);
    }
    ~FixedSeedGuard() { crt::rand_fixed_seed() = saved; }
};

MissionSnapshot run_c1m1_headless(const char *write_name, uint32_t seed, bool insert_photo,
                                  int total_live_frames, int photo_at_frame, int photo_frames,
                                  bool *all_frozen_identical, bool *resumed_after_photo) {
    // Ours (#781): native frame counters span missions; each deterministic run
    // needs the same initial counter, including node update stamps.
    struct FrameCounterScope {
        zcls::Frames saved = zcls::frames();
        FrameCounterScope() { zcls::frames() = {}; }
        ~FrameCounterScope() { zcls::frames() = saved; }
    } frame_counters;
    SavedMounts keep;
    zutl::mounts() = zutl::Mounts{};
    zutl::mount(MW3_GAME_DIR);
    zutl::set_write_dir(temp_dir(write_name));
    mech3::reset_states();
    reset_process_state();
    mech3::missions() = mech3::Missions{};
    mech3::options() = mech3::Options{};
    FixedSeedGuard seed_guard(seed);

    FakeWindow window;
    FakeAlert alert;
    SteppingClock clock;
    FakeScreen screen;
    platform::SilentSoundOutput sound;
    mech3::MountFiles files;
    mech3::Platform p;
    p.window = &window;
    p.alert = &alert;
    p.clock = &clock;
    p.movie_clock = &fast_movie_clock();
    p.screen = &screen;
    p.sound = &sound;
    p.files = &files;

    MissionSnapshot final_snapshot;
    bool frozen_ok = true;
    bool resumed_ok = false;
    {
        mech3::GameEngine engine(p, "mech3.exe -nofmv");
        engine.quiet = true;
        mech3::Mech3App app(&engine);
        mech3::set_app(&app);
        EXPECT(app.init_instance());
        EXPECT(!mech3::arena::arena_headless());
        mech3::GameEngine::Launch l; // c1m1 campaign mission
        engine.set_launch(l);
        app.post_intro_ = &mech3::states().load;

        int live_frames = 0;
        int frozen_drawn = 0;
        bool in_photo = false;
        bool waiting_transition = false;
        MissionSnapshot entry_snapshot;
        bool done = false;

        engine.on_present = [&](int) {
            if (app.current() != &mech3::states().core)
                return;
            mech3::CoreState &core = mech3::states().core;
            if (in_photo) {
                ++frozen_drawn;
                const MissionSnapshot after = capture_mission_snapshot(engine, core);
                if (!snapshots_bit_identical(entry_snapshot, after, true))
                    frozen_ok = false;
                if (frozen_drawn < photo_frames) {
                    mech3::photo::Pose moved = core.photo_mode.entry_pose();
                    moved.eye[0] += static_cast<float>(frozen_drawn) * 1.5f;
                    moved.eye[1] += 3.0f;
                    moved.eye[2] -= static_cast<float>(frozen_drawn) * 0.75f;
                    moved.yaw += static_cast<float>(frozen_drawn) * 0.05f;
                    moved.pitch = 0.1f;
                    moved.roll = (frozen_drawn % 2 == 0) ? 0.08f : -0.08f;
                    moved.vertical_fov_degrees = 50.0f + static_cast<float>(frozen_drawn % 20);
                    core.photo_mode.set_pose(moved, 4.0f / 3.0f);
                    core.photo_mode.set_hud_shown((frozen_drawn % 2) == 0);
                } else {
                    core.photo_mode.exit();
                    const MissionSnapshot on_exit = capture_mission_snapshot(engine, core);
                    if (!snapshots_bit_identical(entry_snapshot, on_exit, true))
                        frozen_ok = false;
                    in_photo = false;
                    waiting_transition = true;
                }
                return;
            }
            if (waiting_transition) {
                // Transition frame is excluded from N live simulation frames.
                waiting_transition = false;
                return;
            }
            ++live_frames;
            if (insert_photo && live_frames == photo_at_frame) {
                // Capture the baseline snapshot BEFORE PhotoMode::enter() so enter()
                // itself is verified to preserve all simulation/camera/RNG state.
                entry_snapshot = capture_mission_snapshot(engine, core);
                if (core.photo_mode.enter(engine, core)) {
                    // The frontend snapshots body centres after entry. Its lazy centroid
                    // cache queries must preserve this same complete mission snapshot.
                    EXPECT(!mech3::photo_targets(engine).empty());
                    const MissionSnapshot after_enter = capture_mission_snapshot(engine, core);
                    if (!snapshots_bit_identical(entry_snapshot, after_enter, true))
                        frozen_ok = false;
                    in_photo = true;
                    mech3::photo::Pose moved = core.photo_mode.entry_pose();
                    moved.eye[1] += 2.0f;
                    core.photo_mode.set_pose(moved, 4.0f / 3.0f);
                    core.photo_mode.set_hud_shown(false);
                } else {
                    frozen_ok = false;
                }
                return;
            }
            if (live_frames >= total_live_frames) {
                final_snapshot = capture_mission_snapshot(engine, core);
                resumed_ok = final_snapshot.step > entry_snapshot.step &&
                             final_snapshot.total_scaled > entry_snapshot.total_scaled;
                done = true;
            }
        };

        CountingPump pump;
        pump.limit = 1500;
        pump.stop = [&] { return done; };
        app.run(pump);
        EXPECT(done);
        mech3::missions().cleanup(false);
        app.stop_game();
        app.exit_instance();
        mech3::set_app(nullptr);
    }
    zrdr::close_archives(true);
    mech3::reset_states();
    reset_process_state();
    mech3::missions() = mech3::Missions{};
    mech3::options() = mech3::Options{};
    if (all_frozen_identical)
        *all_frozen_identical = frozen_ok;
    if (resumed_after_photo)
        *resumed_after_photo = resumed_ok;
    return final_snapshot;
}

} // namespace

// Ours (#781): real headless c1m1 mission (real render_world, no GPU) verifying
// bit-identical snapshot across 32 frozen frames with moved pose + HUD toggling,
// exit, and resumed gameplay.
TEST(photo_mode_mission_c1m1_frozen_frames_preserve_state_headless) {
    if (!have_game())
        return;
    bool all_frozen_identical = false;
    bool resumed_after_photo = false;
    const MissionSnapshot final_snap = run_c1m1_headless(
        "photo_c1m1_frozen", 781u, true, 20, 10, 32, &all_frozen_identical, &resumed_after_photo);
    EXPECT(all_frozen_identical);
    EXPECT(resumed_after_photo);
    EXPECT(final_snap.has_camera);
    EXPECT(!final_snap.nodes.empty());
}

// Ours (#781): two fixed-seed headless c1m1 runs of the same N simulation frames,
// one with a 30-frame photo session inserted, must reach identical final state.
TEST(photo_mode_mission_c1m1_determinism_with_inserted_session_headless) {
    if (!have_game())
        return;
    const MissionSnapshot baseline =
        run_c1m1_headless("photo_c1m1_det_base", 781u, false, 20, 0, 0, nullptr, nullptr);
    bool frozen_ok = false;
    const MissionSnapshot with_photo =
        run_c1m1_headless("photo_c1m1_det_photo", 781u, true, 20, 10, 30, &frozen_ok, nullptr);
    EXPECT(frozen_ok);
    EXPECT(baseline.has_camera && with_photo.has_camera);
    EXPECT(!baseline.nodes.empty());
    EXPECT(snapshots_bit_identical(baseline, with_photo, false));
}

// Ours (#781): every required live eligibility fact is independently necessary.
TEST(photo_mode_entry_eligibility_rejects_every_excluded_boundary) {
    mech3::PhotoEligibility facts;
    facts.core_state = facts.mission = facts.player = facts.view = facts.camera = true;
    for (int kind : {1, 2, 4}) {
        facts.game_type = kind;
        EXPECT(mech3::photo_eligible(facts));
    }
    for (int kind : {-1, 0, 3, 5}) {
        facts.game_type = kind;
        EXPECT(!mech3::photo_eligible(facts));
    }
    facts.game_type = 1;
    for (bool mech3::PhotoEligibility::* required : {
             &mech3::PhotoEligibility::core_state, &mech3::PhotoEligibility::mission,
             &mech3::PhotoEligibility::player, &mech3::PhotoEligibility::view,
             &mech3::PhotoEligibility::camera}) {
        facts.*required = false;
        EXPECT(!mech3::photo_eligible(facts));
        facts.*required = true;
    }
    for (bool mech3::PhotoEligibility::* excluded : {
             &mech3::PhotoEligibility::multiplayer, &mech3::PhotoEligibility::network_active,
             &mech3::PhotoEligibility::session_open, &mech3::PhotoEligibility::excluded_launch}) {
        facts.*excluded = true;
        EXPECT(!mech3::photo_eligible(facts));
        facts.*excluded = false;
    }
}

TEST(photo_mode_target_snapshot_orders_player_mechs_vehicles_and_objects) {
    Fixture fixture;
    struct Facts : mech3::EntityFacts {
        std::vector<uint32_t> handles;
        mech3::EntityClass class_of(uint32_t object) override {
            for (size_t index = 0; index < handles.size(); ++index) {
                if (handles[index] != object) continue;
                if (index == 0) return mech3::EntityClass::plain;
                if (index == 1 || index == 4) return mech3::EntityClass::mech;
                if (index == 2) return mech3::EntityClass::vehicle;
                return mech3::EntityClass::target;
            }
            return mech3::EntityClass::none;
        }
        const char* pilot_name(uint32_t) override { return "fixture"; }
        const char* player_name() override { return "player"; }
        uint32_t player_vehicle() override { return handles[4]; }
        uint8_t target_e8(uint32_t) override { return 0; }
        void place(uint32_t object, float output[3]) override {
            output[0] = float(object); output[1] = 2; output[2] = 3;
        }
        void target_centre(uint32_t object, float output[3]) override {
            place(object, output);
            output[1] += 7.0f;
        }
    } facts;
    int objects[5] = {};
    for (int& object : objects) facts.handles.push_back(fixture.engine.handle_of(&object));
    auto* previous = &mech3::entity_facts();
    mech3::set_entity_facts(&facts);
    std::vector<uint32_t> candidates = facts.handles;
    candidates.push_back(facts.handles[1]);
    candidates.push_back(0);
    const auto targets = mech3::photo_target_snapshot(fixture.engine, facts.handles[4], candidates);
    EXPECT(targets.size() == 4); // hidden target and duplicate are omitted
    for (const auto &target : targets) EXPECT(target.position.centre[1] == 9.0f);
    if (targets.size() == 4) {
        EXPECT(targets[0].position.centre[0] == float(facts.handles[4]));
        EXPECT(targets[1].position.centre[0] == float(facts.handles[1]));
        EXPECT(targets[2].position.centre[0] == float(facts.handles[2]));
        EXPECT(targets[3].position.centre[0] == float(facts.handles[0]));
    }
    mech3::set_entity_facts(previous);
}

// Ours (#781): real hardware photo draw through zcls::render_world verifying
// actual transported ProducerView camera position+rotation (entry, free, orbit,
// resume), exterior/cockpit node visibility, and strict restoration without
// private game assets.
TEST(photo_mode_real_render_world_transports_camera_and_visibility_states) {
    struct RenderStateGuard {
        mech3::Rect old_render = mech3::render();
        zmth::MatrixStack old_stack = zmth::matrix_stack();
        zmth::View old_view = zmth::view();
        zmth::Projection old_projection = zmth::projection();
        std::unique_ptr<zcls::SceneWalk> old_walk =
            std::make_unique<zcls::SceneWalk>(zcls::scene_walk());
        zcls::WorldRenderHooks old_hooks = zcls::world_render_hooks();
        zmod::WalkState old_model_walk = zmod::walk_state();
        zmod::DrawState old_draw = zmod::draw_state();
        zmod::Lighting old_lighting = zmod::lighting();
        zmod::LightList old_lights = zmod::light_list();
        zmod::Zones old_zones = zmod::zones();
        zmod::ViewPolygon old_polygon = zmod::view_polygon();
        platform::Render3D *old_renderer = zvid::render3d();
        platform::DrawState old_device_draw = zvid::draw_state();
        zvid::DeviceState old_device_state = zvid::device_state();
        zvid::ProducerViewStateForTest old_producer = zvid::capture_producer_view_state_for_test();
        zcls::World *world_data = nullptr;

        RenderStateGuard() {
            zvid::set_render3d(nullptr);
            zmth::reset_stack();
            zcls::scene_walk().reset();
            zcls::world_render_hooks() = {};
            zmod::walk_state() = {};
            mech3::set_render_origin(0, 0);
            mech3::set_render_size(640, 480);
            zmod::draw_state().shadows = 0;
            zmod::zones().mode = 0;
        }
        ~RenderStateGuard() {
            if (world_data)
                zmod::retire_world_lights(world_data);
            zmth::matrix_stack() = old_stack;
            zmth::view() = old_view;
            zmth::projection() = old_projection;
            zcls::scene_walk() = *old_walk;
            zcls::world_render_hooks() = old_hooks;
            zmod::walk_state() = old_model_walk;
            mech3::render() = old_render;
            zmod::draw_state() = old_draw;
            zmod::lighting() = old_lighting;
            zmod::light_list() = old_lights;
            zmod::zones() = old_zones;
            zmod::view_polygon() = old_polygon;
            zvid::restore_producer_view_for_test(old_producer);
            zvid::set_render3d(old_renderer);
            zvid::draw_state() = old_device_draw;
            zvid::device_state() = old_device_state;
        }
    } render_guard;

    Fixture fixture;
    zcls::interp::clear();

    zcls::Node *exterior = zcls::object3d_create();
    zcls::Node *torso = zcls::object3d_create();
    zcls::Node *cockpit = zcls::object3d_create();
    zcls::Node *camera = zcls::camera_create();
    EXPECT(exterior && torso && cockpit && camera);
    if (!exterior || !torso || !cockpit || !camera)
        return;

    zcls::node_add_child(exterior, torso);
    zcls::node_add_child(torso, cockpit);
    zcls::node_add_child(torso, camera);
    zcls::node_set_active(exterior, 1);
    zcls::node_set_active(torso, 1);
    zcls::node_set_active(cockpit, 1);

    zcls::Node window_node{}, world_node{};
    zcls::Window window{};
    zcls::World world{};
    zcls::Partition partitions[25]{};
    zcls::Partition *rows[5]{};
    for (size_t row = 0; row < 5; ++row)
        rows[row] = &partitions[row * 5];
    window_node.put<int32_t>(0x34, 3);
    window_node.data = &window;
    window.put<int32_t>(8, 640);
    window.put<int32_t>(12, 480);
    world_node.put<int32_t>(0x34, 2);
    world_node.data = &world;
    world.rows = rows;
    world.put(0x34, -2000.0f);
    world.put(0x38, -2000.0f);
    world.put(0x44, 2000.0f);
    world.put(0x48, 2000.0f);
    world.put(0x64, 4000.0f);
    world.put(0x68, 4000.0f);
    world.put(0x74, 1.0f / 4000.0f);
    world.put(0x78, 1.0f / 4000.0f);
    world.put<int32_t>(0x88, 1);
    world.put<int32_t>(0x8c, 1);
    render_guard.world_data = &world;

    EXPECT(zcls::camera_set_world(camera, &world_node) == 0);
    EXPECT(zcls::camera_set_window(camera, &window_node) == 0);
    EXPECT(zcls::camera_set_clip(camera, 1.0f, 800.0f) == 0);
    EXPECT(zcls::camera_set_fov_angles(camera, 1.2f, 0.9f) == 0);

    const auto set_object_pose = [](zcls::Node *node, const float pos[3], const float rot[3]) {
        zmth::Mat34 matrix;
        const float scale[3] = {1.0f, 1.0f, 1.0f};
        zmth::push(&matrix);
        zmth::load_identity();
        zmth::euler(rot, pos, scale);
        zmth::pop();
        zcls::object3d_set_matrix(node, matrix.m);
    };
    const float ext_pos_a[3] = {40.0f, 10.0f, -60.0f};
    const float ext_rot_a[3] = {0.0f, 0.4f, 0.0f};
    const float torso_pos_a[3] = {0.0f, 6.0f, 0.0f};
    const float torso_rot_a[3] = {0.1f, 0.3f, 0.0f};
    set_object_pose(exterior, ext_pos_a, ext_rot_a);
    set_object_pose(torso, torso_pos_a, torso_rot_a);
    zcls::camera_set_position(camera, 0.0f, 1.5f, -0.5f);
    zcls::camera_set_rotation(camera, 0.05f, 0.0f, 0.0f);
    zcls::interp::record();

    const float ext_pos_b[3] = {44.0f, 10.0f, -56.0f};
    const float ext_rot_b[3] = {0.0f, 0.6f, 0.0f};
    set_object_pose(exterior, ext_pos_b, ext_rot_b);
    zcls::interp::record();

    auto *camera_data = static_cast<zcls::Camera *>(camera->data);
    camera_data->put<int32_t>(0x1e0, 1);

    // Observe the owned view at the actual device draw, after zvid binds it,
    // rather than sampling camera fields before the world starts emitting.
    struct PhotoDrawReceiver : platform::Render3D {
        platform::ProducerView current{}, observed{};
        int draws = 0;
        int camera_resets = 0, camera_frames = 0;
        void reset_drawn_camera_history() override { ++camera_resets; }
        void begin_drawn_frame(std::uintptr_t, std::uint32_t) override { ++camera_frames; }
        platform::ProducerViewRestoreToken exchange_producer_view(
            const platform::ProducerView &view) override {
            platform::ProducerViewRestoreToken token{};
            token.previous = current;
            current = view;
            return token;
        }
        void restore_producer_view(const platform::ProducerViewRestoreToken &token) noexcept override {
            current = token.previous;
        }
        void draw(platform::Primitive, const platform::TLVertex *, int count,
                  const platform::DrawState &) override {
            EXPECT(count == 1);
            observed = current;
            ++draws;
        }
        int32_t create_texture(int, int, const uint8_t *, uint8_t) override { return 0; }
        void release_texture(int32_t) override {}
        void update_texture(int32_t, int, int, const uint8_t *) override {}
        void set_viewport(int, int, int, int) override {}
        void clear(bool, uint8_t, uint8_t, uint8_t) override {}
        void begin_scene() override {}
        void end_scene() override {}
        void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
        void present() override {}
    } receiver;

    struct RealWorldPhotoEngine : DrawRecordingEngine {
        zcls::Node *exterior_node = nullptr;
        zcls::Node *cockpit_node_ptr = nullptr;
        mech3::Handle exterior_handle = 0;
        mech3::Handle cockpit_handle = 0;
        platform::ProducerView observed_producer{};
        PhotoDrawReceiver *receiver = nullptr;
        bool observed_world_exterior_active = false;
        bool observed_world_cockpit_active = false;
        int32_t observed_world_forced_zone = -1;
        int world_passes = 0;
        int cockpit_draws = 0;
        bool observed_cockpit_pass_exterior_active = false;
        bool observed_cockpit_pass_cockpit_active = false;

        explicit RealWorldPhotoEngine(const mech3::Platform &platform)
            : DrawRecordingEngine(platform) {}

        mech3::Handle vehicle_node(mech3::Handle) override { return exterior_handle; }
        mech3::Handle cockpit_node(mech3::Handle) override { return cockpit_handle; }
        void node_set_active(mech3::Handle node, int32_t on) override {
            if (auto *n = static_cast<zcls::Node *>(object_of(node)))
                zcls::node_set_active(n, on);
        }
        void view_draw_node(mech3::Handle, mech3::Handle part, mech3::Handle) override {
            if (part == cockpit_handle) {
                ++cockpit_draws;
                observed_cockpit_pass_exterior_active = (exterior_node->flags() & 4u) != 0;
                observed_cockpit_pass_cockpit_active = (cockpit_node_ptr->flags() & 4u) != 0;
            }
        }
        uint32_t vcall(mech3::Handle obj, uint32_t slot,
                       std::initializer_list<mech3::Arg> args) override {
            if (obj == fake_view && slot == 0x04) {
                if (zcls::Node *cam = photo_camera_node()) {
                    const zvid::ProducerPurposeScope purpose(
                        platform::ProducerPurpose::MainWorld);
                    zcls::render_world(cam, 0);
                }
                return 0;
            }
            return DrawRecordingEngine::vcall(obj, slot, args);
        }
    };

    RealWorldPhotoEngine engine(Fixture::platform(fixture.clock, fixture.music));
    engine.exterior_node = exterior;
    engine.cockpit_node_ptr = cockpit;
    engine.receiver = &receiver;
    zvid::set_render3d(&receiver);
    engine.exterior_handle = engine.handle_of(exterior);
    engine.cockpit_handle = engine.handle_of(cockpit);
    mech3::Mech3App application(&engine);
    mech3::set_app(&application);
    application.activate();
    auto &mission = fixture.mission;
    mission.renderer_ = mech3::CoreState::kHardware;

    auto &hooks = zcls::world_render_hooks();
    hooks.ctx = &engine;
    hooks.begin_scene = [](void *context) {
        auto &eng = *static_cast<RealWorldPhotoEngine *>(context);
        ++eng.world_passes;
        const int before = eng.receiver->draws;
        const float screen_point[3] = {320.0f, 240.0f, 0.5f};
        zvid::draw_point(screen_point, 0xffffu, 255);
        EXPECT(eng.receiver->draws == before + 1);
        eng.observed_producer = eng.receiver->observed;
        EXPECT(!eng.receiver->current.present); // binding restored after the draw
        eng.observed_world_exterior_active = (eng.exterior_node->flags() & 4u) != 0;
        eng.observed_world_cockpit_active = (eng.cockpit_node_ptr->flags() & 4u) != 0;
        if (zcls::Node *cam = eng.photo_camera_node(); cam && cam->data) {
            eng.observed_world_forced_zone =
                static_cast<const zcls::Camera *>(cam->data)->get<int32_t>(0x1e0);
        }
    };

    mech3::mission_fixed_step().reset();
    mech3::mission_fixed_step().feed(0.0166666667); // alpha == 0.5

    const zcls::Camera original_camera = *camera_data;
    uint8_t saved_camera_raw[sizeof(zcls::Node::raw)];
    uint8_t saved_exterior_raw[sizeof(zcls::Node::raw)];
    uint8_t saved_cockpit_raw[sizeof(zcls::Node::raw)];
    std::memcpy(saved_camera_raw, camera->raw, sizeof saved_camera_raw);
    std::memcpy(saved_exterior_raw, exterior->raw, sizeof saved_exterior_raw);
    std::memcpy(saved_cockpit_raw, cockpit->raw, sizeof saved_cockpit_raw);

    const auto expect_restored = [&] {
        EXPECT(std::memcmp(camera_data->raw, original_camera.raw, sizeof original_camera.raw) == 0);
        EXPECT(std::memcmp(camera->raw, saved_camera_raw, sizeof saved_camera_raw) == 0);
        EXPECT(std::memcmp(exterior->raw, saved_exterior_raw, sizeof saved_exterior_raw) == 0);
        EXPECT(std::memcmp(cockpit->raw, saved_cockpit_raw, sizeof saved_cockpit_raw) == 0);
        EXPECT((exterior->flags() & 4u) != 0);
        EXPECT((cockpit->flags() & 4u) != 0);
    };

    const auto expected_transported_camera = [](const mech3::photo::Pose &pose) {
        constexpr float kPi = 3.14159265358979323846f;
        const float rot[3] = {-pose.pitch, pose.yaw + kPi, pose.roll};
        const float scale[3] = {1.0f, 1.0f, 1.0f};
        zmth::Mat34 world_matrix;
        zmth::push(&world_matrix);
        zmth::load_identity();
        zmth::euler(rot, pose.eye, scale);
        world_matrix = zmth::matrix_stack().matrix();
        zmth::pop();
        const zmth::View saved_view = zmth::view();
        zmth::set_view(world_matrix);
        const zmth::Mat34 transported = zmth::view().camera;
        zmth::view() = saved_view;
        return transported;
    };

    // Capture exact interpolated entry camera matrix for comparison.
    zmth::Mat34 expected_entry_camera;
    {
        zcls::interp::PhotoDrawScope scope(mech3::mission_fixed_step().alpha());
        zmth::Mat34 slot;
        zmth::push(&slot);
        zcls::camera_update(camera);
        expected_entry_camera = zmth::view().camera;
        zmth::pop();
    }
    expect_restored();

    engine.set_mission_view(engine.fake_view, engine.handle_of(camera));
    EXPECT(mission.photo_mode.enter(engine, mission));
    expect_restored();

    const int entry_camera_resets = receiver.camera_resets;

    // 1. Untouched cockpit entry: exterior hidden during render_world, cockpit drawn explicitly,
    //    transported ProducerView camera matches interpolated parented cockpit pose.
    EXPECT(!mission.update());
    EXPECT(engine.world_passes == 1);
    EXPECT(receiver.camera_frames == 0 && receiver.camera_resets == entry_camera_resets + 1);
    EXPECT(engine.observed_producer.present);
    EXPECT(engine.observed_producer.purpose == platform::ProducerPurpose::MainWorld);
    EXPECT(!engine.observed_world_exterior_active);
    EXPECT(engine.observed_world_forced_zone == 1);
    EXPECT(engine.cockpit_draws == 1);
    EXPECT(engine.observed_cockpit_pass_exterior_active);
    EXPECT(engine.observed_cockpit_pass_cockpit_active);
    for (int i = 0; i < 12; ++i)
        EXPECT(near(engine.observed_producer.camera[i], expected_entry_camera.m[i]));
    expect_restored();

    // 2. Untouched cockpit H-off: exterior stays hidden, cockpit/HUD omitted.
    engine.cockpit_draws = 0;
    engine.frame_calls.clear();
    mission.photo_mode.set_hud_shown(false);
    EXPECT(!mission.update());
    EXPECT(engine.world_passes == 2);
    EXPECT(!engine.observed_world_exterior_active);
    EXPECT(engine.cockpit_draws == 0);
    EXPECT(!has_call(engine.frame_calls, "hud_draw_photo"));
    expect_restored();

    // 3. Free-camera custom pose with HUD on: exterior visible, attached cockpit hidden,
    //    transported MainWorld camera position, rotation and FOV match the custom pose.
    mech3::photo::Pose free_pose = mission.photo_mode.entry_pose();
    free_pose.eye[0] = -25.0f;
    free_pose.eye[1] = 35.0f;
    free_pose.eye[2] = 90.0f;
    free_pose.pitch = 0.22f;
    free_pose.yaw = -0.85f;
    free_pose.roll = 0.14f;
    free_pose.vertical_fov_degrees = 42.0f;
    mission.photo_mode.set_pose(free_pose, 16.0f / 9.0f);
    mission.photo_mode.set_hud_shown(true);
    engine.cockpit_draws = 0;
    engine.frame_calls.clear();
    EXPECT(!mission.update());
    EXPECT(engine.world_passes == 3);
    EXPECT(engine.observed_producer.present);
    EXPECT(engine.observed_producer.purpose == platform::ProducerPurpose::MainWorld);
    EXPECT(engine.observed_world_exterior_active);
    EXPECT(!engine.observed_world_cockpit_active);
    EXPECT(engine.observed_world_forced_zone == 0);
    EXPECT(engine.cockpit_draws == 0);
    EXPECT(has_call(engine.frame_calls, "hud_draw_photo"));
    const zmth::Mat34 expected_free_cam = expected_transported_camera(free_pose);
    for (int i = 0; i < 12; ++i)
        EXPECT(near(engine.observed_producer.camera[i], expected_free_cam.m[i]));
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    EXPECT(near(engine.observed_producer.projection.fov_v, 42.0f * kDegToRad));
    expect_restored();

    // 4. Orbit-camera custom pose with HUD off: transported MainWorld camera position+rotation
    //    match mech3::photo::Camera in Mode::Orbit; exterior visible, cockpit hidden.
    mech3::photo::Camera orbit_camera;
    orbit_camera.begin(free_pose);
    mech3::photo::Target orbit_target{};
    orbit_target.centre[0] = 42.0f;
    orbit_target.centre[1] = 16.0f;
    orbit_target.centre[2] = -58.0f;
    orbit_camera.set_targets({orbit_target});
    orbit_camera.set_mode(mech3::photo::Mode::Orbit);
    orbit_camera.frame_target();
    mech3::photo::Input orbit_input{};
    orbit_input.look_right = 1.0f;
    orbit_input.look_down = -0.5f;
    orbit_input.forward = 0.5f;
    const mech3::photo::Pose orbit_pose = orbit_camera.update(orbit_input, 0.2f);
    mission.photo_mode.set_pose(orbit_pose, 4.0f / 3.0f);
    mission.photo_mode.set_hud_shown(false);
    engine.cockpit_draws = 0;
    engine.frame_calls.clear();
    EXPECT(!mission.update());
    EXPECT(engine.world_passes == 4);
    EXPECT(engine.observed_world_exterior_active);
    EXPECT(!engine.observed_world_cockpit_active);
    EXPECT(engine.cockpit_draws == 0);
    EXPECT(!has_call(engine.frame_calls, "hud_draw_photo"));
    const zmth::Mat34 expected_orbit_cam = expected_transported_camera(orbit_pose);
    for (int i = 0; i < 12; ++i)
        EXPECT(near(engine.observed_producer.camera[i], expected_orbit_cam.m[i]));
    expect_restored();

    // 5. Leave (kResumeTransition): first frame returns to untouched cockpit visibility and pose.
    mission.photo_mode.exit();
    engine.cockpit_draws = 0;
    engine.frame_calls.clear();
    EXPECT(!mission.update());
    EXPECT(engine.world_passes == 5);
    EXPECT(receiver.camera_frames == 0 && receiver.camera_resets == entry_camera_resets + 5);
    EXPECT(!engine.observed_world_exterior_active);
    EXPECT(engine.observed_world_forced_zone == 1);
    EXPECT(engine.cockpit_draws == 1);
    EXPECT(engine.observed_cockpit_pass_exterior_active);
    EXPECT(engine.observed_cockpit_pass_cockpit_active);
    EXPECT(has_call(engine.frame_calls, "hud_draw_photo"));
    for (int i = 0; i < 12; ++i)
        EXPECT(near(engine.observed_producer.camera[i], expected_entry_camera.m[i]));
    expect_restored();

    mission.photo_mode.teardown();
    engine.set_mission_view(0, 0);
    zcls::interp::clear();
    zcls::node_delete(camera);
    zcls::node_delete(cockpit);
    zcls::node_delete(torso);
    zcls::node_delete(exterior);
    mech3::set_app(&fixture.application);
}
