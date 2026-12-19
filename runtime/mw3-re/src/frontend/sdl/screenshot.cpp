#include "frontend/sdl/screenshot.h"
#include "frontend/sdl/sdl_render3d.h"

#include <SDL3/SDL.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

// Ours (#781): exclusive temporary files stay open through SDL's encoder. Publication
// never replaces a destination, including a file created concurrently by another process.
namespace sdlfe {
namespace {
namespace fs = std::filesystem;

struct TemporaryScreenshot {
  fs::path path;
  bool owned{};
  ~TemporaryScreenshot() {
    if (owned) {
      std::error_code ignored;
      fs::remove(path, ignored);
    }
  }
};

std::FILE* open_exclusive(const fs::path& path, bool& owned) {
#ifdef _WIN32
  const int descriptor = _wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
                                _S_IREAD | _S_IWRITE);
  if (descriptor < 0) return nullptr;
  owned = true;
  std::FILE* file = _fdopen(descriptor, "wb");
  if (!file) {
    const int open_error = errno;
    _close(descriptor);
    errno = open_error;
  }
#else
  const int descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (descriptor < 0) return nullptr;
  owned = true;
  std::FILE* file = fdopen(descriptor, "wb");
  if (!file) {
    const int open_error = errno;
    close(descriptor);
    errno = open_error;
  }
#endif
  return file;
}

size_t SDLCALL write_pixels(void* userdata, const void* bytes, size_t size,
                           SDL_IOStatus* status) {
  const auto written = std::fwrite(bytes, 1, size, static_cast<std::FILE*>(userdata));
  if (written != size) {
    *status = SDL_IO_STATUS_ERROR;
    SDL_SetError("Screenshot write failed: %s", std::strerror(errno));
  }
  return written;
}

bool SDLCALL flush_pixels(void* userdata, SDL_IOStatus* status) {
  if (std::fflush(static_cast<std::FILE*>(userdata)) == 0) return true;
  *status = SDL_IO_STATUS_ERROR;
  return SDL_SetError("Screenshot flush failed: %s", std::strerror(errno));
}

bool SDLCALL close_pixels(void* userdata) {
  if (std::fclose(static_cast<std::FILE*>(userdata)) == 0) return true;
  return SDL_SetError("Screenshot close failed: %s", std::strerror(errno));
}

std::error_code publish(const fs::path& temporary, const fs::path& destination) {
#ifdef _WIN32
  if (MoveFileExW(temporary.c_str(), destination.c_str(), 0)) return {};
  return {static_cast<int>(GetLastError()), std::system_category()};
#else
  if (link(temporary.c_str(), destination.c_str()) != 0)
    return {errno, std::generic_category()};
  return {};
#endif
}
}  // namespace

ScreenshotWriter::ScreenshotWriter(
    std::optional<std::chrono::system_clock::time_point> fixed_timestamp)
    : fixed_timestamp_(fixed_timestamp) {}

ScreenshotResult ScreenshotWriter::write(const ScreenshotRequest& request,
                                         const ScreenshotImage& image) {
  ScreenshotResult result{request.identifier, ScreenshotStatus::failure, {}, {}};
  try {
    if (request.write_directory.empty())
      throw std::runtime_error("Screenshot write directory is empty");
    if (image.width <= 0 || image.height <= 0 ||
        image.width > std::numeric_limits<int>::max() / 4 ||
        static_cast<std::size_t>(image.width) >
            std::numeric_limits<std::size_t>::max() / static_cast<std::size_t>(image.height) ||
        image.argb.size() != static_cast<std::size_t>(image.width) * image.height)
      throw std::runtime_error("Screenshot readback has invalid pixel dimensions");
    const auto directory = fs::u8path(request.write_directory) / "screenshots";
    // The profile must already exist: capture owns creation of this one child only.
    std::error_code directory_error;
    fs::create_directory(directory, directory_error);
    if (directory_error) throw std::system_error(directory_error, "Screenshot directory");
    const auto timestamp = fixed_timestamp_.value_or(std::chrono::system_clock::now());
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
        timestamp.time_since_epoch()).count();
    for (unsigned attempt = 0; attempt < 128; ++attempt) {
      if (counter_ == std::numeric_limits<std::uint64_t>::max())
        throw std::runtime_error("Screenshot filename counter exhausted");
      const auto stem = "screenshot-" + std::to_string(milliseconds) + "-" +
                        std::to_string(counter_++);
      const auto destination = directory / (stem + ".png");
      auto destination_text = destination.u8string();
      TemporaryScreenshot temporary{directory / (stem + ".tmp"), false};
      std::FILE* file = open_exclusive(temporary.path, temporary.owned);
      if (!file) {
        if (errno == EEXIST) continue;
        throw std::system_error(errno, std::generic_category(), "Screenshot temporary file");
      }
      SDL_IOStreamInterface stream_interface{};
      SDL_INIT_INTERFACE(&stream_interface);
      stream_interface.write = write_pixels;
      stream_interface.flush = flush_pixels;
      stream_interface.close = close_pixels;
      SDL_IOStream* stream = SDL_OpenIO(&stream_interface, file);
      if (!stream) {
        std::fclose(file);
        throw std::runtime_error(SDL_GetError());
      }
      std::unique_ptr<SDL_IOStream, decltype(&SDL_CloseIO)> stream_owner(stream, SDL_CloseIO);
      std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)> surface(SDL_CreateSurfaceFrom(
          image.width, image.height, SDL_PIXELFORMAT_ARGB8888,
          const_cast<std::uint32_t*>(image.argb.data()), image.width * 4), SDL_DestroySurface);
      const bool encoded = surface && SDL_SavePNG_IO(surface.get(), stream, false);
      const std::string encoding_error = encoded ? std::string{} : SDL_GetError();
      // SDL_SavePNG_IO(closeio=true) does not expose close failure separately.
      const bool closed = SDL_CloseIO(stream_owner.release());
      if (!encoded) throw std::runtime_error("Screenshot encoding failed: " + encoding_error);
      if (!closed) throw std::runtime_error(SDL_GetError());
      const auto publication_error = publish(temporary.path, destination);
      if (publication_error) {
        std::error_code inspect_error;
        if (publication_error == std::errc::file_exists &&
            fs::is_regular_file(destination, inspect_error)) continue;
        throw std::system_error(publication_error, "Screenshot publication");
      }
      result.path = std::move(destination_text);
#ifndef _WIN32
      // A successful link already published the complete PNG. An unlink failure is
      // cleanup failure, never a collision to retry with another screenshot name.
      if (unlink(temporary.path.c_str()) != 0)
        throw std::system_error(errno, std::generic_category(),
                                "Screenshot published but temporary cleanup failed");
#endif
      temporary.owned = false;
      result.status = ScreenshotStatus::success;
      return result;
    }
    throw std::runtime_error("Screenshot filename collision limit reached");
  } catch (const std::exception& error) {
    result.error = error.what();
  } catch (...) {
    result.error = "Unknown screenshot write failure";
  }
  return result;
}

ScreenshotStatus ScreenshotCapture::request(ScreenshotRequest request) {
  if (pending_ || completed_ || writing_.valid()) return ScreenshotStatus::busy;
  pending_ = std::move(request);
  return ScreenshotStatus::accepted;
}

void ScreenshotCapture::submit(ScreenshotImage image) {
  if (!pending_) return;
  const auto identifier = pending_->identifier;
  writing_identifier_ = identifier;
  try {
    if (!writer_) writer_ = std::make_shared<ScreenshotWriter>();
    auto request = std::move(*pending_);
    pending_.reset();
    writing_ = std::async(std::launch::async,
        [writer = writer_, request = std::move(request), image = std::move(image)] {
          return writer->write(request, image);
        });
  } catch (const std::exception& error) {
    pending_.reset();
    completed_ = ScreenshotResult{identifier, ScreenshotStatus::failure, {}, error.what()};
  }
}

void ScreenshotCapture::fail(std::string error) {
  if (!pending_) return;
  completed_ = ScreenshotResult{pending_->identifier, ScreenshotStatus::failure, {}, std::move(error)};
  pending_.reset();
}

std::optional<ScreenshotResult> ScreenshotCapture::take_result() {
  if (writing_.valid() && writing_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    try {
      completed_ = writing_.get();
    } catch (const std::exception& error) {
      completed_ = ScreenshotResult{writing_identifier_, ScreenshotStatus::failure, {}, error.what()};
    } catch (...) {
      completed_ = ScreenshotResult{writing_identifier_, ScreenshotStatus::failure, {},
                                    "Unknown screenshot worker failure"};
    }
  }
  return std::exchange(completed_, std::nullopt);
}

void PhotoDetailTime::hold(bool held, double wall_seconds) {
  if (held == held_) return;
  if (held) hold_started_ = wall_seconds;
  else removed_seconds_ += wall_seconds - hold_started_;
  held_ = held;
}

double PhotoDetailTime::sample(double presentation_seconds) {
  if (!held_) last_seconds_ = presentation_seconds - removed_seconds_;
  return last_seconds_;
}

void FrameRenderer::capture_png_frame() {
  if (!png_capture_.needs_pixels()) return;
  try {
    flush();
    ScreenshotImage image;
    if (!read_png_pixels(&image.argb, &image.width, &image.height)) {
      png_capture_.fail("Screenshot GPU readback failed");
      return;
    }
    png_capture_.submit(std::move(image));
  } catch (const std::exception& error) {
    png_capture_.fail(std::string("Screenshot readback failed: ") + error.what());
  } catch (...) {
    png_capture_.fail("Unknown screenshot readback failure");
  }
}
}  // namespace sdlfe
