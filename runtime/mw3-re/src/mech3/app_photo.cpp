// Ours (#781): frozen photo-mode frame rendering for CoreState.
// Entry point: CoreState::draw_photo_frame().
// Draws the frozen world from the borrowed photo camera inside strictly
// restoring interpolation and RNG scopes, bypassing all simulation, input,
// action lists, sound updates, shadow updates, HUD updates and message-box
// updates. Synchronous on the game thread; writes no files.
#include "mech3/app_states.h"

#include <algorithm>
#include <cmath>

#include "crt/msvc_rand.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/interp.h"
#include "gamez/ztwod/twod_weather.h"
#include "mech3/app.h"
#include "mech3/photo_camera.h"

namespace mech3 {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegreesToRadians = kPi / 180.0f;

float clamped_vertical_fov_degrees(float vertical_fov_degrees) {
    if (!std::isfinite(vertical_fov_degrees))
        return 60.0f;
    return std::clamp(vertical_fov_degrees, photo::kMinimumVerticalFov, photo::kMaximumVerticalFov);
}

// Borrow the mission camera node for this photo draw only. PhotoDrawScope
// strictly restores the full Camera struct and node flags on exit.
void apply_borrowed_photo_camera(zcls::Node *camera_node, const PhotoMode &photo_mode) {
    if (!camera_node || camera_node->cls() != 1 || !camera_node->data)
        return;
    auto *camera_data = static_cast<zcls::Camera *>(camera_node->data);
    if (!photo_mode.has_custom_pose()) {
        // PhotoDrawScope::apply(entry_alpha) already placed the camera at its exact
        // displayed (interpolated) position, rotation, and FOV. Leaving them and
        // forced-zone mode (+0x1e0) in place avoids any round-trip drift on default
        // photo frames.
        return;
    }

    // Clear forced-zone mode (+0x1e0) so render_world's ground probe chooses the
    // detached camera's visibility zones and rebuilds culling for the new pose.
    camera_data->put<int32_t>(0x1e0, 0);

    // Ours (#781): custom poses are world-space even for a torso-parented cockpit.
    // Borrow only the raw parent count, restored by PhotoDrawScope. Leave parent
    // arrays, child arrays and scene lists untouched; no relink callbacks run.
    camera_node->put<int32_t>(0x54, 0);
    camera_data->put<uint32_t>(0x10, camera_data->get<uint32_t>(0x10) | 4u);
    const photo::Pose pose = photo_mode.pose();
    zcls::camera_set_rotation(camera_node, -pose.pitch, pose.yaw + kPi, pose.roll);
    zcls::camera_set_position(camera_node, pose.eye[0], pose.eye[1], pose.eye[2]);
    const float vertical_degrees = clamped_vertical_fov_degrees(pose.vertical_fov_degrees);
    const float horizontal_degrees =
        photo::horizontal_fov_degrees(vertical_degrees, photo_mode.draw_aspect());
    // Ours (#781): Pose supplies actual angles, independent of gameplay zoom
    // divisors. The enclosing scope restores the original divisors and FOV.
    camera_data->put(0xd8, 1.0f);
    camera_data->put(0xdc, 1.0f);
    zcls::camera_set_fov_angles(camera_node, horizontal_degrees * kDegreesToRadians,
                                vertical_degrees * kDegreesToRadians);
}

struct ScopedWeatherRects {
    const ztwod::Rect *saved[2] = {};
    ScopedWeatherRects() {
        saved[0] = ztwod::weather_layer().rects[0];
        saved[1] = ztwod::weather_layer().rects[1];
    }
    ~ScopedWeatherRects() {
        ztwod::weather_layer().rects[0] = saved[0];
        ztwod::weather_layer().rects[1] = saved[1];
    }
};

struct ScopedGlobalLightOff {
    Engine &engine;
    int32_t saved_light;
    explicit ScopedGlobalLightOff(Engine &target_engine)
        : engine(target_engine), saved_light(target_engine.model_global_light()) {
        engine.model_set_global_light(0);
    }
    ~ScopedGlobalLightOff() { engine.model_set_global_light(saved_light); }
};

struct ScopedNodeShadow {
    Engine &engine;
    Handle node;
    ScopedNodeShadow(Engine &target_engine, Handle target_node)
        : engine(target_engine), node(target_node) {
        if (node)
            engine.node_set_shadow(node, 1);
    }
    ~ScopedNodeShadow() {
        if (node)
            engine.node_set_shadow(node, 0);
    }
};

void draw_cockpit_part(Engine &engine, Handle part) {
    if (!part)
        return;
    const Handle view = engine.player_view();
    engine.view_draw_node(engine.field32(view, 0x4), part, engine.field32(view, 0x14));
}

// Borrow exterior/cockpit active flags inside PhotoDrawScope only; the scope
// restores every node's original flags on exit without relinking the tree.
void prepare_photo_vehicle_visibility(Engine &engine, Handle vehicle, bool cockpit_view,
                                      bool custom_pose) {
    if (!vehicle)
        return;
    const Handle exterior_node = engine.vehicle_node(vehicle);
    if (custom_pose) {
        if (exterior_node)
            engine.node_set_active(exterior_node, 1);
        // Attached cockpit shell/dashboard can be parented under the torso;
        // hide it during exterior world passes regardless of the HUD switch.
        if (const Handle cockpit_node = engine.cockpit_node(vehicle))
            engine.node_set_active(cockpit_node, 0);
    } else if (cockpit_view) {
        // Match live draw_* paths: hide the player's exterior hull for the
        // cockpit world pass so it does not enclose the cockpit camera.
        if (exterior_node)
            engine.node_set_active(exterior_node, 0);
    }
}

void draw_photo_hardware(Engine &engine, Handle vehicle, bool cockpit_view, bool custom_pose,
                         bool hud_shown) {
    const Handle render_rectangle = engine.render_rect();
    engine.display_rect();
    const Handle window_rectangle = engine.window_rect();
    engine.video_clear_b(window_rectangle);
    // Reuse the last prepared shadow state; never call update_shadows() while frozen.
    const Handle back_buffer = engine.video_back_buffer();
    const Handle depth_buffer = engine.display_depth();
    engine.render_set_target(engine.video_target(), render_rectangle, depth_buffer, back_buffer);
    engine.scene_begin_3d();
    prepare_photo_vehicle_visibility(engine, vehicle, cockpit_view, custom_pose);
    const Handle scene = engine.scene_begin();
    engine.vcall(engine.player_view(), 0x04, {});
    if (hud_shown && vehicle)
        engine.hud_zoom_photo();
    engine.weather_rect(0, window_rectangle);
    engine.video_begin_3d();
    engine.weather_draw_photo();
    engine.video_end_3d();
    engine.video_begin_scene();
    engine.video_draw_3d();
    engine.video_end_scene();
    if (cockpit_view && !custom_pose && hud_shown && vehicle) {
        if (const Handle exterior_node = engine.vehicle_node(vehicle))
            engine.node_set_active(exterior_node, 1);
        {
            ScopedGlobalLightOff light_scope(engine);
            draw_cockpit_part(engine, engine.cockpit_node(vehicle));
        }
        draw_cockpit_part(engine, engine.arm_node(vehicle, 0x394));
        draw_cockpit_part(engine, engine.arm_node(vehicle, 0x398));
    }
    engine.view_camera_refresh(engine.player_view());
    if (vehicle) {
        ScopedNodeShadow shadow_scope(engine, engine.cockpit_node(vehicle));
        engine.camera_draw_scene(engine.field32(engine.field32(engine.player_view(), 0x4), 0x38),
                                 scene);
    }
    engine.end_gameplay_world();
    if (hud_shown) {
        engine.hud_draw3d_photo();
        engine.video_begin_3d();
        engine.hud_draw_photo();
        engine.video_end_3d();
    }
}

void draw_photo_software(Engine &engine, Handle vehicle, bool cockpit_view, bool custom_pose,
                         bool hud_shown) {
    const Handle render_rectangle = engine.render_rect();
    engine.display_rect();
    const Handle window_rectangle = engine.window_rect();
    engine.video_set_frame_mode(0);
    engine.video_clear(window_rectangle);
    const Handle back_buffer = engine.video_back_buffer();
    const Handle depth_buffer = engine.display_depth();
    engine.render_set_target(engine.video_target(), render_rectangle, depth_buffer, back_buffer);
    prepare_photo_vehicle_visibility(engine, vehicle, cockpit_view, custom_pose);
    const Handle scene = engine.scene_begin();
    engine.vcall(engine.player_view(), 0x04, {});
    engine.scene_draw(scene);
    engine.weather_rect(0, render_rectangle);
    engine.video_lock();
    engine.weather_draw_photo();
    engine.render_flush(window_rectangle);
    engine.render_finish();
    engine.video_unlock();
    if (cockpit_view && !custom_pose && hud_shown && vehicle) {
        if (const Handle exterior_node = engine.vehicle_node(vehicle))
            engine.node_set_active(exterior_node, 1);
        draw_cockpit_part(engine, engine.arm_node(vehicle, 0x394));
        draw_cockpit_part(engine, engine.arm_node(vehicle, 0x398));
        draw_cockpit_part(engine, engine.cockpit_node(vehicle));
        engine.scene_draw(scene);
    }
    engine.view_camera_refresh(engine.player_view());
    engine.scene_end(scene);
    engine.scene_set_scale(0, 1.0f);
    engine.scene_present();
    engine.scene_reset();
    if (hud_shown) {
        engine.video_lock();
        engine.hud_draw_photo();
        engine.video_unlock();
    }
}

// Ours (#781): mirror draw_doubled's view-window switch. Both rectangles take
// the same extent, so the existing scale factors stay valid and need no update.
void set_photo_view_window(Engine &engine, Handle rectangle) {
    const Handle data = engine.field32(engine.player_view(), 0x8);
    for (int coordinate = 0; coordinate < 4; ++coordinate) {
        const uint32_t value = engine.field32(rectangle, 4 * coordinate);
        engine.set_field32(data, 0x8 + 4 * coordinate, value);
        engine.set_field32(data, 0x18 + 4 * coordinate, value);
    }
    engine.set_field8(data, 0x28, 0);
    const int32_t left = static_cast<int32_t>(engine.field32(data, 0x8));
    const int32_t top = static_cast<int32_t>(engine.field32(data, 0xc));
    const int32_t right = static_cast<int32_t>(engine.field32(data, 0x10));
    const int32_t bottom = static_cast<int32_t>(engine.field32(data, 0x14));
    const Handle window = engine.field32(data, 0x4);
    engine.window_set_size(window, right - left, bottom - top);
    engine.window_set_origin(window, left, top);
}

void draw_photo_doubled(Engine &engine, Handle vehicle, bool cockpit_view, bool custom_pose,
                        bool hud_shown) {
    const Handle render_rectangle = engine.render_rect();
    const Handle display_rectangle = engine.display_rect();
    const Handle window_rectangle = engine.window_rect();
    engine.video_set_frame_mode(0);
    engine.video_clear(window_rectangle);
    const Handle back_buffer = engine.video_buffer_cd0();
    const Handle front_buffer = engine.video_front_buffer();
    const Handle view_rectangle = engine.field32(engine.player_view(), 0x8) + 0x8;
    engine.render_set_target(engine.video_buffer_ca0(), view_rectangle, front_buffer, back_buffer);
    prepare_photo_vehicle_visibility(engine, vehicle, cockpit_view, custom_pose);
    const Handle scene = engine.scene_begin();
    engine.vcall(engine.player_view(), 0x04, {});
    engine.scene_draw(scene);
    if (cockpit_view && !custom_pose && hud_shown && vehicle) {
        if (const Handle exterior_node = engine.vehicle_node(vehicle))
            engine.node_set_active(exterior_node, 1);
        draw_cockpit_part(engine, engine.arm_node(vehicle, 0x394));
        engine.scene_draw(scene);
        draw_cockpit_part(engine, engine.arm_node(vehicle, 0x398));
        engine.scene_draw(scene);
        draw_cockpit_part(engine, engine.cockpit_node(vehicle));
        engine.scene_draw(scene);
    }
    engine.weather_rect(0, render_rectangle);
    engine.video_begin_3d();
    engine.weather_draw_photo();
    engine.video_end_3d();
    engine.video_double(render_rectangle, display_rectangle);
    engine.video_lock();
    engine.render_flush(window_rectangle);
    engine.view_camera_refresh(engine.player_view());
    engine.scene_set_scale_b(2.0f);
    engine.scene_end(scene);
    set_photo_view_window(engine, window_rectangle); // Ours (#781): present at the doubled size.
    engine.window_apply(engine.field32(engine.field32(engine.player_view(), 0x4), 0x38));
    engine.scene_set_scale(0, 1.0f);
    engine.scene_present();
    set_photo_view_window(engine, render_rectangle); // Ours (#781): subsequent draws use render size.
    engine.scene_reset();
    engine.video_unlock();
    if (hud_shown) {
        engine.video_lock();
        engine.hud_draw_photo();
        engine.video_unlock();
    }
}

} // namespace

bool CoreState::draw_photo_frame() {
    Engine &engine = e();
    {
        crt::PhotoFrameRandom random_scope;
        zcls::interp::PhotoDrawScope interpolation_scope(photo_mode.entry_alpha());
        ScopedWeatherRects weather_rects_scope;
        apply_borrowed_photo_camera(engine.photo_camera_node(), photo_mode);

        const Handle view = engine.player_view();
        const Handle target = view ? engine.field32(view, 0x64) : 0;
        const Handle vehicle = target ? engine.vcall(target, 0x50, {}) : 0;
        bool cockpit_view = false;
        if (vehicle) {
            const Handle camera_mode = engine.field32(view, 0x58);
            cockpit_view = camera_mode && engine.field32(camera_mode, 0x4) == 1;
        }
        const bool custom_pose = photo_mode.has_custom_pose();
        const bool hud_shown = photo_mode.hud_shown();

        switch (renderer_) {
        case kSoftware:
            draw_photo_software(engine, vehicle, cockpit_view, custom_pose, hud_shown);
            break;
        case kDoubled:
            draw_photo_doubled(engine, vehicle, cockpit_view, custom_pose, hud_shown);
            break;
        case kHardware:
            draw_photo_hardware(engine, vehicle, cockpit_view, custom_pose, hud_shown);
            break;
        default:
            break;
        }
    }
    engine.video_flip(0, 0, 0, 0);
    return false;
}

} // namespace mech3
