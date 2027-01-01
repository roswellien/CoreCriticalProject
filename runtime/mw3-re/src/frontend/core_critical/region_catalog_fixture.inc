// A minimal region surface-material catalog (BWSFM1): one material with one height image.
namespace region_catalog_fixture {
constexpr unsigned image_side = 16;

inline std::vector<std::uint32_t> height_pixels() {
  return std::vector<std::uint32_t>(image_side * image_side, 0xff808080U);
}
inline std::uint64_t height_hash() {
  const auto pixels = height_pixels();
  return mw34::materials::normal_hash(pixels.data(), pixels.size() * 4);
}

struct Options {
  const char *magic = "BWSFM1\0\0";
  std::string region = "operation2";
  std::string material = "c2ter01";
  std::uint64_t uv_hash = 0;
  float amplitude = .35f;
  std::uint32_t height_image = 0;
  std::uint64_t image_hash = height_hash();
  bool truncate = false; // Leaves out half of the pixels.
};

inline std::string encode(const Options &options) {
  const auto pixels = height_pixels();
  std::ostringstream out(std::ios::binary);
  auto u32 = [&](std::uint32_t v) {
    for (unsigned b = 0; b < 4; ++b)
      out.put(char(v >> (b * 8)));
  };
  auto u64 = [&](std::uint64_t v) {
    u32(std::uint32_t(v));
    u32(std::uint32_t(v >> 32));
  };
  auto f32 = [&](float v) { u32(std::bit_cast<std::uint32_t>(v)); };
  auto text = [&](std::string_view s) {
    u32(std::uint32_t(s.size()));
    out.write(s.data(), std::streamsize(s.size()));
  };
  out.write(options.magic, 8);
  u32(1); u32(1); u32(1); u32(1); u64(options.uv_hash); u32(0);
  text(options.region); text(options.material);
  u32(options.height_image); u32(mw34::materials::no_surface_image);
  f32(.5f); f32(options.amplitude); f32(std::abs(options.amplitude)); u32(1);
  f32(1.f); f32(1.f); f32(0.f); f32(0.f);
  u32(mw34::materials::surface_address_wrap); u32(mw34::materials::surface_address_wrap);
  f32(0.f); f32(0.f); f32(1.f); f32(1.f);
  for (unsigned i = 0; i < 6; ++i)
    f32(0.f);
  f32(.75f); f32(.04f); f32(0.f);
  text("h_" + options.material); u32(mw34::materials::surface_role_height);
  u32(image_side); u32(image_side); u64(options.image_hash);
  const std::size_t write_bytes = options.truncate ? pixels.size() * 2 : pixels.size() * 4;
  out.write(reinterpret_cast<const char *>(pixels.data()), std::streamsize(write_bytes));
  return out.str();
}
} // namespace region_catalog_fixture
