// Scenes prepared while the GPU still draws earlier ones must give the same picture as
// scenes that wait (#1150). Nothing is cleared after the first scene, and every scene
// blends its own shape and colour over the last, so one scene drawn from another's
// buffers, or out of order, changes the final picture.
std::vector<std::uint8_t> draw_scene_sequence(bool overlap, unsigned &overlapped) {
  namespace vk = mw34::vkscene;
  constexpr unsigned width = 1024, height = 768;
  constexpr unsigned scene_count = 60;
  // Enough overdraw that the GPU is still busy when the next scene is prepared.
  constexpr unsigned layers = 40;
  vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {2, 1, 1, false});
  renderer.set_scene_overlap(overlap);
  for (unsigned scene_index = 0; scene_index < scene_count; ++scene_index) {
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
      vertices.push_back({x, y, .5f, 1, colour, 0, 0, 0});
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
    draw.texture = -1;
    draw.key = {1, 5, 6, 0, 8, 1, 1};
    draw.push.target[0] = width;
    draw.push.target[1] = height;
    draw.push.mode[0] = draw.push.mode[1] = draw.push.mode[2] = 2;
    draw.scissor = {{0, 0}, {width, height}};
    scene.draws.push_back(draw);
    scene.order.push_back({false, 0});
    renderer.render(scene, false, false);
  }
  overlapped = unsigned(renderer.overlapped_scenes());
  std::vector<std::uint8_t> pixels;
  unsigned pixel_width = 0, pixel_height = 0;
  renderer.capture_fullres_bgra(pixels, pixel_width, pixel_height);
  require(!pixels.empty(), "The overlap check read no picture");
  return pixels;
}

void check_scene_overlap() {
  unsigned waited = 0, overlapped = 0;
  const auto expected = draw_scene_sequence(false, waited);
  const auto actual = draw_scene_sequence(true, overlapped);
  require(waited == 0, "Scenes overlapped with the overlap off");
  // The first scene creates the images, so it cannot overlap.
  require(overlapped >= 50, "Scenes did not overlap with the overlap on");
  const std::set<std::uint8_t> levels(expected.begin(), expected.end());
  require(levels.size() > 32, "The overlap check drew almost nothing");
  require(expected == actual, "Overlapped scenes drew a different picture");
}
