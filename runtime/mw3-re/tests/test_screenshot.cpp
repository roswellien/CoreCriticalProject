// Ours (#781): authored pixels exercise the writer and request lifecycle without a GPU.
// These cases establish file contents/ownership, not live renderer readback correctness.
#include "check.h"
#include "frontend/sdl/screenshot.h"
#include "frontend/sdl/sdl_render3d.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <thread>

namespace {
namespace fs = std::filesystem;
using sdlfe::ScreenshotStatus;

fs::path screenshot_root(const char* name) {
  const auto root = fs::path(MW3_TEST_TMP) / name;
  fs::create_directories(root);
  return root;
}

sdlfe::ScreenshotImage authored_image() {
  return {{0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu,
           0xff102030u, 0xffabcdefu}, 3, 2};
}

std::string contents(const fs::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

std::chrono::system_clock::time_point fixed_timestamp() {
  return std::chrono::system_clock::time_point(std::chrono::milliseconds(1234));
}

std::optional<sdlfe::ScreenshotResult> wait_result(sdlfe::FrameRenderer& renderer) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  do {
    if (auto result = renderer.take_png_capture_result()) return result;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  } while (std::chrono::steady_clock::now() < deadline);
  return std::nullopt;
}

struct ScreenshotRenderer : sdlfe::FrameRenderer {
  unsigned reads{}, flushes{}, presents{};
  bool read_succeeds{true}, read_throws{};
  bool ok() const override { return true; }
  int32_t create_texture(int, int, const uint8_t*, uint8_t) override { return -1; }
  void release_texture(int32_t) override {}
  void update_texture(int32_t, int, int, const uint8_t*) override {}
  void set_viewport(int, int, int, int) override {}
  void clear(bool, uint8_t, uint8_t, uint8_t) override {}
  void begin_scene() override {}
  void end_scene() override {}
  void draw(platform::Primitive, const platform::TLVertex*, int,
            const platform::DrawState&) override {}
  void set_fog_color(uint8_t, uint8_t, uint8_t) override {}
  void capture_next(const char*) override {}
  void flush() override { ++flushes; }
  bool viewport(int* x, int* y, int* width, int* height) const override {
    *x = *y = 0; *width = 3; *height = 2;
    return true;
  }
  void set_shape(const sdlfe::FrameShape*) override {}
  void present() override {
    capture_png_frame();
    ++presents;
  }
  bool read_back(std::vector<uint32_t>* pixels, int* width, int* height) override {
    ++reads;
    if (read_throws) throw std::runtime_error("authored readback failure");
    if (!read_succeeds) return false;
    auto image = authored_image();
    *pixels = std::move(image.argb), *width = image.width, *height = image.height;
    return true;
  }
};
}  // namespace

TEST(screenshot_png_signature_dimensions_orientation_and_unicode) {
  const auto root = screenshot_root("screenshot-pixels") / fs::u8path(u8"caf\u00e9-\u65e5\u672c");
  fs::create_directory(root);
  sdlfe::ScreenshotWriter writer(fixed_timestamp());
  const auto image = authored_image();
  const auto result = writer.write({17, root.u8string()}, image);
  EXPECT(result.identifier == 17 && result.status == ScreenshotStatus::success);
  EXPECT(result.error.empty() && fs::u8path(result.path).parent_path() == root / "screenshots");
  const auto encoded = contents(fs::u8path(result.path));
  EXPECT(encoded.size() > 24 && encoded.substr(0, 8) == std::string("\x89PNG\r\n\x1a\n", 8));
  SDL_Surface* decoded = SDL_LoadPNG(result.path.c_str());
  EXPECT(decoded != nullptr);
  if (!decoded) return;
  EXPECT(decoded->w == 3 && decoded->h == 2);
  SDL_Surface* converted = SDL_ConvertSurface(decoded, SDL_PIXELFORMAT_ARGB8888);
  EXPECT(converted != nullptr);
  if (converted) {
    for (int y = 0; y < image.height; ++y) {
      const auto* row = reinterpret_cast<const uint32_t*>(
          static_cast<const uint8_t*>(converted->pixels) + y * converted->pitch);
      for (int x = 0; x < image.width; ++x)
        EXPECT(row[x] == image.argb[static_cast<size_t>(y) * image.width + x]);
    }
  }
  SDL_DestroySurface(converted);
  SDL_DestroySurface(decoded);
}

TEST(screenshot_preserves_existing_files_and_uses_monotonic_counter) {
  const auto root = screenshot_root("screenshot-collisions");
  const auto directory = root / "screenshots";
  fs::create_directory(directory);
  const auto foreign_temporary = directory / "screenshot-1234-0.tmp";
  const auto existing_png = directory / "screenshot-1234-1.png";
  std::ofstream(foreign_temporary, std::ios::binary) << "another process owns this";
  std::ofstream(existing_png, std::ios::binary) << "keep this existing screenshot";
  sdlfe::ScreenshotWriter writer(fixed_timestamp());
  const auto result = writer.write({3, root.u8string()}, authored_image());
  EXPECT(result.status == ScreenshotStatus::success);
  EXPECT(fs::u8path(result.path).filename() == "screenshot-1234-2.png");
  EXPECT(contents(foreign_temporary) == "another process owns this");
  EXPECT(contents(existing_png) == "keep this existing screenshot");
  EXPECT(!fs::exists(directory / "screenshot-1234-1.tmp"));
  EXPECT(!fs::exists(directory / "screenshot-1234-2.tmp"));
  const auto second = writer.write({4, root.u8string()}, authored_image());
  EXPECT(second.status == ScreenshotStatus::success);
  EXPECT(fs::u8path(second.path).filename() == "screenshot-1234-3.png");
}

TEST(screenshot_concurrent_writers_never_replace_a_published_png) {
  const auto root = screenshot_root("screenshot-concurrent");
  auto first_image = authored_image();
  auto second_image = authored_image();
  second_image.argb[0] = 0xff887766u;
  auto save = [root](sdlfe::ScreenshotImage image) {
    sdlfe::ScreenshotWriter writer(fixed_timestamp());
    return writer.write({5, root.u8string()}, image);
  };
  auto first = std::async(std::launch::async, save, first_image);
  auto second = std::async(std::launch::async, save, second_image);
  const auto first_result = first.get(), second_result = second.get();
  EXPECT(first_result.status == ScreenshotStatus::success);
  EXPECT(second_result.status == ScreenshotStatus::success);
  EXPECT(first_result.path != second_result.path);
  EXPECT(contents(fs::u8path(first_result.path)) != contents(fs::u8path(second_result.path)));
  for (const auto& entry : fs::directory_iterator(root / "screenshots"))
    EXPECT(entry.path().extension() == ".png");
}

TEST(screenshot_real_directory_and_publication_failures_clean_owned_temporary) {
  const auto blocked_root = screenshot_root("screenshot-blocked-directory");
  std::ofstream(blocked_root / "screenshots") << "existing file";
  sdlfe::ScreenshotWriter blocked_writer(fixed_timestamp());
  const auto blocked = blocked_writer.write({7, blocked_root.u8string()}, authored_image());
  EXPECT(blocked.status == ScreenshotStatus::failure && !blocked.error.empty());
  EXPECT(contents(blocked_root / "screenshots") == "existing file");

  const auto root = screenshot_root("screenshot-blocked-publication");
  const auto destination = root / "screenshots" / "screenshot-1234-0.png";
  fs::create_directories(destination);
  std::ofstream(destination / "keep.txt") << "owned by somebody else";
  sdlfe::ScreenshotWriter writer(fixed_timestamp());
  const auto failed = writer.write({8, root.u8string()}, authored_image());
  EXPECT(failed.status == ScreenshotStatus::failure && !failed.error.empty());
  EXPECT(failed.path.empty() && contents(destination / "keep.txt") == "owned by somebody else");
  EXPECT(!fs::exists(root / "screenshots" / "screenshot-1234-0.tmp"));
  EXPECT(std::distance(fs::directory_iterator(root / "screenshots"), fs::directory_iterator{}) == 1);

  const auto missing = root / "missing" / "profile";
  const auto missing_result = writer.write({9, missing.u8string()}, authored_image());
  EXPECT(missing_result.status == ScreenshotStatus::failure && !fs::exists(root / "missing"));
}

TEST(screenshot_invalid_pixels_fail_before_creating_files) {
  const auto root = screenshot_root("screenshot-invalid-pixels");
  sdlfe::ScreenshotWriter writer;
  for (const auto& image : {sdlfe::ScreenshotImage{}, sdlfe::ScreenshotImage{{1}, 2, 2},
                            sdlfe::ScreenshotImage{{1}, -1, 1}}) {
    const auto result = writer.write({10, root.u8string()}, image);
    EXPECT(result.status == ScreenshotStatus::failure && !result.error.empty());
  }
  EXPECT(!fs::exists(root / "screenshots"));
}

TEST(screenshot_owned_requests_busy_results_and_no_request_idle_path) {
  const auto root = screenshot_root("screenshot-request");
  ScreenshotRenderer renderer;
  renderer.present();
  EXPECT(renderer.reads == 0 && renderer.flushes == 0 && renderer.presents == 1);
  EXPECT(!renderer.png_capture_pending() && !renderer.take_png_capture_result());
  sdlfe::ScreenshotRequest request{42, root.u8string()};
  EXPECT(renderer.request_png_capture(request) == ScreenshotStatus::accepted);
  request.identifier = 999, request.write_directory.clear();
  EXPECT(renderer.png_capture_pending());
  EXPECT(renderer.request_png_capture({43, root.u8string()}) == ScreenshotStatus::busy);
  renderer.present();
  EXPECT(renderer.reads == 1 && renderer.flushes == 1 && renderer.presents == 2);
  EXPECT(!renderer.png_capture_pending());
  // Completion, even if already finished on disk, remains owned until consumed.
  EXPECT(renderer.request_png_capture({44, root.u8string()}) == ScreenshotStatus::busy);
  const auto result = wait_result(renderer);
  EXPECT(result && result->identifier == 42 && result->status == ScreenshotStatus::success);
  EXPECT(result && fs::u8path(result->path).parent_path() == root / "screenshots");
  EXPECT(!renderer.take_png_capture_result());
  renderer.present();
  EXPECT(renderer.reads == 1 && renderer.flushes == 1 && renderer.presents == 3);
}

TEST(screenshot_readback_and_write_failures_are_results_and_still_present) {
  const auto root = screenshot_root("screenshot-request-failures");
  ScreenshotRenderer renderer;
  for (const bool throws : {false, true}) {
    renderer.read_succeeds = false, renderer.read_throws = throws;
    EXPECT(renderer.request_png_capture({53, root.u8string()}) == ScreenshotStatus::accepted);
    renderer.present();
    EXPECT(!renderer.png_capture_pending());
    EXPECT(renderer.request_png_capture({54, root.u8string()}) == ScreenshotStatus::busy);
    const auto result = renderer.take_png_capture_result();
    EXPECT(result && result->identifier == 53 && result->status == ScreenshotStatus::failure);
    EXPECT(result && !result->error.empty() && result->path.empty());
  }
  EXPECT(renderer.presents == 2);
  renderer.read_succeeds = true, renderer.read_throws = false;
  std::ofstream(root / "screenshots") << "blocked";
  EXPECT(renderer.request_png_capture({55, root.u8string()}) == ScreenshotStatus::accepted);
  renderer.present();
  const auto failed_write = wait_result(renderer);
  EXPECT(failed_write && failed_write->identifier == 55 &&
         failed_write->status == ScreenshotStatus::failure && !failed_write->error.empty());
  EXPECT(renderer.presents == 3);
}

TEST(screenshot_photo_detail_time_holds_and_rebases_without_catchup) {
  sdlfe::PhotoDetailTime time;
  EXPECT(time.sample(100.0) == 100.0);
  time.hold(true, 20.0);
  EXPECT(time.held() && time.sample(120.0) == 100.0);
  time.hold(true, 40.0);  // repeated entry cannot move the owned hold boundary
  EXPECT(time.sample(159.0) == 100.0);
  time.hold(false, 80.0);
  EXPECT(!time.held() && std::abs(time.sample(160.02) - 100.02) < 1e-9);
  time.hold(false, 90.0);
  EXPECT(std::abs(time.sample(160.04) - 100.04) < 1e-9);
  time.hold(true, 90.0);
  EXPECT(std::abs(time.sample(200.0) - 100.04) < 1e-9);
  time.hold(false, 100.0);
  EXPECT(std::abs(time.sample(170.06) - 100.06) < 1e-9);
}
