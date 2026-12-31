// Checks for how the renderer stores and reports textures (#518). Everything
// here is pure code with no Vulkan device, so it runs on any machine.
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "frontend/core_critical/renderer/normal_storage.hpp"
#include "frontend/core_critical/renderer/kept_pixels.hpp"
#include "frontend/core_critical/renderer/resource_timing.hpp"
#include "frontend/core_critical/renderer/texture_memory_report.hpp"
#include "frontend/core_critical/renderer/texture_staging.hpp"
#include "platform/rgb565.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char *what) {
  if (condition)
    return;
  std::fprintf(stderr, "TEST FAILURE: %s\n", what);
  ++g_failures;
}

void check_equal(const std::string &actual, const std::string &expected, const char *what) {
  if (actual == expected)
    return;
  std::fprintf(stderr, "TEST FAILURE: %s\n  expected: %s\n  actual:   %s\n", what,
               expected.c_str(), actual.c_str());
  ++g_failures;
}

using mw34::vkscene::DriverFigures;
using mw34::vkscene::TextureMemoryRow;
using mw34::vkscene::TextureSource;
constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;

void check_memory_line_totals() {
  const std::vector<TextureMemoryRow> rows{
      {TextureSource::guest, 256, 256, 256 * 256 * 4, false},
      {TextureSource::guest, 256, 256, 256 * 256 * 2, true},
      {TextureSource::prepared_skin, 512, 512, 512 * 512 * 4, false, true},
      {TextureSource::normal, 1024, 512, 1024 * 512 * 4, false},
      {TextureSource::normal, 1024, 256, 1024 * 256 * 4, false, true},
      // The parallax height images arrive as one total with no size.
      {TextureSource::height, 0, 0, 3 * kMiB / 2, false},
  };
  const std::string sources =
      "textures 5.8 MiB in 5, 16-bit 0.1 MiB; guest 0.3, skin 1.0, normal 3.0, canvas 0.0, "
      "height 1.5 MiB; top: 1024x512 n=1 2.0 MiB, 1024x256 n=1 1.0 MiB, 512x512 n=1 "
      "1.0 MiB, 256x256 n=2 0.3 MiB; normal two-channel 1.0 MiB, four-channel 2.0 MiB";
  check_equal(mw34::vkscene::texture_memory_line("mission preload", rows, 8 * kMiB,
                                                 DriverFigures{3072 * kMiB, 6144 * kMiB}),
              "mw3: texture memory (mission preload): tracked 8.0 MiB, driver usage 3072.0 of "
              "budget 6144.0 MiB; " +
                  sources,
              "Memory line totals, sources or sizes with driver figures");
  check_equal(mw34::vkscene::texture_memory_line("periodic", rows, 8 * kMiB, std::nullopt),
              "mw3: texture memory (periodic): tracked 8.0 MiB, driver figures unavailable; " +
                  sources,
              "Memory line without driver figures");
}

void check_memory_line_sizes() {
  check_equal(mw34::vkscene::texture_memory_line("empty", {}, 0, std::nullopt),
              "mw3: texture memory (empty): tracked 0.0 MiB, driver figures unavailable; "
              "textures 0.0 MiB in 0, 16-bit 0.0 MiB; guest 0.0, skin 0.0, normal 0.0, "
              "canvas 0.0, height 0.0 MiB; top: none; normal two-channel 0.0 MiB, four-channel 0.0 MiB",
              "Memory line with no textures");
  // Ten sizes of equal total: only the eight largest sizes are listed, larger first.
  std::vector<TextureMemoryRow> rows;
  for (unsigned edge = 1; edge <= 10; ++edge)
    rows.push_back({TextureSource::guest, edge, edge, kMiB, false});
  const auto line = mw34::vkscene::texture_memory_line("ties", rows, 0, std::nullopt);
  check(line.find("top: 10x10 n=1 1.0 MiB, 9x9 n=1 1.0 MiB,") != std::string::npos,
        "Equal size totals are not listed largest size first");
  check(line.find("3x3 n=1 1.0 MiB") != std::string::npos &&
            line.find("2x2 n=1") == std::string::npos,
        "The size list is not cut to the eight largest");
}

// The periodic memory line's gate: nothing while timing is off, the first
// report at once, then one per interval.
void check_periodic_gate() {
  using std::chrono::seconds;
  const std::chrono::steady_clock::time_point start{};
  mw34::timing::PeriodicReportGate off;
  check(!off.should_report(false, start, seconds(3)), "The gate reported with timing off");
  mw34::timing::PeriodicReportGate gate;
  check(gate.should_report(true, start, seconds(3)), "The gate held back the first report");
  check(!gate.should_report(true, start + seconds(2), seconds(3)),
        "The gate reported again inside the interval");
  check(gate.should_report(true, start + seconds(3), seconds(3)),
        "The gate held back a report once the interval passed");
  check(!gate.should_report(true, start + seconds(5), seconds(3)),
        "The interval did not restart at the last report");
}

namespace staging = mw34::texture_staging;
using staging::Pack16;

// The game's bit replication of an n-bit channel (gamez/zvideo/zvid_ddd3d.cpp, expand).
unsigned replicate(unsigned value, unsigned bits) {
  unsigned widened = 0;
  unsigned filled = 0;
  while (filled < 8) {
    widened = widened << bits | value;
    filled += bits;
  }
  return (widened >> (filled - 8)) & 0xff;
}
std::uint32_t texel(unsigned red, unsigned green, unsigned blue, unsigned alpha) {
  return red | green << 8 | blue << 16 | alpha << 24;
}

void check_normal_storage() {
  namespace normal = mw34::normal_storage;

  const std::array<std::uint32_t, 2> flat = {texel(128, 128, 255, 255), texel(128, 128, 255, 255)};
  check(normal::qualifies_for_two_channels(flat.data(), flat.size()), "Flat normal map qualifies");

  const std::array<std::uint32_t, 2> translucent = {texel(128, 128, 255, 255),
                                                    texel(128, 128, 255, 254)};
  check(!normal::qualifies_for_two_channels(translucent.data(), translucent.size()),
        "One alpha 254 texel rejects the map");

  const std::uint32_t blue_two_off = texel(204, 128, 228, 255);
  check(normal::qualifies_for_two_channels(&blue_two_off, 1), "Blue two bytes off qualifies");

  const std::uint32_t blue_three_off = texel(204, 128, 227, 255);
  check(!normal::qualifies_for_two_channels(&blue_three_off, 1),
        "Blue three bytes off rejects the map");

  const std::uint32_t neutral = texel(128, 128, 255, 255);
  check(normal::qualifies_for_two_channels(&neutral, 1), "Neutral texel qualifies");

  const std::uint32_t blue_zero = texel(128, 128, 0, 255);
  check(!normal::qualifies_for_two_channels(&blue_zero, 1),
        "Neutral texel with blue zero rejects the map");

  const std::array<std::uint32_t, 3> odd = {texel(128, 128, 255, 255), texel(204, 128, 230, 255),
                                            texel(128, 204, 224, 255)};
  check(!normal::qualifies_for_two_channels(odd.data(), odd.size()),
        "Odd map checks the final texel");

  const std::array<std::uint32_t, 3> pack_input = {texel(1, 2, 30, 40), texel(51, 62, 70, 80),
                                                   texel(91, 102, 110, 120)};
  std::array<unsigned char, 7> packed = {0, 0, 0, 0, 0, 0, 0xa5};
  staging::stage_rgba8(packed.data(), pack_input.data(), pack_input.size(), Pack16::r8g8_normal);
  const std::array<unsigned char, 7> expected = {1, 2, 51, 62, 91, 102, 0xa5};
  check(packed == expected, "Packer writes red then green for every texel");
  check(staging::staged_bytes(3, 1, Pack16::r8g8_normal) == 8,
        "Three two-channel texels do not stage in 8 aligned bytes");
}

// Which storage a normal map gets, over every image it may find in the cache.
void check_normal_storage_choice() {
  const auto is = [](staging::Pack16Choice choice, Pack16 pack, bool recreate) {
    return choice.pack == pack && choice.recreate == recreate;
  };
  constexpr bool has_image = true, same_size = true, fits = true;
  using staging::choose_normal_storage;
  check(is(choose_normal_storage(!has_image, !same_size, Pack16::none, fits),
           Pack16::r8g8_normal, false),
        "A new normal map that fits was not stored as two channels");
  check(is(choose_normal_storage(!has_image, !same_size, Pack16::none, !fits), Pack16::none, false),
        "A new normal map that does not fit was not stored as RGBA8");
  check(is(choose_normal_storage(has_image, same_size, Pack16::none, fits), Pack16::none, false),
        "An RGBA8 normal map was narrowed in place");
  check(is(choose_normal_storage(has_image, same_size, Pack16::r8g8_normal, fits),
           Pack16::r8g8_normal, false),
        "A two-channel image was remade for content that still fits");
  check(is(choose_normal_storage(has_image, same_size, Pack16::r8g8_normal, !fits), Pack16::none,
           true),
        "A two-channel image was kept for content that needs its own blue");
  check(is(choose_normal_storage(has_image, !same_size, Pack16::none, fits), Pack16::r8g8_normal,
           true),
        "A resized normal map did not choose its storage afresh");
  check(is(choose_normal_storage(has_image, same_size, Pack16::r5g6b5, !fits), Pack16::none, true),
        "A normal map was put in a 16-bit colour image");
}

// Every 16-bit value of one format, widened one way into RGBA8, packs back to
// its own 16-bit value.
void check_round_trip(Pack16 format, const char *what, std::vector<std::uint32_t> rgba,
                      const std::vector<std::uint16_t> &expected) {
  std::vector<std::uint16_t> packed(rgba.size());
  staging::pack16(reinterpret_cast<unsigned char *>(packed.data()), rgba.data(), rgba.size(),
                  format);
  check(packed == expected, what);
}

void check_pack_formats() {
  std::vector<std::uint16_t> r5g6b5, a1r5g5b5, b4g4r4a4;
  std::vector<std::uint32_t> r5g6b5_replicated, r5g6b5_rounded, a1r5g5b5_replicated,
      a1r5g5b5_rounded, b4g4r4a4_widened;
  for (unsigned value = 0; value < 65536; ++value) {
    const unsigned red5 = value >> 11, green6 = (value >> 5) & 63, blue5 = value & 31;
    r5g6b5.push_back(std::uint16_t(value));
    r5g6b5_replicated.push_back(
        texel(replicate(red5, 5), replicate(green6, 6), replicate(blue5, 5), 255));
    r5g6b5_rounded.push_back(::platform::rgb565::to_rgba8(std::uint16_t(value)));

    const unsigned alpha1 = value >> 15, red = (value >> 10) & 31, green = (value >> 5) & 31,
                   blue = value & 31;
    a1r5g5b5.push_back(std::uint16_t(value));
    a1r5g5b5_replicated.push_back(texel(replicate(red, 5), replicate(green, 5),
                                        replicate(blue, 5), alpha1 ? 255 : 0));
    a1r5g5b5_rounded.push_back(staging::expand(std::uint16_t(value), 1));

    // The game's ARGB4444 value, stored on the card as B4G4R4A4.
    const unsigned alpha4 = value >> 12, red4 = (value >> 8) & 15, green4 = (value >> 4) & 15,
                   blue4 = value & 15;
    b4g4r4a4_widened.push_back(staging::expand(std::uint16_t(value), 2));
    b4g4r4a4.push_back(std::uint16_t(blue4 << 12 | green4 << 8 | red4 << 4 | alpha4));
  }
  check_round_trip(Pack16::r5g6b5, "R5G6B5 widened by bit replication", r5g6b5_replicated,
                   r5g6b5);
  // The shared widening (platform/rgb565.hpp) that pack replacements, prepared
  // skins and the renderer's RGB565 inputs all use.
  check_round_trip(Pack16::r5g6b5, "R5G6B5 widened by rounding down", r5g6b5_rounded, r5g6b5);
  // The round trip above also holds for other roundings, so pin the values:
  // 16 of 31 widens to 131 (bit repetition would give 132) and 32 of 63 to 129;
  // the HUD's premultiplied form scales by alpha and rounds to nearest.
  namespace rgb565 = ::platform::rgb565;
  check(rgb565::to_rgba8(0x0000) == 0xff000000u && rgb565::to_rgba8(0xffff) == 0xffffffffu &&
            rgb565::to_rgba8(0x8410) == 0xff838183u && rgb565::to_rgba8(0x8410, 7) == 0x07838183u,
        "The shared RGB565 widening no longer gives c * 255 / max rounded down");
  check(rgb565::to_premultiplied_rgba8(0xffff, 128) == 0x80808080u &&
            rgb565::to_premultiplied_rgba8(0x8410, 255) == 0xff838183u &&
            rgb565::to_premultiplied_rgba8(0x8410, 0) == 0,
        "The shared premultiplied RGB565 widening changed");
  check_round_trip(Pack16::a1r5g5b5, "A1R5G5B5 widened by bit replication",
                   a1r5g5b5_replicated, a1r5g5b5);
  check_round_trip(Pack16::a1r5g5b5, "A1R5G5B5 widened by rounding down", a1r5g5b5_rounded,
                   a1r5g5b5);
  check_round_trip(Pack16::b4g4r4a4, "ARGB4444 widened into B4G4R4A4", b4g4r4a4_widened,
                   b4g4r4a4);

  // The game's upload key format codes (zvid's create_texture and reload_texture).
  check(staging::pack16_for_upload_format(1) == Pack16::r5g6b5 &&
            staging::pack16_for_upload_format(2) == Pack16::a1r5g5b5 &&
            staging::pack16_for_upload_format(3) == Pack16::b4g4r4a4,
        "An upload key format code names the wrong 16-bit format");
  check(staging::pack16_for_upload_format(0) == Pack16::none &&
            staging::pack16_for_upload_format(4) == Pack16::none,
        "No key, or an unknown code, named a 16-bit format");
}

void check_staging_sizes() {
  check(staging::staged_bytes(1, 1, Pack16::r5g6b5) == 4, "A 1x1 16-bit texture is not 4 bytes");
  check(staging::staged_bytes(3, 1, Pack16::b4g4r4a4) == 8,
        "A 3x1 16-bit texture is not rounded up to 8 bytes");
  check(staging::staged_bytes(4, 4, Pack16::a1r5g5b5) == 32, "A 4x4 16-bit texture is not 32");
  check(staging::staged_bytes(2, 2, Pack16::none) == 16, "A 2x2 RGBA8 texture is not 16");

  // stage_rgba8 copies RGBA8 as it is and packs 16-bit textures.
  const std::vector<std::uint32_t> rgba{texel(255, 0, 0, 255), texel(0, 255, 0, 255)};
  std::array<unsigned char, 8> copied{};
  staging::stage_rgba8(copied.data(), rgba.data(), rgba.size(), Pack16::none);
  check(std::memcmp(copied.data(), rgba.data(), 8) == 0, "RGBA8 staging changed the texels");
  std::array<std::uint16_t, 2> packed{};
  staging::stage_rgba8(reinterpret_cast<unsigned char *>(packed.data()), rgba.data(),
                       rgba.size(), Pack16::r5g6b5);
  check(packed[0] == 0xf800 && packed[1] == 0x07e0,
        "R5G6B5 staging put red or green in the wrong bits");
}

void check_sources_and_rule() {
  check(staging::may_pack16(TextureSource::guest) &&
            staging::may_pack16(TextureSource::prepared_skin),
        "Guest surfaces or skins may not be stored at 16 bits");
  check(!staging::may_pack16(TextureSource::normal) &&
            !staging::may_pack16(TextureSource::canvas) &&
            !staging::may_pack16(TextureSource::height),
        "A normal map, canvas or height image may be stored at 16 bits");

  // `content` is the 16-bit format the texels came from; none means 8-bit data,
  // an unknown origin, or a source that may not narrow. `narrowing_is_free`
  // says remaking the image strands no memory (a preload's question).
  const auto choose = [](staging::Pack16Rule rule, bool has_image, Pack16 current,
                         Pack16 content, unsigned allowed = staging::kAllPack16,
                         bool narrowing_is_free = true) {
    return staging::choose_pack16(rule, has_image, current, content, allowed,
                                  narrowing_is_free);
  };
  const auto is = [](staging::Pack16Choice choice, Pack16 pack, bool recreate) {
    return choice.pack == pack && choice.recreate == recreate;
  };
  using staging::Pack16Rule;
  for (const auto rule : {Pack16Rule::from_content, Pack16Rule::keep_or_widen}) {
    check(is(choose(rule, false, Pack16::none, Pack16::r5g6b5), Pack16::r5g6b5, false),
          "A new image with 16-bit content was not made 16-bit");
    check(is(choose(rule, false, Pack16::none, Pack16::none), Pack16::none, false),
          "A new image with 8-bit content was not made RGBA8");
    check(is(choose(rule, false, Pack16::none, Pack16::b4g4r4a4,
                    staging::kAllPack16 & ~staging::pack16_bit(Pack16::b4g4r4a4)),
             Pack16::none, false),
          "A new image used a format the device can't");
  }
  // At a preload the format follows the content, in either direction.
  check(is(choose(Pack16Rule::from_content, true, Pack16::none, Pack16::r5g6b5),
           Pack16::r5g6b5, true),
        "Preload kept an RGBA8 image for new 16-bit content");
  check(is(choose(Pack16Rule::from_content, true, Pack16::r5g6b5, Pack16::r5g6b5),
           Pack16::r5g6b5, false),
        "Preload remade an image whose format already fits");
  check(is(choose(Pack16Rule::from_content, true, Pack16::r5g6b5, Pack16::a1r5g5b5),
           Pack16::a1r5g5b5, true),
        "Preload did not move an image to the format its new content came in");
  check(is(choose(Pack16Rule::from_content, true, Pack16::a1r5g5b5, Pack16::none), Pack16::none,
           true),
        "Preload kept a 16-bit image for 8-bit content");
  // Where remaking would strand the old image's memory, a preload leaves an
  // RGBA8 image as it is, but still remakes a 16-bit one its content no longer fits.
  constexpr bool strands_memory = false;
  check(is(choose(Pack16Rule::from_content, true, Pack16::none, Pack16::r5g6b5,
                  staging::kAllPack16, strands_memory),
           Pack16::none, false),
        "Preload narrowed an image whose old memory stays allocated");
  check(is(choose(Pack16Rule::from_content, true, Pack16::r5g6b5, Pack16::none,
                  staging::kAllPack16, strands_memory),
           Pack16::none, true),
        "Preload kept a 16-bit image for 8-bit content because its memory stays allocated");
  check(is(choose(Pack16Rule::from_content, true, Pack16::r5g6b5, Pack16::a1r5g5b5,
                  staging::kAllPack16, strands_memory),
           Pack16::a1r5g5b5, true),
        "Preload kept a 16-bit image for content in another 16-bit format");
  // During play an image never narrows and never changes 16-bit format.
  check(is(choose(Pack16Rule::keep_or_widen, true, Pack16::none, Pack16::r5g6b5), Pack16::none,
           false),
        "Play narrowed an RGBA8 image");
  check(is(choose(Pack16Rule::keep_or_widen, true, Pack16::r5g6b5, Pack16::r5g6b5),
           Pack16::r5g6b5, false),
        "Play remade a 16-bit image whose new content came in its format");
  check(is(choose(Pack16Rule::keep_or_widen, true, Pack16::r5g6b5, Pack16::a1r5g5b5),
           Pack16::none, true),
        "Play moved an image to another 16-bit format instead of RGBA8");
  check(is(choose(Pack16Rule::keep_or_widen, true, Pack16::b4g4r4a4, Pack16::none),
           Pack16::none, true),
        "Play kept a 16-bit image for 8-bit content");
  check(is(choose(Pack16Rule::keep_or_widen, true, Pack16::r5g6b5, Pack16::r5g6b5, 0),
           Pack16::none, true),
        "Play kept a 16-bit format the device no longer allows");
}

// Every 16-bit value in every format, widened both ways, must be kept at 16 bits
// and come back exactly; texels that never were 16-bit must be kept whole (#1277).
void check_kept_pixels() {
  using namespace mw34::texture_staging;
  constexpr std::size_t kValues = 65536;
  const auto widen_all = [](auto unpack) {
    std::vector<std::uint32_t> texels(kValues);
    for (std::size_t value = 0; value < kValues; ++value)
      texels[value] = unpack(std::uint16_t(value));
    return texels;
  };
  const auto comes_back = [](const std::vector<std::uint32_t> &texels, Pack16 format,
                             bool expect_packed) {
    KeptPixels copied, moved;
    copied.store(texels.data(), texels.size(), format);
    moved.store(std::vector<std::uint32_t>(texels), format);
    return copied.is_packed() == expect_packed && moved.is_packed() == expect_packed &&
           copied.size() == texels.size() && copied.expand() == texels &&
           moved.expand() == texels && copied.bytes() == texels.size() * (expect_packed ? 2 : 4);
  };
  const auto repeated565 = widen_all(unpack16_texel<Pack16::r5g6b5, Widening::repeat_bits>);
  const auto scaled565 = widen_all(unpack16_texel<Pack16::r5g6b5, Widening::scale>);
  check(repeated565 != scaled565, "The two widenings are the same, so nothing tells them apart");
  // The scaled table must be the shared rounding itself, not a second version of it.
  bool matches_shared_rounding = true;
  for (std::size_t value = 0; value < kValues; ++value)
    matches_shared_rounding &=
        scaled565[value] == ::platform::rgb565::to_rgba8(std::uint16_t(value));
  check(matches_shared_rounding, "Scaled RGB565 differs from platform/rgb565.hpp");
  check(comes_back(repeated565, Pack16::r5g6b5, true), "Game RGB565 texels changed");
  check(comes_back(scaled565, Pack16::r5g6b5, true), "Pack RGB565 texels changed");
  check(comes_back(widen_all(unpack16_texel<Pack16::a1r5g5b5, Widening::repeat_bits>),
                   Pack16::a1r5g5b5, true),
        "Game ARGB1555 texels changed");
  check(comes_back(widen_all(unpack16_texel<Pack16::a1r5g5b5, Widening::scale>),
                   Pack16::a1r5g5b5, true),
        "Scaled ARGB1555 texels changed");
  check(comes_back(widen_all(unpack16_texel<Pack16::b4g4r4a4, Widening::repeat_bits>),
                   Pack16::b4g4r4a4, true),
        "Game ARGB4444 texels changed");
  // One texel off in the last place, wrongly named formats and unnamed ones stay whole.
  auto one_off = repeated565;
  one_off.back() ^= 1;
  check(comes_back(one_off, Pack16::r5g6b5, false), "A texel that is not 16-bit was altered");
  check(comes_back(repeated565, Pack16::b4g4r4a4, false), "A wrongly named format altered texels");
  check(comes_back(repeated565, Pack16::none, false), "Texels of unknown origin were altered");
  // Replacing the content either way leaves only the new texels.
  KeptPixels replaced;
  check(replaced.empty() && replaced.expand().empty(), "New kept pixels are not empty");
  replaced.store(scaled565.data(), scaled565.size(), Pack16::r5g6b5);
  replaced.store(one_off.data(), one_off.size(), Pack16::r5g6b5);
  check(!replaced.is_packed() && replaced.expand() == one_off, "Old 16-bit texels were kept");
  replaced.store(repeated565.data(), repeated565.size(), Pack16::r5g6b5);
  check(replaced.is_packed() && replaced.expand() == repeated565 &&
            replaced.bytes() == kValues * 2,
        "Old RGBA8 texels were kept");
  check(replaced.take() == repeated565 && replaced.empty() && replaced.bytes() == 0,
        "Taking the texels did not hand them over");
}

} // namespace

int main() {
  check_memory_line_totals();
  check_memory_line_sizes();
  check_periodic_gate();
  check_normal_storage();
  check_normal_storage_choice();
  check_pack_formats();
  check_staging_sizes();
  check_sources_and_rule();
  check_kept_pixels();
  if (g_failures) {
    std::fprintf(stderr, "mw3texture_checks: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("mw3texture_checks: all checks passed\n");
  return 0;
}
