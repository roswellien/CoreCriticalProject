// Ours (#781): mission photo controls and capture-safe frontend text submission.
#include "frontend/sdl/photo_mode_view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

#include "frontend/sdl/replay_ui.h"
#include "frontend/sdl/sdl_input.h"
#include "frontend/sdl/sdl_render3d.h"
#include "gamez/zclass/list.h"
#include "gamez/zutil/ztimer.h"
#include "mech3/app_engine.h"
#include "mech3/app_states.h"
#include "frontend/sdl/watch_launch.h"

namespace sdlfe {
namespace {
unsigned modifiers(SDL_Keymod value) {
  return ((value & SDL_KMOD_ALT) ? 1u : 0u) | ((value & SDL_KMOD_CTRL) ? 2u : 0u) |
         ((value & SDL_KMOD_SHIFT) ? 4u : 0u);
}
bool input_event(Uint32 type) {
  return (type >= SDL_EVENT_KEY_DOWN && type <= SDL_EVENT_TEXT_EDITING_CANDIDATES) ||
         (type >= SDL_EVENT_MOUSE_MOTION && type <= SDL_EVENT_MOUSE_WHEEL) ||
         (type >= SDL_EVENT_JOYSTICK_AXIS_MOTION && type <= SDL_EVENT_JOYSTICK_BUTTON_UP) ||
         (type >= SDL_EVENT_GAMEPAD_AXIS_MOTION && type <= SDL_EVENT_GAMEPAD_BUTTON_UP);
}

}

// Ours (#781): excluded launches retain their existing input interceptors and clocks.
bool photo_launch_allowed(const WatchArgs& watch, bool network_host, const std::string& network_join) {
  return watch.arena_path.empty() && watch.replay_path.empty() && watch.replay3d_path.empty() &&
         !watch.benchmark_run && watch.benchmark_path.empty() && !network_host && network_join.empty();
}

// Textures remain alive through presentation. Evict only at the next frame boundary.
struct PhotoModeView::TextCache {
  struct Texture { int32_t handle; int width; int height; };
  FrameRenderer& renderer;
  TextRenderer font;
  std::map<std::string, Texture> textures;
  explicit TextCache(FrameRenderer& value) : renderer(value) { font.open(); }
  ~TextCache() { clear(); }
  void clear() {
    for (const auto& item : textures) renderer.release_texture(item.second.handle);
    textures.clear();
  }
};

PhotoModeView::PhotoModeView(mech3::GameEngine& engine, SdlInput& input, FrameRenderer& renderer,
                           std::string write_directory)
    : engine_(engine), input_(input), renderer_(renderer), write_directory_(std::move(write_directory)) {
  input_.photo_input_enabled = true;
}
PhotoModeView::~PhotoModeView() {
  if (session_) leave();
  if (capture_waiting_ && renderer_.png_capture_pending()) {
    // No further frame can supply pixels during shutdown. No file was written.
    std::printf("mw3: screenshot failure: shutdown before frame readback\n");
    capture_waiting_ = false;
  }
  // The renderer already owns the encoding job and its destructor waits too.
  // Collect its result here while the frontend still owns the completion log.
  while (capture_waiting_) {
    poll_capture();
    if (capture_waiting_) SDL_Delay(1);
  }
  input_.photo_input_enabled = false;
}

bool PhotoModeView::mission_eligible() const {
  return eligible ? eligible() : mech3::photo_mission_eligible(engine_);
}
void PhotoModeView::clear_input() {
  std::fill(std::begin(held_), std::end(held_), false);
  pending_ = {};
  camera_changed_ = false; // Ours (#781): no deferred action survives focus loss or exit.
  last_ns_ = 0;
}
void PhotoModeView::leave() {
  auto& photo = mech3::states().core.photo_mode;
  if (photo.frozen()) {
    photo.exit();
  }
  input_.set_photo_quarantine(false);
  renderer_.set_photo_time_hold(false);
  session_ = false;
  targets_.clear();
  clear_input();
}

void PhotoModeView::warn_conflict(const char* action, unsigned scan, unsigned mods) {
  if (conflict_warned_) return;
  const auto* map = zin::current_map();
  if (!map || !map->bindings) return;
  const unsigned key = scan | (mods << 8);
  for (int command = 0; command < map->count; ++command) {
    const unsigned binding = map->bindings[command];
    if ((binding & 0x7ffu) != key && ((binding >> 11) & 0x7ffu) != key) continue;
    std::printf("mw3: photo hotkey conflict: %s (%s) overrides game command %d; rebind it in Controls\n",
                action, hotkey_name(scan, mods).c_str(), command);
    conflict_warned_ = true;
    return;
  }
}

uint64_t PhotoModeView::monotonic_ns() const { return now_ns ? now_ns() : SDL_GetTicksNS(); }

void PhotoModeView::set_status(std::string message) {
  status_ = std::move(message);
  if (status_.size() > 512) status_.resize(512);
  status_set_ns_ = monotonic_ns();
}

void PhotoModeView::capture() {
  if (!mission_eligible()) return;
  const auto result = renderer_.request_png_capture({++capture_identifier_, write_directory_});
  if (result == ScreenshotStatus::accepted) capture_waiting_ = true;
  else if (result == ScreenshotStatus::busy) set_status("Screenshot busy; wait for completion");
  else if (result != ScreenshotStatus::accepted) {
    set_status("Screenshot request failed");
    std::printf("mw3: screenshot failure: request rejected\n");
  }
}

bool PhotoModeView::handle(const SDL_Event& event) {
  if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_WINDOW_FOCUS_GAINED) {
    focused_ = event.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
    // Ours (#781): releases while unfocused will never clear these hotkey edges.
    std::fill(std::begin(swallowed_), std::end(swallowed_), false);
    clear_input();
    return false;
  }
  if (session_ && !mech3::states().core.photo_mode.frozen()) leave();
  if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
    const auto scan = event.key.scancode;
    if (scan < 0 || scan >= SDL_SCANCODE_COUNT) return session_;
    const bool down = event.type == SDL_EVENT_KEY_DOWN;
    if (swallowed_[scan]) {
      if (!down) swallowed_[scan] = false;
      return true;
    }
    if (!session_ && !mission_eligible()) return false;
    const auto& keys = input_.photo_hotkeys();
    const unsigned dik = dik_from_scancode(scan);
    if (down && input_.photo_key_blocked(dik)) return true; // Ours (#781): held across focus regain.
    const unsigned mods = modifiers(event.key.mod);
    const bool photo_key = dik == keys.photo.scan && mods == keys.photo.mods;
    const bool capture_key = dik == keys.screenshot.scan && mods == keys.screenshot.mods;
    if (down && (photo_key || capture_key)) {
      if (event.key.repeat) return true;
      swallowed_[scan] = true;
      input_.reserve_photo_key(static_cast<uint8_t>(dik));
      warn_conflict(photo_key ? "Photo mode" : "Screenshot", dik, mods);
      if (photo_key) {
        if (session_) leave();
        else if (mech3::states().core.photo_mode.enter(engine_, mech3::states().core)) {
          session_ = true;
          legend_ = true;
          clear_input();
          camera_.begin(mech3::states().core.photo_mode.entry_pose());
          targets_ = mech3::photo_targets(engine_);
          std::vector<mech3::photo::Target> positions;
          for (const auto& target : targets_) positions.push_back(target.position);
          camera_.set_targets(positions);
          input_.set_photo_quarantine(true);
          renderer_.set_photo_time_hold(true);
        }
      } else capture();
      return true;
    }
    if (!session_) return false;
    if (event.key.repeat) return true;
    held_[scan] = down;
    if (!down) return true;
    switch (scan) {
      case SDL_SCANCODE_ESCAPE:
        swallowed_[scan] = true;
        input_.reserve_photo_key(static_cast<uint8_t>(dik));
        leave();
        break;
      case SDL_SCANCODE_C:
        if (camera_.mode() == mech3::photo::Mode::Free) camera_.frame_target();
        else camera_.set_mode(mech3::photo::Mode::Free);
        camera_changed_ = true;
        break;
      case SDL_SCANCODE_TAB:
      case SDL_SCANCODE_RIGHTBRACKET:
      case SDL_SCANCODE_LEFTBRACKET: {
        const bool orbit = camera_.mode() == mech3::photo::Mode::Orbit;
        camera_.cycle_target(scan == SDL_SCANCODE_LEFTBRACKET ? -1 : 1);
        if (orbit) camera_.frame_target();
        camera_changed_ = true;
        break;
      }
      case SDL_SCANCODE_R: camera_.reset(); camera_changed_ = true; break;
      case SDL_SCANCODE_H: mech3::states().core.photo_mode.toggle_hud_shown(); break;
      case SDL_SCANCODE_F1: legend_ = !legend_; break;
      case SDL_SCANCODE_EQUALS:
      case SDL_SCANCODE_KP_PLUS: pending_.speed_steps += 1; break;
      case SDL_SCANCODE_MINUS:
      case SDL_SCANCODE_KP_MINUS: pending_.speed_steps -= 1; break;
      default: break;
    }
    return true;
  }
  if (!session_) return false;
  if (event.type == SDL_EVENT_MOUSE_MOTION && focused_) {
    pending_.look_dx += event.motion.xrel;
    pending_.look_dy += event.motion.yrel;
  }
  if (event.type == SDL_EVENT_MOUSE_WHEEL && focused_) pending_.fov_steps += event.wheel.y;
  return input_event(event.type);
}

void PhotoModeView::update() {
  if (capture_waiting_) poll_capture();
  if (!session_) return;
  if (!mech3::states().core.photo_mode.frozen() || !mission_eligible()) { leave(); return; }
  if (!focused_) return;
  const uint64_t now = monotonic_ns();
  const float seconds = last_ns_ && now >= last_ns_ ? static_cast<float>((now - last_ns_) * 1e-9) : 0;
  last_ns_ = now;
  pending_.forward = float(held_[SDL_SCANCODE_W]) - float(held_[SDL_SCANCODE_S]);
  pending_.right = float(held_[SDL_SCANCODE_D]) - float(held_[SDL_SCANCODE_A]);
  pending_.up = float(held_[SDL_SCANCODE_E]) - float(held_[SDL_SCANCODE_Q]);
  pending_.look_right = float(held_[SDL_SCANCODE_RIGHT]) - float(held_[SDL_SCANCODE_LEFT]);
  pending_.look_down = float(held_[SDL_SCANCODE_DOWN]) - float(held_[SDL_SCANCODE_UP]);
  pending_.roll = float(held_[SDL_SCANCODE_X]) - float(held_[SDL_SCANCODE_Z]);
  pending_.fov = float(held_[SDL_SCANCODE_PAGEDOWN]) - float(held_[SDL_SCANCODE_PAGEUP]);
  pending_.fast = held_[SDL_SCANCODE_LSHIFT] || held_[SDL_SCANCODE_RSHIFT];
  pending_.slow = held_[SDL_SCANCODE_LCTRL] || held_[SDL_SCANCODE_RCTRL];
  int left, top, width, height;
  renderer_.viewport(&left, &top, &width, &height);
  if (input_.window) SDL_GetWindowSizeInPixels(input_.window, &width, &height);
  // Ours (#781): viewport() reports logical coordinates, while both renderers
  // fit the 3D pixel target to the effective frame shape in the actual window.
  const auto fitted = fit_rect(float(width), float(height), input_.effective_shape());
  const float aspect = fitted.h > 0 ? fitted.w / fitted.h : 1.0f;
  const bool timed_camera_input = seconds > 0 && (pending_.forward || pending_.right ||
      pending_.up || pending_.look_right || pending_.look_down || pending_.roll || pending_.fov);
  const bool camera_input = camera_changed_ || timed_camera_input || pending_.look_dx ||
      pending_.look_dy || pending_.fov_steps;
  const auto pose = camera_.update(pending_, seconds);
  // Ours (#781): untouched frames retain exact entry matrices/FOV, including zoom.
  if (camera_input) mech3::states().core.photo_mode.set_pose(pose, aspect);
  camera_changed_ = false;
  pending_ = {};
}

std::string PhotoModeView::hotkey_name(unsigned scan, unsigned mods) const {
  std::string name;
  if (mods & 1) name += "Alt+";
  if (mods & 2) name += "Ctrl+";
  if (mods & 4) name += "Shift+";
  for (int code = 0; code < SDL_SCANCODE_COUNT; ++code) {
    if (dik_from_scancode(static_cast<SDL_Scancode>(code)) == scan) {
      const char* label = SDL_GetScancodeName(static_cast<SDL_Scancode>(code));
      return name + (label && *label ? label : "Key");
    }
  }
  return name + "Key " + std::to_string(scan);
}

bool PhotoModeView::overlay_visible() const {
  // F1 hides the key list inside photo mode. A screenshot result during ordinary play
  // is still shown, so a hidden key list never silently swallows "Saved ...".
  const bool key_list_visible = session_ && legend_;
  const bool play_status_visible = !session_ && !status_.empty();
  return !renderer_.png_capture_pending() && (key_list_visible || play_status_visible);
}

void PhotoModeView::text(const std::string& line, float top) {
  if (!text_cache_) text_cache_ = std::make_unique<TextCache>(renderer_);
  auto found = text_cache_->textures.find(line);
  if (found == text_cache_->textures.end()) {
    SDL_Surface* surface = text_cache_->font.render(line, {240, 240, 240, 255});
    if (!surface) return;
    SDL_Surface* rgba = SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(surface);
    if (!rgba) return;
    std::vector<uint8_t> pixels(static_cast<size_t>(rgba->w) * rgba->h * 4);
    for (int row = 0; row < rgba->h; ++row)
      std::memcpy(pixels.data() + static_cast<size_t>(row) * rgba->w * 4,
                  static_cast<const uint8_t*>(rgba->pixels) + static_cast<size_t>(row) * rgba->pitch,
                  static_cast<size_t>(rgba->w) * 4);
    TextCache::Texture texture{renderer_.create_texture(rgba->w, rgba->h, pixels.data(), 4), rgba->w, rgba->h};
    SDL_DestroySurface(rgba);
    if (texture.handle < 0) return;
    found = text_cache_->textures.emplace(line, texture).first;
  }
  const auto& texture = found->second;
  const float left = 12, right = left + texture.width, bottom = top + texture.height;
  const platform::TLVertex vertices[4] = {
      {left, top, 1, 1, 0xffffffffu, 0xff000000u, 0, 0},
      {right, top, 1, 1, 0xffffffffu, 0xff000000u, 1, 0},
      {right, bottom, 1, 1, 0xffffffffu, 0xff000000u, 1, 1},
      {left, bottom, 1, 1, 0xffffffffu, 0xff000000u, 0, 1}};
  platform::DrawState state;
  state.texture = texture.handle;
  state.sharp = true;
  state.blend = true;
  state.depth_write = false;
  state.depth_always = true;
  state.alpha_modulate = true;
  state.address_u = state.address_v = 3;
  renderer_.draw(platform::Primitive::kFan, vertices, 4, state);
}

void PhotoModeView::poll_capture() {
  if (auto result = renderer_.take_png_capture_result()) {
    if (result->status == ScreenshotStatus::success) {
      set_status("Saved " + result->path);
      std::printf("mw3: screenshot saved: %s\n", result->path.c_str());
    } else {
      set_status("Screenshot failed: " + result->error);
      std::printf("mw3: screenshot failure: %s\n", result->error.c_str());
    }
    capture_waiting_ = false;
  }
}

void PhotoModeView::pre_present() {
  // Never-opened mode has only this cheap check on the ordinary frame path.
  if (!session_ && status_.empty() && !capture_waiting_) return;
  if (capture_waiting_) poll_capture();
  constexpr uint64_t kStatusShownNanoseconds = 4'000'000'000ull;
  const bool status_expired =
      !status_.empty() && monotonic_ns() - status_set_ns_ > kStatusShownNanoseconds;
  if (status_expired) status_.clear();
  if (!session_ && !mission_eligible()) return;
  // Renderer capture reads the frame on present: omit ALL frontend text on that frame.
  if (!overlay_visible()) return;
  if (text_cache_ && text_cache_->textures.size() > 48) text_cache_->clear();
  if (session_) {
    const auto& keys = input_.photo_hotkeys();
    text("Photo mode | " + hotkey_name(keys.photo.scan, keys.photo.mods) + "/Esc: leave | " +
         hotkey_name(keys.screenshot.scan, keys.screenshot.mods) + ": PNG | F1: key list/status", 12);
    text("W/A/S/D: fly | Q/E: down/up | Mouse/arrows: look | Z/X: roll", 34);
    text("PgUp/PgDn/wheel: FOV | Shift/Ctrl: fast/slow | +/-: speed | R: roll/FOV reset", 56);
    text("C: free/orbit | Tab/]: next target | [: previous | H: HUD/cockpit", 78);
    char values[160];
    std::snprintf(values, sizeof values, "%s | FOV %.1f deg | Speed %.1f m/s | HUD %s",
                  camera_.mode() == mech3::photo::Mode::Orbit ? "Orbit" : "Free",
                  camera_.pose().vertical_fov_degrees, camera_.movement_speed(),
                  mech3::states().core.photo_mode.hud_shown() ? "on" : "off");
    text(values, 100);
    if (!targets_.empty()) text("Target: " + targets_[camera_.target_index()].name, 122);
  }
  if (!status_.empty()) text(status_, session_ ? 144.0f : 12.0f);
  renderer_.flush();  // The SDL backend presents completed runs, unlike Vulkan auto-flush.
}
} // namespace sdlfe
