#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "platform/rgb565.hpp"
#include "texture_staging.hpp"

namespace mw34::texture_staging {

// The two ways the game's 16-bit colours were widened to RGBA8 (platform/rgb565.hpp).
// They differ in the low bits of some values, so going back needs the right one.
enum class Widening : std::uint8_t {
  repeat_bits,  // the game's own decode repeats each channel's top bits
  scale,        // ours: value * 255 / max, rounded down
};

template <unsigned Bits> constexpr std::uint32_t widen_bits(std::uint32_t value, Widening widening) {
  constexpr std::uint32_t max = (1u << Bits) - 1;
  if (widening == Widening::scale)
    return ::platform::rgb565::widen_channel(value, max);
  return value << (8 - Bits) | value >> (2 * Bits - 8);
}

// One 16-bit texel, in pack16_texel's layout, as the RGBA8 texel it was widened to.
template <Pack16 Format, Widening Widen>
constexpr std::uint32_t unpack16_texel(std::uint16_t packed) {
  const std::uint32_t value = packed;
  if constexpr (Format == Pack16::r5g6b5) {
    return widen_bits<5>(value >> 11, Widen) | widen_bits<6>((value >> 5) & 63, Widen) << 8 |
           widen_bits<5>(value & 31, Widen) << 16 | 0xff000000u;
  } else if constexpr (Format == Pack16::a1r5g5b5) {
    const std::uint32_t alpha = (value & 0x8000u) ? 0xff000000u : 0u;
    return widen_bits<5>((value >> 10) & 31, Widen) | widen_bits<5>((value >> 5) & 31, Widen) << 8 |
           widen_bits<5>(value & 31, Widen) << 16 | alpha;
  } else {
    static_assert(Format == Pack16::b4g4r4a4);
    // Both widenings give value * 17 for four bits.
    return ((value >> 4) & 15) * 17 | ((value >> 8) & 15) * 17 << 8 | (value >> 12) * 17 << 16 |
           (value & 15) * 17 << 24;
  }
}

// The texels a texture was last given, kept in RAM so they can go to the
// graphics card again (#496) without the memory cost of a full RGBA8 copy
// (#1277). Texels that came from 16-bit colours are kept at 16 bits, but only
// after checking that every one of them widens back to exactly the same value;
// anything else is kept as RGBA8. expand() always returns the texels stored.
class KeptPixels {
public:
  bool empty() const { return wide_.empty() && packed_.empty(); }
  std::size_t size() const { return packed_.empty() ? wide_.size() : packed_.size(); }
  std::size_t bytes() const {
    return wide_.capacity() * sizeof(std::uint32_t) + packed_.capacity() * sizeof(std::uint16_t);
  }
  bool is_packed() const { return !packed_.empty(); }

  // `format` is the 16-bit format the texels are believed to come from, or none.
  void store(const std::uint32_t *rgba, std::size_t count, Pack16 format) {
    if (try_pack(rgba, count, format))
      return;
    release_packed();
    // A HUD texture is replaced at the same size every frame: reuse its memory.
    wide_.resize(count);
    std::copy_n(rgba, count, wide_.data());
  }
  void store(std::vector<std::uint32_t> &&rgba, Pack16 format) {
    if (try_pack(rgba.data(), rgba.size(), format))
      return;
    release_packed();
    wide_ = std::move(rgba);
  }

  std::vector<std::uint32_t> expand() const {
    if (packed_.empty())
      return wide_;
    std::vector<std::uint32_t> rgba(packed_.size());
    with_format(format_, widening_, [&](auto unpack) {
      for (std::size_t index = 0; index < packed_.size(); ++index)
        rgba[index] = unpack(packed_[index]);
      return true;
    });
    return rgba;
  }
  // The texels, leaving nothing kept.
  std::vector<std::uint32_t> take() {
    auto rgba = packed_.empty() ? std::move(wide_) : expand();
    release_wide();
    release_packed();
    return rgba;
  }

private:
  // Calls `use` with the conversion for this format and widening, fixed at compile
  // time so the loops over whole textures stay simple enough to vectorize.
  template <class Use> static bool with_format(Pack16 format, Widening widening, Use use) {
    const bool scale = widening == Widening::scale;
    switch (format) {
    case Pack16::r5g6b5:
      return scale ? use([](std::uint16_t texel) { return unpack16_texel<Pack16::r5g6b5, Widening::scale>(texel); })
                   : use([](std::uint16_t texel) { return unpack16_texel<Pack16::r5g6b5, Widening::repeat_bits>(texel); });
    case Pack16::a1r5g5b5:
      return scale ? use([](std::uint16_t texel) { return unpack16_texel<Pack16::a1r5g5b5, Widening::scale>(texel); })
                   : use([](std::uint16_t texel) { return unpack16_texel<Pack16::a1r5g5b5, Widening::repeat_bits>(texel); });
    case Pack16::b4g4r4a4:
      return use([](std::uint16_t texel) { return unpack16_texel<Pack16::b4g4r4a4, Widening::repeat_bits>(texel); });
    case Pack16::none:
      break;
    }
    return false;
  }

  bool try_pack(const std::uint32_t *rgba, std::size_t count, Pack16 format) {
    if (format == Pack16::none || count == 0)
      return false;
    std::vector<std::uint16_t> packed(count);
    for (const auto widening : {Widening::repeat_bits, Widening::scale}) {
      const bool exact = with_format(format, widening, [&](auto unpack) {
        // Checked in blocks, so a texture that does not fit is given up early.
        constexpr std::size_t kBlock = 4096;
        for (std::size_t start = 0; start < count; start += kBlock) {
          const std::size_t end = std::min(count, start + kBlock);
          std::uint32_t difference = 0;
          for (std::size_t index = start; index < end; ++index) {
            packed[index] = pack16_texel(rgba[index], format);
            difference |= unpack(packed[index]) ^ rgba[index];
          }
          if (difference != 0)
            return false;
        }
        return true;
      });
      if (!exact)
        continue;
      packed_ = std::move(packed);
      format_ = format;
      widening_ = widening;
      release_wide();
      return true;
    }
    return false;
  }
  // Assigning a new vector frees the memory; clear() would keep it.
  void release_wide() { wide_ = std::vector<std::uint32_t>(); }
  void release_packed() { packed_ = std::vector<std::uint16_t>(); }

  std::vector<std::uint32_t> wide_;
  std::vector<std::uint16_t> packed_;
  Pack16 format_{Pack16::none};
  Widening widening_{Widening::repeat_bits};
};

} // namespace mw34::texture_staging
