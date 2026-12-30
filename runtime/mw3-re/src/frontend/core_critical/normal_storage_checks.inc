// Two-channel normal maps on the device (#1008): which maps are stored as red
// and green only, and that a draw looks the same as with the RGBA8 image.
// Included by adapter_checks.cpp after parallax_checks.inc, whose lit quad it draws.
namespace normal_storage_checks {
namespace vk = mw34::vkscene;
namespace staging = mw34::texture_staging;
using staging::Pack16;

constexpr unsigned kTwoChannelBit = staging::pack16_bit(Pack16::r8g8_normal);
constexpr unsigned kMapSize = 128;
constexpr unsigned kMipSampling = 0x10000; // Renderer::sampler's anisotropy and mip levels

// A unit normal leaning by the given slopes, stored as the normal packs store it.
std::uint32_t normal_texel(double slope_x, double slope_y) {
  const double length = std::sqrt(slope_x * slope_x + slope_y * slope_y + 1);
  const auto byte = [length](double part) {
    return std::uint32_t(std::lround(128 + 127 * part / length));
  };
  return byte(slope_x) | byte(slope_y) << 8 | byte(1) << 16 | 0xff000000u;
}

// Broad waves with fine grain on top, leaning up to 37 degrees like rough rock.
// `grain` 0 leaves the smooth waves alone.
std::vector<std::uint32_t> wavy_map(double grain, unsigned size = kMapSize) {
  std::vector<std::uint32_t> texels(size * size);
  for (unsigned y = 0; y < size; ++y)
    for (unsigned x = 0; x < size; ++x) {
      const double broad_x = .25 * std::sin(x * .05), broad_y = .25 * std::cos(y * .07);
      const double fine_x = grain * std::sin(x * 1.9 + y * .7);
      const double fine_y = grain * std::cos(y * 2.3 - x * .4);
      texels[y * size + x] = normal_texel(broad_x + fine_x, broad_y + fine_y);
    }
  return texels;
}

vk::TextureRef normal_map(std::uint64_t key, std::uint64_t hash, unsigned size,
                          std::vector<std::uint32_t> texels) {
  vk::TextureRef texture{key, hash, size, size, vk::TexFormat::rgba8888, {}, std::move(texels)};
  texture.source = vk::TextureSource::normal;
  return texture;
}

mw34::sun::Settings lit_settings(float normal_strength) {
  mw34::sun::Settings settings;
  settings.enabled = settings.normals = true;
  settings.normal_strength = settings.ground_normal_strength = normal_strength;
  // The quad faces the camera down -Z; the default sun would light its back.
  settings.azimuth = -45;
  return settings;
}

// The lit quad drawn with this normal map, as raw RGBA8 bytes.
std::vector<unsigned char> draw_with(vk::Renderer &renderer, pom_checks::Route route,
                                     double incidence, const vk::TextureRef &map) {
  auto fixture = pom_checks::fixture(route, pom_checks::Height::constant, .04f, .5f, incidence);
  fixture.scene.pom_diagnostic_mode = 0;
  fixture.scene.draws[0].height_binding.reset();
  fixture.scene.textures[1] = map;
  // Without this bit the sampler reads the full-size level alone.
  fixture.scene.draws[0].sampler |= kMipSampling;
  renderer.render(fixture.scene);
  return fixture.scene.pom_rgba8;
}

// Largest and mean colour difference over the pixels, in 1/255 steps.
struct Difference {
  int largest{};
  double mean{};
};
Difference difference(const std::vector<unsigned char> &left,
                      const std::vector<unsigned char> &right) {
  require(!left.empty() && left.size() == right.size(), "Normal map draws have no pixels");
  Difference result;
  double total = 0;
  for (std::size_t index = 0; index < left.size(); ++index) {
    const int step = std::abs(int(left[index]) - int(right[index]));
    result.largest = std::max(result.largest, step);
    total += step;
  }
  result.mean = total / double(left.size());
  return result;
}

// Every way a scene reaches the shader, face on and at a grazing angle, with
// the map shrunk about four times so its mip levels are used.
void two_channel_draws_match_rgba8() {
  using pom_checks::Route;
  constexpr std::uint64_t kMapKey = 9100;
  // The launcher's mech levels; the ground always uses the last.
  for (const char *level : {"light", "normal", "strong", "ultra"}) {
    const float strength = mw34::sun::mech_normal_strength(level);
    vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 16, false}, true,
                          lit_settings(strength), true);
    std::uint64_t key = kMapKey;
    for (const double grain : {0., .3}) {
      const auto texels = wavy_map(grain);
      for (const Route route : {Route::model, Route::world, Route::tl, Route::native})
        for (const double incidence : {.95, .3}) {
          const auto four_channel = normal_map(++key, 1, kMapSize, texels);
          renderer.set_pack16_disabled_for_test(kTwoChannelBit);
          const auto expected = draw_with(renderer, route, incidence, four_channel);
          const auto two_channel = normal_map(++key, 1, kMapSize, texels);
          renderer.set_pack16_disabled_for_test(0);
          const auto actual = draw_with(renderer, route, incidence, two_channel);
          require(renderer.texture_format_for_test(four_channel.key) == Pack16::none &&
                      renderer.texture_format_for_test(two_channel.key) == Pack16::r8g8_normal,
                  "Normal map fixture was not stored both ways");
          const auto step = difference(expected, actual);
          std::printf("normal_two_channel strength=%.2f grain=%.1f route=%d incidence=%.2f "
                      "max=%d mean=%.3f\n",
                      double(strength), grain, int(route), incidence, step.largest, step.mean);
          require(step.largest <= 2 && step.mean <= .25,
                  "A two-channel normal map drew differently from its RGBA8 copy");
          // Without this the match above would also pass if normals were ignored.
          const auto flat =
              normal_map(++key, 1, kMapSize,
                         std::vector<std::uint32_t>(kMapSize * kMapSize, 0xffff8080u));
          require(difference(actual, draw_with(renderer, route, incidence, flat)).largest > 2,
                  "The normal map fixture does not change the picture");
        }
    }
  }
}

// The parallax path samples the normal map through its own displaced lookup.
void two_channel_parallax_matches_rgba8() {
  using pom_checks::Height;
  using pom_checks::Route;
  constexpr unsigned kParallaxMapSize = 32; // what the fixture's height image expects
  cc_mw3_re::RendererBridgeConfig config;
  config.parallax_materials = true;
  config.parallax_quality = 2;
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 1, false}, true,
                        lit_settings(1), true, config);
  const auto texels = wavy_map(.3, kParallaxMapSize);
  // Every route draws the same quad; only the model fixture still carries its vertices.
  const auto model_fixture = pom_checks::fixture(Route::model, Height::ramp_u);
  const auto &vertices = model_fixture.scene.draws[0].model->geometry->vertices;
  std::uint64_t key = 9500;
  for (const Route route : {Route::model, Route::world, Route::tl, Route::native}) {
    const auto draw = [&](unsigned disabled_formats) {
      auto fixture = pom_checks::fixture(route, Height::ramp_u);
      auto &scene = fixture.scene;
      scene.pom_diagnostic_mode = 0;
      scene.textures[1] = normal_map(++key, 1, kParallaxMapSize, texels);
      const auto material = scene.draws[0].height_binding->material;
      scene.draws[0].height_binding =
          pom_checks::binding(vertices, scene.textures[0].pixels, texels, Height::ramp_u,
                              material, fixture.budget, route != Route::model);
      renderer.set_pack16_disabled_for_test(disabled_formats);
      renderer.render(scene);
      require(renderer.height_uploads > 0, "The parallax fixture drew without its relief");
      return scene.pom_rgba8;
    };
    const auto expected = draw(kTwoChannelBit);
    const auto actual = draw(0);
    require(renderer.texture_format_for_test(key) == Pack16::r8g8_normal,
            "Parallax fixture was not stored as two channels");
    const auto step = difference(expected, actual);
    std::printf("normal_two_channel parallax route=%d max=%d mean=%.3f\n", int(route), step.largest,
                step.mean);
    require(step.largest <= 2 && step.mean <= .25,
            "A two-channel normal map drew differently through parallax");
  }
}

// The known limit of the format. Neighbouring texels at right angles blend to
// (.5, 0, .5) in RGBA8, a 45 degree lean; two channels blend to x .5 alone, a
// 30 degree lean. Both pictures must match a flat map with that very lean.
void opposite_texels_blend_as_calculated() {
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 16, false}, true,
                        lit_settings(1), true);
  std::vector<std::uint32_t> stripes(kMapSize * kMapSize);
  for (std::size_t index = 0; index < stripes.size(); ++index)
    stripes[index] = index % 2 ? 0xffff8080u : 0xff8080ffu;
  const auto leaning = [](double degrees) {
    const double slope = std::tan(degrees * 3.14159265358979323846 / 180);
    return std::vector<std::uint32_t>(kMapSize * kMapSize, normal_texel(slope, 0));
  };
  std::uint64_t key = 9700;
  const auto draw = [&](const std::vector<std::uint32_t> &texels, unsigned disabled_formats) {
    renderer.set_pack16_disabled_for_test(disabled_formats);
    return draw_with(renderer, pom_checks::Route::native, .95,
                     normal_map(++key, 1, kMapSize, texels));
  };
  const auto four_channel = draw(stripes, kTwoChannelBit);
  const auto two_channel = draw(stripes, 0);
  require(renderer.texture_format_for_test(key) == Pack16::r8g8_normal,
          "Striped normal map was not stored as two channels");
  const auto four_step = difference(four_channel, draw(leaning(45), kTwoChannelBit));
  const auto two_step = difference(two_channel, draw(leaning(30), kTwoChannelBit));
  const auto between = difference(four_channel, two_channel);
  std::printf("normal_worst_case between formats max=%d mean=%.3f; from calculated: "
              "four-channel max=%d, two-channel max=%d\n",
              between.largest, between.mean, four_step.largest, two_step.largest);
  require(four_step.largest <= 3 && two_step.largest <= 3,
          "Opposite texels did not blend to the calculated lean");
}

// What is stored for each kind of content, at a preload and during play.
void storage_follows_content() {
  const std::vector<std::uint32_t> fits{normal_texel(0, 0), normal_texel(.3, 0),
                                        normal_texel(0, -.4), normal_texel(.2, .2)};
  auto own_blue = fits, uses_alpha = fits;
  own_blue[3] &= 0xff00ffffu; // blue 0, as in an authored map
  uses_alpha[2] &= 0x7fffffffu;
  const auto two_channel_texels = [&] {
    std::vector<std::uint32_t> values;
    for (const auto texel : fits)
      values.push_back(texel & 0xffff);
    return values;
  }();

  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 2, false}, true);
  const auto preload = [&renderer](const std::vector<vk::TextureRef> &maps) {
    renderer.begin_preload();
    for (const auto &map : maps)
      require(renderer.preload_texture(map), "Normal map preload was rejected");
    renderer.finalize_preload();
    renderer.end_preload();
  };
  const auto play = [&renderer](const vk::TextureRef &map) {
    vk::Scene scene{};
    scene.width = scene.height = 4;
    scene.color.resize(16);
    scene.depth.resize(16);
    scene.textures = {map};
    renderer.render(scene);
  };
  const auto stored = [&renderer](std::uint64_t key, Pack16 format,
                                  const std::vector<std::uint32_t> &texels, const char *message) {
    require(renderer.texture_format_for_test(key) == format &&
                renderer.texture_pixels_for_test(key) == texels,
            message);
  };

  preload({normal_map(1, 1, 2, fits), normal_map(2, 1, 2, own_blue),
           normal_map(3, 1, 2, uses_alpha), normal_map(4, 1, 2, own_blue)});
  stored(1, Pack16::r8g8_normal, two_channel_texels, "Preload did not store two channels");
  stored(2, Pack16::none, own_blue, "Preload dropped a normal map's own blue");
  stored(3, Pack16::none, uses_alpha, "Preload dropped a normal map's alpha");

  // An RGBA8 image keeps its place in the shared block, whatever arrives.
  const auto memory_before = renderer.texture_memory_for_test(4);
  play(normal_map(4, 2, 2, fits));
  preload({normal_map(4, 3, 2, fits)});
  stored(4, Pack16::none, fits, "An RGBA8 normal map was narrowed in place");
  require(renderer.texture_memory_for_test(4) == memory_before,
          "An RGBA8 normal map was remade for content it already held");

  play(normal_map(5, 1, 2, fits));
  stored(5, Pack16::r8g8_normal, two_channel_texels, "Play did not store two channels");
  play(normal_map(5, 2, 2, own_blue));
  stored(5, Pack16::none, own_blue, "Play kept two channels for a map with its own blue");
  preload({normal_map(1, 2, 2, uses_alpha)});
  stored(1, Pack16::none, uses_alpha, "Preload kept two channels for a map that uses alpha");

  // The same texels as a game texture are colour, not a normal.
  auto colour = normal_map(6, 1, 2, fits);
  colour.source = vk::TextureSource::guest;
  play(colour);
  stored(6, Pack16::none, fits, "A colour texture was stored as two channels");

  renderer.set_pack16_disabled_for_test(kTwoChannelBit);
  play(normal_map(7, 1, 2, fits));
  stored(7, Pack16::none, fits, "Two channels were used with the format switched off");
}
} // namespace normal_storage_checks

void check_two_channel_normals() {
  normal_storage_checks::storage_follows_content();
  normal_storage_checks::two_channel_draws_match_rgba8();
  normal_storage_checks::two_channel_parallax_matches_rgba8();
  normal_storage_checks::opposite_texels_blend_as_calculated();
}
