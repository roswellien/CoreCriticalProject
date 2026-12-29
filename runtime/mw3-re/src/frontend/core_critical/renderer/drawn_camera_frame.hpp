#pragma once
#include "camera_history.hpp"
#include "platform/drawn_camera.h"
#include <limits>
#include <optional>
#include <utility>

namespace mw34::temporal {
// Collection is tied to CoreState's blended draw scope. Neither a packet nor
// an EndScene owns this clock, and a sealed packet owns all of its values.
class DrawnFrame {
public:
  struct Packet {
    std::uint64_t frame{};
    std::array<std::optional<platform::DrawnCamera>, 2> views;
    std::uintptr_t controller{};
    std::uint32_t mode{};
    Reset reset{Reset::none};
  };
  void begin(std::uintptr_t controller, std::uint32_t mode) {
    if (active_ || frame_ == std::numeric_limits<std::uint64_t>::max())
      throw std::runtime_error("Invalid drawn camera frame sequence");
    packet_ = {};
    packet_.frame = frame_ + 1;
    packet_.controller = controller;
    packet_.mode = mode;
    packet_.reset = std::exchange(deferred_reset_, Reset::none);
    active_ = true;
  }
  void observe(const platform::DrawnCamera& camera);
  void invalidate(Reset reason) {
    auto& reset = active_ ? packet_.reset : deferred_reset_;
    if (reset == Reset::none || reset == Reset::transition)
      reset = reason;
    // A transition fences the previous frame; only a bad draw loses its camera.
    if (active_ && reason != Reset::transition)
      packet_.views = {};
  }
  // Returns an owned copy of the active packet without advancing the completed
  // frame clock or ending the active scope. Call commit() only once backend
  // completion succeeds, or abort() if completion fails or is skipped.
  Packet prepare() const {
    if (!active_)
      throw std::runtime_error("Drawn camera frame completed twice");
    return packet_;
  }
  void commit() {
    if (!active_)
      throw std::runtime_error("Drawn camera frame completed twice");
    frame_ = packet_.frame;
    active_ = false;
    packet_ = {};
  }
  Packet abort() {
    if (!active_)
      throw std::runtime_error("Drawn camera frame completed twice");
    invalidate(Reset::missing);
    packet_.frame = 0;
    active_ = false;
    return std::exchange(packet_, Packet{});
  }
  Packet finish(bool drawn = true) {
    if (!drawn)
      return abort();
    Packet packet = prepare();
    commit();
    return packet;
  }
  bool active() const { return active_; }
  std::uint64_t completed_frame() const { return frame_; }

private:
  Packet packet_;
  std::uint64_t frame_{};
  Reset deferred_reset_{Reset::none};
  bool active_{};
};

inline Snapshot snapshot(const platform::DrawnCamera& camera,
                         const DrawnFrame::Packet& frame, unsigned role) {
  Snapshot result;
  result.view = {camera.context, camera.node, camera.data, role};
  result.frame = frame.frame;
  result.load_epoch = camera.view.mission_epoch;
  result.camera_epoch = camera.cut_epoch;
  result.viewport = camera.window;
  result.controller = frame.controller;
  result.mode = frame.mode;
  std::memcpy(result.camera.data(), camera.view.camera, sizeof(camera.view.camera));
  result.inverse = camera.inverse;
  const auto& projection = camera.view.projection;
  result.projection = {projection.near_z, projection.fx, projection.fy,
                       projection.cx, projection.cy, projection.far_z};
  result.far_clip = projection.far_z;
  const auto& rectangle = camera.view.camera_rect;
  if (camera.view.camera_rect_available && rectangle.x >= 0 && rectangle.y >= 0 &&
      rectangle.width > 0 && rectangle.height > 0)
    result.viewport_rect = {unsigned(rectangle.x), unsigned(rectangle.y),
                            unsigned(rectangle.width), unsigned(rectangle.height)};
  const auto& canvas = camera.view.canvas;
  if (camera.view.canvas_available && canvas.x >= 0 && canvas.y >= 0 &&
      canvas.width > 0 && canvas.height > 0)
    result.canvas_rect = {unsigned(canvas.x), unsigned(canvas.y),
                          unsigned(canvas.width), unsigned(canvas.height)};
  else
    result.canvas_rect = result.viewport_rect;
  return result;
}

inline void DrawnFrame::observe(const platform::DrawnCamera& camera) {
  if (!active_ || (packet_.reset != Reset::none && packet_.reset != Reset::transition))
    return;
  const auto purpose = camera.view.purpose;
  if (!camera.view.present ||
      (purpose != platform::ProducerPurpose::MainWorld &&
       purpose != platform::ProducerPurpose::WorldZoom))
    return;
  const unsigned role = purpose == platform::ProducerPurpose::MainWorld ? 0 : 1;
  if (!packet_.views[role]) {
    packet_.views[role] = camera;
    return;
  }
  const auto& previous = *packet_.views[role];
  const auto same_rect = [](const platform::ProducerRect& a, const platform::ProducerRect& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
  };
  // Compare captured storage, including all 21 projection floats. Numeric
  // Snapshot equality omits derived projection fields, treats signed zero as
  // equal and can raise guest FP exceptions on a signalling NaN. Projection
  // has no padding (asserted in producer_view.h); camera is a float array.
  // A new walk's producer_generation is deliberately not camera identity.
  const bool same_capture =
      previous.context == camera.context && previous.node == camera.node &&
      previous.data == camera.data && previous.window == camera.window &&
      previous.cut_epoch == camera.cut_epoch && previous.inverse == camera.inverse &&
      previous.view.record_version == camera.view.record_version &&
      previous.view.mission_epoch == camera.view.mission_epoch &&
      previous.view.mission.world_index == camera.view.mission.world_index &&
      previous.view.mission.number == camera.view.mission.number &&
      previous.view.camera_rect_available == camera.view.camera_rect_available &&
      previous.view.canvas_available == camera.view.canvas_available &&
      (!camera.view.camera_rect_available ||
       same_rect(previous.view.camera_rect, camera.view.camera_rect)) &&
      (!camera.view.canvas_available || same_rect(previous.view.canvas, camera.view.canvas)) &&
      std::memcmp(previous.view.camera, camera.view.camera, sizeof(camera.view.camera)) == 0 &&
      std::memcmp(&previous.view.projection, &camera.view.projection,
                  sizeof(camera.view.projection)) == 0 &&
      std::memcmp(&previous.view.clip_near, &camera.view.clip_near,
                  sizeof(camera.view.clip_near)) == 0;
  if (!same_capture)
    invalidate(Reset::ambiguous);
}

struct AppliedJitter {
  std::array<float, 2> offset{};
  std::uint32_t phase{};
  std::uint32_t phase_count{};
};

inline void observe_packet(History& history, const DrawnFrame::Packet& packet,
                            std::uintptr_t target, std::uintptr_t attachment,
                            const std::array<unsigned, 6>& sizes,
                            const std::array<AppliedJitter, 2>& jitter = {}) {
  if (packet.reset != Reset::none)
    history.invalidate(packet.reset);
  if (!packet.views[0] && (packet.reset == Reset::none || packet.reset == Reset::transition))
    history.invalidate(Reset::missing);
  for (unsigned role = 0; role < packet.views.size(); ++role) {
    if (!packet.views[role]) continue;
    auto current = snapshot(*packet.views[role], packet, role);
    current.target = target;
    current.attachment = attachment;
    current.sizes = sizes;
    current.jitter = jitter[role].offset;
    current.jitter_phase = jitter[role].phase;
    current.jitter_phase_count = jitter[role].phase_count;
    history.observe(std::make_shared<const Snapshot>(std::move(current)));
  }
}
}  // namespace mw34::temporal
