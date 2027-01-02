#include <cstdint>
#include <vector>

#include "check.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "gamez/zvideo/zvid_format.h"

namespace {
// A channel of `bits` bits, its lowest at `shift`, stretched to 8 by repeating its bits. Worked
// out apart from the code under test: 4 bits repeat once, 5 and 6 add their own top bits.
int stretched(uint32_t pixel, int shift, int bits) {
  const uint32_t value = pixel >> shift & ((1u << bits) - 1);
  if (bits == 1) return value ? 255 : 0;
  if (bits == 4) return static_cast<int>(value * 17);
  return static_cast<int>(value << (8 - bits) | value >> (2 * bits - 8));
}

struct SavedDisplay {
  zvid::Display display = zvid::display();
  zvid::ChannelMasks masks = zvid::channel_masks();
  zvid::PixelFormat format = zvid::pixel_format();
  ~SavedDisplay() {
    zvid::display() = display;
    zvid::channel_masks() = masks;
    zvid::pixel_format() = format;
  }
};
}  // namespace

// Every pixel value there is, in each of the formats a texture can be uploaded in.
TEST(texture_rgba_expands_every_pixel_value_in_every_format) {
  constexpr int kSide = 256;
  constexpr int kValues = kSide * kSide;
  SavedDisplay saved;
  zvid::channel_masks() = {0xf800, 0x07e0, 0x001f};
  zvid::pixel_format().g_bits = 6;
  std::vector<uint16_t> pixels(kValues);
  std::vector<uint8_t> plane(kValues);
  for (int i = 0; i < kValues; ++i) {
    pixels[i] = static_cast<uint16_t>(i);
    plane[i] = static_cast<uint8_t>(i * 7 >> 3);
  }
  zimg::Texture image{};
  image.pixels = pixels.data();
  image.width = image.height = kSide;
  std::vector<uint8_t> rgba(kValues * 4);
  const auto wrong_pixels = [&](auto expected) {
    int wrong = 0;
    for (int i = 0; i < kValues; ++i) {
      int want[4];
      expected(static_cast<uint32_t>(i), plane[i], want);
      for (int c = 0; c < 4; ++c) wrong += rgba[4 * i + c] != want[c];
    }
    return wrong;
  };

  // No transparency: the display's RGB565.
  zvid::texture_rgba(image, 0, rgba.data());
  EXPECT(wrong_pixels([](uint32_t p, uint8_t, int* want) {
           want[0] = stretched(p, 11, 5), want[1] = stretched(p, 5, 6);
           want[2] = stretched(p, 0, 5), want[3] = 255;
         }) == 0);

  // One bit of transparency. Red and green move down a bit, so green's lowest bit is added to
  // blue's top one. Without an alpha plane, black is transparent.
  const auto one_bit = [](uint32_t p, bool opaque, int* want) {
    const uint32_t moved = (p & 0x1f) | (p & 0xffe0) >> 1;
    want[0] = stretched(moved, 10, 5), want[1] = stretched(moved, 5, 5);
    want[2] = stretched(moved, 0, 5), want[3] = opaque ? 255 : 0;
  };
  zvid::texture_rgba(image, 2, rgba.data());
  EXPECT(wrong_pixels([&](uint32_t p, uint8_t, int* want) { one_bit(p, p != 0, want); }) == 0);
  image.alpha = plane.data();
  zvid::display().alpha_4444 = 0;
  zvid::texture_rgba(image, 2, rgba.data());
  EXPECT(wrong_pixels([&](uint32_t p, uint8_t a, int* want) { one_bit(p, a >= 128, want); }) == 0);

  // Four bits each: the top four of every channel.
  zvid::display().alpha_4444 = 1;
  zvid::texture_rgba(image, 2, rgba.data());
  EXPECT(wrong_pixels([](uint32_t p, uint8_t a, int* want) {
           want[0] = stretched(p, 12, 4), want[1] = stretched(p, 7, 4);
           want[2] = stretched(p, 1, 4), want[3] = stretched(a, 4, 4);
         }) == 0);
}
