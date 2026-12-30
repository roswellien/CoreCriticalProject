#pragma once
// Ours (#939): reads the explosion flipbook sheets (platform/blast_sheets.h)
// from the folder given with --cc-blast-sheets. Each sheet is an MW3H-v1 image
// (prepared_hud.h's decoder: premultiplied RGBA), 8 square frames across and
// its table row count down.
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

#include "platform/blast_sheets.h"
#include "platform/prepared_hud.h"

namespace mw34::blasts {

using BlastSheetImages =
    std::array<std::shared_ptr<const ::platform::HudImage>, ::platform::kBlastSheetCount>;

// The seven sheets at 2048 by 2048 are 112 MiB decoded; this leaves room for
// larger sheets later without letting a bad folder take all memory.
constexpr std::uint64_t kBlastSheetDecodeLimitBytes = 256ULL * 1024 * 1024;

// The frame size of a sheet `width` by `height` pixels with `rows` rows of
// kBlastSheetColumns frames, or 0 when the image is not that shape.
inline unsigned blast_sheet_frame_size(unsigned width, unsigned height, int rows) {
  const unsigned columns = ::platform::kBlastSheetColumns;
  if (width == 0 || rows <= 0 || width % columns != 0) return 0;
  const unsigned frame = width / columns;
  return height == frame * unsigned(rows) ? frame : 0;
}

// Every sheet in table order. Throws std::runtime_error naming the sheet when
// one is missing, unreadable or the wrong shape: the sheets are used all
// together or not at all.
inline BlastSheetImages load_blast_sheet_images(const std::filesystem::path &folder) {
  BlastSheetImages images;
  std::uint64_t remaining = kBlastSheetDecodeLimitBytes;
  for (std::size_t index = 0; index < ::platform::kBlastSheetCount; ++index) {
    const auto &info = ::platform::kBlastSheets[index];
    const auto file = folder / info.file;
    std::shared_ptr<::platform::HudImage> image;
    try {
      image = ::platform::load_hud_image(file, remaining);
    } catch (const std::exception &error) {
      throw std::runtime_error(std::string("blast sheet ") + info.file + ": " + error.what());
    }
    if (blast_sheet_frame_size(image->width, image->height, info.rows) == 0)
      throw std::runtime_error(std::string("blast sheet ") + info.file + " is " +
                               std::to_string(image->width) + "x" + std::to_string(image->height) +
                               ", not 8 square frames by " + std::to_string(info.rows) + " rows");
    remaining -= std::uint64_t(image->pixels.size()) * sizeof(std::uint32_t);
    images[index] = std::move(image);
  }
  return images;
}

}  // namespace mw34::blasts
