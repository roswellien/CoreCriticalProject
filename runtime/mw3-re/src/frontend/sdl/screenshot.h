#pragma once

#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Ours (#781): owned output-resolution ARGB pixels are encoded off the frame thread.
// Only the resolved writable profile is accepted; generated PNGs live in its screenshots child.
namespace sdlfe {
struct ScreenshotRequest {
  std::uint64_t identifier{};
  std::string write_directory;
};

enum class ScreenshotStatus { accepted, busy, success, failure };

struct ScreenshotResult {
  std::uint64_t identifier{};
  ScreenshotStatus status{ScreenshotStatus::failure};
  std::string path;
  std::string error;
};

struct ScreenshotImage {
  std::vector<std::uint32_t> argb;
  int width{}, height{};
};

// One writer is used serially. A fixed timestamp lets fixtures exercise real filesystem
// collisions without accepting arbitrary filenames or changing the production clock.
class ScreenshotWriter {
 public:
  explicit ScreenshotWriter(
      std::optional<std::chrono::system_clock::time_point> fixed_timestamp = std::nullopt);
  ScreenshotResult write(const ScreenshotRequest& request, const ScreenshotImage& image);

 private:
  std::optional<std::chrono::system_clock::time_point> fixed_timestamp_;
  std::uint64_t counter_{};
};

// Producer-thread state. An unread result occupies the one slot too, so rapid requests
// cannot silently discard a completion. The async job owns its writer, request and pixels.
class ScreenshotCapture {
 public:
  ScreenshotStatus request(ScreenshotRequest request);
  bool needs_pixels() const { return pending_.has_value(); }
  void submit(ScreenshotImage image);
  void fail(std::string error);
  std::optional<ScreenshotResult> take_result();

 private:
  std::optional<ScreenshotRequest> pending_;
  std::optional<ScreenshotResult> completed_;
  std::future<ScreenshotResult> writing_;
  std::uint64_t writing_identifier_{};
  std::shared_ptr<ScreenshotWriter> writer_;
};

// Presentation clocks remain independent of guest time. Held wall seconds are removed
// on release; callers bypass this helper entirely for benchmark timestamps.
class PhotoDetailTime {
 public:
  void hold(bool held, double wall_seconds);
  bool held() const { return held_; }
  double sample(double presentation_seconds);

 private:
  bool held_{};
  double hold_started_{}, removed_seconds_{}, last_seconds_{};
};
}  // namespace sdlfe
