// Scenes prepared while the GPU still draws earlier ones must give the same picture as
// scenes that wait (#1150). Nothing is cleared after the first scene, and every scene
// blends its own shape, colour and texture over the last, so one scene drawn from
// another's buffers, or out of order, changes the final picture. All scenes share one
// texture whose texels change every time. With FXAA, each scene is a whole gameplay world,
// smoothed in a submission of its own.
std::vector<std::uint8_t> draw_scene_sequence(bool overlap, bool fxaa, unsigned &overlapped) {
  namespace vk = mw34::vkscene;
  constexpr unsigned width = 1024, height = 768;
  constexpr unsigned scene_count = 60;
  // Enough overdraw that the GPU is still busy when the next scene is prepared.
  constexpr unsigned layers = 40;
  // The renderer smooths with either FXAA or supersampling, not both.
  const vk::Renderer::Quality quality{fxaa ? 1U : 2U, 1, 1, fxaa};
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, quality);
  renderer.set_scene_overlap(overlap);
  for (unsigned scene_index = 0; scene_index < scene_count; ++scene_index) {
    if (fxaa)
      renderer.begin_gameplay_world();
    vk::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    if (scene_index == 0) {
      scene.clears.push_back({3, {0, 0, 0, 1}, 0, {{{0, 0}, {width, height}}}});
      scene.order.push_back({true, 0});
    }
    const float left = float(scene_index * 97 % 700), top = float(scene_index * 61 % 500);
    const float right = left + 324, bottom = top + 268;
    const std::uint32_t colour =
        0x20000000u | (scene_index * 0x35a7c1u + 0x40u) % 0x01000000u;
    // Scenes of different sizes make the buffers grow while earlier scenes are drawing.
    const unsigned quads = layers + scene_index % 7 * 30;
    std::vector<::platform::TLVertex> vertices;
    const auto corner = [&](float x, float y) {
      vertices.push_back({x, y, .5f, 1, colour, 0, (x - left) / 324, (y - top) / 268});
    };
    for (unsigned quad = 0; quad < quads; ++quad) {
      corner(left, top);
      corner(right, top);
      corner(left, bottom);
      corner(left, bottom);
      corner(right, top);
      corner(right, bottom);
    }
    const auto *bytes = reinterpret_cast<const unsigned char *>(vertices.data());
    scene.vertices.assign(bytes, bytes + vertices.size() * sizeof(vertices[0]));
    vk::Draw draw{};
    draw.count = unsigned(vertices.size());
    draw.texture = 0;
    draw.key = {1, 5, 6, 0, 8, 1, 1};
    draw.push.target[0] = width;
    draw.push.target[1] = height;
    draw.push.mode[0] = 2 | 4;  // Pre-transformed vertices, textured.
    draw.push.mode[1] = draw.push.mode[2] = 2;
    draw.scissor = {{0, 0}, {width, height}};
    constexpr unsigned texture_size = 64;
    std::vector<std::uint32_t> texels(texture_size * texture_size);
    for (unsigned texel = 0; texel < texels.size(); ++texel)
      texels[texel] = 0xff000000u | ((texel + scene_index) * 0x9e3779b1u >> 8);
    // The same key with a new content hash replaces the texels of the same image.
    scene.textures.push_back(vk::TextureRef{1, scene_index + 1, texture_size, texture_size,
                                            vk::TexFormat::rgba8888, {}, std::move(texels)});
    scene.draws.push_back(draw);
    scene.order.push_back({false, 0});
    renderer.render(scene, false, false);
    if (fxaa) {
      renderer.end_gameplay_world();
      renderer.finish_world();
    }
  }
  overlapped = unsigned(renderer.overlapped_scenes());
  std::vector<std::uint8_t> pixels;
  unsigned pixel_width = 0, pixel_height = 0;
  renderer.capture_fullres_bgra(pixels, pixel_width, pixel_height);
  require(!pixels.empty(), "The overlap check read no picture");
  return pixels;
}

void check_scene_overlap(SDL_Window *window, sdlfe::RendererBackend backend) {
  for (const bool fxaa : {false, true}) {
    unsigned waited = 0, overlapped = 0;
    const auto expected = draw_scene_sequence(false, fxaa, waited);
    const auto actual = draw_scene_sequence(true, fxaa, overlapped);
    require(waited == 0, "Scenes overlapped with the overlap off");
    std::printf("Scenes prepared while the GPU was drawing: %u, FXAA %s\n", overlapped,
                fxaa ? "on" : "off");
    // How many depends on the machine's speed, but some must.
    require(overlapped >= 10, "Scenes did not overlap with the overlap on");
    const std::set<std::uint8_t> levels(expected.begin(), expected.end());
    require(levels.size() > 32, "The overlap check drew almost nothing");
    require(expected == actual, "Overlapped scenes drew a different picture");
  }
  if (std::getenv("MW3_CC_SCENE_OVERLAP"))
    return;  // Someone chose, so there is no default to check.
  const bool threads_before = threaded_checks;
  for (const bool threaded : {false, true}) {
    threaded_checks = threaded;
    const auto host = make_check_renderer(window, backend);
    threaded_checks = threads_before;
    require(cc_mw3_re::testing::scene_overlap(*host) == threaded,
            "Scenes must overlap by default with the render thread, and only then");
  }
}
