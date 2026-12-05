#pragma once

#include <SDL3/SDL.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "mech3/photo_mode.h"

// Ours (#781): mission-only frontend control of the existing owned photo session.
// Events update a detached camera on a monotonic clock; pre_present submits bounded
// text textures unless the completed frame is being captured. Only the renderer
// writes files, below the supplied resolved writable profile directory.
namespace mech3 { class GameEngine; }
namespace sdlfe {
class SdlInput;
class FrameRenderer;
// Ours (#781): keep launch admission testable without opening the native game window.
struct WatchArgs;
bool photo_launch_allowed(const WatchArgs& watch, bool network_host, const std::string& network_join);
class PhotoModeView {
 public:
  PhotoModeView(mech3::GameEngine& engine, SdlInput& input, FrameRenderer& renderer,
                std::string write_directory);
  ~PhotoModeView();
  bool handle(const SDL_Event& event);
  void update();
  void pre_present();
  // The eligibility source and monotonic clock can be supplied by authored fixtures.
  std::function<bool()> eligible;
  std::function<uint64_t()> now_ns;
  const mech3::photo::Camera& camera() const { return camera_; }
  bool legend_shown() const { return legend_; }
  bool overlay_visible() const;

 private:
  bool mission_eligible() const;
  void clear_input();
  void leave();
  void capture();
  void poll_capture();
  void warn_conflict(const char* action, unsigned scan, unsigned modifiers);
  std::string hotkey_name(unsigned scan, unsigned modifiers) const;
  void text(const std::string& line, float top);
  struct TextCache;
  mech3::GameEngine& engine_;
  SdlInput& input_;
  FrameRenderer& renderer_;
  std::string write_directory_;
  mech3::photo::Camera camera_;
  std::vector<mech3::PhotoTarget> targets_;
  std::unique_ptr<TextCache> text_cache_;
  bool held_[SDL_SCANCODE_COUNT] = {};
  bool swallowed_[SDL_SCANCODE_COUNT] = {};
  bool camera_changed_ = false; // Ours (#781): discrete camera actions also publish a pose.
  bool capture_waiting_ = false;
  bool session_ = false, focused_ = true, legend_ = true, conflict_warned_ = false;
  mech3::photo::Input pending_;
  uint64_t last_ns_ = 0, capture_identifier_ = 0;
  std::string status_;
  // A screenshot taken during play must not leave its message on screen for the
  // rest of the mission, so the status line is dropped a few seconds after it is set.
  uint64_t status_set_ns_ = 0;
  void set_status(std::string message);
  uint64_t monotonic_ns() const;
};
} // namespace sdlfe
