// FidelityFX P2b temporal inputs GPU and analytic oracle checks (#107).
// Authored fixtures only; no game installation or original media required.
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/interp.h"
#include "gamez/zclass/lod.h"
#include "gamez/zclass/object3d.h"
#include "gamez/zclass/window.h"
#include "gamez/zgeometry/zgeo_model.h"
#include <type_traits>

namespace {

struct TemporalEnvGuard {
  std::optional<std::string> inputs, jitter, dump, dump_dir;
  TemporalEnvGuard() {
    if (const char *v = std::getenv("MW34_TEMPORAL_INPUTS"))
      inputs = v;
    if (const char *v = std::getenv("MW34_TEMPORAL_JITTER"))
      jitter = v;
    if (const char *v = std::getenv("MW34_TEMPORAL_DUMP"))
      dump = v;
    if (const char *v = std::getenv("MW34_TEMPORAL_DUMP_DIR"))
      dump_dir = v;
  }
  ~TemporalEnvGuard() {
    local_light_test_env("MW34_TEMPORAL_INPUTS", inputs ? inputs->c_str() : nullptr);
    local_light_test_env("MW34_TEMPORAL_JITTER", jitter ? jitter->c_str() : nullptr);
    local_light_test_env("MW34_TEMPORAL_DUMP", dump ? dump->c_str() : nullptr);
    local_light_test_env("MW34_TEMPORAL_DUMP_DIR", dump_dir ? dump_dir->c_str() : nullptr);
  }
};

// Build an authored DrawnCamera for a camera at world position `eye` rotated by
// `yaw_rad` around +Y (right-handed, looking toward +Z when yaw = 0).
platform::DrawnCamera temporal_camera_fixture(unsigned role, std::array<float, 3> eye,
                                              float yaw_rad, int canvas_w, int canvas_h,
                                              platform::ProducerRect camera_rect) {
  platform::DrawnCamera cam{};
  cam.context = 0x100000001ULL;
  cam.node = 0x200000001ULL + role;
  cam.data = 0x300000001ULL + role;
  cam.window = 0x400000001ULL + role;
  cam.view.present = true;
  cam.view.purpose = role ? platform::ProducerPurpose::WorldZoom
                          : platform::ProducerPurpose::MainWorld;
  cam.view.producer_generation = 1 + role;
  cam.view.mission_epoch = 1;
  cam.view.projection.near_z = 1.0f;
  cam.view.projection.far_z = 500.0f;
  // Standard MW3 convention: fx > 0 (X right), fy < 0 (Y down on screen, +Y up in camera).
  const float fx = float(camera_rect.width) * 0.75f;
  const float fy = -float(camera_rect.height) * 0.75f;
  cam.view.projection.fx = fx;
  cam.view.projection.fy = fy;
  cam.view.projection.fx_near = fx / cam.view.projection.near_z;
  cam.view.projection.fy_near = fy / cam.view.projection.near_z;
  cam.view.projection.cx = float(camera_rect.x) + float(camera_rect.width) * 0.5f;
  cam.view.projection.cy = float(camera_rect.y) + float(camera_rect.height) * 0.5f;
  cam.view.canvas_available = true;
  cam.view.canvas = {0, 0, canvas_w, canvas_h};
  cam.view.camera_rect_available = true;
  cam.view.camera_rect = camera_rect;

  // GameZ row-vector camera-to-world:
  // row 0 = right = (cos, 0, -sin), row 1 = up = (0, 1, 0), row 2 = fwd = (sin, 0, cos),
  // row 3 = eye.
  const float c = std::cos(yaw_rad);
  const float s = std::sin(yaw_rad);
  const float c2w[12] = {c, 0.f, -s, 0.f, 1.f, 0.f, s, 0.f, c, eye[0], eye[1], eye[2]};
  std::memcpy(cam.view.camera, c2w, sizeof(c2w));
  // Inverse (world-to-camera): R^T, translation = -eye * R^T.
  const float w2c[12] = {
      c,
      0.f,
      s,
      0.f,
      1.f,
      0.f,
      -s,
      0.f,
      c,
      -(eye[0] * c - eye[2] * s),
      -eye[1],
      -(eye[0] * s + eye[2] * c),
  };
  for (unsigned i = 0; i < 12; ++i)
    cam.inverse[i] = std::bit_cast<std::uint32_t>(w2c[i]);
  return cam;
}

// Project a world-space point through an authored DrawnCamera into guest TL
// coordinates (sx, sy, sz = near / z_cam).
bool project_world_point(const platform::DrawnCamera &cam, std::array<double, 3> world,
                         platform::TLVertex &out, uint32_t color) {
  double w2c[12]{};
  for (unsigned i = 0; i < 12; ++i)
    w2c[i] = double(std::bit_cast<float>(cam.inverse[i]));
  const double cx = world[0] * w2c[0] + world[1] * w2c[3] + world[2] * w2c[6] + w2c[9];
  const double cy = world[0] * w2c[1] + world[1] * w2c[4] + world[2] * w2c[7] + w2c[10];
  const double cz = world[0] * w2c[2] + world[1] * w2c[5] + world[2] * w2c[8] + w2c[11];
  if (!(cz > double(cam.view.projection.near_z)))
    return false;
  const double sz = double(cam.view.projection.near_z) / cz;
  out.sx = float(double(cam.view.projection.fx) * cx / cz + double(cam.view.projection.cx));
  out.sy = float(double(cam.view.projection.fy) * cy / cz + double(cam.view.projection.cy));
  out.sz = float(sz);
  out.rhw = float(sz);
  out.diffuse = color;
  out.specular = 0xff000000u;
  out.tu = 0.f;
  out.tv = 0.f;
  return true;
}

// Draw a large world-space plane at Z = world_z (spanning X in [-80, 80], Y in [-80, 80])
// projected through `cam` under its ProducerView scope.
void draw_world_plane(platform::Render3D &renderer, const platform::DrawnCamera &cam,
                      double world_z, uint32_t color, bool static_scenery) {
  const std::array<std::array<double, 3>, 4> corners{{
      {-80.0, 80.0, world_z},
      {80.0, 80.0, world_z},
      {80.0, -80.0, world_z},
      {-80.0, -80.0, world_z},
  }};
  platform::TLVertex verts[4]{};
  for (unsigned i = 0; i < 4; ++i)
    require(project_world_point(cam, corners[i], verts[i], color),
            "temporal-plane corner fell behind near plane");
  auto token = renderer.exchange_producer_view(cam.view);
  platform::DrawState state{};
  state.depth_write = true;
  state.depth_always = false;
  state.static_scenery = static_scenery;
  renderer.draw(platform::Primitive::kFan, verts, 4, state);
  renderer.restore_producer_view(token);
}

// Independent double-precision ray-plane oracle for Z = world_z.
// Does not call production temporal_inputs.hpp motion math.
struct RayPlaneOracle {
  double expected_depth{};
  double expected_dx{};
  double expected_dy{};
  bool valid{};
};

RayPlaneOracle ray_plane_oracle(const platform::DrawnCamera &prev_cam,
                                const platform::DrawnCamera &curr_cam,
                                unsigned px, unsigned py,
                                unsigned internal_w, unsigned internal_h,
                                std::array<float, 2> curr_jitter,
                                double world_z) {
  const double sx = double(internal_w) / double(curr_cam.view.canvas.width);
  const double sy = double(internal_h) / double(curr_cam.view.canvas.height);
  const double fx_c = double(curr_cam.view.projection.fx) * sx;
  const double fy_c = double(curr_cam.view.projection.fy) * sy;
  const double cx_c = (double(curr_cam.view.projection.cx) - curr_cam.view.canvas.x) * sx;
  const double cy_c = (double(curr_cam.view.projection.cy) - curr_cam.view.canvas.y) * sy;

  const double u_curr = double(px) + 0.5 - double(curr_jitter[0]);
  const double v_curr = double(py) + 0.5 - double(curr_jitter[1]);
  // Ray in current camera space: (rx, ry, 1) * z_cam.
  const double rx = (u_curr - cx_c) / fx_c;
  const double ry = (v_curr - cy_c) / fy_c;
  const double *c2w_f = nullptr;
  (void)c2w_f;
  double c2w[12]{};
  for (unsigned i = 0; i < 12; ++i)
    c2w[i] = double(curr_cam.view.camera[i]);
  // World ray origin = (c2w[9], c2w[10], c2w[11]), direction = rx*row0 + ry*row1 + row2.
  const double dir_x = rx * c2w[0] + ry * c2w[3] + c2w[6];
  const double dir_y = rx * c2w[1] + ry * c2w[4] + c2w[7];
  const double dir_z = rx * c2w[2] + ry * c2w[5] + c2w[8];
  if (std::abs(dir_z) < 1e-9)
    return {};
  const double z_cam = (world_z - c2w[11]) / dir_z;
  if (!(z_cam > double(curr_cam.view.projection.near_z)))
    return {};
  const double wx = c2w[9] + dir_x * z_cam;
  const double wy = c2w[10] + dir_y * z_cam;
  const double wz = world_z;

  double prev_w2c[12]{};
  for (unsigned i = 0; i < 12; ++i)
    prev_w2c[i] = double(std::bit_cast<float>(prev_cam.inverse[i]));
  const double px_cam = wx * prev_w2c[0] + wy * prev_w2c[3] + wz * prev_w2c[6] + prev_w2c[9];
  const double py_cam = wx * prev_w2c[1] + wy * prev_w2c[4] + wz * prev_w2c[7] + prev_w2c[10];
  const double pz_cam = wx * prev_w2c[2] + wy * prev_w2c[5] + wz * prev_w2c[8] + prev_w2c[11];
  if (!(pz_cam > 0.0))
    return {};

  const double fx_p = double(prev_cam.view.projection.fx) * sx;
  const double fy_p = double(prev_cam.view.projection.fy) * sy;
  const double cx_p = (double(prev_cam.view.projection.cx) - prev_cam.view.canvas.x) * sx;
  const double cy_p = (double(prev_cam.view.projection.cy) - prev_cam.view.canvas.y) * sy;
  const double u_prev = fx_p * px_cam / pz_cam + cx_p;
  const double v_prev = fy_p * py_cam / pz_cam + cy_p;
  return {double(curr_cam.view.projection.near_z) / z_cam, u_prev - u_curr, v_prev - v_curr, true};
}

void check_temporal_controls() {
  TemporalEnvGuard guard;
  local_light_test_env("MW34_TEMPORAL_INPUTS", nullptr);
  local_light_test_env("MW34_TEMPORAL_JITTER", nullptr);
  local_light_test_env("MW34_TEMPORAL_DUMP", nullptr);
  local_light_test_env("MW34_TEMPORAL_DUMP_DIR", nullptr);
  {
    const auto cfg = cc_mw3_re::configure_bridge();
    require(!cfg.temporal_inputs && !cfg.temporal_jitter &&
                cfg.temporal_dump_frames.empty() && cfg.temporal_dump_dir.empty(),
            "temporal controls must default off");
  }
  // MW34_TEMPORAL_DUMP_DIR must not be captured when MW34_TEMPORAL_DUMP is unset.
  local_light_test_env("MW34_TEMPORAL_DUMP_DIR", "ignored-without-dump");
  {
    const auto cfg = cc_mw3_re::configure_bridge();
    require(cfg.temporal_dump_frames.empty() && cfg.temporal_dump_dir.empty(),
            "MW34_TEMPORAL_DUMP_DIR was captured without MW34_TEMPORAL_DUMP");
  }
  local_light_test_env("MW34_TEMPORAL_DUMP_DIR", nullptr);
#ifdef MW3_PACKAGE_BUILD
  local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
  local_light_test_env("MW34_TEMPORAL_JITTER", "1");
  local_light_test_env("MW34_TEMPORAL_DUMP", "0,2");
  local_light_test_env("MW34_TEMPORAL_DUMP_DIR", "pkg-dump-dir");
  const auto pkg = cc_mw3_re::configure_bridge();
  require(!pkg.temporal_inputs && !pkg.temporal_jitter &&
              pkg.temporal_dump_frames.empty() && pkg.temporal_dump_dir.empty(),
          "package build must force temporal inputs, jitter, and dump controls off");
#else
  // Dependency violation: jitter without temporal inputs must fail visibly.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "0");
  local_light_test_env("MW34_TEMPORAL_JITTER", "1");
  bool rejected_dep = false;
  try {
    (void)cc_mw3_re::configure_bridge();
  } catch (const std::runtime_error &) {
    rejected_dep = true;
  }
  require(rejected_dep, "MW34_TEMPORAL_JITTER=1 without MW34_TEMPORAL_INPUTS=1 was accepted");

  // Dependency violation: dump without temporal inputs must fail visibly.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "0");
  local_light_test_env("MW34_TEMPORAL_JITTER", "0");
  local_light_test_env("MW34_TEMPORAL_DUMP", "1");
  bool rejected_dump_dep = false;
  try {
    (void)cc_mw3_re::configure_bridge();
  } catch (const std::runtime_error &) {
    rejected_dump_dep = true;
  }
  require(rejected_dump_dep, "MW34_TEMPORAL_DUMP without MW34_TEMPORAL_INPUTS=1 was accepted");
  local_light_test_env("MW34_TEMPORAL_DUMP", nullptr);

  // Malformed jitter value must fail visibly.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
  local_light_test_env("MW34_TEMPORAL_JITTER", "yes");
  bool rejected_bad_jitter = false;
  try {
    (void)cc_mw3_re::configure_bridge();
  } catch (const std::runtime_error &) {
    rejected_bad_jitter = true;
  }
  require(rejected_bad_jitter, "malformed MW34_TEMPORAL_JITTER was accepted");

  // Malformed temporal inputs value must fail visibly.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "2");
  local_light_test_env("MW34_TEMPORAL_JITTER", "0");
  bool rejected_bad_inputs = false;
  try {
    (void)cc_mw3_re::configure_bridge();
  } catch (const std::runtime_error &) {
    rejected_bad_inputs = true;
  }
  require(rejected_bad_inputs, "malformed MW34_TEMPORAL_INPUTS was accepted");

  // Empty MW34_TEMPORAL_DUMP must fail visibly; exercise the production parser
  // directly because Windows _putenv_s(name, "") unsets the variable.
  bool rejected_empty_dump = false;
  try {
    (void)cc_mw3_re::RendererBridgeConfig::parse_temporal_dump_frames("");
  } catch (const std::runtime_error &) {
    rejected_empty_dump = true;
  }
  require(rejected_empty_dump, "empty MW34_TEMPORAL_DUMP value was accepted");

  // Nonempty malformed MW34_TEMPORAL_DUMP values (empty segments, sign,
  // whitespace, trailing junk, hex, uint64 overflow) must fail visibly.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
  local_light_test_env("MW34_TEMPORAL_JITTER", "0");
  for (const char *bad_dump :
       {",", "1,", ",1", "1,,2", "-1", "+1", " 1", "1 ", "1, 2", "1a", "0x10",
        "18446744073709551616", "99999999999999999999999"}) {
    local_light_test_env("MW34_TEMPORAL_DUMP", bad_dump);
    bool rejected_bad_dump = false;
    try {
      (void)cc_mw3_re::configure_bridge();
    } catch (const std::runtime_error &) {
      rejected_bad_dump = true;
    }
    require(rejected_bad_dump, "malformed MW34_TEMPORAL_DUMP value was accepted");
  }

  // Valid dev combination (including frame 0 and uint64 max) and benchmark suppression.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
  local_light_test_env("MW34_TEMPORAL_JITTER", "1");
  local_light_test_env("MW34_TEMPORAL_DUMP", "0,2,18446744073709551615");
  local_light_test_env("MW34_TEMPORAL_DUMP_DIR", "custom-dump-dir");
  const auto dev = cc_mw3_re::configure_bridge();
  const std::vector<std::uint64_t> expected_dump_frames{
      0ULL, 2ULL, (std::numeric_limits<std::uint64_t>::max)()};
  require(dev.temporal_inputs && dev.temporal_jitter &&
              dev.temporal_dump_frames == expected_dump_frames &&
              dev.temporal_dump_dir == "custom-dump-dir",
          "valid temporal dev controls did not parse as expected");
  const auto benchmark_output = std::filesystem::temp_directory_path() /
      ("mw3-temporal-bench-" + std::to_string(SDL_GetTicksNS()));
  sdlfe::benchmark::Run benchmark({}, 0, 64, 64, benchmark_output, {});
  sdlfe::CoreCriticalAssets scored;
  scored.benchmark_run = &benchmark;
  // A scored benchmark refuses the validation layer, which these checks run with.
  const char *validation = std::getenv("MW34_VK_VALIDATION");
  const std::string saved_validation = validation ? validation : "0";
  local_light_test_env("MW34_VK_VALIDATION", "0");
  const auto bench = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_dxgi, {}, scored);
  local_light_test_env("MW34_VK_VALIDATION", saved_validation.c_str());
  require(!bench.temporal_inputs && !bench.temporal_jitter &&
              bench.temporal_dump_frames.empty() && bench.temporal_dump_dir.empty(),
          "benchmark run must force temporal inputs, jitter, and dump controls off");
#endif
  std::fprintf(stderr, "temporal-inputs: controls and dependency rejection passed\n");
}

#ifndef MW3_PACKAGE_BUILD
void check_temporal_p3a_gpu_models(SDL_Window *window, sdlfe::RendererBackend backend,
                                   std::string_view selected_case);

struct OffCommandSummary {
  unsigned begin_cmd{}, end_cmd{}, queue_submit{};
  unsigned begin_render_pass{}, end_render_pass{};
  unsigned set_viewport{}, nonzero_viewport{}, set_scissor{};
  unsigned bind_graphics_pipeline{}, bind_compute_pipeline{};
  unsigned clear_attachments{}, draw{}, draw_vertex_sum{};
  unsigned dispatch{}, pipeline_barrier{};
  unsigned copy_image_to_buffer{}, copy_buffer_to_image{}, clear_color_image{};
  VkViewport last_viewport{};
};

struct ScopedCommandBaselineProbe {
  static inline ScopedCommandBaselineProbe *active = nullptr;
  mw34::vkscene::Renderer::CommandDispatchTableForTest slots{};
  PFN_vkBeginCommandBuffer orig_begin_cmd{};
  PFN_vkEndCommandBuffer orig_end_cmd{};
  PFN_vkCmdBeginRenderPass orig_begin_rp{};
  PFN_vkCmdEndRenderPass orig_end_rp{};
  PFN_vkCmdSetViewport orig_set_vp{};
  PFN_vkCmdSetScissor orig_set_sc{};
  PFN_vkCmdBindPipeline orig_bind_pipe{};
  PFN_vkCmdClearAttachments orig_clear_att{};
  PFN_vkCmdDraw orig_draw{};
  PFN_vkCmdDispatch orig_dispatch{};
  PFN_vkCmdPipelineBarrier orig_barrier{};
  PFN_vkCmdCopyImageToBuffer orig_copy_i2b{};
  PFN_vkCmdCopyBufferToImage orig_copy_b2i{};
  PFN_vkCmdClearColorImage orig_clear_img{};
  PFN_vkQueueSubmit orig_submit{};
  OffCommandSummary summary{};
  std::mutex counting; // the motion replay is recorded by a second thread

  static VKAPI_ATTR VkResult VKAPI_CALL wrap_begin_cmd(
      VkCommandBuffer cb, const VkCommandBufferBeginInfo *info) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.begin_cmd;
    return active->orig_begin_cmd(cb, info);
  }
  static VKAPI_ATTR VkResult VKAPI_CALL wrap_end_cmd(VkCommandBuffer cb) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.end_cmd;
    return active->orig_end_cmd(cb);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_begin_rp(
      VkCommandBuffer cb, const VkRenderPassBeginInfo *info, VkSubpassContents contents) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.begin_render_pass;
    active->orig_begin_rp(cb, info, contents);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_end_rp(VkCommandBuffer cb) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.end_render_pass;
    active->orig_end_rp(cb);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_set_vp(
      VkCommandBuffer cb, uint32_t first, uint32_t count, const VkViewport *vps) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.set_viewport;
    for (uint32_t i = 0; i < count; ++i)
      if (vps[i].x != 0.f || vps[i].y != 0.f)
        ++active->summary.nonzero_viewport;
    if (count > 0 && vps)
      active->summary.last_viewport = vps[0];
    active->orig_set_vp(cb, first, count, vps);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_set_sc(
      VkCommandBuffer cb, uint32_t first, uint32_t count, const VkRect2D *scs) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.set_scissor;
    active->orig_set_sc(cb, first, count, scs);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_bind_pipe(
      VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    const std::lock_guard<std::mutex> lock(active->counting);
    if (bp == VK_PIPELINE_BIND_POINT_COMPUTE)
      ++active->summary.bind_compute_pipeline;
    else
      ++active->summary.bind_graphics_pipeline;
    active->orig_bind_pipe(cb, bp, p);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_clear_att(
      VkCommandBuffer cb, uint32_t att_count, const VkClearAttachment *atts,
      uint32_t rect_count, const VkClearRect *rects) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.clear_attachments;
    active->orig_clear_att(cb, att_count, atts, rect_count, rects);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_draw(
      VkCommandBuffer cb, uint32_t vcount, uint32_t icount, uint32_t firstv, uint32_t firsti) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.draw;
    active->summary.draw_vertex_sum += vcount;
    active->orig_draw(cb, vcount, icount, firstv, firsti);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_dispatch(
      VkCommandBuffer cb, uint32_t gx, uint32_t gy, uint32_t gz) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.dispatch;
    active->orig_dispatch(cb, gx, gy, gz);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_barrier(
      VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
      VkDependencyFlags flags, uint32_t mbc, const VkMemoryBarrier *mbs,
      uint32_t bmbc, const VkBufferMemoryBarrier *bmbs,
      uint32_t imbc, const VkImageMemoryBarrier *imbs) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.pipeline_barrier;
    active->orig_barrier(cb, src, dst, flags, mbc, mbs, bmbc, bmbs, imbc, imbs);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_copy_i2b(
      VkCommandBuffer cb, VkImage img, VkImageLayout layout, VkBuffer buf,
      uint32_t count, const VkBufferImageCopy *regions) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.copy_image_to_buffer;
    active->orig_copy_i2b(cb, img, layout, buf, count, regions);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_copy_b2i(
      VkCommandBuffer cb, VkBuffer buf, VkImage img, VkImageLayout layout,
      uint32_t count, const VkBufferImageCopy *regions) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.copy_buffer_to_image;
    active->orig_copy_b2i(cb, buf, img, layout, count, regions);
  }
  static VKAPI_ATTR void VKAPI_CALL wrap_clear_img(
      VkCommandBuffer cb, VkImage img, VkImageLayout layout, const VkClearColorValue *color,
      uint32_t count, const VkImageSubresourceRange *ranges) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.clear_color_image;
    active->orig_clear_img(cb, img, layout, color, count, ranges);
  }
  static VKAPI_ATTR VkResult VKAPI_CALL wrap_submit(
      VkQueue q, uint32_t count, const VkSubmitInfo *submits, VkFence f) {
    const std::lock_guard<std::mutex> lock(active->counting);
    ++active->summary.queue_submit;
    return active->orig_submit(q, count, submits, f);
  }

  explicit ScopedCommandBaselineProbe(mw34::vkscene::Renderer &r)
      : slots(r.command_dispatch_for_test()) {
    active = this;
    orig_begin_cmd = std::exchange(*slots.begin_command_buffer, &wrap_begin_cmd);
    orig_end_cmd = std::exchange(*slots.end_command_buffer, &wrap_end_cmd);
    orig_begin_rp = std::exchange(*slots.cmd_begin_render_pass, &wrap_begin_rp);
    orig_end_rp = std::exchange(*slots.cmd_end_render_pass, &wrap_end_rp);
    orig_set_vp = std::exchange(*slots.cmd_set_viewport, &wrap_set_vp);
    orig_set_sc = std::exchange(*slots.cmd_set_scissor, &wrap_set_sc);
    orig_bind_pipe = std::exchange(*slots.cmd_bind_pipeline, &wrap_bind_pipe);
    orig_clear_att = std::exchange(*slots.cmd_clear_attachments, &wrap_clear_att);
    orig_draw = std::exchange(*slots.cmd_draw, &wrap_draw);
    orig_dispatch = std::exchange(*slots.cmd_dispatch, &wrap_dispatch);
    orig_barrier = std::exchange(*slots.cmd_pipeline_barrier, &wrap_barrier);
    orig_copy_i2b = std::exchange(*slots.cmd_copy_image_to_buffer, &wrap_copy_i2b);
    orig_copy_b2i = std::exchange(*slots.cmd_copy_buffer_to_image, &wrap_copy_b2i);
    orig_clear_img = std::exchange(*slots.cmd_clear_color_image, &wrap_clear_img);
    orig_submit = std::exchange(*slots.queue_submit, &wrap_submit);
  }
  ~ScopedCommandBaselineProbe() {
    *slots.begin_command_buffer = orig_begin_cmd;
    *slots.end_command_buffer = orig_end_cmd;
    *slots.cmd_begin_render_pass = orig_begin_rp;
    *slots.cmd_end_render_pass = orig_end_rp;
    *slots.cmd_set_viewport = orig_set_vp;
    *slots.cmd_set_scissor = orig_set_sc;
    *slots.cmd_bind_pipeline = orig_bind_pipe;
    *slots.cmd_clear_attachments = orig_clear_att;
    *slots.cmd_draw = orig_draw;
    *slots.cmd_dispatch = orig_dispatch;
    *slots.cmd_pipeline_barrier = orig_barrier;
    *slots.cmd_copy_image_to_buffer = orig_copy_i2b;
    *slots.cmd_copy_buffer_to_image = orig_copy_b2i;
    *slots.cmd_clear_color_image = orig_clear_img;
    *slots.queue_submit = orig_submit;
    active = nullptr;
  }
};
#endif

// Helpers for the reactive-mask and upscaler-input checks (#1199). The scenes
// are authored by hand, so every expected value below can be worked out on paper.
struct EffectQuad {
  std::array<float, 4> rect; // left, top, right, bottom in guest pixels
  float depth;               // near / z: larger is nearer
  std::uint32_t color;       // 0xAARRGGBB
  // Surface ABI blend factors (D3DBLEND); source 0 means not blended.
  std::uint8_t source{}, destination{};
  bool writes_depth{};
  bool static_scenery{};
  std::uint32_t flags{}; // push.mode[0]
  bool textured{};
  float first_u{}; // rain shapes are told apart by where u starts
};

mw34::vkscene::Scene effect_scene(int width, int height) {
  mw34::vkscene::Scene scene{};
  scene.width = width;
  scene.height = height;
  scene.has_depth = true;
  mw34::vkscene::Clear clear{};
  clear.flags = 3;
  clear.color[3] = 1.f;
  clear.rects.push_back({{0, 0}, {unsigned(width), unsigned(height)}});
  scene.clears.push_back(clear);
  scene.order.push_back({true, 0});
  return scene;
}

mw34::vkscene::Draw &add_effect_quad(mw34::vkscene::Scene &scene,
                                     const platform::DrawnCamera &camera, const EffectQuad &quad) {
  const auto corner = [&](bool right, bool bottom) {
    return platform::TLVertex{quad.rect[right ? 2 : 0],
                              quad.rect[bottom ? 3 : 1],
                              quad.depth,
                              1.f,
                              quad.color,
                              0,
                              quad.first_u + (right ? 1.f : 0.f),
                              bottom ? 1.f : 0.f};
  };
  const platform::TLVertex vertices[6]{corner(false, false), corner(true, false),
                                       corner(true, true),   corner(false, false),
                                       corner(true, true),   corner(false, true)};
  mw34::vkscene::Draw draw{};
  draw.first = unsigned(scene.vertices.size() / sizeof(platform::TLVertex));
  draw.count = 6;
  draw.texture = quad.textured ? 0 : -1;
  const bool blended = quad.source != 0;
  draw.key = {std::uint8_t(blended), quad.source, quad.destination, 1, 7, quad.writes_depth, 1, 0};
  draw.push.target[0] = float(scene.width);
  draw.push.target[1] = float(scene.height);
  constexpr std::uint32_t kSelectDiffuse = 2u;
  constexpr std::uint32_t kTextureTimesDiffuse = 4u | (2u << 8);
  draw.push.mode[0] = quad.flags | (quad.textured ? 4u : 0u);
  draw.push.mode[1] = draw.push.mode[2] = quad.textured ? kTextureTimesDiffuse : kSelectDiffuse;
  draw.scissor = {{0, 0}, {scene.width, scene.height}};
  draw.producer_view = camera.view;
  draw.static_scenery = quad.static_scenery;
  const auto *bytes = reinterpret_cast<const unsigned char *>(vertices);
  scene.vertices.insert(scene.vertices.end(), bytes, bytes + sizeof(vertices));
  scene.order.push_back({false, unsigned(scene.draws.size())});
  scene.draws.push_back(draw);
  return scene.draws.back();
}

using EffectReadback =
    decltype(std::declval<mw34::vkscene::Renderer &>().temporal_inputs_readback_for_test());

EffectReadback render_effect_frame(mw34::vkscene::Renderer &renderer,
                                   mw34::temporal::DrawnFrame &frame,
                                   mw34::vkscene::Scene &scene,
                                   std::initializer_list<platform::DrawnCamera> cameras) {
  frame.begin(42, 1);
  for (const auto &camera : cameras)
    frame.observe(camera);
  renderer.begin_gameplay_world(frame.active());
  renderer.render(scene, false, false);
  renderer.end_gameplay_world();
  renderer.complete_drawn_camera_frame(frame.prepare());
  frame.commit();
  return renderer.temporal_inputs_readback_for_test();
}

bool effect_byte_matches(std::uint8_t actual, int expected) {
  return std::abs(int(actual) - expected) <= 1;
}

bool effect_motion_matches(const std::array<float, 2> &actual, const RayPlaneOracle &expected) {
  return expected.valid && std::abs(double(actual[0]) - expected.expected_dx) < 2e-2 &&
         std::abs(double(actual[1]) - expected.expected_dy) < 2e-2;
}

// Blended draws over a plane that moves on screen: the plane keeps its motion and
// the effects show up in the reactive mask instead.
void check_temporal_effect_masks(unsigned scale_percent, bool jitter) {
  constexpr int kWidth = 96, kHeight = 64;
  constexpr float kPlaneDepth = .05f; // near 1, so 20 units away
  constexpr float kBoxDepth = .2f;    // 5 units away
  constexpr int kCapped = 230;        // 0.9
  constexpr std::uint8_t kZero = 1, kOne = 2, kSourceColor = 3, kSourceAlpha = 5, kInvAlpha = 6,
                         kDestColor = 9, kSubtract = mw34::vkscene::kReverseSubtractBlend;
  auto config = cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false);
  config.temporal_inputs = true;
  config.temporal_jitter = jitter;
  config.world_scale_percent = scale_percent;
  mw34::vkscene::Renderer renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                   {1, 1, 1, false}, false, {}, false, config);
  const platform::ProducerRect full{0, 0, kWidth, kHeight};
  const auto before = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, full);
  const auto after = temporal_camera_fixture(0, {2.f, .5f, 0.f}, 0.f, kWidth, kHeight, full);

  auto scene = effect_scene(kWidth, kHeight);
  // Uniform texture: half transparent, so that only the texture can give 0.25.
  scene.textures.push_back(mw34::vkscene::TextureRef{1, 1, 2, 2, mw34::vkscene::TexFormat::rgba8888,
                                                     {}, {0x80ffffffu, 0x80ffffffu, 0x80ffffffu,
                                                          0x80ffffffu}});
  add_effect_quad(scene, after,
                  {{0, 0, kWidth, kHeight}, kPlaneDepth, 0xff306090u, 0, 0, true, true});

  // One effect (or stack) per 16-pixel cell, sampled in the middle of the cell.
  struct Cell {
    const char *name;
    int expected;
    std::vector<EffectQuad> quads; // rect is filled in from the cell
  };
  const auto effect = [](std::uint32_t color, std::uint8_t source, std::uint8_t destination,
                         std::uint32_t flags = 0, bool textured = false) {
    return EffectQuad{{}, kBoxDepth, color, source, destination, false, false, flags, textured};
  };
  const auto quarter = effect(0x40ffffffu, kSourceAlpha, kInvAlpha);
  const auto half = effect(0x80ffffffu, kSourceAlpha, kInvAlpha);
  auto occluded = half;
  occluded.depth = .03f;
  const auto rain = [&](float first_u) {
    auto shape = effect(0x60ffffffu, kOne, kOne, mw34::world_rain::kRainFlag);
    shape.first_u = first_u;
    return shape;
  };
  const std::vector<Cell> cells{
      {"no effect", 0, {}},
      {"50% alpha", 128, {half}},
      {"0.25 then 0.5", 128, {quarter, half}},
      {"0.5 then 0.25", 128, {half, quarter}},
      // The alpha bytes differ from every expected value, so reading alpha shows.
      {"additive", 0xa0, {effect(0x2010a040u, kOne, kOne)}},
      {"brighten", 0x90, {effect(0x20109040u, kDestColor, kOne)}},
      {"subtract", 0x70, {effect(0x20102070u, kSubtract, kOne)}},
      {"multiply", 255 - 0x50, {effect(0x20c050ffu, kZero, kSourceColor)}},
      {"opaque alpha is capped", kCapped, {effect(0xffffffffu, kSourceAlpha, kInvAlpha)}},
      {"occluded effect", 0, {occluded}},
      {"textured alpha", 64, {effect(0x80ffffffu, kSourceAlpha, kInvAlpha, 0, true)}},
      {"rain streak", 0x60, {rain(0.f)}},
      {"rain streak cluster", 0x60, {rain(4.f)}},
      // Covers the ground but shows only small impacts, so it is left unmarked.
      {"rain ground patch", 0, {rain(6.f)}},
      {"lightning bolt", 0x60, {rain(8.f)}},
      {"missile exhaust", 0x50,
       {effect(0x50ffffffu, kOne, kOne, mw34::missile_exhaust::kExhaustFlag)}},
  };
  constexpr int kCell = 16, kColumns = kWidth / kCell;
  const auto cell_rect = [](std::size_t cell) {
    const float left = float(int(cell) % kColumns * kCell);
    const float top = float(int(cell) / kColumns * kCell);
    return std::array<float, 4>{left, top, left + kCell, top + kCell};
  };
  for (std::size_t cell = 0; cell < cells.size(); ++cell)
    for (auto quad : cells[cell].quads) {
      quad.rect = cell_rect(cell);
      add_effect_quad(scene, after, quad);
    }

  // The bottom row: a scissored effect, a colour clear over an effect, a blended
  // draw that owns the depth, an opaque moving box without an object history, and a
  // projected shadow: a multiplying pass that repeats the ground's depth and writes it.
  const std::size_t scissor_cell = 18, cleared_cell = 19, blended_owner_cell = 20, box_cell = 21,
                    shadow_cell = 22;
  static_assert(kColumns * 3 == 18, "the bottom row starts at cell 18");
  require(cells.size() <= scissor_cell, "the effect cells reached the bottom row");
  add_effect_quad(scene, after, {cell_rect(shadow_cell), kPlaneDepth, 0xffc050ffu, kZero,
                                 kSourceColor, true, false});
  auto scissored = half;
  scissored.rect = cell_rect(scissor_cell);
  add_effect_quad(scene, after, scissored).scissor = {{0, 48}, {8, 16}};
  auto blended_owner = quarter;
  blended_owner.rect = cell_rect(blended_owner_cell);
  blended_owner.writes_depth = blended_owner.static_scenery = true;
  add_effect_quad(scene, after, blended_owner);
  add_effect_quad(scene, after, {cell_rect(box_cell), kBoxDepth, 0xffff2020u, 0, 0, true, false});
  auto cleared = half;
  cleared.rect = cell_rect(cleared_cell);
  add_effect_quad(scene, after, cleared);
  mw34::vkscene::Clear color_clear{};
  color_clear.flags = 1;
  color_clear.color[3] = 1.f;
  color_clear.rects.push_back({{16, 48}, {16, 16}});
  scene.clears.push_back(color_clear);
  scene.order.push_back({true, 1});

  const auto untouched = renderer.temporal_inputs_readback_for_test();
  require(untouched.reset_required[0] && untouched.reset_required[1],
          "a renderer without any frame did not ask for a reset");
  mw34::temporal::DrawnFrame frame;
  const auto first = render_effect_frame(renderer, frame, scene, {before});
  const std::size_t pixel_count = std::size_t(first.width) * first.height;
  for (std::size_t i = 0; i < pixel_count; ++i)
    require(first.fsr_motion[i] == std::array<float, 2>{} && first.fsr_reactive[i] == kCapped &&
                first.fallback_reason[i] == 5 && first.validity[i] == 0,
            "a frame without a camera pair did not resolve to labelled zero motion");
  require(first.reset_required[0], "a frame without a camera pair did not ask for a reset");

  const auto planes = render_effect_frame(renderer, frame, scene, {after});
  require(!planes.reset_required[0] && planes.reset_required[1],
          "reset_required did not follow the camera pair of each view");
  const auto phase_jitter = renderer.camera_history.pairs().begin()->second.current->jitter;
  const auto pixel_at = [&](float x, float y) {
    return std::array<unsigned, 2>{unsigned(x * float(planes.width) / kWidth),
                                   unsigned(y * float(planes.height) / kHeight)};
  };
  const auto index_of = [&](const std::array<unsigned, 2> &pixel) {
    return std::size_t(pixel[1]) * planes.width + pixel[0];
  };
  const auto oracle = [&](const std::array<unsigned, 2> &pixel, double world_z) {
    return ray_plane_oracle(before, after, pixel[0], pixel[1], planes.width, planes.height,
                            phase_jitter, world_z);
  };
  const auto center_of = [&](std::size_t cell) {
    const auto rect = cell_rect(cell);
    return pixel_at(rect[0] + kCell / 2, rect[1] + kCell / 2);
  };
  const auto require_plane_motion = [&](const std::array<unsigned, 2> &pixel, const char *name) {
    const auto at = index_of(pixel);
    const auto expected = oracle(pixel, 20.0);
    const bool trusted = planes.validity[at] == 255 && planes.fallback_reason[at] == 0;
    if (!trusted || !effect_motion_matches(planes.motion[at], expected) ||
        planes.fsr_motion[at] != planes.motion[at])
      throw std::runtime_error(std::string("plane under an effect lost its motion: ") + name);
  };

  for (std::size_t cell = 0; cell < cells.size(); ++cell) {
    const auto pixel = center_of(cell);
    const auto at = index_of(pixel);
    if (!effect_byte_matches(planes.reactive[at], cells[cell].expected))
      throw std::runtime_error(std::string("reactive coverage mismatch: ") + cells[cell].name +
                               " gave " + std::to_string(planes.reactive[at]) + ", expected " +
                               std::to_string(cells[cell].expected));
    require_plane_motion(pixel, cells[cell].name);
    require(planes.fsr_reactive[at] == planes.reactive[at],
            "the resolve changed the reactive value of a trusted pixel");
  }

  const auto inside_scissor = pixel_at(4, 56), outside_scissor = pixel_at(12, 56);
  require(effect_byte_matches(planes.reactive[index_of(inside_scissor)], 128) &&
              planes.reactive[index_of(outside_scissor)] == 0,
          "the reactive replay ignored the draw's scissor");
  require_plane_motion(outside_scissor, "outside the scissor");
  require(planes.reactive[index_of(center_of(cleared_cell))] == 0,
          "a colour clear left the effect it erased in the reactive mask");

  // Untrusted surfaces: nothing is claimed in the diagnostic planes, and the
  // upscaler gets the camera's motion at that depth with the strongest marking.
  struct Untrusted {
    std::size_t cell;
    double world_z;
  };
  // The shadow is a known gap: it hides the ground's trusted motion although the
  // ground is still what is seen.
  for (const auto [cell, world_z] : {Untrusted{blended_owner_cell, 5.0}, Untrusted{box_cell, 5.0},
                                     Untrusted{shadow_cell, 20.0}}) {
    const auto pixel = center_of(cell);
    const auto at = index_of(pixel);
    require(planes.validity[at] == 0 && planes.motion[at] == std::array<float, 2>{},
            "a surface without trusted motion was reported as valid");
    require(effect_motion_matches(planes.fsr_motion[at], oracle(pixel, world_z)),
            "fallback motion is not the camera motion at the surface's depth");
    require(std::abs(planes.fsr_motion[at][0]) > 1.f && planes.fsr_reactive[at] == kCapped &&
                planes.fallback_reason[at] == 1,
            "fallback motion is not labelled and marked as reactive");
  }
}

// A zoom surface without trusted motion must fall back to the zoom camera.
void check_temporal_zoom_fallback() {
  constexpr int kWidth = 96, kHeight = 64;
  auto config = cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false);
  config.temporal_inputs = true;
  config.temporal_jitter = false;
  mw34::vkscene::Renderer renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                   {1, 1, 1, false}, false, {}, false, config);
  const platform::ProducerRect full{0, 0, kWidth, kHeight};
  const platform::ProducerRect zoom_rect{kWidth / 2, 0, kWidth / 2, kHeight / 2};
  // The two cameras move in opposite directions, so the wrong one is obvious.
  const auto main_before = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, full);
  const auto main_after = temporal_camera_fixture(0, {2.f, 0.f, 0.f}, 0.f, kWidth, kHeight, full);
  const auto zoom_before =
      temporal_camera_fixture(1, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, zoom_rect);
  const auto zoom_after =
      temporal_camera_fixture(1, {-3.f, 0.f, 0.f}, 0.f, kWidth, kHeight, zoom_rect);

  auto scene = effect_scene(kWidth, kHeight);
  add_effect_quad(scene, main_after,
                  {{0, 0, kWidth, kHeight}, .05f, 0xff306090u, 0, 0, true, true});
  add_effect_quad(scene, main_after, {{8, 40, 24, 56}, .2f, 0xffff2020u, 0, 0, true, false});
  mw34::vkscene::Clear zoom_depth{};
  zoom_depth.flags = 2;
  zoom_depth.rects.push_back({{kWidth / 2, 0}, {kWidth / 2, kHeight / 2}});
  scene.clears.push_back(zoom_depth);
  scene.order.push_back({true, 1});
  add_effect_quad(scene, zoom_after,
                  {{kWidth / 2, 0, kWidth, kHeight / 2}, .05f, 0xff906030u, 0, 0, true, true});
  add_effect_quad(scene, zoom_after, {{64, 8, 80, 24}, .2f, 0xffff2020u, 0, 0, true, false});
  add_effect_quad(scene, zoom_after, {{80, 8, 96, 24}, .2f, 0x80ffffffu, 5, 6, false, false});

  mw34::temporal::DrawnFrame frame;
  render_effect_frame(renderer, frame, scene, {main_before, zoom_before});
  const auto planes = render_effect_frame(renderer, frame, scene, {main_after, zoom_after});
  require(!planes.reset_required[0] && !planes.reset_required[1],
          "a view with a camera pair asked for a reset");
  const auto index_of = [](unsigned x, unsigned y) { return std::size_t(y) * kWidth + x; };
  const auto main_box = index_of(16, 48), zoom_box = index_of(72, 16);
  const auto zoom_effect = index_of(88, 16);
  for (const auto box : {main_box, zoom_box})
    require(planes.validity[box] == 0 && planes.motion[box] == std::array<float, 2>{} &&
                planes.fsr_reactive[box] == 230 && planes.fallback_reason[box] == 1,
            "an untrusted box was not labelled as a fallback");
  require(effect_motion_matches(planes.fsr_motion[main_box],
                                ray_plane_oracle(main_before, main_after, 16, 48, kWidth, kHeight,
                                                 {}, 5.0)),
          "main-view fallback motion did not use the main camera");
  require(effect_motion_matches(planes.fsr_motion[zoom_box],
                                ray_plane_oracle(zoom_before, zoom_after, 72, 16, kWidth, kHeight,
                                                 {}, 5.0)),
          "zoom-view fallback motion did not use the zoom camera");
  require(planes.validity[zoom_effect] == 255 &&
              effect_byte_matches(planes.reactive[zoom_effect], 128) &&
              effect_motion_matches(planes.fsr_motion[zoom_effect],
                                    ray_plane_oracle(zoom_before, zoom_after, 88, 16, kWidth,
                                                     kHeight, {}, 20.0)),
          "an effect over the zoom view hid the motion of the plane behind it");
}

// The upscaler's motion pass needs more storage images than Vulkan guarantees, so a
// device without them must be refused by name and not by an invalid pipeline layout.
void check_temporal_storage_image_limit() {
  constexpr int kWidth = 96, kHeight = 64;
  struct LimitReset {
    ~LimitReset() { mw34::vkscene::storage_image_limit_for_test.store(0); }
  } limit_reset;
  auto config = cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false);
  config.temporal_jitter = false;
  const platform::ProducerRect full{0, 0, kWidth, kHeight};
  const auto camera = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, full);
  mw34::vkscene::Scene scene{};
  scene.width = kWidth;
  scene.height = kHeight;
  scene.has_depth = true;
  mw34::vkscene::Clear clear{};
  clear.flags = 3;
  clear.rects.push_back({{0, 0}, {kWidth, kHeight}});
  scene.clears.push_back(clear);
  scene.order.push_back({true, 0});
  // The temporal stage is set up by the first world frame, so each case draws one.
  const auto failure_with_limit = [&](std::uint32_t limit, bool temporal_inputs) {
    mw34::vkscene::storage_image_limit_for_test.store(limit);
    config.temporal_inputs = temporal_inputs;
    try {
      mw34::vkscene::Renderer renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                       {1, 1, 1, false}, false, {}, false, config);
      mw34::temporal::DrawnFrame frame;
      frame.begin(42, 1);
      frame.observe(camera);
      renderer.begin_gameplay_world(frame.active());
      renderer.render(scene, false, false);
      renderer.end_gameplay_world();
    } catch (const std::runtime_error &error) {
      return std::string(error.what());
    }
    return std::string();
  };
  require(failure_with_limit(4, true).find("5 compute storage images") != std::string::npos,
          "a device with four storage images was not refused");
  require(failure_with_limit(5, true).empty(), "a device with five storage images was refused");
  require(failure_with_limit(4, false).empty(),
          "the storage image limit was applied with temporal inputs off");
}

void check_temporal_effect_inputs() {
  check_temporal_storage_image_limit();
  check_temporal_effect_masks(100, false);
  check_temporal_effect_masks(100, true);
  check_temporal_effect_masks(75, true);
  std::fprintf(stderr, "temporal-inputs: reactive coverage and labelled fallback passed\n");
  check_temporal_zoom_fallback();
  std::fprintf(stderr, "temporal-inputs: zoom-camera fallback passed\n");
}

void check_temporal_inputs_gpu(SDL_Window *window, sdlfe::RendererBackend backend) {
#ifdef MW3_PACKAGE_BUILD
  check_temporal_controls();
  return;
#else
  if (const char *p3a_case = std::getenv("MW3_TEST_TEMPORAL_P3A_CASE");
      p3a_case && *p3a_case) {
    check_temporal_p3a_gpu_models(window, backend, p3a_case);
    return;
  }
  check_temporal_controls();
  TemporalEnvGuard guard;
  // Clear external dump controls so normal fixtures never write dump files.
  local_light_test_env("MW34_TEMPORAL_DUMP", nullptr);
  local_light_test_env("MW34_TEMPORAL_DUMP_DIR", nullptr);
  constexpr int kWidth = 96;
  constexpr int kHeight = 64;
  require(SDL_SetWindowSize(window, kWidth, kHeight) && SDL_SyncWindow(window), SDL_GetError());
  check_temporal_effect_inputs();

  // Exercise a real depth write outside the ownership replay. Such unsupported
  // coverage must never inherit a stale static owner, even with a valid pair.
  {
    cc_mw3_re::RendererBridgeConfig config;
    config.temporal_inputs = true;
    mw34::vkscene::Renderer direct(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                   {}, {1, 1, 1, false}, false, {}, false, config);
    mw34::vkscene::Scene scene{};
    scene.width = kWidth;
    scene.height = kHeight;
    scene.has_depth = true;
    mw34::vkscene::Clear clear{};
    clear.flags = 3;
    clear.color[3] = 1.f;
    clear.rects.push_back({{0, 0}, {kWidth, kHeight}});
    scene.clears.push_back(clear);
    scene.order.push_back({true, 0});
    const platform::TLVertex vertices[3]{
        {-100.f, -100.f, .05f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
        {400.f, -100.f, .05f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
        {-100.f, 400.f, .05f, 1.f, 0xffffffffu, 0, 0.f, 0.f}};
    scene.vertices.resize(sizeof(vertices));
    std::memcpy(scene.vertices.data(), vertices, sizeof(vertices));
    const auto cam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f,
                                              kWidth, kHeight, {0, 0, kWidth, kHeight});
    mw34::vkscene::Draw draw{};
    draw.count = 3;
    draw.texture = -1;
    draw.key.zenable = draw.key.zwrite = draw.key.cull = 1;
    draw.key.zfunc = 7;
    draw.push.target[0] = float(kWidth);
    draw.push.target[1] = float(kHeight);
    draw.scissor = {{0, 0}, {kWidth, kHeight}};
    draw.producer_view = cam.view;
    draw.static_scenery = true;
    scene.draws.push_back(draw);
    scene.order.push_back({false, 0});
    mw34::temporal::DrawnFrame frame;
    for (unsigned number = 1; number <= 7; ++number) {
      frame.begin(42, 1);
      frame.observe(cam);
      direct.begin_gameplay_world(frame.active());
      auto surface_scene = scene;
      if (number >= 6) surface_scene.draws[0].detail_role = number - 5;
      direct.render(surface_scene, false, false);
      if (number == 5) {
        auto unknown_alpha = scene;
        unknown_alpha.clears.clear();
        unknown_alpha.order = {{false, 0}};
        unknown_alpha.draws[0].static_scenery = false;
        unknown_alpha.draws[0].push.mode[0] = 32U | 128U;
        unknown_alpha.draws[0].push.mode[3] = 5U | (128U << 8);
        auto alpha_vertices = std::array{vertices[0], vertices[1], vertices[2]};
        for (auto &vertex : alpha_vertices) {
          vertex.sz = .2f;
          vertex.diffuse = 0x00ffffffu;
        }
        std::memcpy(unknown_alpha.vertices.data(), alpha_vertices.data(), sizeof(vertices));
        direct.render(unknown_alpha, false, false);
      }
      if (number == 3) {
        auto unsupported = scene;
        unsupported.hud = true; // Deliberately bypass the world replay.
        unsupported.draws.clear();
        unsupported.vertices.clear();
        unsupported.order.resize(1);
        unsupported.clears[0].flags = 2;
        unsupported.clears[0].z = .2f;
        direct.render(unsupported, false, false);
      }
      direct.end_gameplay_world();
      if (number == 2) {
        // P1's boundary, rather than a material's sharp/HUD classification,
        // seals both depth and ownership against later output-target writes.
        auto unclassified_overlay = scene;
        unclassified_overlay.draws.clear();
        unclassified_overlay.vertices.clear();
        unclassified_overlay.order.resize(1);
        unclassified_overlay.clears[0].flags = 2;
        unclassified_overlay.clears[0].z = .9f;
        direct.render(unclassified_overlay, false, false);
      }
      const auto packet = frame.prepare();
      if (number == 4) {
        direct.temporal_dispatch_probe_for_test = [] { throw std::bad_alloc{}; };
        bool failed = false;
        try { direct.complete_drawn_camera_frame(packet); }
        catch (const std::bad_alloc &) { failed = true; }
        require(failed && direct.camera_history.completed_frame() == 3 &&
                    direct.camera_history.pairs().begin()->second.current->frame == 3,
                "temporal dispatch failure consumed the drawn-frame clock or replaced pairs");
        direct.temporal_dispatch_probe_for_test = nullptr;
      }
      direct.complete_drawn_camera_frame(packet);
      frame.commit();
      const auto rb = direct.temporal_inputs_readback_for_test();
      const auto pixel = std::size_t(kHeight / 2) * kWidth + kWidth / 2;
      if (number == 2)
        require(rb.depth[pixel] == .05f && rb.validity[pixel] == 255,
                "post-world unclassified draw contaminated temporal ownership or depth");
      if (number == 4)
        require(rb.validity[pixel] == 255,
                "temporal direct fixture failed to recover valid static depth");
      if (number == 3)
        require(direct.camera_history.pairs().begin()->second.valid() &&
                    rb.depth[pixel] == .2f && rb.validity[pixel] == 0,
                "actual/replayed depth disagreement inherited a stale static owner");
      if (number == 5)
        require(rb.depth[pixel] == .05f && rb.validity[pixel] == 0,
                "unsupported alpha footprint inherited static validity");
      if (number >= 6)
        require(rb.depth[pixel] == .05f && rb.validity[pixel] == 0,
                "animated detail-role surface inherited static validity");
    }

    for (unsigned scale : {100u, 75u}) {
      auto safe_config = config;
      safe_config.world_scale_percent = scale;
      mw34::vkscene::Renderer safe(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                   {}, {1, 1, 1, false}, false, {}, false, safe_config);
      mw34::temporal::DrawnFrame safe_frame;
      const auto internal_width = (kWidth * scale + 50u) / 100u;
      const auto internal_height = (kHeight * scale + 50u) / 100u;
      const auto center = std::size_t(internal_height / 2) * internal_width + internal_width / 2;
      for (unsigned number = 1; number <= 6; ++number) {
        safe_frame.begin(42, 1);
        safe_frame.observe(cam);
        safe.begin_gameplay_world(safe_frame.active());
        if (number == 1) {
          // Create output attachments, but never record a gameplay world.
          auto hud = scene;
          hud.hud = true;
          hud.draws.clear();
          hud.order.resize(1);
          safe.render(hud, false, false);
        } else if (number != 4) {
          safe.render(scene, false, false);
          if (number == 3 && scale < 100) {
            // Force readback promotion BEFORE end_gameplay_world while the
            // temporal world is still open. Follow with a later world draw so
            // we prove mid-world promotion poisons the entire frame instead of
            // keeping partial internal mask/depth.
            auto overlay = scene;
            overlay.hud = true;
            overlay.draws.clear();
            overlay.order.resize(1);
            overlay.clears[0].flags = 2;
            overlay.clears[0].z = .9f;
            overlay.color.resize(kWidth * kHeight);
            overlay.depth.resize(kWidth * kHeight);
            safe.render(overlay, false, true);
            auto late_world = scene;
            late_world.clears.clear();
            late_world.order = {{false, 0}};
            safe.render(late_world, false, false);
          }
        }
        safe.end_gameplay_world();
        safe.complete_drawn_camera_frame(safe_frame.prepare());
        safe_frame.commit();
        const auto rb = safe.temporal_inputs_readback_for_test();
        require(rb.width == internal_width && rb.height == internal_height,
                "uncaptured/promotion check has wrong internal extent");
        if (number == 1 || number == 4) {
          require(std::all_of(rb.depth.begin(), rb.depth.end(), [](float z) { return z == 0.f; }) &&
                      std::all_of(rb.owner_mask.begin(), rb.owner_mask.end(), [](auto v) { return v == 0; }) &&
                      std::all_of(rb.validity.begin(), rb.validity.end(), [](auto v) { return v == 0; }) &&
                      std::all_of(rb.motion.begin(), rb.motion.end(), [](auto v) { return v[0] == 0 && v[1] == 0; }),
                  "uncaptured frame exposed undefined/stale depth, owner, validity, or motion");
          require(!safe.camera_history.pairs().empty() &&
                      !safe.camera_history.pairs().begin()->second.valid(),
                  "uncaptured frame retained a valid view/history pair");
        }
        if (number == 3) {
          if (scale < 100) {
            require(safe.camera_history.pairs().empty() &&
                        safe.camera_history.last_reset() ==
                            mw34::temporal::Reset::external_write,
                    "mid-world promotion failed to poison frame with Reset::external_write");
            require(std::all_of(rb.depth.begin(), rb.depth.end(), [](float z) { return z == 0.f; }) &&
                        std::all_of(rb.owner_mask.begin(), rb.owner_mask.end(), [](auto v) { return v == 0; }) &&
                        std::all_of(rb.validity.begin(), rb.validity.end(), [](auto v) { return v == 0; }) &&
                        std::all_of(rb.motion.begin(), rb.motion.end(), [](auto v) { return v[0] == 0 && v[1] == 0; }),
                    "mid-world promotion retained partial temporal depth/owner/validity/motion");
          } else {
            require(rb.depth[center] == .05f && rb.validity[center] == 255,
                    "100% scale frame 3 unexpectedly lost valid static depth");
          }
        }
        if (number == 5)
          require(!safe.camera_history.pairs().begin()->second.valid(),
                  "uncaptured or poisoned frame seeded next-frame history");
        if (number == 6)
          require(rb.depth[center] == .05f && rb.validity[center] == 255,
                  "normal end_gameplay_world promotion failed to recover valid history");
      }
    }
    std::fprintf(stderr, "temporal-inputs: uncaptured clear, invalid history, and mid-world promotion poison passed\n");

    // Color-only clear replay (flags & 1 without depth clear): clears owner
    // mask and prev_pos over the cleared rect while preserving owner depth
    // (later farther draw stays occluded, nearer draw passes, unaffected region
    // retains static validity).
    {
      mw34::vkscene::Renderer clear_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                             {}, {1, 1, 1, false}, false, {}, false, config);
      mw34::temporal::DrawnFrame clear_frame;
      auto make_quad_verts = [](float x0, float y0, float x1, float y1, float sz,
                                uint32_t color) {
        return std::array<platform::TLVertex, 6>{{
            {x0, y0, sz, 1.f, color, 0, 0.f, 0.f},
            {x1, y0, sz, 1.f, color, 0, 1.f, 0.f},
            {x1, y1, sz, 1.f, color, 0, 1.f, 1.f},
            {x0, y0, sz, 1.f, color, 0, 0.f, 0.f},
            {x1, y1, sz, 1.f, color, 0, 1.f, 1.f},
            {x0, y1, sz, 1.f, color, 0, 0.f, 1.f},
        }};
      };
      const auto base_q = make_quad_verts(0.f, 0.f, float(kWidth), float(kHeight), .2f, 0xff4080c0u);
      const auto far_q = make_quad_verts(8.f, 8.f, 40.f, 56.f, .05f, 0xff20ff20u);
      const auto near_q = make_quad_verts(8.f, 8.f, 24.f, 24.f, .5f, 0xffff4040u);
      mw34::vkscene::Scene clear_scene{};
      clear_scene.width = kWidth;
      clear_scene.height = kHeight;
      clear_scene.has_depth = true;
      clear_scene.vertices.resize(sizeof(base_q) + sizeof(far_q) + sizeof(near_q));
      std::memcpy(clear_scene.vertices.data(), base_q.data(), sizeof(base_q));
      std::memcpy(clear_scene.vertices.data() + sizeof(base_q), far_q.data(), sizeof(far_q));
      std::memcpy(clear_scene.vertices.data() + sizeof(base_q) + sizeof(far_q), near_q.data(),
                  sizeof(near_q));
      mw34::vkscene::Clear full_clear{};
      full_clear.flags = 3;
      full_clear.color[3] = 1.f;
      full_clear.rects.push_back({{0, 0}, {kWidth, kHeight}});
      mw34::vkscene::Clear color_only_rect{};
      color_only_rect.flags = 1; // Color-only clear on left half.
      color_only_rect.color[0] = 0.25f;
      color_only_rect.color[3] = 1.f;
      color_only_rect.rects.push_back({{0, 0}, {kWidth / 2, kHeight}});
      clear_scene.clears = {full_clear, color_only_rect};
      auto make_static_draw = [&](unsigned first) {
        mw34::vkscene::Draw d = draw;
        d.first = first;
        d.count = 6;
        d.static_scenery = true;
        return d;
      };
      clear_scene.draws = {make_static_draw(0), make_static_draw(6), make_static_draw(12)};
      for (unsigned number = 1; number <= 2; ++number) {
        clear_scene.order = {{true, 0}, {false, 0}};
        if (number == 2) {
          clear_scene.order.push_back({true, 1});
          clear_scene.order.push_back({false, 1});
          clear_scene.order.push_back({false, 2});
        }
        clear_frame.begin(42, 1);
        clear_frame.observe(cam);
        clear_renderer.begin_gameplay_world(true);
        clear_renderer.render(clear_scene, false, false);
        clear_renderer.end_gameplay_world();
        clear_renderer.complete_drawn_camera_frame(clear_frame.prepare());
        clear_frame.commit();
      }
      const auto rb_clear = clear_renderer.temporal_inputs_readback_for_test();
      const auto cleared_occluded = std::size_t(32) * kWidth + 32;
      const auto cleared_nearer = std::size_t(16) * kWidth + 16;
      const auto unaffected_right = std::size_t(32) * kWidth + 72;
      require(rb_clear.validity[cleared_occluded] == 0 &&
                  rb_clear.owner_mask[cleared_occluded] == 0 &&
                  rb_clear.depth[cleared_occluded] == .2f,
              "color-only clear failed to invalidate owner or failed to preserve owner depth");
      require(rb_clear.validity[cleared_nearer] == 255 &&
                  rb_clear.owner_mask[cleared_nearer] == 128 &&
                  rb_clear.depth[cleared_nearer] == .5f,
              "nearer static draw over color-only cleared rect did not pass preserved depth test");
      require(rb_clear.validity[unaffected_right] == 255 &&
                  rb_clear.owner_mask[unaffected_right] == 128 &&
                  rb_clear.depth[unaffected_right] == .2f,
              "color-only rect clear disturbed unaffected static region");
      std::fprintf(stderr, "temporal-inputs: color-only rect clear and preserved depth passed\n");
    }

    // Readback scenes (readback_out = true) must receive zero jitter even at
    // 100% scale (output == internal), where mid-world promotion cannot occur.
    {
      auto rb_jitter_cfg = config;
      rb_jitter_cfg.world_scale_percent = 100u;
      rb_jitter_cfg.temporal_jitter = true;
      auto rb_unjitter_cfg = config;
      rb_unjitter_cfg.world_scale_percent = 100u;
      rb_unjitter_cfg.temporal_jitter = false;
      mw34::vkscene::Renderer jittered_rb(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                          {}, {1, 1, 1, false}, false, {}, false, rb_jitter_cfg);
      mw34::vkscene::Renderer baseline_rb(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                          {}, {1, 1, 1, false}, false, {}, false, rb_unjitter_cfg);
      mw34::vkscene::Renderer control_no_rb(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                            {}, {1, 1, 1, false}, false, {}, false, rb_jitter_cfg);
      const platform::TLVertex edge_tris[12]{
          // Vertical edge at x = 48.5 (phase 1 jx=-0.25 covers pixel 48, phase 2 jx=+0.25 misses)
          {48.5f, 0.f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
          {float(kWidth), 0.f, .5f, 1.f, 0xffffffffu, 0, 1.f, 0.f},
          {float(kWidth), float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
          {48.5f, 0.f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
          {float(kWidth), float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
          {48.5f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 0.f, 1.f},
          // Horizontal edge at y = 32.5
          {0.f, 32.5f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
          {40.f, 32.5f, .5f, 1.f, 0xffffffffu, 0, 1.f, 0.f},
          {40.f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
          {0.f, 32.5f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
          {40.f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
          {0.f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 0.f, 1.f},
      };
      auto make_edge_scene = [&](bool allocate_rb) {
        mw34::vkscene::Scene s{};
        s.width = kWidth;
        s.height = kHeight;
        s.has_depth = true;
        s.clears.push_back(clear);
        s.order.push_back({true, 0});
        s.vertices.resize(sizeof(edge_tris));
        std::memcpy(s.vertices.data(), edge_tris, sizeof(edge_tris));
        mw34::vkscene::Draw d = draw;
        d.first = 0;
        d.count = 12;
        d.static_scenery = true;
        s.draws.push_back(d);
        s.order.push_back({false, 0});
        if (allocate_rb) {
          s.color.resize(std::size_t(kWidth) * kHeight);
          s.depth.resize(std::size_t(kWidth) * kHeight);
        }
        return s;
      };
      auto base_scene = make_edge_scene(true);
      mw34::temporal::DrawnFrame base_frame, rb_frame, ctrl_frame;
      base_frame.begin(42, 1);
      base_frame.observe(cam);
      baseline_rb.begin_gameplay_world(true);
      baseline_rb.render(base_scene, false, true);
      baseline_rb.end_gameplay_world();
      baseline_rb.complete_drawn_camera_frame(base_frame.prepare());
      base_frame.commit();

      std::array<bool, 3> ctrl_pixel48{};
      for (unsigned phase = 0; phase < 3; ++phase) {
        auto rb_scene = make_edge_scene(true);
        rb_frame.begin(42, 1);
        rb_frame.observe(cam);
        jittered_rb.begin_gameplay_world(true);
        jittered_rb.render(rb_scene, false, true);
        jittered_rb.end_gameplay_world();
        jittered_rb.complete_drawn_camera_frame(rb_frame.prepare());
        rb_frame.commit();
        require(rb_scene.color == base_scene.color && rb_scene.depth == base_scene.depth,
                "readback_out=true scene received jitter at 100% scale");
        require(jittered_rb.camera_history.pairs().size() == 1u,
                "100% readback-only frame lost camera history pair");
        const auto &rb_pair = jittered_rb.camera_history.pairs().begin()->second;
        require(rb_pair.current && rb_pair.current->jitter[0] == 0.f &&
                    rb_pair.current->jitter[1] == 0.f && rb_pair.current->jitter_phase == 0u &&
                    rb_pair.current->jitter_phase_count == 0u,
                "100% readback-only frame fabricated nonzero Halton jitter in Snapshot");
        if (phase > 0) {
          require(rb_pair.valid(), "100% readback-only consecutive frames lost valid camera pair");
          const auto rb_t = jittered_rb.temporal_inputs_readback_for_test();
          const std::size_t static_px = std::size_t(48) * kWidth + 64;
          require(rb_t.validity[static_px] == 255 && rb_t.owner_mask[static_px] == 128 &&
                      std::abs(rb_t.motion[static_px][0]) < 1e-4f &&
                      std::abs(rb_t.motion[static_px][1]) < 1e-4f,
                  "100% readback-only static scene produced nonzero motion from fabricated jitter");
        }

        auto ctrl_scene = make_edge_scene(false);
        ctrl_frame.begin(42, 1);
        ctrl_frame.observe(cam);
        control_no_rb.begin_gameplay_world(true);
        control_no_rb.render(ctrl_scene, false, false);
        control_no_rb.end_gameplay_world();
        control_no_rb.complete_drawn_camera_frame(ctrl_frame.prepare());
        ctrl_frame.commit();
        auto fetch_scene = make_edge_scene(true);
        control_no_rb.fetch_resident(fetch_scene);
        ctrl_pixel48[phase] = fetch_scene.color[std::size_t(32) * kWidth + 48] == 0xffffu;
      }
      require(ctrl_pixel48[1] && !ctrl_pixel48[2],
              "readback jitter control did not observe active jitter when readback_out=false");

      // Readback-only frames must not have advanced the Halton phase: the first
      // subsequent non-readback frame must still start at phase 0.
      {
        auto next_scene = make_edge_scene(false);
        rb_frame.begin(42, 1);
        rb_frame.observe(cam);
        jittered_rb.begin_gameplay_world(true);
        jittered_rb.render(next_scene, false, false);
        jittered_rb.end_gameplay_world();
        jittered_rb.complete_drawn_camera_frame(rb_frame.prepare());
        rb_frame.commit();
        const auto &next_pair = jittered_rb.camera_history.pairs().begin()->second;
        require(next_pair.current && next_pair.current->jitter_phase == 0u &&
                    next_pair.current->jitter_phase_count > 0u,
                "100% readback-only frames unexpectedly advanced Halton jitter phase");
      }

      // Moving-camera 100% readback-only analytic motion check: Snapshot.jitter
      // must be (0, 0) and motion must match the zero-jitter ray-plane oracle.
      {
        mw34::vkscene::Renderer move_rb(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                        {}, {1, 1, 1, false}, false, {}, false, rb_jitter_cfg);
        mw34::temporal::DrawnFrame move_frame;
        const auto cam_rb1 = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight,
                                                     {0, 0, int(kWidth), int(kHeight)});
        const auto cam_rb2 = temporal_camera_fixture(0, {0.6f, 0.f, 0.f}, 0.02f, kWidth, kHeight,
                                                     {0, 0, int(kWidth), int(kHeight)});
        auto make_plane_scene = [&](const platform::DrawnCamera &c) {
          mw34::vkscene::Scene ps{};
          ps.width = kWidth;
          ps.height = kHeight;
          ps.has_depth = true;
          ps.clears.push_back(clear);
          ps.order.push_back({true, 0});
          const std::array<std::array<double, 3>, 4> corners{{
              {-80.0, 80.0, 20.0},
              {80.0, 80.0, 20.0},
              {80.0, -80.0, 20.0},
              {-80.0, -80.0, 20.0},
          }};
          platform::TLVertex q[6]{};
          platform::TLVertex c4[4]{};
          for (unsigned i = 0; i < 4; ++i)
            require(project_world_point(c, corners[i], c4[i], 0xffffffffu),
                    "100% readback moving-camera plane corner behind near");
          q[0] = c4[0]; q[1] = c4[1]; q[2] = c4[2];
          q[3] = c4[0]; q[4] = c4[2]; q[5] = c4[3];
          ps.vertices.resize(sizeof(q));
          std::memcpy(ps.vertices.data(), q, sizeof(q));
          mw34::vkscene::Draw pd = draw;
          pd.first = 0;
          pd.count = 6;
          pd.static_scenery = true;
          pd.producer_view = c.view;
          ps.draws.push_back(pd);
          ps.order.push_back({false, 0});
          ps.color.resize(std::size_t(kWidth) * kHeight);
          ps.depth.resize(std::size_t(kWidth) * kHeight);
          return ps;
        };
        for (const auto *cptr : {&cam_rb1, &cam_rb2}) {
          auto ps = make_plane_scene(*cptr);
          move_frame.begin(42, 1);
          move_frame.observe(*cptr);
          move_rb.begin_gameplay_world(true);
          move_rb.render(ps, false, true);
          move_rb.end_gameplay_world();
          move_rb.complete_drawn_camera_frame(move_frame.prepare());
          move_frame.commit();
        }
        const auto &mpair = move_rb.camera_history.pairs().begin()->second;
        require(mpair.valid() && mpair.current->jitter[0] == 0.f &&
                    mpair.current->jitter[1] == 0.f,
                "100% moving-camera readback frame lost validity or fabricated jitter");
        const auto mrb = move_rb.temporal_inputs_readback_for_test();
        const unsigned px = kWidth / 2, py = kHeight / 2;
        const auto oracle =
            ray_plane_oracle(cam_rb1, cam_rb2, px, py, kWidth, kHeight, {0.f, 0.f}, 20.0);
        const std::size_t pidx = std::size_t(py) * kWidth + px;
        require(oracle.valid && mrb.validity[pidx] == 255 && mrb.owner_mask[pidx] == 128 &&
                    std::abs(mrb.motion[pidx][0] - float(oracle.expected_dx)) < 0.01f &&
                    std::abs(mrb.motion[pidx][1] - float(oracle.expected_dy)) < 0.01f,
                "100% moving-camera readback motion diverged from zero-jitter analytic oracle");
      }

      // Mixed jittered + unjittered readback scenes in one drawn frame at 100%
      // scale must poison the frame with Reset::external_write in either order.
      for (bool readback_first : {false, true}) {
        mw34::vkscene::Renderer mix_r(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                      {}, {1, 1, 1, false}, false, {}, false, rb_jitter_cfg);
        mw34::temporal::DrawnFrame mix_f;
        // Seed frame 1 cleanly so frame 2 would otherwise be valid.
        {
          auto s1 = make_edge_scene(false);
          mix_f.begin(42, 1);
          mix_f.observe(cam);
          mix_r.begin_gameplay_world(true);
          mix_r.render(s1, false, false);
          mix_r.end_gameplay_world();
          mix_r.complete_drawn_camera_frame(mix_f.prepare());
          mix_f.commit();
        }
        auto s_first = make_edge_scene(readback_first);
        auto s_second = make_edge_scene(!readback_first);
        s_second.clears.clear();
        s_second.order = {{false, 0}};
        mix_f.begin(42, 1);
        mix_f.observe(cam);
        mix_r.begin_gameplay_world(true);
        mix_r.render(s_first, false, readback_first);
        mix_r.render(s_second, false, !readback_first);
        mix_r.end_gameplay_world();
        mix_r.complete_drawn_camera_frame(mix_f.prepare());
        mix_f.commit();
        require(mix_r.camera_history.pairs().empty() &&
                    mix_r.camera_history.last_reset() == mw34::temporal::Reset::external_write,
                readback_first
                    ? "100% mixed readback-then-jittered frame did not poison external_write"
                    : "100% mixed jittered-then-readback frame did not poison external_write");
        const auto mix_rb = mix_r.temporal_inputs_readback_for_test();
        const std::size_t cidx = std::size_t(48) * kWidth + 64;
        require(mix_rb.validity[cidx] == 0 && mix_rb.owner_mask[cidx] == 0 &&
                    mix_rb.depth[cidx] == 0.f,
                "100% mixed jittered/readback poisoned frame retained validity/owner/depth");
      }

      // 100% scale mid-world guest_surface_write and upload_in regressions:
      // both must poison external_write, suppress jitter for subsequent draws
      // in the same frame, and clear temporal depth/owner/model_history, while
      // a normal initial full clear before world draws does NOT poison.
      for (bool test_upload : {false, true}) {
        mw34::vkscene::Renderer ext_r(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                      {}, {1, 1, 1, false}, false, {}, false, rb_jitter_cfg);
        mw34::temporal::DrawnFrame ext_f;
        // Frame 1: normal initial full clear (guest_surface_write=true) followed
        // by world draw must NOT poison and must seed frame 1.
        {
          mw34::vkscene::Scene init_clear{};
          init_clear.width = kWidth;
          init_clear.height = kHeight;
          init_clear.has_depth = true;
          init_clear.guest_surface_write = true;
          init_clear.clears.push_back(clear);
          init_clear.order.push_back({true, 0});
          auto s1 = make_edge_scene(false);
          ext_f.begin(42, 1);
          ext_f.observe(cam);
          ext_r.begin_gameplay_world(true);
          ext_r.render(init_clear, false, false);
          ext_r.render(s1, false, false);
          ext_r.end_gameplay_world();
          ext_r.complete_drawn_camera_frame(ext_f.prepare());
          ext_f.commit();
          require(ext_r.camera_history.pairs().size() == 1u &&
                      ext_r.camera_history.last_reset() != mw34::temporal::Reset::external_write,
                  "100% initial full guest_surface_write clear wrongly poisoned frame");
        }
        // Frame 2 (phase 1 jitter would shift edge at x=48.5 if not suppressed):
        // world draw -> mid-world guest_surface_write or upload_in -> post-poison
        // edge draw. Must poison, clear depth/owner, and suppress jitter on the
        // post-poison edge draw (matching unjittered base_scene).
        {
          auto s_world = make_edge_scene(false);
          mw34::vkscene::Scene s_mid{};
          s_mid.width = kWidth;
          s_mid.height = kHeight;
          s_mid.has_depth = true;
          if (!test_upload) {
            s_mid.guest_surface_write = true;
            mw34::vkscene::Clear partial{};
            partial.flags = 1;
            partial.rects.push_back({{0, 0}, {8, 8}});
            s_mid.clears.push_back(partial);
            s_mid.order.push_back({true, 0});
          } else {
            s_mid.color.assign(std::size_t(kWidth) * kHeight, 0u);
            s_mid.depth.assign(std::size_t(kWidth) * kHeight, 0.f);
          }
          auto s_after = make_edge_scene(false);
          ext_f.begin(42, 1);
          ext_f.observe(cam);
          ext_r.begin_gameplay_world(true);
          ext_r.render(s_world, false, false);
          ext_r.render(s_mid, test_upload, false);
          ext_r.render(s_after, false, false);
          ext_r.end_gameplay_world();
          ext_r.complete_drawn_camera_frame(ext_f.prepare());
          ext_f.commit();

          auto fetch_after = make_edge_scene(true);
          ext_r.fetch_resident(fetch_after);
          require(fetch_after.color == base_scene.color && fetch_after.depth == base_scene.depth,
                  test_upload
                      ? "100% mid-world upload_in did not suppress jitter on later draws"
                      : "100% mid-world guest_surface_write did not suppress jitter on later draws");
          require(ext_r.camera_history.pairs().empty() &&
                      ext_r.camera_history.last_reset() == mw34::temporal::Reset::external_write &&
                      ext_r.model_history.completed_count() == 0u,
                  test_upload
                      ? "100% mid-world upload_in did not poison external_write"
                      : "100% mid-world guest_surface_write did not poison external_write");
          const auto ext_rb = ext_r.temporal_inputs_readback_for_test();
          const std::size_t cidx = std::size_t(48) * kWidth + 64;
          require(ext_rb.validity[cidx] == 0 && ext_rb.owner_mask[cidx] == 0 &&
                      ext_rb.depth[cidx] == 0.f,
                  test_upload
                      ? "100% mid-world upload_in retained temporal depth/owner"
                      : "100% mid-world guest_surface_write retained temporal depth/owner");
        }
      }
      std::fprintf(stderr, "temporal-inputs: readback_out zero-jitter, mixed-order, and 100%% poison checks passed\n");

      // The flare sky-depth replay consumes the same scene and must obey its
      // readback exclusion too. Count actual viewport commands after warmup.
      auto sky_config = rb_jitter_cfg;
      sky_config.lens_flare = true;
      for (bool readback : {false, true}) {
        mw34::vkscene::Renderer sky_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                            {}, {1, 1, 1, false}, false, {}, false, sky_config);
        sky_renderer.set_lens_flare_sky(true);
        mw34::temporal::DrawnFrame sky_frame;
        auto sky_scene = make_edge_scene(true);
        sky_scene.draws[0].native_sky = true;
        for (unsigned number = 1; number <= 2; ++number) {
          sky_frame.begin(42, 1);
          sky_frame.observe(cam);
          sky_renderer.begin_gameplay_world(true);
          if (number == 1) {
            sky_renderer.render(sky_scene, false, false);
          } else {
            ScopedCommandBaselineProbe probe(sky_renderer);
            sky_renderer.render(sky_scene, false, readback);
            require(probe.summary.begin_render_pass >= 3u,
                    "readback sky jitter fixture failed to exercise auxiliary sky replay");
            std::fprintf(stderr, "readback sky replay: readback=%d passes=%u viewports=%u nonzero=%u\n",
                         int(readback), probe.summary.begin_render_pass,
                         probe.summary.set_viewport, probe.summary.nonzero_viewport);
            if (readback)
              require(probe.summary.nonzero_viewport == 0u,
                      "readback sky-depth replay received jitter");
            else
              require(probe.summary.nonzero_viewport > 0u,
                      "non-readback sky-depth replay control lost jitter");
          }
          sky_renderer.end_gameplay_world();
          sky_renderer.complete_drawn_camera_frame(sky_frame.prepare());
          sky_frame.commit();
        }
      }
      std::fprintf(stderr, "temporal-inputs: readback sky replay zero-jitter and control passed\n");
    }

    // Mid-world promotion at reduced scale with jitter ON must stop jitter for
    // subsequent draws in the same frame and poison history with external_write.
    {
      auto promo_cfg = config;
      promo_cfg.world_scale_percent = 75u;
      promo_cfg.temporal_jitter = true;
      auto unjitter_cfg = config;
      unjitter_cfg.world_scale_percent = 100u;
      unjitter_cfg.temporal_jitter = false;
      auto ctrl_cfg = config;
      ctrl_cfg.world_scale_percent = 100u;
      ctrl_cfg.temporal_jitter = true;
      mw34::vkscene::Renderer promo_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                             {}, {1, 1, 1, false}, false, {}, false, promo_cfg);
      mw34::vkscene::Renderer unjitter_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                                {}, {1, 1, 1, false}, false, {}, false, unjitter_cfg);
      mw34::vkscene::Renderer ctrl_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                            {}, {1, 1, 1, false}, false, {}, false, ctrl_cfg);
      const platform::TLVertex post_promo_edge[12]{
          // Vertical edge at x = 48.5
          {48.5f, 0.f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
          {float(kWidth), 0.f, .5f, 1.f, 0xffffffffu, 0, 1.f, 0.f},
          {float(kWidth), float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
          {48.5f, 0.f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
          {float(kWidth), float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
          {48.5f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 0.f, 1.f},
          // Horizontal top edge at y = 32.5 (phase 1 jy = +1/6 uncovers row 32)
          {0.f, 32.5f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
          {40.f, 32.5f, .5f, 1.f, 0xffffffffu, 0, 1.f, 0.f},
          {40.f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
          {0.f, 32.5f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
          {40.f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
          {0.f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 0.f, 1.f},
      };
      mw34::vkscene::Scene edge_scene{};
      edge_scene.width = kWidth;
      edge_scene.height = kHeight;
      edge_scene.has_depth = true;
      edge_scene.clears.push_back(clear);
      edge_scene.order.push_back({true, 0});
      edge_scene.vertices.resize(sizeof(post_promo_edge));
      std::memcpy(edge_scene.vertices.data(), post_promo_edge, sizeof(post_promo_edge));
      mw34::vkscene::Draw edge_draw = draw;
      edge_draw.first = 0;
      edge_draw.count = 12;
      edge_draw.static_scenery = true;
      edge_scene.draws.push_back(edge_draw);
      edge_scene.order.push_back({false, 0});

      auto unjitter_ref = edge_scene;
      unjitter_ref.color.resize(std::size_t(kWidth) * kHeight);
      unjitter_ref.depth.resize(std::size_t(kWidth) * kHeight);
      unjitter_renderer.begin_gameplay_world(false);
      unjitter_renderer.render(unjitter_ref, false, true);
      unjitter_renderer.end_gameplay_world();

      // Positive control: active phase-1 jitter (jx = -0.25, jy = +1/6) at
      // output size changes the rendered edge relative to unjitter_ref.
      auto ctrl_edge_scene = edge_scene;
      mw34::temporal::DrawnFrame ctrl_frame;
      ctrl_frame.begin(42, 1);
      ctrl_frame.observe(cam);
      ctrl_renderer.begin_gameplay_world(true);
      ctrl_renderer.render(scene, false, false);
      ctrl_renderer.end_gameplay_world();
      ctrl_renderer.complete_drawn_camera_frame(ctrl_frame.prepare());
      ctrl_frame.commit();
      ctrl_frame.begin(42, 1);
      ctrl_frame.observe(cam);
      ctrl_renderer.begin_gameplay_world(true);
      ctrl_renderer.render(ctrl_edge_scene, false, false);
      ctrl_renderer.end_gameplay_world();
      ctrl_renderer.complete_drawn_camera_frame(ctrl_frame.prepare());
      ctrl_frame.commit();
      mw34::vkscene::Scene ctrl_fetch{};
      ctrl_fetch.width = kWidth;
      ctrl_fetch.height = kHeight;
      ctrl_fetch.color.resize(std::size_t(kWidth) * kHeight);
      ctrl_fetch.depth.resize(std::size_t(kWidth) * kHeight);
      ctrl_renderer.fetch_resident(ctrl_fetch);
      require(ctrl_fetch.color != unjitter_ref.color,
              "post-promotion jitter positive control did not observe active phase-1 jitter");

      // Late post-promotion world draw issues no full clear so it renders onto
      // the promoted output target (already cleared to black by mid_rb) instead
      // of re-entering the reduced internal target.
      edge_scene.clears.clear();
      edge_scene.order = {{false, 0}};

      mw34::temporal::DrawnFrame promo_frame;
      // Frame 1 advances jitter to phase 1 (jx = -0.25, jy = +1/6).
      promo_frame.begin(42, 1);
      promo_frame.observe(cam);
      promo_renderer.begin_gameplay_world(true);
      promo_renderer.render(scene, false, false);
      promo_renderer.end_gameplay_world();
      promo_renderer.complete_drawn_camera_frame(promo_frame.prepare());
      promo_frame.commit();

      // Frame 2: start reduced world, trigger mid-world readback promotion
      // (with full clear to black on the promoted output target), then render
      // the clear-less late edge_scene at output size before end_gameplay_world().
      promo_frame.begin(42, 1);
      promo_frame.observe(cam);
      promo_renderer.begin_gameplay_world(true);
      promo_renderer.render(scene, false, false);
      auto mid_rb = scene;
      mid_rb.hud = true;
      mid_rb.draws.clear();
      mid_rb.order.resize(1);
      mid_rb.color.resize(std::size_t(kWidth) * kHeight);
      mid_rb.depth.resize(std::size_t(kWidth) * kHeight);
      promo_renderer.render(mid_rb, false, true);
      promo_renderer.render(edge_scene, false, false);
      promo_renderer.end_gameplay_world();
      promo_renderer.complete_drawn_camera_frame(promo_frame.prepare());
      promo_frame.commit();

      mw34::vkscene::Scene post_fetch{};
      post_fetch.width = kWidth;
      post_fetch.height = kHeight;
      post_fetch.color.resize(std::size_t(kWidth) * kHeight);
      post_fetch.depth.resize(std::size_t(kWidth) * kHeight);
      promo_renderer.fetch_resident(post_fetch);
      require(post_fetch.color == unjitter_ref.color &&
                  post_fetch.color[std::size_t(16) * kWidth + 16] == 0x0000u &&
                  post_fetch.color[std::size_t(48) * kWidth + 64] == 0xffffu,
              "post-promotion draw in poisoned frame still received jitter");
      const auto promo_rb = promo_renderer.temporal_inputs_readback_for_test();
      const auto promo_int_w = (kWidth * 75u + 50u) / 100u;
      const auto promo_int_h = (kHeight * 75u + 50u) / 100u;
      require(promo_rb.width == promo_int_w && promo_rb.height == promo_int_h &&
                  std::all_of(promo_rb.depth.begin(), promo_rb.depth.end(),
                              [](float z) { return z == 0.f; }) &&
                  std::all_of(promo_rb.owner_mask.begin(), promo_rb.owner_mask.end(),
                              [](auto v) { return v == 0; }) &&
                  std::all_of(promo_rb.validity.begin(), promo_rb.validity.end(),
                              [](auto v) { return v == 0; }) &&
                  std::all_of(promo_rb.motion.begin(), promo_rb.motion.end(),
                              [](auto v) { return v[0] == 0 && v[1] == 0; }),
              "poisoned jitter frame retained internal temporal depth/owner/validity/motion");
      require(promo_renderer.camera_history.pairs().empty() &&
                  promo_renderer.camera_history.last_reset() ==
                      mw34::temporal::Reset::external_write,
              "poisoned jitter frame failed to record Reset::external_write");
      std::fprintf(stderr, "temporal-inputs: mid-world promotion stops jitter for remainder of frame passed\n");
    }

    // Current production POM (sun_scene.frag / parallax_material.glsl) only
    // displaces UVs and never writes gl_FragDepth, so its depth is geometric.
    // An unsupported POM draw (Route::model) behind static foreground at .5f
    // fails depth test and leaves both foreground and outside pixels valid;
    // when visible in front of static background (.1f), its covered footprint
    // stays invalid (not camera-only) while outside pixels remain valid.
    auto relief = pom_checks::fixture(pom_checks::Route::model, pom_checks::Height::constant);
    relief.scene.pom_diagnostic_mode = 0;
    relief.scene.pom_raw_readback = false;
    mw34::sun::Settings lighting;
    lighting.enabled = lighting.normals = true;
    auto relief_config = config;
    relief_config.parallax_materials = true;
    relief_config.parallax_quality = 2;
    relief_config.temporal_jitter = true;
    mw34::vkscene::Renderer relief_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                            {}, {1, 1, 1, false}, true, lighting,
                                            true, relief_config);
    auto foreground = scene;
    foreground.width = foreground.height = 32;
    foreground.clears[0].rects = {{{0, 0}, {32, 32}}};
    foreground.draws[0].scissor = {{0, 0}, {32, 32}};
    foreground.draws[0].push.target[0] = foreground.draws[0].push.target[1] = 32;
    auto foreground_vertices = std::array{vertices[0], vertices[1], vertices[2]};
    for (auto &vertex : foreground_vertices) vertex.sz = .5f;
    std::memcpy(foreground.vertices.data(), foreground_vertices.data(), sizeof(vertices));
    auto relief_cam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, 32, 32, {0, 0, 32, 32});
    relief_cam.view.projection.fx = relief_cam.view.projection.fx_near = 16;
    relief_cam.view.projection.fy = relief_cam.view.projection.fy_near = 16;
    foreground.draws[0].producer_view = relief.scene.draws[0].producer_view = relief_cam.view;
    mw34::temporal::DrawnFrame relief_frame;
    for (unsigned number = 1; number <= 2; ++number) {
      relief_frame.begin(42, 1);
      relief_frame.observe(relief_cam);
      relief_renderer.begin_gameplay_world(true);
      relief_renderer.render(foreground, false, false);
      relief_renderer.render(relief.scene, false, false);
      relief_renderer.end_gameplay_world();
      relief_renderer.complete_drawn_camera_frame(relief_frame.prepare());
      relief_frame.commit();
    }
    const auto relief_rb = relief_renderer.temporal_inputs_readback_for_test();
    require(relief_renderer.height_uploads > 0 && relief_rb.depth[16u * 32u + 16u] == .5f &&
                relief_rb.validity[16u * 32u + 16u] == 255 &&
                relief_rb.owner_mask[16u * 32u + 16u] == 128 &&
                relief_rb.validity[2u * 32u + 2u] == 255,
            "occluded UV-only POM wrongly invalidated static foreground or outside pixels");
    // Visible unsupported POM (in front of static background at depth .1f)
    // must stay invalid over its visible footprint while outside remains valid.
    auto background = foreground;
    for (auto &vertex : foreground_vertices) vertex.sz = .1f;
    std::memcpy(background.vertices.data(), foreground_vertices.data(), sizeof(vertices));
    relief_frame.begin(42, 1);
    relief_frame.observe(relief_cam);
    relief_renderer.begin_gameplay_world(true);
    relief_renderer.render(background, false, false);
    relief_renderer.render(relief.scene, false, false);
    relief_renderer.end_gameplay_world();
    relief_renderer.complete_drawn_camera_frame(relief_frame.prepare());
    relief_frame.commit();
    const auto relief_vis_rb = relief_renderer.temporal_inputs_readback_for_test();
    require(relief_vis_rb.depth[16u * 32u + 16u] > .2f &&
                relief_vis_rb.validity[16u * 32u + 16u] == 0 &&
                relief_vis_rb.motion[16u * 32u + 16u][0] == 0.f &&
                relief_vis_rb.motion[16u * 32u + 16u][1] == 0.f &&
                relief_vis_rb.validity[2u * 32u + 2u] == 255,
            "visible unsupported POM did not stay invalid or disturbed outside static pixels");
    for (auto route : {pom_checks::Route::model, pom_checks::Route::world,
                       pom_checks::Route::tl, pom_checks::Route::native}) {
      auto known = pom_checks::fixture(route, pom_checks::Height::constant);
      known.scene.pom_diagnostic_mode = 0;
      known.scene.pom_raw_readback = false;
      known.scene.draws[0].height_binding.reset();
      known.scene.draws[0].producer_view = relief_cam.view;
      known.scene.clears = foreground.clears;
      known.scene.order.insert(known.scene.order.begin(), {true, 0});
      for (bool is_static : {true, false}) {
        known.scene.draws[0].static_scenery = is_static;
        relief_frame.begin(42, 1);
        relief_frame.observe(relief_cam);
        relief_renderer.begin_gameplay_world(true);
        relief_renderer.render(known.scene, false, false);
        relief_renderer.end_gameplay_world();
        relief_renderer.complete_drawn_camera_frame(relief_frame.prepare());
        relief_frame.commit();
        const auto rb = relief_renderer.temporal_inputs_readback_for_test();
        const auto pixel = 16u * 32u + 16u;
        require(rb.depth[pixel] > 0 && rb.validity[pixel] == (is_static ? 255 : 0) &&
                    std::abs(rb.motion[pixel][0]) < 1e-4f &&
                    std::abs(rb.motion[pixel][1]) < 1e-4f,
                "world shader route lost static validity or admitted an unknown draw");
      }
    }
    std::fprintf(stderr, "temporal-inputs: depth disagreement and dispatch rollback passed\n");
  }

  // 1. Temporal OFF: zero temporal allocations, unchanged draw receipts/TL
  // combine grouping, and byte-identical color output.
  struct TemporalOffBatchObserver : public cc_mw3_re::testing::ProducerViewObserver {
    struct Receipt {
      std::size_t scene_draws{};
      unsigned first{}, count{}, logical_draws{};
      bool combined{};
    };
    std::vector<Receipt> appends;
    std::array<Receipt, 16> backend_groups{};
    std::atomic<std::size_t> backend_count{0};
    void producer(const cc_mw3_re::testing::ProducerViewObservation &obs) override {
      if (obs.stage == cc_mw3_re::testing::ProducerViewStage::append)
        appends.push_back({obs.scene_draws, obs.first, obs.count, obs.logical_draws, obs.combined});
    }
    void backend(const cc_mw3_re::testing::ProducerViewObservation &obs) noexcept override {
      if (obs.stage != cc_mw3_re::testing::ProducerViewStage::backend_group)
        return;
      const auto slot = backend_count.fetch_add(1, std::memory_order_relaxed);
      if (slot < backend_groups.size())
        backend_groups[slot] = {obs.scene_draws, obs.first, obs.count, obs.logical_draws,
                                obs.combined};
    }
  };
  auto run_temporal_off_case = [&](const char *env_val, bool first_static,
                                   std::vector<uint32_t> &pixels,
                                   TemporalOffBatchObserver &observer) {
    local_light_test_env("MW34_TEMPORAL_INPUTS", env_val);
    local_light_test_env("MW34_TEMPORAL_JITTER", env_val);
    auto renderer = make_check_renderer(window, backend);
    require(cc_mw3_re::testing::observe_producer_views(*renderer, &observer),
            "temporal-off failed to attach producer view observer");
    renderer->set_viewport(0, 0, kWidth, kHeight);
    const auto cam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight,
                                             {0, 0, kWidth, kHeight});
    renderer->begin_drawn_frame(42, 1);
    renderer->begin_gameplay_world();
    renderer->clear(true, 10, 20, 30);
    renderer->begin_scene();
    {
      auto token = renderer->exchange_producer_view(cam.view);
      platform::DrawState st_a{};
      st_a.depth_write = true;
      st_a.static_scenery = first_static;
      quad(*renderer, 4.f, 44.f, 0.25f, 0xff4488ccu, st_a);
      platform::DrawState st_b{};
      st_b.depth_write = true;
      st_b.static_scenery = false;
      quad(*renderer, 48.f, 92.f, 0.25f, 0xff4488ccu, st_b);
      renderer->restore_producer_view(token);
    }
    renderer->end_scene();
    renderer->end_gameplay_world();
    renderer->end_drawn_frame(true);
    const auto rb = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
    require(!rb.allocated && rb.allocation_count == 0,
            "temporal-off allocated temporal GPU targets");
    int w = 0, h = 0;
    require(renderer->read_back(&pixels, &w, &h) && w == kWidth && h == kHeight,
            "temporal-off readback failed");
    cc_mw3_re::testing::observe_producer_views(*renderer, nullptr);
  };
  std::vector<uint32_t> off_pixels_a, off_pixels_b;
  TemporalOffBatchObserver obs_mixed, obs_baseline;
  run_temporal_off_case("0", true, off_pixels_a, obs_mixed);
  run_temporal_off_case(nullptr, false, off_pixels_b, obs_baseline);
  require(off_pixels_a == off_pixels_b, "temporal-off color output differed from default");
  require(obs_mixed.appends.size() == obs_baseline.appends.size() &&
              !obs_mixed.appends.empty() && obs_mixed.appends.back().scene_draws == 1 &&
              obs_mixed.appends.back().count == 12 &&
              obs_mixed.appends.back().count == obs_baseline.appends.back().count,
          "temporal-off static_scenery altered producer draw batching");
  const std::size_t bg_a = obs_mixed.backend_count.load();
  const std::size_t bg_b = obs_baseline.backend_count.load();
  require(bg_a == 1 && bg_a == bg_b &&
              obs_mixed.backend_groups[0].count == obs_baseline.backend_groups[0].count &&
              obs_mixed.backend_groups[0].logical_draws ==
                  obs_baseline.backend_groups[0].logical_draws,
          "temporal-off static_scenery altered backend TL combine receipts");
  std::fprintf(stderr,
               "temporal-inputs: temporal-off zero-alloc, batching, and byte-identical passed\n");

  // 1b. Independent fixed command-summary baseline when temporal is off:
  // Wraps actual Vulkan dispatch pointers via Renderer::command_dispatch_for_test()
  // (zero hot-path instrumentation) on a steady-state direct Renderer frame and
  // asserts exact hard-coded command counts, viewport arguments, and fixed pixels.
  {
    cc_mw3_re::RendererBridgeConfig off_cfg{};
    off_cfg.temporal_inputs = false;
    off_cfg.temporal_jitter = false;
    mw34::vkscene::Renderer direct_off(mw34::vkscene::Renderer::ColorTarget::rgba8,
                                       {}, {1, 1, 1, false}, false, {}, false, off_cfg);
    const auto off_cam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f,
                                                 kWidth, kHeight, {0, 0, kWidth, kHeight});
    // Two opaque quads, and a blended one that the reactive pass would replay.
    const platform::TLVertex off_vertices[18]{
        {4.f, 8.f, .25f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
        {44.f, 8.f, .25f, 1.f, 0xffffffffu, 0, 1.f, 0.f},
        {44.f, 56.f, .25f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
        {4.f, 8.f, .25f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
        {44.f, 56.f, .25f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
        {4.f, 56.f, .25f, 1.f, 0xffffffffu, 0, 0.f, 1.f},
        {48.f, 8.f, .25f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
        {92.f, 8.f, .25f, 1.f, 0xffffffffu, 0, 1.f, 0.f},
        {92.f, 56.f, .25f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
        {48.f, 8.f, .25f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
        {92.f, 56.f, .25f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
        {48.f, 56.f, .25f, 1.f, 0xffffffffu, 0, 0.f, 1.f},
        {4.f, 58.f, .25f, 1.f, 0x80ffffffu, 0, 0.f, 0.f},
        {44.f, 58.f, .25f, 1.f, 0x80ffffffu, 0, 1.f, 0.f},
        {44.f, 63.f, .25f, 1.f, 0x80ffffffu, 0, 1.f, 1.f},
        {4.f, 58.f, .25f, 1.f, 0x80ffffffu, 0, 0.f, 0.f},
        {44.f, 63.f, .25f, 1.f, 0x80ffffffu, 0, 1.f, 1.f},
        {4.f, 63.f, .25f, 1.f, 0x80ffffffu, 0, 0.f, 1.f},
    };
    mw34::vkscene::Scene off_scene{};
    off_scene.width = kWidth;
    off_scene.height = kHeight;
    off_scene.has_depth = true;
    mw34::vkscene::Clear off_clear{};
    off_clear.flags = 3;
    off_clear.color[3] = 1.f;
    off_clear.rects.push_back({{0, 0}, {kWidth, kHeight}});
    off_scene.clears.push_back(off_clear);
    off_scene.order.push_back({true, 0});
    off_scene.vertices.resize(sizeof(off_vertices));
    std::memcpy(off_scene.vertices.data(), off_vertices, sizeof(off_vertices));
    mw34::vkscene::Draw off_d0{};
    off_d0.first = 0;
    off_d0.count = 6;
    off_d0.texture = -1;
    off_d0.key.zenable = off_d0.key.zwrite = off_d0.key.cull = 1;
    off_d0.key.zfunc = 7;
    off_d0.push.target[0] = float(kWidth);
    off_d0.push.target[1] = float(kHeight);
    off_d0.scissor = {{0, 0}, {kWidth, kHeight}};
    off_d0.producer_view = off_cam.view;
    off_d0.static_scenery = true;
    mw34::vkscene::Draw off_d1 = off_d0;
    off_d1.first = 6;
    off_d1.static_scenery = false;
    mw34::vkscene::Draw off_blended = off_d1;
    off_blended.first = 12;
    off_blended.key.blend = 1;
    off_blended.key.src = 5; // source alpha over inverse source alpha
    off_blended.key.dst = 6;
    off_blended.key.zwrite = 0;
    off_scene.draws = {off_d0, off_d1, off_blended};
    off_scene.order.push_back({false, 0});
    off_scene.order.push_back({false, 1});
    off_scene.order.push_back({false, 2});

    // The counts below are for a frame that waits; overlapping scenes add one barrier.
    direct_off.set_scene_overlap(false);
    mw34::temporal::DrawnFrame off_frame;
    // Frame 1: warm up device, targets, initial layout transitions, and pipeline cache.
    off_frame.begin(42, 1);
    off_frame.observe(off_cam);
    direct_off.begin_gameplay_world(true);
    direct_off.render(off_scene, false, false);
    direct_off.end_gameplay_world();
    direct_off.complete_drawn_camera_frame(off_frame.prepare());
    off_frame.commit();

    // Frame 2: steady-state command-summary capture against fixed baseline.
    OffCommandSummary actual{};
    {
      ScopedCommandBaselineProbe probe(direct_off);
      off_frame.begin(42, 1);
      off_frame.observe(off_cam);
      direct_off.begin_gameplay_world(true);
      direct_off.render(off_scene, false, false);
      direct_off.end_gameplay_world();
      direct_off.complete_drawn_camera_frame(off_frame.prepare());
      off_frame.commit();
      actual = probe.summary;
    }
    require(actual.begin_cmd == 1u && actual.end_cmd == 1u && actual.queue_submit == 1u,
            "temporal-off steady-state frame submitted extra command buffers");
    require(actual.begin_render_pass == 1u && actual.end_render_pass == 1u,
            "temporal-off steady-state frame recorded extra render passes");
    require(actual.set_viewport == 1u &&
                actual.last_viewport.x == 0.f && actual.last_viewport.y == 0.f &&
                actual.last_viewport.width == float(kWidth) &&
                actual.last_viewport.height == float(kHeight) &&
                actual.last_viewport.minDepth == 0.f && actual.last_viewport.maxDepth == 1.f,
            "temporal-off steady-state frame emitted extra or shifted viewport commands");
    // The opaque quads are combined into one draw; the blended one needs its own. Each
    // submitted draw binds its pipeline and sets its scissor.
    require(actual.set_scissor == 2u && actual.bind_graphics_pipeline == 2u &&
                actual.bind_compute_pipeline == 0u && actual.clear_attachments == 1u &&
                actual.draw == 2u && actual.draw_vertex_sum == 18u,
            "temporal-off steady-state frame altered pipeline/draw/combine command counts");
    require(actual.dispatch == 0u && actual.pipeline_barrier == 2u &&
                actual.copy_image_to_buffer == 0u && actual.copy_buffer_to_image == 0u &&
                actual.clear_color_image == 0u,
            "temporal-off steady-state frame emitted extra barriers, copies, clears, or dispatches");
    const auto off_rb = direct_off.temporal_inputs_readback_for_test();
    require(!off_rb.allocated && off_rb.allocation_count == 0u,
            "temporal-off direct baseline allocated temporal targets");

    // Fixed pixel fixture check (outside command probe).
    mw34::vkscene::Scene pixel_rb{};
    pixel_rb.width = kWidth;
    pixel_rb.height = kHeight;
    pixel_rb.color.resize(std::size_t(kWidth) * kHeight);
    pixel_rb.depth.resize(std::size_t(kWidth) * kHeight);
    direct_off.fetch_resident(pixel_rb);
    require(pixel_rb.color[std::size_t(2) * kWidth + 2] == 0x0000u &&
                pixel_rb.depth[std::size_t(2) * kWidth + 2] == 0u &&
                pixel_rb.color[std::size_t(32) * kWidth + 24] == 0xffffu &&
                pixel_rb.depth[std::size_t(32) * kWidth + 24] > 0u &&
                pixel_rb.color[std::size_t(32) * kWidth + 46] == 0x0000u &&
                pixel_rb.color[std::size_t(32) * kWidth + 70] == 0xffffu &&
                pixel_rb.depth[std::size_t(32) * kWidth + 70] > 0u,
            "temporal-off fixed pixel fixture mismatch");
    std::fprintf(stderr, "temporal-inputs: temporal-off fixed command-summary and pixel baseline passed\n");
  }

  // Photo-style rendering opens a world without begin/end_drawn_frame.
  // A horizontal pixel-centre edge exposes phase-0's vertical jitter.
  std::vector<uint32_t> photo_baseline;
  for (const char* enabled : {"0", "1"}) {
    local_light_test_env("MW34_TEMPORAL_INPUTS", enabled);
    local_light_test_env("MW34_TEMPORAL_JITTER", enabled);
    auto photo = make_check_renderer(window, backend);
    photo->set_viewport(0, 0, kWidth, kHeight);
    const auto camera = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight,
                                                 {0, 0, kWidth, kHeight});
    photo->begin_gameplay_world();
    photo->clear(true, 0, 0, 0);
    photo->begin_scene();
    auto token = photo->exchange_producer_view(camera.view);
    platform::DrawState state{};
    state.depth_write = state.static_scenery = true;
    const platform::TLVertex edge[4] = {
        {0.f, 32.5f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
        {float(kWidth), 32.5f, .5f, 1.f, 0xffffffffu, 0, 1.f, 0.f},
        {float(kWidth), float(kHeight), .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
        {0.f, float(kHeight), .5f, 1.f, 0xffffffffu, 0, 0.f, 1.f}};
    photo->draw(platform::Primitive::kFan, edge, 4, state);
    photo->restore_producer_view(token);
    photo->end_scene();
    photo->end_gameplay_world();
    const auto inputs = cc_mw3_re::testing::temporal_inputs_readback(*photo);
    require(!inputs.allocated && inputs.allocation_count == 0,
            "photo mode ran temporal mask/capture passes without a drawn frame");
    std::vector<uint32_t> pixels;
    int width{}, height{};
    require(photo->read_back(&pixels, &width, &height) && width == kWidth && height == kHeight,
            "photo-mode pixel readback failed");
    if (*enabled == '0') photo_baseline = pixels;
    else require(pixels == photo_baseline, "photo mode received phase-0 jitter");
  }
  std::fprintf(stderr, "temporal-inputs: photo mode unjittered with zero temporal passes passed\n");

  // 2. Direct GPU Halton(2,3) viewport jitter shift oracle: a sharp vertical
  // edge placed at pixel center x = 48.5 must cover pixel 48 at phase 1
  // (jx = -0.25 -> edge at 48.25 < 48.5) and miss pixel 48 at phase 2
  // (jx = +0.25 -> edge at 48.75 > 48.5), while the guest camera stays unchanged.
  local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
  local_light_test_env("MW34_TEMPORAL_JITTER", "1");
  {
    auto renderer = make_check_renderer(window, backend);
    renderer->set_viewport(0, 0, kWidth, kHeight);
    const auto cam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight,
                                             {0, 0, kWidth, kHeight});
    std::array<bool, 3> pixel48_lit{};
    std::array<bool, 3> row32_lit{};
    std::array<bool, 3> overlay_lit{};
    for (unsigned phase = 0; phase < 3; ++phase) {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      {
        auto token = renderer->exchange_producer_view(cam.view);
        platform::DrawState st{};
        st.depth_write = true;
        st.static_scenery = true;
        const platform::TLVertex edge_quad[4] = {
            {48.5f, 0.f, 0.5f, 1.f, 0xffffffffu, 0xff000000u, 0.f, 0.f},
            {float(kWidth), 0.f, 0.5f, 1.f, 0xffffffffu, 0xff000000u, 1.f, 0.f},
            {float(kWidth), float(kHeight), 0.5f, 1.f, 0xffffffffu, 0xff000000u, 1.f, 1.f},
            {48.5f, float(kHeight), 0.5f, 1.f, 0xffffffffu, 0xff000000u, 0.f, 1.f}};
        renderer->draw(platform::Primitive::kFan, edge_quad, 4, st);
        const platform::TLVertex horizontal_edge[4] = {
            {0.f, 32.5f, 0.5f, 1.f, 0xffffffffu, 0xff000000u, 0.f, 0.f},
            {40.f, 32.5f, 0.5f, 1.f, 0xffffffffu, 0xff000000u, 1.f, 0.f},
            {40.f, float(kHeight), 0.5f, 1.f, 0xffffffffu, 0xff000000u, 1.f, 1.f},
            {0.f, float(kHeight), 0.5f, 1.f, 0xffffffffu, 0xff000000u, 0.f, 1.f}};
        renderer->draw(platform::Primitive::kFan, horizontal_edge, 4, st);
        renderer->restore_producer_view(token);
      }
      renderer->end_scene();
      renderer->end_gameplay_world();
      renderer->begin_scene();
      {
        // Deliberately retain MainWorld metadata and avoid the sharp material
        // hint. The closed world phase must still keep this overlay unjittered.
        auto token = renderer->exchange_producer_view(cam.view);
        platform::DrawState overlay{};
        const platform::TLVertex v[4] = {
            {12.4f, 8.f, .5f, 1.f, 0xffffffffu, 0, 0.f, 0.f},
            {20.f, 8.f, .5f, 1.f, 0xffffffffu, 0, 1.f, 0.f},
            {20.f, 20.f, .5f, 1.f, 0xffffffffu, 0, 1.f, 1.f},
            {12.4f, 20.f, .5f, 1.f, 0xffffffffu, 0, 0.f, 1.f}};
        renderer->draw(platform::Primitive::kFan, v, 4, overlay);
        renderer->restore_producer_view(token);
      }
      renderer->end_scene();
      renderer->end_drawn_frame(true);
      std::vector<uint32_t> color;
      int cw = 0, ch = 0;
      require(renderer->read_back(&color, &cw, &ch) && cw == kWidth && ch == kHeight,
              "jitter edge readback failed");
      pixel48_lit[phase] = (color[32u * kWidth + 48u] & 0x00ffffffu) == 0x00ffffffu;
      row32_lit[phase] = (color[32u * kWidth + 16u] & 0x00ffffffu) == 0x00ffffffu;
      overlay_lit[phase] = (color[12u * kWidth + 12u] & 0x00ffffffu) == 0x00ffffffu;
    }
    require(pixel48_lit[1] && !pixel48_lit[2],
            "Halton viewport jitter did not shift world rasterization by expected sign/magnitude");
    require(row32_lit[0] && !row32_lit[1] && row32_lit[2],
            "Halton Y viewport jitter did not shift world rasterization down/up as expected");
    require(overlay_lit[0] && overlay_lit[1] && overlay_lit[2],
            "post-world unclassified overlay inherited world jitter");
    std::fprintf(stderr, "temporal-inputs: GPU Halton edge-shift oracle passed\n");
  }

  // 3. Analytic ray-plane depth + motion oracle at 50%, 67%, and 100% scale,
  // with camera XYZ translation + yaw rotation and Halton jitter ON.
  for (unsigned scale_percent : {100u, 67u, 50u}) {
    sdlfe::CoreCriticalAssets assets;
    assets.world_scale_percent = scale_percent;
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->set_viewport(0, 0, kWidth, kHeight);
    const unsigned expected_iw =
        scale_percent == 100u ? unsigned(kWidth)
                              : std::max(1u, unsigned(std::uint64_t(kWidth) * scale_percent / 100u));
    const unsigned expected_ih =
        scale_percent == 100u ? unsigned(kHeight)
                              : std::max(1u, unsigned(std::uint64_t(kHeight) * scale_percent / 100u));
    const std::uint32_t expected_phase_count =
        mw34::temporal::jitter_phase_count(expected_iw, unsigned(kWidth));

    const auto cam1 = temporal_camera_fixture(0, {1.5f, -0.5f, 0.0f}, 0.0f, kWidth, kHeight,
                                              {0, 0, kWidth, kHeight});
    const auto cam2 = temporal_camera_fixture(0, {2.75f, 0.25f, 1.25f}, 0.08f, kWidth, kHeight,
                                              {0, 0, kWidth, kHeight});
    // Frame 1: seeds history at phase 0; no valid pair yet -> whole view invalid.
    {
      auto cam1_copy = cam1;
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam1_copy);
      // Verify guest camera input is unchanged after capture.
      require(std::memcmp(cam1_copy.view.camera, cam1.view.camera, sizeof(cam1.view.camera)) == 0 &&
                  cam1_copy.view.projection.cx == cam1.view.projection.cx &&
                  cam1_copy.view.projection.cy == cam1.view.projection.cy,
              "temporal capture mutated guest camera");
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      draw_world_plane(*renderer, cam1, 20.0, 0xff306090u, true);
      renderer->end_scene();
      renderer->end_gameplay_world();
      // Draw a HUD overlay AFTER end_gameplay_world() to verify world depth/mask
      // were captured before HUD.
      renderer->begin_scene();
      platform::DrawState hud_state{};
      hud_state.sharp = true;
      hud_state.depth_always = true;
      hud_state.depth_write = true;
      quad(*renderer, 0, float(kWidth), 0.99f, 0xff00ff00u, hud_state);
      renderer->end_scene();
      renderer->end_drawn_frame(true);

      const auto hist = renderer->camera_history_state();
      require(hist.pairs().size() == 1, "temporal frame 1 missing main camera");
      const auto &pair1 = hist.pairs().begin()->second;
      require(!pair1.valid() && pair1.current && pair1.current->jitter_phase == 0 &&
                  pair1.current->jitter_phase_count == expected_phase_count,
              "temporal frame 1 did not record phase 0 and expected phase count");
      const auto expected_j0 = mw34::temporal::halton_jitter(0, expected_phase_count);
      require(pair1.current->jitter == expected_j0,
              "temporal frame 1 snapshot jitter did not match Halton phase 0");
      const auto rb1 = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
      require(rb1.allocated && rb1.width == expected_iw && rb1.height == expected_ih,
              "temporal frame 1 targets did not match internal resolution");
      require(rb1.depth_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                  rb1.motion_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL &&
                  rb1.validity_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              "temporal frame 1 outputs did not finish in shader-read-only layout");
      for (std::size_t i = 0; i < rb1.validity.size(); ++i)
        require(rb1.validity[i] == 0 && rb1.motion[i][0] == 0.f && rb1.motion[i][1] == 0.f,
                "temporal frame 1 without prior pair produced nonzero validity or motion");
    }

    // Frame 2: valid two-camera pair with translation + yaw rotation at phase 1.
    {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam2);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      draw_world_plane(*renderer, cam2, 20.0, 0xff306090u, true);
      renderer->end_scene();
      // Second EndScene in the same drawn frame must NOT advance jitter phase.
      renderer->begin_scene();
      renderer->end_scene();
      renderer->end_gameplay_world();
      // HUD draw overwriting depth at 0.99 after end_gameplay_world must NOT
      // contaminate temporal_depth.
      renderer->begin_scene();
      platform::DrawState hud_state{};
      hud_state.sharp = true;
      hud_state.depth_always = true;
      hud_state.depth_write = true;
      quad(*renderer, 0, float(kWidth), 0.99f, 0xff00ff00u, hud_state);
      renderer->end_scene();
      renderer->end_drawn_frame(true);

      const auto hist = renderer->camera_history_state();
      const auto &pair2 = hist.pairs().begin()->second;
      require(pair2.valid() && pair2.current->jitter_phase == 1 &&
                  pair2.current->jitter_phase_count == expected_phase_count,
              "temporal frame 2 did not advance jitter phase once");
      const auto expected_j1 = mw34::temporal::halton_jitter(1, expected_phase_count);
      require(pair2.current->jitter == expected_j1,
              "temporal frame 2 snapshot jitter did not match Halton phase 1");

      const auto rb2 = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
      require(rb2.width == expected_iw && rb2.height == expected_ih,
              "temporal frame 2 dimensions mismatch");
      // Verify interior pixels against independent double-precision ray-plane oracle.
      unsigned checked = 0;
      for (unsigned py = 4; py + 4 < expected_ih; py += 4) {
        for (unsigned px = 4; px + 4 < expected_iw; px += 4) {
          const auto oracle = ray_plane_oracle(cam1, cam2, px, py, expected_iw, expected_ih,
                                               expected_j1, 20.0);
          require(oracle.valid, "ray-plane oracle unexpectedly invalid");
          const std::size_t idx = std::size_t(py) * expected_iw + px;
          require(std::abs(double(rb2.depth[idx]) - oracle.expected_depth) < 2e-4,
                  "temporal depth mismatch against ray-plane oracle (or HUD leaked into depth)");
          require(rb2.validity[idx] == 255, "static scenery pixel marked invalid");
          require(std::abs(double(rb2.motion[idx][0]) - oracle.expected_dx) < 2e-2 &&
                      std::abs(double(rb2.motion[idx][1]) - oracle.expected_dy) < 2e-2,
                  "temporal camera motion mismatch against independent ray-plane oracle");
          ++checked;
        }
      }
      require(checked >= 20, "temporal oracle checked too few pixels");
    }

    // Frame 3: moving/unknown depth-writing occluders in front invalidate their
    // footprint. Effects in front that write no depth leave the surface behind
    // them valid and mark it as reactive. Draws behind static foreground fail
    // the depth test and change nothing.
    {
      const auto cam3 = temporal_camera_fixture(0, {3.0f, 0.25f, 1.25f}, 0.08f, kWidth, kHeight,
                                                {0, 0, kWidth, kHeight});
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam3);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      // Static plane at Z = 20 (depth = 0.05) across full screen.
      draw_world_plane(*renderer, cam3, 20.0, 0xff306090u, true);
      {
        auto token = renderer->exchange_producer_view(cam3.view);
        auto rect_quad = [&](float x0, float y0, float x1, float y1, float sz, uint32_t color,
                             const platform::DrawState &st) {
          const platform::TLVertex v[4] = {
              {x0, y0, sz, 1.f, color, 0xff000000u, 0.f, 0.f},
              {x1, y0, sz, 1.f, color, 0xff000000u, 1.f, 0.f},
              {x1, y1, sz, 1.f, color, 0xff000000u, 1.f, 1.f},
              {x0, y1, sz, 1.f, color, 0xff000000u, 0.f, 1.f}};
          renderer->draw(platform::Primitive::kFan, v, 4, st);
        };
        platform::DrawState moving_state{};
        moving_state.depth_write = true;
        moving_state.static_scenery = false;
        // Nearer depth-writing moving/unknown quad at center [36..60, 20..44], depth 0.2.
        rect_quad(36.f, 20.f, 60.f, 44.f, 0.2f, 0xffff2020u, moving_state);
        // Farther depth-writing moving quad at top-left [4..24, 4..24], depth 0.02 -> occluded!
        rect_quad(4.f, 4.f, 24.f, 24.f, 0.02f, 0xff20ff20u, moving_state);
        // Static foreground quad at bottom-right [68..90, 38..58] at depth 0.1 (z = 10).
        platform::DrawState static_fg{};
        static_fg.depth_write = true;
        static_fg.static_scenery = true;
        rect_quad(68.f, 38.f, 90.f, 58.f, 0.1f, 0xff40a0c0u, static_fg);
        // Unknown non-depth-writing blended/effect draw:
        platform::DrawState effect_state{};
        effect_state.blend = true;
        effect_state.depth_write = false;
        effect_state.static_scenery = false;
        // (a) Farther than static foreground (depth 0.03 < 0.1) -> occluded, must NOT wipe static!
        rect_quad(68.f, 38.f, 90.f, 58.f, 0.03f, 0x80ff8000u, effect_state);
        // (b) Nearer than static background at bottom-left [6..26, 38..58] (depth 0.25 > 0.05)
        //     -> visible foreground effect, marks its footprint as reactive and leaves the
        //     depth and motion of the plane behind it alone.
        rect_quad(6.f, 38.f, 26.f, 58.f, 0.25f, 0x80ffff00u, effect_state);
        // (c) The other blend modes, along the top edge, without depth writes. They check
        //     that the renderer's blend factors select the intended coverage.
        platform::DrawState light_state = effect_state;
        light_state.additive = true;
        rect_quad(28.f, 2.f, 36.f, 14.f, 0.25f, 0x20a04010u, light_state);
        light_state.additive = false;
        light_state.subtract = true;
        rect_quad(36.f, 2.f, 44.f, 14.f, 0.25f, 0x20104070u, light_state);
        light_state.subtract = false;
        light_state.brighten = true;
        rect_quad(44.f, 2.f, 52.f, 14.f, 0.25f, 0x20109040u, light_state);
        platform::DrawState shadow_state = effect_state;
        shadow_state.multiply = true;
        rect_quad(52.f, 2.f, 60.f, 14.f, 0.25f, 0x20c050ffu, shadow_state);
        // (d) The game's only multiplying draws are projected shadows. They repeat the
        //     ground polygon at its own depth and leave depth writes on.
        rect_quad(68.f, 20.f, 90.f, 34.f, 0.1f, 0xff40a0c0u, static_fg);
        shadow_state.depth_write = true;
        rect_quad(79.f, 20.f, 90.f, 34.f, 0.1f, 0xffc050ffu, shadow_state);
        renderer->restore_producer_view(token);
      }
      renderer->end_scene();
      renderer->end_gameplay_world();
      renderer->end_drawn_frame(true);

      const auto rb3 = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
      const auto sample_at = [&](float norm_x, float norm_y) {
        const unsigned px = std::min(expected_iw - 1u, unsigned(norm_x * float(expected_iw)));
        const unsigned py = std::min(expected_ih - 1u, unsigned(norm_y * float(expected_ih)));
        return std::size_t(py) * expected_iw + px;
      };
      // Center: nearer depth-writing moving occluder -> invalid + depth 0.2.
      const std::size_t center_idx = sample_at(0.5f, 0.5f);
      require(rb3.validity[center_idx] == 0 && rb3.motion[center_idx][0] == 0.f &&
                  rb3.motion[center_idx][1] == 0.f,
              "nearer moving occluder did not invalidate static depth pixels");
      require(std::abs(rb3.depth[center_idx] - 0.2f) < 1e-4f,
              "nearer moving occluder depth not captured in temporal depth");
      // Top-left: occluded farther depth-writing moving draw -> static stays valid.
      const std::size_t tl_idx = sample_at(14.f / float(kWidth), 14.f / float(kHeight));
      require(rb3.validity[tl_idx] == 255,
              "occluded farther moving draw wrongly invalidated static terrain pixel");
      // Bottom-right: static foreground blocking farther unknown non-depth-writing draw -> valid!
      const std::size_t br_idx = sample_at(79.f / float(kWidth), 48.f / float(kHeight));
      require(rb3.validity[br_idx] == 255 && std::abs(rb3.depth[br_idx] - 0.1f) < 1e-4f,
              "occluded farther unknown non-depth-writing draw wrongly invalidated static foreground");
      require(rb3.reactive[br_idx] == 0, "occluded effect marked the static foreground reactive");
      // Bottom-left: nearer non-depth-writing effect draw -> depth and motion remain those of
      // the underlying plane, whose camera depth changes with the pose.
      const std::size_t bl_idx = sample_at(16.f / float(kWidth), 48.f / float(kHeight));
      require(effect_byte_matches(rb3.reactive[bl_idx], 128),
              "nearer non-depth-writing effect did not mark its footprint reactive");
      const auto underlying_plane = ray_plane_oracle(
          cam2, cam3, unsigned(bl_idx % expected_iw), unsigned(bl_idx / expected_iw),
          expected_iw, expected_ih, mw34::temporal::halton_jitter(2, expected_phase_count), 20.0);
      require(underlying_plane.valid &&
                  std::abs(double(rb3.depth[bl_idx]) - underlying_plane.expected_depth) < 2e-4,
              "non-depth-writing effect draw unexpectedly overwrote temporal depth");
      require(rb3.validity[bl_idx] == 255 &&
                  effect_motion_matches(rb3.motion[bl_idx], underlying_plane),
              "non-depth-writing effect hid the motion of the surface behind it");
      const auto reactive_at = [&](float x, float y) {
        return rb3.reactive[sample_at(x / float(kWidth), y / float(kHeight))];
      };
      require(effect_byte_matches(reactive_at(32.f, 8.f), 0xa0) &&
                  effect_byte_matches(reactive_at(40.f, 8.f), 0x70) &&
                  effect_byte_matches(reactive_at(48.f, 8.f), 0x90) &&
                  effect_byte_matches(reactive_at(56.f, 8.f), 255 - 0x50),
              "a blend state selected the wrong reactive coverage");
      const std::size_t lit_ground = sample_at(73.f / float(kWidth), 27.f / float(kHeight));
      const std::size_t shadowed_ground = sample_at(85.f / float(kWidth), 27.f / float(kHeight));
      require(rb3.validity[lit_ground] == 255 && rb3.fsr_reactive[lit_ground] == 0 &&
                  rb3.validity[shadowed_ground] == 0 && rb3.fsr_reactive[shadowed_ground] == 230 &&
                  rb3.fallback_reason[shadowed_ground] == 1,
              "a depth-writing projected shadow was not resolved as an untrusted surface");
      // Top-right: untouched static background outside all unknown footprints -> stays valid!
      const std::size_t tr_idx = sample_at(79.f / float(kWidth), 14.f / float(kHeight));
      require(rb3.validity[tr_idx] == 255,
              "unknown non-depth-writing draw wiped static pixels outside its footprint");
    }

    // Frame 4: reset invalidates whole frame and restarts jitter phase to 0.
    {
      renderer->reset_drawn_camera_history();
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam2);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      draw_world_plane(*renderer, cam2, 20.0, 0xff306090u, true);
      renderer->end_scene();
      renderer->end_gameplay_world();
      renderer->end_drawn_frame(true);

      const auto hist = renderer->camera_history_state();
      const auto &pair_reset = hist.pairs().begin()->second;
      require(!pair_reset.valid() && pair_reset.current->jitter_phase == 0,
              "reset did not restart jitter phase to 0");
      const auto rb_reset = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
      for (std::size_t i = 0; i < rb_reset.validity.size(); ++i)
        require(rb_reset.validity[i] == 0 && rb_reset.motion[i][0] == 0.f &&
                    rb_reset.motion[i][1] == 0.f,
                "post-reset frame emitted valid motion");
    }
    std::fprintf(stderr, "temporal-inputs: %u%% scale ray-plane, overlap, and reset passed\n",
                 scale_percent);
  }

  // 3. Main + Zoom separate cameras/jitter/history + Resize lifecycle.
  {
    auto renderer = make_check_renderer(window, backend);
    renderer->set_viewport(0, 0, kWidth, kHeight);
    const platform::ProducerRect main_rect{0, 0, kWidth, kHeight};
    const platform::ProducerRect zoom_rect{kWidth / 2, 0, kWidth / 2, kHeight / 2};
    const auto main1 = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto main2 = temporal_camera_fixture(0, {2.0f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto zoom1 = temporal_camera_fixture(1, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, zoom_rect);
    const auto zoom2 = temporal_camera_fixture(1, {-3.0f, 0.f, 0.f}, 0.f, kWidth, kHeight, zoom_rect);

    auto run_main_and_zoom = [&](const platform::DrawnCamera &m, const platform::DrawnCamera &z) {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(m);
      renderer->capture_drawn_camera(z);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      draw_world_plane(*renderer, m, 20.0, 0xff306090u, true);
      renderer->end_scene();
      renderer->begin_scene();
      renderer->clear_depth_rect(zoom_rect.x, zoom_rect.y, zoom_rect.x + zoom_rect.width,
                                 zoom_rect.y + zoom_rect.height);
      draw_world_plane(*renderer, z, 20.0, 0xff906030u, true);
      renderer->end_scene();
      renderer->end_gameplay_world();
      renderer->end_drawn_frame(true);
    };
    run_main_and_zoom(main1, zoom1);
    run_main_and_zoom(main2, zoom2);

    const auto hist = renderer->camera_history_state();
    require(hist.pairs().size() == 2, "main+zoom did not produce two view pairs");
    const auto rb = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
    const auto j1 = mw34::temporal::halton_jitter(1, 8);
    // Pixel in main-only region (bottom-left): X = 16, Y = 48 -> positive motion_x (+2m camera right)
    const auto main_oracle = ray_plane_oracle(main1, main2, 16, 48, kWidth, kHeight, j1, 20.0);
    const std::size_t main_idx = 48u * kWidth + 16u;
    require(rb.validity[main_idx] == 255 &&
                std::abs(double(rb.motion[main_idx][0]) - main_oracle.expected_dx) < 2e-2 &&
                rb.motion[main_idx][0] > 1.0f,
            "main-view pixel motion did not match main camera");
    // Pixel in zoom region (top-right): X = 72, Y = 16 -> negative motion_x (-3m zoom camera left)
    const auto zoom_oracle = ray_plane_oracle(zoom1, zoom2, 72, 16, kWidth, kHeight, j1, 20.0);
    const std::size_t zoom_idx = 16u * kWidth + 72u;
    require(rb.validity[zoom_idx] == 255 &&
                std::abs(double(rb.motion[zoom_idx][0]) - zoom_oracle.expected_dx) < 2e-2 &&
                rb.motion[zoom_idx][0] < -1.0f,
            "zoom-view pixel motion used main camera instead of zoom camera");

    // Resize: temporal targets release and reallocate at new size; first frame invalid + phase 0.
    const auto allocs_before = rb.allocation_count;
    constexpr int kResizeW = 64, kResizeH = 48;
    require(SDL_SetWindowSize(window, kResizeW, kResizeH) && SDL_SyncWindow(window),
            SDL_GetError());
    renderer->set_viewport(0, 0, kResizeW, kResizeH);
    const auto rcam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kResizeW, kResizeH,
                                              {0, 0, kResizeW, kResizeH});
    renderer->begin_drawn_frame(42, 1);
    renderer->capture_drawn_camera(rcam);
    renderer->begin_gameplay_world();
    renderer->clear(true, 0, 0, 0);
    renderer->begin_scene();
    draw_world_plane(*renderer, rcam, 20.0, 0xff306090u, true);
    renderer->end_scene();
    renderer->end_gameplay_world();
    renderer->end_drawn_frame(true);

    const auto rb_resized = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
    require(rb_resized.width == unsigned(kResizeW) && rb_resized.height == unsigned(kResizeH) &&
                rb_resized.allocation_count > allocs_before,
            "resize did not recreate temporal targets at new resolution");
    const auto hist_resized = renderer->camera_history_state();
    require(hist_resized.pairs().size() == 1 && !hist_resized.pairs().begin()->second.valid() &&
                hist_resized.pairs().begin()->second.current->jitter_phase == 0,
            "resize did not invalidate history and reset jitter phase to 0");
    std::fprintf(stderr, "temporal-inputs: main+zoom separation and resize (%s) passed\n",
                 threaded_checks ? "render-thread" : "inline");
  }

  // 4. Native producer classification check: exercises actual zcls::render_cells
  // -> zcls::render_node -> zmod::draw_model -> zvid::draw_state().static_scenery
  // and zmod::current_model_context() (never manually setting static_scenery)
  // for authored terrain/scenery, runtime-linked moving cell nodes, moved static
  // ancestors, world children, and temporal-OFF baseline cell-walk gating.
  {
    require(SDL_SetWindowSize(window, kWidth, kHeight) && SDL_SyncWindow(window), SDL_GetError());
    struct NativeStateGuard {
      zmth::MatrixStack stack = zmth::matrix_stack();
      zmth::View view = zmth::view();
      zmth::Projection projection = zmth::projection();
      std::unique_ptr<zcls::SceneWalk> scene =
          std::make_unique<zcls::SceneWalk>(zcls::scene_walk());
      zmod::WalkState model_walk = zmod::walk_state();
      zmod::Lighting lighting = zmod::lighting();
      zmod::LightList lights = zmod::light_list();
      zmod::Zones zones = zmod::zones();
      zmod::ViewPolygon polygon = zmod::view_polygon();
      ~NativeStateGuard() {
        zmth::matrix_stack() = stack;
        zmth::view() = view;
        zmth::projection() = projection;
        zcls::scene_walk() = *scene;
        zmod::walk_state() = model_walk;
        zmod::lighting() = lighting;
        zmod::light_list() = lights;
        zmod::zones() = zones;
        zmod::view_polygon() = polygon;
      }
    } native_state;
    zcls::Node *world = zcls::world_create();
    zcls::Node *cam_node = zcls::camera_create();
    zcls::Node *window_node = zcls::window_create();
    zcls::Node *static_terrain = zcls::object3d_create();
    zcls::Node *static_parent = zcls::object3d_create();
    zcls::Node *static_child = zcls::object3d_create();
    zcls::Node *runtime_cell_node = zcls::object3d_create();
    zcls::Node *world_child_node = zcls::object3d_create();
    require(world && cam_node && window_node && static_terrain && static_parent && static_child &&
                runtime_cell_node && world_child_node,
            "native producer temporal check failed to allocate zcls nodes");

    // Minimal valid 1-triangle strip model (type 0, opaque, untextured) so
    // zmod::draw_model runs its full classification and invokes draw_table().flat.
    float verts[9] = {-2.f, -2.f, -20.f, 2.f, -2.f, -20.f, 0.f, 2.f, -20.f};
    uint32_t indices[3] = {0, 1, 2};
    float poly_colors[9] = {1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f};
    zmod::Material mat{};
    mat.alpha = 255;
    mat.flags = 0;
    mat.r = mat.g = mat.b = 200.f;
    zmod::Polygon poly{};
    poly.flags = 3u | 0x400u; // 3-vertex strip -> bypasses backface culling
    poly.vertex_indices = indices;
    poly.colors = poly_colors;
    poly.material = &mat;
    zmod::Model model{};
    std::memset(model.header, 0, sizeof(model.header));
    const uint32_t one = 1u, three = 3u;
    std::memcpy(model.header + 0x10, &one, 4);
    std::memcpy(model.header + 0x14, &three, 4);
    model.polygons = &poly;
    model.vertices = verts;

    auto init_box = [&](zcls::Node *n) {
      const float box[6] = {-5.f, -5.f, -25.f, 5.f, 5.f, -15.f};
      std::memcpy(n->raw + 0x74, box, sizeof(box));
      n->set_flags(n->flags() | 0x100u);
      n->model = &model;
    };
    init_box(static_terrain);
    init_box(static_parent);
    init_box(static_child);
    init_box(runtime_cell_node);
    init_box(world_child_node);

    zcls::world_set_origin(world, -100.f, 100.f);
    zcls::world_set_size(world, 200.f, -200.f);
    zcls::world_make_grid(world, 200.f, -200.f);
    auto *wdata = static_cast<zcls::World *>(world->data);
    zcls::Partition &cell = wdata->rows[0][0];
    cell.put<uint32_t>(4, 1u); // visible area mask
    const float cell_centre[3] = {0.f, 0.f, -20.f};
    std::memcpy(cell.floats(0x28), cell_centre, sizeof(cell_centre));
    cell.put<float>(0x34, 200.f);

    // Link authored cell hierarchy BEFORE mark_world_static_scenery (simulating ZBD load).
    zcls::object3d_add_child(static_parent, static_child);
    zcls::world_link(world, static_terrain, 0, 0);
    zcls::world_link(world, static_parent, 0, 0);
    // World direct child (outside cells) is never static scenery.
    zcls::world_link(world, world_child_node, -1, -1);
    zcls::mark_world_static_scenery(world);
    require(!static_terrain->temporal_static_scenery &&
                !static_parent->temporal_static_scenery && !static_child->temporal_static_scenery,
            "temporal-off load hook recorded static scenery metadata");

    zcls::camera_set_world(cam_node, world);
    // set_camera publishes the model culling camera only with a usable window.
    // The direct render_scene fixture does not run render_world's setup.
    zcls::window_set_size(window_node, kWidth, kHeight);
    zcls::camera_set_window(cam_node, window_node);
    zcls::camera_set_clip(cam_node, 1.0f, 500.0f);
    zcls::camera_set_fov_angles(cam_node, 1.0f, 1.0f);
    zcls::camera_set_position(cam_node, 0.f, 0.f, 0.f);
    {
      zmth::Mat34 cam_mat{};
      zmth::push(&cam_mat);
      zcls::camera_update(cam_node);
      zmth::pop();
    }

    struct NativeWalkGuard {
      platform::Render3D *prev_render = zvid::render3d();
      decltype(zmod::walk_state().draw) prev_walk_draw = zmod::walk_state().draw;
      zmod::DrawTable prev_table = zmod::draw_table();
      int32_t prev_hse = zcls::scene_walk().hidden_surface;
      zcls::Camera *prev_cam = zcls::scene_walk().camera;
      zmod::DrawState prev_mod_state = zmod::draw_state();
      platform::DrawState prev_vid_state = zvid::draw_state();
      zmth::Projection prev_proj = zmth::projection();
      zcls::Node *world{};
      zcls::Node *cam{};
      zcls::Node *window{};
      zcls::Node *n0{}, *n1{}, *n2{}, *n3{}, *n4{};
      ~NativeWalkGuard() {
        zvid::set_render3d(prev_render);
        zmod::walk_state().draw = prev_walk_draw;
        zmod::draw_table() = prev_table;
        zcls::scene_walk().hidden_surface = prev_hse;
        zcls::scene_walk().camera = prev_cam;
        zmod::draw_state() = prev_mod_state;
        zvid::draw_state() = prev_vid_state;
        zmth::projection() = prev_proj;
        for (zcls::Node *n : {n0, n1, n2, n3, n4})
          if (n) n->model = nullptr;
        if (world && n0) zcls::world_remove_child(world, n0);
        if (world && n1) zcls::world_remove_child(world, n1);
        if (n1 && n2) zcls::object3d_remove_child(n1, n2);
        if (world && n3) zcls::world_remove_child(world, n3);
        if (world && n4) zcls::world_remove_child(world, n4);
        for (zcls::Node *n : {n0, n2, n1, n3, n4, cam, window, world})
          if (n) zcls::node_delete(n);
      }
    } native_guard{};
    native_guard.world = world;
    native_guard.cam = cam_node;
    native_guard.window = window_node;
    native_guard.n0 = static_terrain;
    native_guard.n1 = static_parent;
    native_guard.n2 = static_child;
    native_guard.n3 = runtime_cell_node;
    native_guard.n4 = world_child_node;

    struct ProducerCapture {
      zcls::Node *active_node{};
      std::unordered_map<const zcls::Node *, std::pair<bool, bool>> seen;
      std::unordered_map<const zcls::Node *, bool> walk_static;
      std::unordered_map<const zcls::Node *, std::vector<bool>> polygon_static;
      cc_mw3_re::VulkanFrameRenderer *gpu_renderer{};
      const platform::DrawnCamera *gpu_cam{};
      std::unordered_map<const zcls::Node *, std::array<float, 4>> rects;
    } capture;

    static ProducerCapture *g_capture = nullptr;
    g_capture = &capture;
    zmod::walk_state().draw = [](zcls::Node *node, uint32_t) {
      g_capture->active_node = node;
      g_capture->walk_static[node] = zmod::draw_state().static_world_walk;
      zmod::draw_model(node, 0);
      g_capture->active_node = nullptr;
      return int32_t{0};
    };
    zmod::draw_table().ctx = &capture;
    zmod::draw_table().flat = [](void *ctx, uint32_t, int32_t, int32_t, int32_t, int32_t) {
      auto *cap = static_cast<ProducerCapture *>(ctx);
      const bool tl_static = zvid::draw_state().static_scenery;
      const bool geom_static =
          cap->active_node ? zmod::current_model_context(*cap->active_node).static_scenery : false;
      cap->seen[cap->active_node] = {tl_static, geom_static};
      cap->polygon_static[cap->active_node].push_back(tl_static);
      if (cap->gpu_renderer && cap->gpu_cam) {
        auto it = cap->rects.find(cap->active_node);
        if (it != cap->rects.end()) {
          const auto &r = it->second;
          auto token = cap->gpu_renderer->exchange_producer_view(cap->gpu_cam->view);
          platform::DrawState st{};
          st.depth_write = true;
          // Feed the EXACT producer-classified static_scenery from zmod::draw_model!
          st.static_scenery = tl_static;
          const platform::TLVertex v[4] = {
              {r[0], r[1], 0.05f, 1.f, 0xff4080c0u, 0xff000000u, 0.f, 0.f},
              {r[2], r[1], 0.05f, 1.f, 0xff4080c0u, 0xff000000u, 1.f, 0.f},
              {r[2], r[3], 0.05f, 1.f, 0xff4080c0u, 0xff000000u, 1.f, 1.f},
              {r[0], r[3], 0.05f, 1.f, 0xff4080c0u, 0xff000000u, 0.f, 1.f}};
          cap->gpu_renderer->draw(platform::Primitive::kFan, v, 4, st);
          cap->gpu_renderer->restore_producer_view(token);
        }
      }
    };

    auto run_native_walk = [&](platform::Render3D *r) {
      capture.seen.clear();
      capture.walk_static.clear();
      capture.polygon_static.clear();
      zvid::set_render3d(r);
      zmod::draw_state().static_world_walk = false;
      zvid::draw_state().static_scenery = false;
      zcls::scene_walk().hidden_surface = 0;
      zcls::scene_walk().camera = static_cast<zcls::Camera *>(cam_node->data);
      zmod::set_camera(zcls::scene_walk().camera);
      require(zmod::walk_state().camera == zcls::scene_walk().camera,
              "native fixture failed to publish its model culling camera");
      zmth::set_projection(0.f, 0.f, float(kWidth) * 0.5f, float(kHeight) * 0.5f, 1.0f, 1.0f,
                           1.0f, 500.0f);
      zmod::draw_state().clip.mask = 0;
      zmod::draw_state().clip.near_z = 1.0f;
      zmod::draw_state().clip.far_z = 500.0f;
      zmod::zone_reset(zmod::zones().list);
      zmth::Mat34 root_mat{};
      zmth::push(&root_mat);
      zmth::load_identity();
      zcls::render_scene(world, cam_node, static_cast<zcls::Camera *>(cam_node->data));
      zmth::pop();
      require(!zmod::draw_state().static_world_walk && !zvid::draw_state().static_scenery,
              "native walk left static_world_walk or static_scenery dirty");
    };

    // (a) Temporal OFF: native cell walk keeps static_world_walk false for every node.
    {
      local_light_test_env("MW34_TEMPORAL_INPUTS", "0");
      local_light_test_env("MW34_TEMPORAL_JITTER", "0");
      auto off_renderer = make_check_renderer(window, backend);
      run_native_walk(off_renderer.get());
      require(capture.seen.count(static_terrain) && !capture.seen[static_terrain].first &&
                  !capture.seen[static_terrain].second,
              "temporal-off native walk classified static terrain instead of staying baseline");
    }

    // (b) Temporal ON: authored static terrain & unmoved parent/child admitted;
    // runtime-linked cell node & world child rejected.
    local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
    local_light_test_env("MW34_TEMPORAL_JITTER", "0");
    auto on_renderer = make_check_renderer(window, backend);
    on_renderer->set_viewport(0, 0, kWidth, kHeight);
    zcls::mark_world_static_scenery(world);
    // Runtime-linked moving nodes in the same cell must not acquire the
    // authored terrain label from the earlier load boundary.
    zcls::world_link(world, runtime_cell_node, 0, 0);
    on_renderer->begin_drawn_frame(42, 1);
    run_native_walk(on_renderer.get());
    on_renderer->end_drawn_frame(false);
    require(capture.seen[static_terrain] == std::pair(true, true),
            "authored ZBD static terrain node was not admitted by native producer");
    require(capture.seen[static_parent] == std::pair(true, true) &&
                capture.seen[static_child] == std::pair(true, true),
            "unmoved authored static parent/child were not admitted by native producer");
    require(capture.seen[runtime_cell_node] == std::pair(false, false),
            "runtime-linked moving class-5 node in cell was wrongly classified as static");
    require(capture.seen[world_child_node] == std::pair(false, false),
            "world direct child node was wrongly classified as static");

    // (c) Move static_parent via object3d_set_translation -> retires static_parent AND
    // invalidates descendant static_child during render_node traversal; verify end-to-end
    // on GPU validity readback across 4 quadrants fed directly from native draw_model.
    zcls::object3d_set_translation(static_parent, 1.5f, 0.f, 0.f);
    capture.rects[static_terrain] = {4.f, 4.f, 44.f, 28.f};      // top-left: static -> VALID
    capture.rects[static_child] = {52.f, 4.f, 92.f, 28.f};       // top-right: moved ancestor -> INVALID
    capture.rects[runtime_cell_node] = {4.f, 36.f, 44.f, 60.f};  // bottom-left: runtime cell -> INVALID
    capture.rects[world_child_node] = {52.f, 36.f, 92.f, 60.f};  // bottom-right: world child -> INVALID

    const auto ncam1 = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight,
                                               {0, 0, kWidth, kHeight});
    const auto ncam2 = temporal_camera_fixture(0, {2.0f, 0.f, 0.f}, 0.f, kWidth, kHeight,
                                               {0, 0, kWidth, kHeight});
    auto run_native_gpu_frame = [&](const platform::DrawnCamera &c) {
      capture.gpu_renderer = on_renderer.get();
      capture.gpu_cam = &c;
      on_renderer->begin_drawn_frame(42, 1);
      on_renderer->capture_drawn_camera(c);
      on_renderer->begin_gameplay_world();
      on_renderer->clear(true, 0, 0, 0);
      on_renderer->begin_scene();
      run_native_walk(on_renderer.get());
      on_renderer->end_scene();
      on_renderer->end_gameplay_world();
      on_renderer->end_drawn_frame(true);
      capture.gpu_renderer = nullptr;
      capture.gpu_cam = nullptr;
    };
    run_native_gpu_frame(ncam1);
    run_native_gpu_frame(ncam2);

    require(capture.seen[static_terrain] == std::pair(true, true),
            "unmutated static terrain lost static classification after sibling moved");
    require(capture.seen[static_parent] == std::pair(false, false) &&
                capture.seen[static_child] == std::pair(false, false),
            "moved static ancestor did not invalidate itself and its child");
    require(capture.seen[runtime_cell_node] == std::pair(false, false),
            "runtime-linked cell node became static");

    const auto rb_native = cc_mw3_re::testing::temporal_inputs_readback(*on_renderer);
    require(rb_native.validity[16u * kWidth + 24u] == 255,
            "native-classified static terrain quadrant was invalid on GPU readback");
    require(rb_native.validity[16u * kWidth + 72u] == 0,
            "moved-ancestor static child quadrant remained valid on GPU readback");
    require(rb_native.validity[48u * kWidth + 24u] == 0,
            "runtime-linked class-5 cell node quadrant was valid on GPU readback");
    require(rb_native.validity[48u * kWidth + 72u] == 0,
            "world direct child quadrant was valid on GPU readback");
    // Every animated surface remains invalid while the native authored node
    // and neighboring ordinary polygons retain their independent provenance.
    for (int axis : {0x28, 0x2c}) {
      const float rate = .125f;
      std::memcpy(model.header + axis, &rate, sizeof(rate));
      run_native_gpu_frame(ncam2);
      require(capture.seen[static_terrain] == std::pair(false, false) &&
                  cc_mw3_re::testing::temporal_inputs_readback(*on_renderer)
                          .validity[16u * kWidth + 24u] == 0,
              "UV-scrolling authored surface was admitted as static");
      const float zero_rate = 0.f;
      std::memcpy(model.header + axis, &zero_rate, sizeof(zero_rate));
    }
    zmod::Cycle cycle{};
    for (unsigned kind = 0; kind < 3; ++kind) {
      mat.flags = kind == 0 ? 4 : 0;
      mat.cycle = kind == 1 ? &cycle : nullptr;
      poly.priority = kind == 2 ? 1 : 0;
      run_native_gpu_frame(ncam2);
      require(!capture.seen[static_terrain].first &&
                  (kind == 2 || !capture.seen[static_terrain].second) &&
                  cc_mw3_re::testing::temporal_inputs_readback(*on_renderer)
                          .validity[16u * kWidth + 24u] == 0,
              "cycling/priority-biased authored polygon was admitted as static");
    }
    poly.priority = 0;
    mat.flags = 0;
    mat.cycle = nullptr;
    zmod::Material animated = mat;
    animated.flags = 4;
    zmod::Polygon siblings[2] = {poly, poly};
    siblings[0].material = &animated;
    model.polygons = siblings;
    const uint32_t two = 2;
    std::memcpy(model.header + 0x10, &two, sizeof(two));
    run_native_gpu_frame(ncam2);
    require(capture.polygon_static[static_terrain] == std::vector<bool>({false, true}),
            "invalid polygon leaked temporal classification into its static sibling");
    model.polygons = &poly;
    std::memcpy(model.header + 0x10, &one, sizeof(one));
    std::fprintf(stderr, "temporal-inputs: native UV-scroll/cycle/priority invalidation passed\n");

    // Factor zero must not turn a morph-capable source into static scenery;
    // after capability disappears there is still no previous deformation.
    require(!(model.header[8] & 8U), "factor-zero fixture already set the late morph flag");
    std::memcpy(model.header + 0x1c, &one, sizeof(one));
    run_native_gpu_frame(ncam2);
    require(capture.seen[static_terrain] == std::pair(false, false) &&
                !static_terrain->temporal_static_scenery &&
                cc_mw3_re::testing::temporal_inputs_readback(*on_renderer)
                        .validity[16u * kWidth + 24u] == 0,
            "zero-factor morph-capable scenery was admitted as static");
    model.header[8] &= ~8U;
    const uint32_t zero = 0;
    std::memcpy(model.header + 0x1c, &zero, sizeof(zero));
    run_native_gpu_frame(ncam2);
    require(capture.seen[static_terrain] == std::pair(false, false) &&
                cc_mw3_re::testing::temporal_inputs_readback(*on_renderer)
                        .validity[16u * kWidth + 24u] == 0,
            "retired deformation source was re-admitted without object history");
    // Exercise render_lod itself at factor zero. The child has no morph
    // capability: the ancestor must close static_world_walk independently.
    zcls::Node* lod = zcls::lod_create();
    zcls::Node* lod_child = zcls::object3d_create();
    require(lod && lod_child, "morph LoD fixture allocation failed");
    init_box(lod_child);
    init_box(lod);
    lod->model = nullptr;
    zcls::node_add_child(lod, lod_child);
    zcls::lod_set_range2(lod, 1, 0.f); // t == far squared, hence factor zero
    zcls::world_link(world, lod, 0, 0);
    // A raw authored fixture has not run the loader's tree-bound calculation.
    lod->set_flags(lod->flags() & ~0x80000u);
    zcls::mark_world_static_scenery(world);
    run_native_gpu_frame(ncam2);
    const bool lod_rejected = capture.seen.count(lod_child) &&
                              !capture.walk_static[lod_child] &&
                              !capture.seen[lod_child].first &&
                              !lod->temporal_static_scenery && model.morphs == nullptr;
    zcls::lod_set_range2(lod, 0, 0.f);
    run_native_gpu_frame(ncam2);
    const bool lod_retired = !capture.walk_static[lod_child];
    zcls::world_remove_child(world, lod);
    zcls::node_remove_child(lod, lod_child);
    lod_child->model = nullptr;
    zcls::node_delete(lod_child);
    zcls::node_delete(lod);
    model.header[8] &= ~8U;
    require(lod_rejected && lod_retired,
            "morphing LoD factor-zero subtree remained static or was re-admitted");

    // Craters already commit replacement meshes through the real node setter.
    // Use the same commit entry point with an authored cut-result model; only
    // allocation/release is replaced for these stack-owned fixture models.
    zmod::Model crater_model = model;
    struct GeometryHooksGuard {
      zgeo::Hooks saved = zgeo::hooks();
      ~GeometryHooksGuard() { zgeo::hooks() = saved; }
    } geometry_hooks;
    zgeo::hooks().model_release = [](zmod::Model*) { return 0; };
    static_terrain->temporal_static_scenery = true;
    zgeo::ClipSet clipped;
    clipped.cells.push_back({{{static_terrain, &crater_model}}, &cell});
    zgeo::commit(clipped);
    run_native_gpu_frame(ncam2);
    const bool crater_rejected = static_terrain->model == &crater_model &&
        !static_terrain->temporal_static_scenery && !capture.seen[static_terrain].first &&
        cc_mw3_re::testing::temporal_inputs_readback(*on_renderer).validity[16u * kWidth + 24u] == 0;
    zcls::node_set_model(static_terrain, &model);
    run_native_gpu_frame(ncam2);
    require(crater_rejected && !static_terrain->temporal_static_scenery &&
                !capture.seen[static_terrain].first,
            "crater mesh commit retained or restored authored static provenance");
    g_capture = nullptr;
    std::fprintf(stderr, "temporal-inputs: native classification, morph LoD, and crater retirement passed\n");
  }

  // 5. Diagnostic temporal dump: requested frames write all 15 files per active
  // view (main/zoom) with per-view owner filtering, exact raw float sizes,
  // PNG signatures, and JSON headers; unrequested frames and stale views are
  // omitted; history-invalid frames dump zero validity/motion; IO failures
  // surface visibly.
  {
    struct ScopedTempDir {
      std::filesystem::path path;
      explicit ScopedTempDir(std::filesystem::path p) : path(std::move(p)) {
        std::error_code ec;
        std::filesystem::create_directories(path, ec);
        require(!ec && std::filesystem::is_directory(path),
                "failed to create temporal dump test directory");
      }
      ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
      }
    };
    ScopedTempDir dump_dir(std::filesystem::temp_directory_path() /
                           ("mw3-temporal-dump-" + std::to_string(SDL_GetTicksNS()) + "-" +
                            (threaded_checks ? "rt" : "inline")));
    const std::string dump_dir_str = dump_dir.path.string();
    local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
    local_light_test_env("MW34_TEMPORAL_JITTER", "1");
    local_light_test_env("MW34_TEMPORAL_DUMP", "1,2,4,5");
    local_light_test_env("MW34_TEMPORAL_DUMP_DIR", dump_dir_str.c_str());

    require(SDL_SetWindowSize(window, kWidth, kHeight) && SDL_SyncWindow(window), SDL_GetError());
    auto renderer = make_check_renderer(window, backend);
    renderer->set_viewport(0, 0, kWidth, kHeight);

    const platform::ProducerRect main_rect{0, 0, kWidth, kHeight};
    const platform::ProducerRect zoom_rect{kWidth / 2, 0, kWidth / 2, kHeight / 2};
    const auto main1 = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto main2 = temporal_camera_fixture(0, {2.0f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto main3 = temporal_camera_fixture(0, {3.0f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto main4 = temporal_camera_fixture(0, {4.0f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto zoom1 = temporal_camera_fixture(1, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, zoom_rect);
    const auto zoom2 = temporal_camera_fixture(1, {-3.0f, 0.f, 0.f}, 0.f, kWidth, kHeight, zoom_rect);
    const auto zoom3 = temporal_camera_fixture(1, {-4.0f, 0.f, 0.f}, 0.f, kWidth, kHeight, zoom_rect);

    auto run_dump_frame = [&](const platform::DrawnCamera &m, const platform::DrawnCamera *z) {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(m);
      if (z)
        renderer->capture_drawn_camera(*z);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      draw_world_plane(*renderer, m, 20.0, 0xff306090u, true);
      renderer->end_scene();
      if (z) {
        renderer->begin_scene();
        renderer->clear_depth_rect(zoom_rect.x, zoom_rect.y, zoom_rect.x + zoom_rect.width,
                                   zoom_rect.y + zoom_rect.height);
        draw_world_plane(*renderer, *z, 20.0, 0xff906030u, true);
        renderer->end_scene();
      }
      renderer->end_gameplay_world();
      renderer->end_drawn_frame(true);
      // Drain render worker before inspecting written files on disk.
      (void)renderer->camera_history_state();
    };

    run_dump_frame(main1, &zoom1); // frame 1: requested, history invalid (first)
    run_dump_frame(main2, &zoom2); // frame 2: requested, history valid (main + zoom)
    run_dump_frame(main3, &zoom3); // frame 3: unrequested
    run_dump_frame(main4, nullptr); // frame 4: requested, main only (zoom absent/stale)

    // Requested frame 5 has a camera but no rendered world. Its dumps must
    // expose cleared inputs and an explicitly invalid view, never frame 4.
    renderer->begin_drawn_frame(42, 1);
    renderer->capture_drawn_camera(main4);
    renderer->end_drawn_frame(true);
    (void)renderer->camera_history_state();

    auto read_bytes = [](const std::filesystem::path &p) {
      std::ifstream in(p, std::ios::binary);
      require(bool(in), "expected temporal dump file missing or unreadable");
      return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in),
                                       std::istreambuf_iterator<char>());
    };
    auto read_text = [](const std::filesystem::path &p) {
      std::ifstream in(p, std::ios::binary);
      require(bool(in), "expected temporal dump json missing or unreadable");
      return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    auto check_png_sig = [&](const std::filesystem::path &p) {
      const auto bytes = read_bytes(p);
      static constexpr std::array<std::uint8_t, 8> kPngSig{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
      require(bytes.size() > 32 && std::equal(kPngSig.begin(), kPngSig.end(), bytes.begin()),
              "temporal dump PNG missing valid PNG signature");
    };
    constexpr std::size_t kPixels = std::size_t(kWidth) * kHeight;
    auto check_view_set = [&](std::uint64_t frame_num, const char *view_name, bool expect_valid,
                              const char *expect_reset) {
      const std::string stem =
          "temporal-" + std::to_string(frame_num) + "-" + std::string(view_name) + "-";
      for (const char *plane : {"validity", "motion", "depth", "reactive", "fsr_motion"}) {
        check_png_sig(dump_dir.path / (stem + plane + ".png"));
        const std::string json = read_text(dump_dir.path / (stem + plane + ".json"));
        require(json.find("\"frame\": " + std::to_string(frame_num)) != std::string::npos,
                "temporal dump json missing expected frame");
        require(json.find(std::string("\"view\": \"") + view_name + "\"") != std::string::npos,
                "temporal dump json missing expected view");
        require(json.find("\"width\": 96") != std::string::npos &&
                    json.find("\"height\": 64") != std::string::npos,
                "temporal dump json missing expected dimensions");
        require(json.find("\"byte_order\": \"little_endian\"") != std::string::npos &&
                    json.find("\"depth_scope\": \"shared_composited_full_extent\"") !=
                        std::string::npos &&
                    json.find("\"depth_convention\":") != std::string::npos &&
                    json.find("\"jitter_x\":") != std::string::npos &&
                    json.find("\"jitter_y\":") != std::string::npos,
                "temporal dump json missing required metadata keys");
        require(json.find(std::string("\"history_pair_valid\": ") +
                          (expect_valid ? "true" : "false")) != std::string::npos,
                "temporal dump json history_pair_valid mismatch");
        require(json.find(std::string("\"reset_reason\": \"") + expect_reset + "\"") !=
                    std::string::npos,
                "temporal dump json reset_reason mismatch");
        const std::string expected_reset_flag =
            std::string("\"reset_required\": ") + (expect_valid ? "false" : "true");
        require(json.find(expected_reset_flag) != std::string::npos &&
                    json.find("\"unknown_owner\": ") != std::string::npos,
                "temporal dump json is missing the reset flag or the fallback counts");
        const std::string plane_name(plane);
        if (plane_name == "validity" || plane_name == "reactive") {
          require(json.find("\"format\": \"R32_SFLOAT\"") != std::string::npos &&
                      json.find("\"source_format\": \"VK_FORMAT_R8_UNORM\"") != std::string::npos,
                  "temporal dump validity json format mismatch");
        } else if (plane_name == "motion" || plane_name == "fsr_motion") {
          require(json.find("\"format\": \"RG32_SFLOAT\"") != std::string::npos &&
                      json.find("\"source_format\": \"VK_FORMAT_R32G32_SFLOAT\"") !=
                          std::string::npos &&
                      json.find("\"motion_convention\":") != std::string::npos,
                  "temporal dump motion json format or convention mismatch");
        } else {
          require(json.find("\"format\": \"R32_SFLOAT\"") != std::string::npos &&
                      json.find("\"source_format\": \"VK_FORMAT_R32_SFLOAT\"") !=
                          std::string::npos,
                  "temporal dump depth json format mismatch");
        }
      }
      require(std::filesystem::file_size(dump_dir.path / (stem + "validity.bin")) ==
                  kPixels * sizeof(float),
              "temporal dump validity.bin byte size mismatch");
      require(std::filesystem::file_size(dump_dir.path / (stem + "motion.bin")) ==
                  kPixels * 2u * sizeof(float),
              "temporal dump motion.bin byte size mismatch");
      require(std::filesystem::file_size(dump_dir.path / (stem + "depth.bin")) ==
                  kPixels * sizeof(float),
              "temporal dump depth.bin byte size mismatch");
      require(std::filesystem::file_size(dump_dir.path / (stem + "reactive.bin")) ==
                      kPixels * sizeof(float) &&
                  std::filesystem::file_size(dump_dir.path / (stem + "fsr_motion.bin")) ==
                      kPixels * 2u * sizeof(float),
              "temporal dump upscaler input byte size mismatch");
    };

    check_view_set(1, "main", false, "transition");
    check_view_set(1, "zoom", false, "transition");
    check_view_set(2, "main", true, "none");
    check_view_set(2, "zoom", true, "none");
    check_view_set(4, "main", true, "none");
    check_view_set(5, "main", false, "missing");
    for (const char* plane : {"depth", "motion", "validity"}) {
      const auto bytes = read_bytes(dump_dir.path / (std::string("temporal-5-main-") + plane + ".bin"));
      require(std::all_of(bytes.begin(), bytes.end(), [](auto byte) { return byte == 0; }),
              "uncaptured requested dump exposed stale depth/motion/validity");
    }

    // Every pixel of an uncaptured frame is a labelled fallback without motion.
    {
      const auto motion = read_bytes(dump_dir.path / "temporal-5-main-fsr_motion.bin");
      require(std::all_of(motion.begin(), motion.end(), [](auto byte) { return byte == 0; }),
              "uncaptured requested dump exposed stale upscaler motion");
      const std::string json = read_text(dump_dir.path / "temporal-5-main-reactive.json");
      require(json.find("\"no_camera_pair\": " + std::to_string(kPixels)) != std::string::npos,
              "uncaptured requested dump did not count its fallback pixels");
    }

    // Frame 1 (invalid history): validity and motion binaries must be all zero.
    for (const char *view_name : {"main", "zoom"}) {
      const std::string stem = std::string("temporal-1-") + view_name + "-";
      const auto vbytes = read_bytes(dump_dir.path / (stem + "validity.bin"));
      std::vector<float> vvals(kPixels);
      std::memcpy(vvals.data(), vbytes.data(), vbytes.size());
      for (float v : vvals)
        require(v == 0.0f, "history-invalid dump wrote nonzero validity");
      const auto mbytes = read_bytes(dump_dir.path / (stem + "motion.bin"));
      std::vector<std::array<float, 2>> mvals(kPixels);
      std::memcpy(mvals.data(), mbytes.data(), mbytes.size());
      for (const auto &mv : mvals)
        require(mv[0] == 0.0f && mv[1] == 0.0f, "history-invalid dump wrote nonzero motion");
    }

    // Frame 2 (valid main + zoom): verify owner-mask isolation per view and shared depth.
    {
      const std::size_t main_idx = 48u * kWidth + 16u;
      const std::size_t zoom_idx = 16u * kWidth + 72u;
      auto load_f32 = [&](const std::string &name) {
        const auto bytes = read_bytes(dump_dir.path / name);
        std::vector<float> out(kPixels);
        std::memcpy(out.data(), bytes.data(), bytes.size());
        return out;
      };
      auto load_rg32 = [&](const std::string &name) {
        const auto bytes = read_bytes(dump_dir.path / name);
        std::vector<std::array<float, 2>> out(kPixels);
        std::memcpy(out.data(), bytes.data(), bytes.size());
        return out;
      };
      const auto main_val = load_f32("temporal-2-main-validity.bin");
      const auto main_mot = load_rg32("temporal-2-main-motion.bin");
      const auto main_dep = load_f32("temporal-2-main-depth.bin");
      const auto zoom_val = load_f32("temporal-2-zoom-validity.bin");
      const auto zoom_mot = load_rg32("temporal-2-zoom-motion.bin");
      const auto zoom_dep = load_f32("temporal-2-zoom-depth.bin");

      require(main_val[main_idx] == 1.0f && main_val[zoom_idx] == 0.0f,
              "main dump validity did not isolate main owner role");
      require(main_mot[main_idx][0] > 1.0f && main_mot[zoom_idx][0] == 0.0f &&
                  main_mot[zoom_idx][1] == 0.0f,
              "main dump motion did not isolate main owner role");
      require(zoom_val[zoom_idx] == 1.0f && zoom_val[main_idx] == 0.0f,
              "zoom dump validity did not isolate zoom owner role");
      require(zoom_mot[zoom_idx][0] < -1.0f && zoom_mot[main_idx][0] == 0.0f &&
                  zoom_mot[main_idx][1] == 0.0f,
              "zoom dump motion did not isolate zoom owner role");
      const auto main_fsr = load_rg32("temporal-2-main-fsr_motion.bin");
      const auto zoom_fsr = load_rg32("temporal-2-zoom-fsr_motion.bin");
      require(main_fsr[main_idx] == main_mot[main_idx] &&
                  zoom_fsr[zoom_idx] == zoom_mot[zoom_idx] &&
                  main_fsr[zoom_idx] == std::array<float, 2>{} &&
                  zoom_fsr[main_idx] == std::array<float, 2>{},
              "dumped upscaler motion did not follow the owner role");
      require(main_dep == zoom_dep && main_dep[main_idx] > 0.01f && main_dep[zoom_idx] > 0.01f,
              "main and zoom depth dumps did not match shared composited depth");
    }

    // No unrequested frame (frame 3) and no stale zoom on frame 4; exact file count 6*15 = 90.
    require(!std::filesystem::exists(dump_dir.path / "temporal-3-main-validity.bin") &&
                !std::filesystem::exists(dump_dir.path / "temporal-3-zoom-validity.bin"),
            "unrequested frame 3 produced temporal dump files");
    require(!std::filesystem::exists(dump_dir.path / "temporal-4-zoom-validity.bin") &&
                !std::filesystem::exists(dump_dir.path / "temporal-4-zoom-validity.png"),
            "stale zoom view produced temporal dump files on frame 4");
    std::size_t file_count = 0;
    for (const auto &entry : std::filesystem::directory_iterator(dump_dir.path)) {
      (void)entry;
      ++file_count;
    }
    require(file_count == 90u, "unexpected file count in temporal dump output directory");

    // Dump IO failure (output dir path points to an existing regular file) must fail visibly.
    {
      const auto blocking_file = dump_dir.path / "not-a-directory";
      {
        std::ofstream f(blocking_file, std::ios::binary);
        f << "block";
      }
      cc_mw3_re::RendererBridgeConfig fail_cfg;
      fail_cfg.temporal_inputs = true;
      fail_cfg.temporal_dump_frames = {1};
      fail_cfg.temporal_dump_dir = blocking_file.string();
      mw34::vkscene::Renderer fail_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                            {1, 1, 1, false}, false, {}, false, fail_cfg);
      mw34::vkscene::Scene scene{};
      scene.width = kWidth;
      scene.height = kHeight;
      scene.has_depth = true;
      mw34::vkscene::Clear clear{};
      clear.flags = 3;
      clear.color[3] = 1.f;
      clear.rects.push_back({{0, 0}, {kWidth, kHeight}});
      scene.clears.push_back(clear);
      scene.order.push_back({true, 0});
      mw34::temporal::DrawnFrame fail_frame;
      fail_frame.begin(42, 1);
      fail_frame.observe(main1);
      fail_renderer.begin_gameplay_world(fail_frame.active());
      fail_renderer.render(scene, false, false);
      fail_renderer.end_gameplay_world();
      bool dump_failed_visibly = false;
      try {
        fail_renderer.complete_drawn_camera_frame(fail_frame.prepare());
      } catch (const std::runtime_error &) {
        dump_failed_visibly = true;
      }
      require(dump_failed_visibly, "temporal dump failure did not throw visibly");
      require(fail_renderer.camera_history.completed_frame() == fail_frame.completed_frame() &&
                  fail_renderer.camera_history.pairs().empty(),
              "temporal dump IO failure consumed the drawn-frame clock or camera pairs");
      require(std::filesystem::remove(blocking_file), "failed to remove dump IO fault fixture");
      fail_renderer.complete_drawn_camera_frame(fail_frame.prepare());
      fail_frame.commit();
      require(fail_renderer.camera_history.completed_frame() == fail_frame.completed_frame() &&
                  fail_frame.completed_frame() == 1 &&
                  std::filesystem::exists(blocking_file / "temporal-1-main-validity.json"),
              "temporal dump retry did not complete the original drawn frame");
    }

    local_light_test_env("MW34_TEMPORAL_DUMP", nullptr);
    local_light_test_env("MW34_TEMPORAL_DUMP_DIR", nullptr);
    std::fprintf(stderr, "temporal-inputs: diagnostic dump (%s) passed\n",
                 threaded_checks ? "render-thread" : "inline");
  }

  check_temporal_p3a_gpu_models(window, backend, "all");
#endif
}

#ifndef MW3_PACKAGE_BUILD
// 6. FidelityFX P3a (#1199): moving GPU models (rigid native, skinned prepared
// BWMESH4, independent main/zoom, occlusion, isolated lifecycle invalidations,
// and temporal-off zero-allocation / byte-identity). Selectable per case via
// MW3_TEST_TEMPORAL_P3A_CASE for targeted mutation testing.
void check_temporal_p3a_gpu_models(SDL_Window *window, sdlfe::RendererBackend backend,
                                   std::string_view selected_case) {
  TemporalEnvGuard guard;
  local_light_test_env("MW34_TEMPORAL_DUMP", nullptr);
  local_light_test_env("MW34_TEMPORAL_DUMP_DIR", nullptr);
  constexpr int kWidth = 96;
  constexpr int kHeight = 64;
  require(SDL_SetWindowSize(window, kWidth, kHeight) && SDL_SyncWindow(window), SDL_GetError());

  const auto want_case = [&](std::string_view name) {
    return selected_case.empty() || selected_case == "all" || selected_case == name;
  };
  constexpr std::array<std::string_view, 17> kKnownCases{
      "all",            "off",        "rigid_motion", "camera_object",
      "occlusion",      "reuse",      "source_rev",   "appearance",
      "geometry_swap",  "model_ptr_swap", "reset",    "zoom",
      "skinned",        "diagnostics", "pom",         "blended_model",
      "cockpit"};
  require(selected_case.empty() ||
              std::find(kKnownCases.begin(), kKnownCases.end(), selected_case) != kKnownCases.end(),
          "Unknown MW3_TEST_TEMPORAL_P3A_CASE selector");

  auto make_m2w = [](std::array<float, 3> pos, float yaw_rad) -> std::array<float, 12> {
    const float c = std::cos(yaw_rad);
    const float s = std::sin(yaw_rad);
    return {c, 0.f, -s, 0.f, 1.f, 0.f, s, 0.f, c, pos[0], pos[1], pos[2]};
  };
  auto compose_m2c = [](const std::array<float, 12> &m2w,
                        const platform::DrawnCamera &cam) -> std::array<float, 12> {
    std::array<float, 12> w2c{};
    for (unsigned i = 0; i < 12; ++i)
      w2c[i] = std::bit_cast<float>(cam.inverse[i]);
    std::array<float, 12> out{};
    for (unsigned r = 0; r < 3; ++r)
      for (unsigned c = 0; c < 3; ++c)
        out[r * 3 + c] = m2w[r * 3 + 0] * w2c[0 * 3 + c] +
                         m2w[r * 3 + 1] * w2c[1 * 3 + c] +
                         m2w[r * 3 + 2] * w2c[2 * 3 + c];
    for (unsigned c = 0; c < 3; ++c)
      out[9 + c] = w2c[9 + c] + m2w[9 + 0] * w2c[0 * 3 + c] +
                   m2w[9 + 1] * w2c[1 * 3 + c] + m2w[9 + 2] * w2c[2 * 3 + c];
    return out;
  };
  auto make_quad_resource = [](std::uint64_t identity, float half_w,
                               float half_h) -> std::shared_ptr<cc::geometry::Resource> {
    auto res = std::make_shared<cc::geometry::Resource>();
    res->identity = identity;
    res->source_vertices = 4;
    res->source_polygons = 2;
    res->source_bounds_valid = true;
    res->source_min = {-half_w, -half_h, 0.f};
    res->source_max = {half_w, half_h, 0.f};
    res->vertices = {
        {-half_w, half_h, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f},
        {half_w, half_h, 0.f, 0.f, 0.f, -1.f, 1.f, 0.f},
        {half_w, -half_h, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f},
        {-half_w, -half_h, 0.f, 0.f, 0.f, -1.f, 0.f, 1.f},
    };
    res->indices = {0, 1, 2, 0, 2, 3};
    res->ranges.push_back({0u, 6u, 0u, true, 0u});
    return res;
  };
  // Independent double-precision analytic oracle for a moving/rotating local Z=0 quad.
  auto moving_quad_oracle = [](const platform::DrawnCamera &prev_cam,
                               const std::array<float, 12> &prev_m2w,
                               const platform::DrawnCamera &curr_cam,
                               const std::array<float, 12> &curr_m2w, unsigned px, unsigned py,
                               unsigned internal_w, unsigned internal_h,
                               std::array<float, 2> curr_jitter) -> RayPlaneOracle {
    const double sx = double(internal_w) / double(curr_cam.view.canvas.width);
    const double sy = double(internal_h) / double(curr_cam.view.canvas.height);
    const double fx_c = double(curr_cam.view.projection.fx) * sx;
    const double fy_c = double(curr_cam.view.projection.fy) * sy;
    const double cx_c = (double(curr_cam.view.projection.cx) - curr_cam.view.canvas.x) * sx;
    const double cy_c = (double(curr_cam.view.projection.cy) - curr_cam.view.canvas.y) * sy;
    const double u_curr = double(px) + 0.5 - double(curr_jitter[0]);
    const double v_curr = double(py) + 0.5 - double(curr_jitter[1]);
    const double rx = (u_curr - cx_c) / fx_c;
    const double ry = (v_curr - cy_c) / fy_c;
    double c2w[12]{};
    for (unsigned i = 0; i < 12; ++i)
      c2w[i] = double(curr_cam.view.camera[i]);
    const double ox_w = c2w[9], oy_w = c2w[10], oz_w = c2w[11];
    const double dx_w = rx * c2w[0] + ry * c2w[3] + c2w[6];
    const double dy_w = rx * c2w[1] + ry * c2w[4] + c2w[7];
    const double dz_w = rx * c2w[2] + ry * c2w[5] + c2w[8];
    const double tx = ox_w - double(curr_m2w[9]);
    const double ty = oy_w - double(curr_m2w[10]);
    const double tz = oz_w - double(curr_m2w[11]);
    const double ox_l = tx * curr_m2w[0] + ty * curr_m2w[1] + tz * curr_m2w[2];
    const double oy_l = tx * curr_m2w[3] + ty * curr_m2w[4] + tz * curr_m2w[5];
    const double oz_l = tx * curr_m2w[6] + ty * curr_m2w[7] + tz * curr_m2w[8];
    const double dx_l = dx_w * curr_m2w[0] + dy_w * curr_m2w[1] + dz_w * curr_m2w[2];
    const double dy_l = dx_w * curr_m2w[3] + dy_w * curr_m2w[4] + dz_w * curr_m2w[5];
    const double dz_l = dx_w * curr_m2w[6] + dy_w * curr_m2w[7] + dz_w * curr_m2w[8];
    if (std::abs(dz_l) < 1e-9)
      return {};
    const double t = -oz_l / dz_l;
    if (!(t > double(curr_cam.view.projection.near_z)))
      return {};
    const double lx = ox_l + dx_l * t;
    const double ly = oy_l + dy_l * t;
    const double wx_p = lx * prev_m2w[0] + ly * prev_m2w[3] + double(prev_m2w[9]);
    const double wy_p = lx * prev_m2w[1] + ly * prev_m2w[4] + double(prev_m2w[10]);
    const double wz_p = lx * prev_m2w[2] + ly * prev_m2w[5] + double(prev_m2w[11]);
    double prev_w2c[12]{};
    for (unsigned i = 0; i < 12; ++i)
      prev_w2c[i] = double(std::bit_cast<float>(prev_cam.inverse[i]));
    const double px_c = wx_p * prev_w2c[0] + wy_p * prev_w2c[3] + wz_p * prev_w2c[6] + prev_w2c[9];
    const double py_c = wx_p * prev_w2c[1] + wy_p * prev_w2c[4] + wz_p * prev_w2c[7] + prev_w2c[10];
    const double pz_c = wx_p * prev_w2c[2] + wy_p * prev_w2c[5] + wz_p * prev_w2c[8] + prev_w2c[11];
    if (!(pz_c > 0.0))
      return {};
    const double fx_p = double(prev_cam.view.projection.fx) * sx;
    const double fy_p = double(prev_cam.view.projection.fy) * sy;
    const double cx_p = (double(prev_cam.view.projection.cx) - prev_cam.view.canvas.x) * sx;
    const double cy_p = (double(prev_cam.view.projection.cy) - prev_cam.view.canvas.y) * sy;
    const double u_prev = fx_p * px_c / pz_c + cx_p;
    const double v_prev = fy_p * py_c / pz_c + cy_p;
    return {double(curr_cam.view.projection.near_z) / t, u_prev - u_curr, v_prev - v_curr, true};
  };

  // Genuine stack-owned zcls::Node fixtures: native_geometry_admissions safely
  // dereferences context.node as const zcls::Node* and reads node->model.
  zcls::Node native_node{};
  zcls::Node prepared_node{};

  auto make_model_context = [&](const platform::DrawnCamera &cam,
                                const std::array<float, 12> &m2w,
                                const std::array<float, 12> &m2c,
                                const std::array<float, 12> &w2c,
                                const zcls::Node &node_ref, std::uint64_t node_life,
                                std::uint32_t node_serial, std::uint64_t source_rev,
                                std::uintptr_t model_cookie,
                                bool include_temporal = true) -> platform::ModelDrawContext {
    platform::ModelDrawContext ctx{};
    ctx.node = &node_ref;
    ctx.model_to_world = m2w.data();
    ctx.model_to_camera = m2c.data();
    ctx.world_to_camera = w2c.data();
    ctx.near_z = cam.view.projection.near_z;
    ctx.clip_near = cam.view.projection.near_z;
    ctx.far_z = cam.view.projection.far_z;
    ctx.fx_near = cam.view.projection.fx_near;
    ctx.fy_near = cam.view.projection.fy_near;
    ctx.cx = cam.view.projection.cx;
    ctx.cy = cam.view.projection.cy;
    ctx.opacity = 1.f;
    ctx.ordinary = true;
    ctx.static_scenery = false;
    if (include_temporal) {
      ctx.temporal.node_life = node_life;
      ctx.temporal.node_serial = node_serial;
      ctx.temporal.source_revision = source_rev;
      ctx.temporal.load_epoch = 1;
      ctx.temporal.model_ptr = model_cookie;
      ctx.temporal.valid = (node_life != 0 || node_serial != 0);
    }
    return ctx;
  };

  const platform::ProducerRect main_rect{0, 0, kWidth, kHeight};
  const platform::ProducerRect zoom_rect{kWidth / 2, 0, kWidth / 2, kHeight / 2};
  const auto quad_a = make_quad_resource(0x503a0001ULL, 7.f, 7.f);
  const auto quad_b = make_quad_resource(0x503a0002ULL, 7.f, 7.f);
  cc::geometry::Material mat_solid{};
  mat_solid.color = 0xff40a0e0u;
  mat_solid.texture = -1;
  cc::geometry::Fog no_fog{};

  // Case "blended_model": a fading prepared GPU model over static scenery leaves the
  // scenery's motion valid and marks itself with its opacity, lit or unlit.
  if (want_case("blended_model")) {
    local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
    local_light_test_env("MW34_TEMPORAL_JITTER", "0");
    const auto cam_before =
        temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto cam_after =
        temporal_camera_fixture(0, {2.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto m2w = make_m2w({1.f, 0.f, 15.f}, 0.f);
    platform::prepared::Batch batch{};
    batch.color = 0xffffffffu;
    batch.vertices = {
        {-3.f, 3.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f}, {3.f, 3.f, 0.f, 0.f, 0.f, -1.f, 1.f, 0.f},
        {3.f, -3.f, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f}, {-3.f, 3.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f},
        {3.f, -3.f, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f}, {-3.f, -3.f, 0.f, 0.f, 0.f, -1.f, 0.f, 1.f},
    };
    platform::prepared::Image image{};
    image.width = image.height = 2;
    image.pixels.assign(4, 0x07e0u);
    for (const char *lighting : {"flat", "normal"}) {
      sdlfe::CoreCriticalAssets assets{};
      assets.geometry = "partial";
      assets.lighting = lighting;
      auto renderer = make_check_renderer(window, backend, {}, assets);
      renderer->set_viewport(0, 0, kWidth, kHeight);
      for (const auto &cam : {cam_before, cam_after}) {
        const auto m2c = compose_m2c(m2w, cam);
        std::array<float, 12> w2c{};
        for (unsigned i = 0; i < 12; ++i)
          w2c[i] = std::bit_cast<float>(cam.inverse[i]);
        auto context =
            make_model_context(cam, m2w, m2c, w2c, prepared_node, 303, 3, 1, 0x1003, true);
        context.opacity = 128.f / 255.f;
        cc_mw3_re::PreparedBatchDraw model{};
        model.batch = &batch;
        model.texture = &image;
        model.world = {1, 0, 0, m2w[9], 0, 1, 0, m2w[10], 0, 0, 1, m2w[11], 0, 0, 0, 1};
        model.camera = {1, 0, 0, m2c[9], 0, 1, 0, m2c[10], 0, 0, 1, m2c[11], 0, 0, 0, 1};
        renderer->begin_drawn_frame(42, 1);
        renderer->capture_drawn_camera(cam);
        renderer->begin_gameplay_world();
        renderer->clear(true, 0, 0, 0);
        renderer->begin_scene();
        draw_world_plane(*renderer, cam, 20.0, 0xff306090u, true);
        auto token = renderer->exchange_producer_view(cam.view);
        cc_mw3_re::testing::emit_prepared_batch_for_test(*renderer, model, context);
        renderer->restore_producer_view(token);
        renderer->end_scene();
        renderer->end_gameplay_world();
        renderer->end_drawn_frame(true);
      }
      const auto planes = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
      const unsigned model_x = kWidth / 2 - 4, row = kHeight / 2;
      const auto on_model = std::size_t(row) * kWidth + model_x;
      const auto beside_model = std::size_t(row) * kWidth + 4;
      require(effect_byte_matches(planes.reactive[on_model], 128) &&
                  planes.reactive[beside_model] == 0,
              "a fading GPU model did not mark its own pixels with its opacity");
      const auto expected = ray_plane_oracle(cam_before, cam_after, model_x, row, kWidth, kHeight,
                                             {}, 20.0);
      require(planes.validity[on_model] == 255 &&
                  effect_motion_matches(planes.motion[on_model], expected),
              "a fading GPU model hid the motion of the scenery behind it");
    }
    std::fprintf(stderr, "temporal-inputs: blended GPU model coverage (%s) passed\n",
                 threaded_checks ? "render-thread" : "inline");
  }

  // Case "off": Temporal OFF -> zero temporal allocation and byte-identical
  // output comparing temporal metadata present vs absent on identical ordinary
  // fields (both native GPU and prepared GPU paths), plus unchanged prepared
  // draw.identity / stable_key.
  if (want_case("off")) {
    require(std::is_nothrow_default_constructible_v<mw34::temporal::ModelHistory>,
            "P3a temporal-off model history constructor can allocate");
    local_light_test_env("MW34_TEMPORAL_INPUTS", "0");
    local_light_test_env("MW34_TEMPORAL_JITTER", "0");
    sdlfe::CoreCriticalAssets assets{};
    assets.geometry = "partial";
    assets.lighting = "flat";
    auto off_with_meta = make_check_renderer(window, backend, {}, assets);
    auto off_without_meta = make_check_renderer(window, backend, {}, assets);
    const auto cam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto m2w = make_m2w({0.f, 0.f, 20.f}, 0.2f);
    const auto m2c = compose_m2c(m2w, cam);
    std::array<float, 12> w2c{};
    for (unsigned i = 0; i < 12; ++i)
      w2c[i] = std::bit_cast<float>(cam.inverse[i]);

    platform::prepared::Batch off_batch{};
    off_batch.color = 0xffffffffu;
    off_batch.vertices = {
        {-3.f, 3.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f},
        {3.f, 3.f, 0.f, 0.f, 0.f, -1.f, 1.f, 0.f},
        {3.f, -3.f, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f},
    };
    platform::prepared::Image off_img{};
    off_img.width = off_img.height = 2;
    off_img.pixels.assign(4, 0x07e0u);

    auto render_off = [&](cc_mw3_re::VulkanFrameRenderer &r, bool with_temporal_meta) {
      const auto ctx_native = make_model_context(cam, m2w, m2c, w2c, native_node, 101, 1, 1,
                                                 0x1001, with_temporal_meta);
      const auto ctx_prep = make_model_context(cam, m2w, m2c, w2c, prepared_node, 202, 2, 1,
                                               0x1002, with_temporal_meta);
      cc_mw3_re::PreparedBatchDraw pdraw{};
      pdraw.batch = &off_batch;
      pdraw.texture = &off_img;
      pdraw.world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 18, 0, 0, 0, 1};
      pdraw.camera = pdraw.world;
      if (with_temporal_meta)
        pdraw.temporal_identity = {false, reinterpret_cast<std::uintptr_t>(&prepared_node), 202, 0};
      // Off-path identity must remain untouched for ordinary prepared models.
      require(!pdraw.identity.cockpit && pdraw.identity.instance == 0 &&
                  pdraw.identity.generation == 0 && pdraw.identity.batch == 0,
              "P3a off-path prepared draw.identity was unexpectedly mutated");
      r.set_viewport(0, 0, kWidth, kHeight);
      r.begin_drawn_frame(42, 1);
      r.capture_drawn_camera(cam);
      r.begin_gameplay_world();
      r.clear(true, 0, 0, 0);
      r.begin_scene();
      auto tok = r.exchange_producer_view(cam.view);
      require(r.submit_model_geometry(quad_a, ctx_native, {mat_solid}, no_fog) ==
                  cc::geometry::Submission::submitted,
              "P3a off-path GPU model submission failed");
      cc_mw3_re::testing::emit_prepared_batch_for_test(r, pdraw, ctx_prep);
      r.restore_producer_view(tok);
      r.end_scene();
      r.end_gameplay_world();
      r.end_drawn_frame(true);
      std::vector<uint32_t> pixels;
      int w = 0, h = 0;
      require(r.read_back(&pixels, &w, &h), "P3a off-path readback failed");
      return pixels;
    };
    const auto px_with = render_off(*off_with_meta, true);
    const auto px_without = render_off(*off_without_meta, false);
    const auto rb_with = cc_mw3_re::testing::temporal_inputs_readback(*off_with_meta);
    const auto rb_without = cc_mw3_re::testing::temporal_inputs_readback(*off_without_meta);
    require(!rb_with.allocated && rb_with.allocation_count == 0 && !rb_without.allocated &&
                rb_without.allocation_count == 0,
            "P3a temporal-off allocated temporal resources");
    require(px_with == px_without,
            "P3a temporal-off pixels differed between temporal metadata present vs absent");

    // Also verify temporal-off with POM enabled: zero temporal allocation and
    // byte-identical pixels comparing temporal metadata present vs absent on a
    // rigid prepared POM batch, with ordinary draw.identity untouched.
    sdlfe::CoreCriticalAssets pom_off_assets{};
    pom_off_assets.geometry = "partial";
    pom_off_assets.lighting = "normal";
    pom_off_assets.pom = true;
    auto pom_off_with = make_check_renderer(window, backend, {}, pom_off_assets);
    auto pom_off_without = make_check_renderer(window, backend, {}, pom_off_assets);
    std::vector<mw34::vkscene::ModelVertex> off_pom_verts;
    for (const auto &v : off_batch.vertices)
      off_pom_verts.push_back({v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]});
    std::vector<std::uint16_t> off_pom_albedo_px(32u * 32u);
    std::vector<std::uint32_t> off_pom_normal_px(32u * 32u);
    for (unsigned y = 0; y < 32u; ++y)
      for (unsigned x = 0; x < 32u; ++x) {
        off_pom_albedo_px[y * 32u + x] = std::uint16_t((x << 11) | ((y * 2u) << 5) | (31u - x));
        off_pom_normal_px[y * 32u + x] =
            (96u + 2u * x) | ((96u + 2u * y) << 8) | (240u << 16) | 0xff000000u;
      }
    platform::prepared::Image off_pom_albedo{};
    off_pom_albedo.width = off_pom_albedo.height = 32;
    off_pom_albedo.pixels = off_pom_albedo_px;
    off_pom_albedo.hash =
        mw34::materials::normal_hash(off_pom_albedo_px.data(), off_pom_albedo_px.size() * 2u);
    platform::prepared::NormalImage off_pom_normal{};
    off_pom_normal.width = off_pom_normal.height = 32;
    off_pom_normal.pixels = off_pom_normal_px;
    off_pom_normal.hash =
        mw34::materials::normal_hash(off_pom_normal_px.data(), off_pom_normal_px.size() * 4u);
    mw34::materials::SurfaceMaterialRecord off_pom_mat{};
    off_pom_mat.height_image = 0u;
    off_pom_mat.height_amplitude = 0.2f;
    off_pom_mat.height_reference = 0.5f;
    auto off_pom_budget = std::make_shared<mw34::materials::SurfaceDecodedBudget>();
    const auto off_pom_binding = pom_checks::binding(
        off_pom_verts, off_pom_albedo_px, off_pom_normal_px, pom_checks::Height::ramp_u,
        off_pom_mat, off_pom_budget, false);
    auto render_pom_off = [&](cc_mw3_re::VulkanFrameRenderer &r, bool with_temporal_meta) {
      const auto ctx_prep = make_model_context(cam, m2w, m2c, w2c, prepared_node, 204, 4, 1,
                                               0x1004, with_temporal_meta);
      cc_mw3_re::PreparedBatchDraw pdraw{};
      pdraw.batch = &off_batch;
      pdraw.texture = &off_pom_albedo;
      pdraw.normal = &off_pom_normal;
      pdraw.surface_material = &off_pom_binding->material;
      pdraw.height_binding = off_pom_binding;
      pdraw.world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 18, 0, 0, 0, 1};
      pdraw.camera = pdraw.world;
      if (with_temporal_meta)
        pdraw.temporal_identity = {false, reinterpret_cast<std::uintptr_t>(&prepared_node), 204, 0};
      require(!pdraw.identity.cockpit && pdraw.identity.instance == 0 &&
                  pdraw.identity.generation == 0 && pdraw.identity.batch == 0,
              "P3a off-path prepared POM draw.identity was unexpectedly mutated");
      r.set_viewport(0, 0, kWidth, kHeight);
      r.begin_drawn_frame(42, 1);
      r.capture_drawn_camera(cam);
      r.begin_gameplay_world();
      r.clear(true, 0, 0, 0);
      r.begin_scene();
      auto tok = r.exchange_producer_view(cam.view);
      cc_mw3_re::testing::emit_prepared_batch_for_test(r, pdraw, ctx_prep);
      r.restore_producer_view(tok);
      r.end_scene();
      r.end_gameplay_world();
      r.end_drawn_frame(true);
      std::vector<uint32_t> pixels;
      int w = 0, h = 0;
      require(r.read_back(&pixels, &w, &h), "P3a off-path POM readback failed");
      return pixels;
    };
    const auto pom_px_with = render_pom_off(*pom_off_with, true);
    const auto pom_px_without = render_pom_off(*pom_off_without, false);
    const auto pom_rb_with = cc_mw3_re::testing::temporal_inputs_readback(*pom_off_with);
    const auto pom_rb_without = cc_mw3_re::testing::temporal_inputs_readback(*pom_off_without);
    require(!pom_rb_with.allocated && pom_rb_with.allocation_count == 0 &&
                !pom_rb_without.allocated && pom_rb_without.allocation_count == 0,
            "P3a temporal-off POM allocated temporal resources");
    require(pom_px_with == pom_px_without,
            "P3a temporal-off POM pixels differed between temporal metadata present vs absent");
  }

  // Native rigid GPU model cases (can run individually or together).
  const bool need_rigid_suite =
      want_case("rigid_motion") || want_case("camera_object") || want_case("occlusion") ||
      want_case("reuse") || want_case("source_rev") || want_case("appearance") ||
      want_case("geometry_swap") || want_case("model_ptr_swap") || want_case("reset") ||
      want_case("zoom");
  if (need_rigid_suite) {
    local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
    local_light_test_env("MW34_TEMPORAL_JITTER", "1");
    sdlfe::CoreCriticalAssets assets{};
    assets.geometry = "partial";
    assets.lighting = "flat";
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->set_viewport(0, 0, kWidth, kHeight);

    auto run_gpu_frame = [&](const platform::DrawnCamera &cam,
                             const std::shared_ptr<cc::geometry::Resource> &res,
                             const std::array<float, 12> &m2w, const zcls::Node &node_ref,
                             std::uint64_t node_life, std::uint32_t node_serial,
                             std::uint64_t source_rev, std::uintptr_t model_cookie,
                             bool add_fg_unknown = false, bool add_bg_unknown = false,
                             const platform::DrawnCamera *zoom_cam = nullptr,
                             const std::array<float, 12> *zoom_m2w = nullptr) {
      const auto m2c = compose_m2c(m2w, cam);
      std::array<float, 12> w2c{};
      for (unsigned i = 0; i < 12; ++i)
        w2c[i] = std::bit_cast<float>(cam.inverse[i]);
      const auto ctx =
          make_model_context(cam, m2w, m2c, w2c, node_ref, node_life, node_serial, source_rev,
                             model_cookie);
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam);
      if (zoom_cam)
        renderer->capture_drawn_camera(*zoom_cam);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      {
        auto tok = renderer->exchange_producer_view(cam.view);
        if (res)
          require(renderer->submit_model_geometry(res, ctx, {mat_solid}, no_fog) ==
                      cc::geometry::Submission::submitted,
                  "P3a moving GPU model submission failed");
        if (add_fg_unknown) {
          platform::DrawState st{};
          st.depth_write = true;
          st.static_scenery = false;
          const platform::TLVertex fg[4] = {
              {float(kWidth / 2), 0.f, 0.25f, 0.25f, 0xffff0000u, 0xff000000u, 0.f, 0.f},
              {float(kWidth), 0.f, 0.25f, 0.25f, 0xffff0000u, 0xff000000u, 1.f, 0.f},
              {float(kWidth), float(kHeight), 0.25f, 0.25f, 0xffff0000u, 0xff000000u, 1.f, 1.f},
              {float(kWidth / 2), float(kHeight), 0.25f, 0.25f, 0xffff0000u, 0xff000000u, 0.f, 1.f},
          };
          renderer->draw(platform::Primitive::kFan, fg, 4, st);
        }
        if (add_bg_unknown) {
          platform::DrawState st{};
          st.depth_write = true;
          st.static_scenery = false;
          const platform::TLVertex bg[4] = {
              {0.f, 0.f, 0.025f, 0.025f, 0xff00ff00u, 0xff000000u, 0.f, 0.f},
              {float(kWidth), 0.f, 0.025f, 0.025f, 0xff00ff00u, 0xff000000u, 1.f, 0.f},
              {float(kWidth), float(kHeight), 0.025f, 0.025f, 0xff00ff00u, 0xff000000u, 1.f, 1.f},
              {0.f, float(kHeight), 0.025f, 0.025f, 0xff00ff00u, 0xff000000u, 0.f, 1.f},
          };
          renderer->draw(platform::Primitive::kFan, bg, 4, st);
        }
        renderer->restore_producer_view(tok);
      }
      renderer->end_scene();
      if (zoom_cam && zoom_m2w) {
        renderer->begin_scene();
        renderer->clear_depth_rect(zoom_rect.x, zoom_rect.y, zoom_rect.x + zoom_rect.width,
                                   zoom_rect.y + zoom_rect.height);
        const auto zm2c = compose_m2c(*zoom_m2w, *zoom_cam);
        std::array<float, 12> zw2c{};
        for (unsigned i = 0; i < 12; ++i)
          zw2c[i] = std::bit_cast<float>(zoom_cam->inverse[i]);
        const auto zctx = make_model_context(*zoom_cam, *zoom_m2w, zm2c, zw2c, node_ref,
                                             node_life, node_serial, source_rev, model_cookie);
        auto tok = renderer->exchange_producer_view(zoom_cam->view);
        require(renderer->submit_model_geometry(res, zctx, {mat_solid}, no_fog) ==
                    cc::geometry::Submission::submitted,
                "P3a zoom moving GPU model submission failed");
        renderer->restore_producer_view(tok);
        renderer->end_scene();
      }
      renderer->end_gameplay_world();
      renderer->end_drawn_frame(true);
      return cc_mw3_re::testing::temporal_inputs_readback(*renderer);
    };

    const auto get_jitter = [&](unsigned role) -> std::array<float, 2> {
      const auto hist = renderer->camera_history_state();
      for (const auto &[v, p] : hist.pairs())
        if (v.role == role && p.current)
          return p.current->jitter;
      return {0.f, 0.f};
    };

    const auto cam_static =
        temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    const auto cam_moved =
        temporal_camera_fixture(0, {1.2f, 0.4f, 0.f}, -0.06f, kWidth, kHeight, main_rect);
    const auto pose1 = make_m2w({0.f, 0.f, 20.f}, 0.0f);
    const auto pose2 = make_m2w({1.5f, -0.8f, 20.f}, 0.30f);
    const auto pose3 = make_m2w({2.8f, -0.3f, 21.5f}, 0.45f);
    const std::size_t center_idx = std::size_t(kHeight / 2) * kWidth + std::size_t(kWidth / 2);
    const unsigned px_left = unsigned(kWidth / 2 - 6);
    const unsigned px_right = unsigned(kWidth / 2 + 10);
    const unsigned py_mid = unsigned(kHeight / 2 + 2);

    // Warm the camera without this model so camera invalidity cannot hide a
    // fabricated first object pose (previous = current would falsely look valid).
    for (unsigned frame = 0; frame < 2; ++frame)
      (void)run_gpu_frame(cam_static, {}, pose1, native_node, 1001, 1, 1, 0x2001);
    const auto warm_camera_history = renderer->camera_history_state();
    require(std::any_of(warm_camera_history.pairs().begin(), warm_camera_history.pairs().end(),
                        [](const auto &entry) { return entry.first.role == 0 && entry.second.valid(); }),
            "P3a spawn fixture did not warm the camera pair");

    // First model draw must be INVALID even with a valid camera pair.
    const auto rb_seed = run_gpu_frame(cam_static, quad_a, pose1, native_node, 1001, 1, 1, 0x2001);
    require(rb_seed.validity[center_idx] == 0 && rb_seed.motion[center_idx][0] == 0.f &&
                rb_seed.motion[center_idx][1] == 0.f,
            "P3a first-spawn moving GPU model was valid or nonzero");

    // Case "rigid_motion": analytic translation + rotation under static camera + jitter.
    const auto rb2 = run_gpu_frame(cam_static, quad_a, pose2, native_node, 1001, 1, 1, 0x2001);
    if (want_case("rigid_motion")) {
      const auto jit2 = get_jitter(0);
      const auto o_left = moving_quad_oracle(cam_static, pose1, cam_static, pose2, px_left, py_mid,
                                             kWidth, kHeight, jit2);
      const auto o_right = moving_quad_oracle(cam_static, pose1, cam_static, pose2, px_right,
                                              py_mid, kWidth, kHeight, jit2);
      require(o_left.valid && o_right.valid, "P3a static-camera rotation oracle invalid");
      const auto mv_left = rb2.motion[std::size_t(py_mid) * kWidth + px_left];
      const auto mv_right = rb2.motion[std::size_t(py_mid) * kWidth + px_right];
      require(rb2.validity[std::size_t(py_mid) * kWidth + px_left] == 255 &&
                  rb2.validity[std::size_t(py_mid) * kWidth + px_right] == 255,
              "P3a moving GPU model pixels were invalid on frame 2");
      require(std::abs(mv_left[0] - float(o_left.expected_dx)) < 0.15f &&
                  std::abs(mv_left[1] - float(o_left.expected_dy)) < 0.15f &&
                  std::abs(mv_right[0] - float(o_right.expected_dx)) < 0.15f &&
                  std::abs(mv_right[1] - float(o_right.expected_dy)) < 0.15f,
              "P3a static-camera translation+rotation motion diverged from analytic oracle");
      require(std::abs(mv_left[0] - mv_right[0]) > 0.35f,
              "P3a rotating quad motion did not vary across pixels (perspective interpolation)");
    }

    // Case "camera_object": combined camera + object motion (with occluded background unknown).
    if (want_case("camera_object")) {
      const auto rb_co =
          run_gpu_frame(cam_moved, quad_a, pose3, native_node, 1001, 1, 1, 0x2001, false, true);
      const auto jit_co = get_jitter(0);
      const auto o_co = moving_quad_oracle(cam_static, pose2, cam_moved, pose3,
                                           unsigned(kWidth / 2), unsigned(kHeight / 2), kWidth,
                                           kHeight, jit_co);
      require(o_co.valid && rb_co.validity[center_idx] == 255 &&
                  std::abs(rb_co.motion[center_idx][0] - float(o_co.expected_dx)) < 0.15f &&
                  std::abs(rb_co.motion[center_idx][1] - float(o_co.expected_dy)) < 0.15f,
              "P3a combined camera+object motion diverged from analytic oracle");
    }

    // Case "occlusion": foreground unknown occludes right half (invalid), left stays valid;
    // background unknown behind moving quad does not disturb validity.
    if (want_case("occlusion")) {
      (void)run_gpu_frame(cam_static, quad_a, pose1, native_node, 1001, 1, 1, 0x2001);
      const auto rb_bg =
          run_gpu_frame(cam_static, quad_a, pose2, native_node, 1001, 1, 1, 0x2001, false, true);
      require(rb_bg.validity[std::size_t(py_mid) * kWidth + px_left] == 255 &&
                  rb_bg.validity[std::size_t(py_mid) * kWidth + px_right] == 255,
              "P3a occluded background unknown draw invalidated visible moving model");
      const auto rb_fg =
          run_gpu_frame(cam_static, quad_a, pose1, native_node, 1001, 1, 1, 0x2001, true, false);
      require(rb_fg.validity[std::size_t(py_mid) * kWidth + px_left] == 255 &&
                  rb_fg.validity[std::size_t(py_mid) * kWidth + px_right] == 0,
              "P3a foreground unknown occlusion did not invalidate occluded moving pixels");
    }

    // Case "reuse": ISOLATED node_life-only change and node_serial-only change
    // on the exact same zcls::Node* address (same geometry, source_rev, model_cookie).
    if (want_case("reuse")) {
      (void)run_gpu_frame(cam_static, quad_a, pose1, native_node, 1001, 1, 1, 0x2001);
      const auto rb_base =
          run_gpu_frame(cam_static, quad_a, pose2, native_node, 1001, 1, 1, 0x2001);
      require(rb_base.validity[center_idx] == 255, "P3a reuse baseline did not stabilize");
      // Change ONLY node_life (1001 -> 1002): must invalidate once, then recover.
      const auto rb_life =
          run_gpu_frame(cam_static, quad_a, pose1, native_node, 1002, 1, 1, 0x2001);
      require(rb_life.validity[center_idx] == 0 && rb_life.motion[center_idx][0] == 0.f &&
                  rb_life.motion[center_idx][1] == 0.f,
              "P3a isolated node_life generation change remained valid");
      const auto rb_life_rec =
          run_gpu_frame(cam_static, quad_a, pose2, native_node, 1002, 1, 1, 0x2001);
      require(rb_life_rec.validity[center_idx] == 255,
              "P3a isolated node_life change did not recover on second frame");
      // Change ONLY node_serial (1 -> 2): must invalidate once, then recover.
      const auto rb_serial =
          run_gpu_frame(cam_static, quad_a, pose1, native_node, 1002, 2, 1, 0x2001);
      require(rb_serial.validity[center_idx] == 0,
              "P3a isolated node_serial change remained valid");
      const auto rb_serial_rec =
          run_gpu_frame(cam_static, quad_a, pose2, native_node, 1002, 2, 1, 0x2001);
      require(rb_serial_rec.validity[center_idx] == 255,
              "P3a isolated node_serial change did not recover on second frame");
    }

    // Case "source_rev": ISOLATED source_revision-only damage/link change
    // (same node, node_life, node_serial, geometry, model_cookie).
    if (want_case("source_rev")) {
      (void)run_gpu_frame(cam_static, quad_a, pose1, native_node, 1003, 3, 1, 0x2001);
      const auto rb_base =
          run_gpu_frame(cam_static, quad_a, pose2, native_node, 1003, 3, 1, 0x2001);
      require(rb_base.validity[center_idx] == 255, "P3a source_rev baseline did not stabilize");
      const auto rb_rev =
          run_gpu_frame(cam_static, quad_a, pose1, native_node, 1003, 3, 2, 0x2001);
      require(rb_rev.validity[center_idx] == 0,
              "P3a isolated source_revision change did not invalidate for one frame");
      const auto rb_rev_rec =
          run_gpu_frame(cam_static, quad_a, pose2, native_node, 1003, 3, 2, 0x2001);
      require(rb_rev_rec.validity[center_idx] == 255,
              "P3a isolated source_revision change did not recover on the following frame");
    }

    // Case "appearance": HUD MFD tint calls between drawn frames preserve
    // motion-source continuity while advancing FixtureNodeProof::source_revision;
    // a real structural fixture_source_changed invalidates once and recovers.
    if (want_case("appearance")) {
      struct HistoryEnableGuard {
        bool prev = zcls::interp::camera_history_enabled();
        ~HistoryEnableGuard() { zcls::interp::set_camera_history_enabled(prev); }
      } history_guard;
      zcls::interp::set_camera_history_enabled(true);

      zcls::Object3d obj_data{};
      zcls::Node appearance_node{};
      appearance_node.put<int32_t>(0x34, 5);
      appearance_node.data = &obj_data;
      appearance_node.serial = 8;
      struct NodeRetireGuard {
        zcls::Node *node{};
        ~NodeRetireGuard() {
          if (node)
            zcls::fixture_source_retire(node);
        }
      } retire_guard{&appearance_node};
      zcls::fixture_source_begin(&appearance_node);

      const auto motion_rev = [&]() -> std::uint64_t {
        const auto rev = zcls::fixture_motion_source_revision(appearance_node.fixture_life);
        require(rev.has_value(), "P3a appearance node motion revision missing");
        return *rev;
      };
      const auto p0 = zcls::fixture_source_proof(appearance_node.fixture_life);
      require(p0.has_value(), "P3a appearance node proof missing");
      const auto rev1 = motion_rev();
      (void)run_gpu_frame(cam_static, quad_a, pose1, appearance_node, appearance_node.fixture_life,
                          appearance_node.serial, rev1, 0x2001);

      const float tint_rgb[3]{0.2f, 0.8f, 0.3f};
      require(zcls::object3d_set_blend(&appearance_node, tint_rgb, 0.5f) == 0 &&
                  zcls::object3d_use_blend(&appearance_node, 1) == 0 &&
                  zcls::object3d_use_blend(&appearance_node, 0) == 0,
              "P3a appearance tint setters failed");
      const auto p_tinted = zcls::fixture_source_proof(appearance_node.fixture_life);
      const auto rev2 = motion_rev();
      require(p_tinted.has_value() && p_tinted->source_revision == p0->source_revision + 3 &&
                  rev2 == rev1,
              "P3a appearance tint altered motion revision or failed to advance proof revision");

      const auto rb_app = run_gpu_frame(cam_static, quad_a, pose2, appearance_node,
                                        appearance_node.fixture_life, appearance_node.serial, rev2,
                                        0x2001);
      const auto jit_app = get_jitter(0);
      const auto o_app = moving_quad_oracle(cam_static, pose1, cam_static, pose2,
                                            unsigned(kWidth / 2), unsigned(kHeight / 2), kWidth,
                                            kHeight, jit_app);
      require(o_app.valid && rb_app.validity[center_idx] == 255 &&
                  std::abs(rb_app.motion[center_idx][0] - float(o_app.expected_dx)) < 0.15f &&
                  std::abs(rb_app.motion[center_idx][1] - float(o_app.expected_dy)) < 0.15f,
              "P3a appearance tint invalidated moving GPU model or diverged from analytic oracle");

      zcls::fixture_source_changed(&appearance_node);
      const auto rev3 = motion_rev();
      require(rev3 == rev2 + 1,
              "P3a structural fixture_source_changed did not advance motion revision");
      const auto rb_struct = run_gpu_frame(cam_static, quad_a, pose1, appearance_node,
                                           appearance_node.fixture_life, appearance_node.serial,
                                           rev3, 0x2001);
      require(rb_struct.validity[center_idx] == 0,
              "P3a structural fixture_source_changed did not invalidate for one frame");
      const auto rb_struct_rec = run_gpu_frame(cam_static, quad_a, pose2, appearance_node,
                                               appearance_node.fixture_life, appearance_node.serial,
                                               rev3, 0x2001);
      const auto jit_rec = get_jitter(0);
      const auto o_rec = moving_quad_oracle(cam_static, pose1, cam_static, pose2,
                                            unsigned(kWidth / 2), unsigned(kHeight / 2), kWidth,
                                            kHeight, jit_rec);
      require(o_rec.valid && rb_struct_rec.validity[center_idx] == 255 &&
                  std::abs(rb_struct_rec.motion[center_idx][0] - float(o_rec.expected_dx)) < 0.15f &&
                  std::abs(rb_struct_rec.motion[center_idx][1] - float(o_rec.expected_dy)) < 0.15f,
              "P3a structural fixture_source_changed did not recover with analytic motion");
    }

    // Case "geometry_swap": ISOLATED geometry/LOD resource-only swap
    // (quad_a -> quad_b; same node, node_life, node_serial, source_rev, model_cookie).
    if (want_case("geometry_swap")) {
      (void)run_gpu_frame(cam_static, quad_a, pose1, native_node, 1004, 4, 1, 0x2001);
      const auto rb_base =
          run_gpu_frame(cam_static, quad_a, pose2, native_node, 1004, 4, 1, 0x2001);
      require(rb_base.validity[center_idx] == 255, "P3a geometry_swap baseline did not stabilize");
      const auto rb_geom =
          run_gpu_frame(cam_static, quad_b, pose1, native_node, 1004, 4, 1, 0x2001);
      require(rb_geom.validity[center_idx] == 0,
              "P3a isolated geometry/LOD swap did not invalidate for one frame");
      const auto rb_geom_rec =
          run_gpu_frame(cam_static, quad_b, pose2, native_node, 1004, 4, 1, 0x2001);
      const auto jit_g = get_jitter(0);
      const auto o_g = moving_quad_oracle(cam_static, pose1, cam_static, pose2,
                                          unsigned(kWidth / 2), unsigned(kHeight / 2), kWidth,
                                          kHeight, jit_g);
      require(o_g.valid && rb_geom_rec.validity[center_idx] == 255 &&
                  std::abs(rb_geom_rec.motion[center_idx][0] - float(o_g.expected_dx)) < 0.15f &&
                  std::abs(rb_geom_rec.motion[center_idx][1] - float(o_g.expected_dy)) < 0.15f,
              "P3a isolated geometry/LOD swap did not recover with analytic motion");
    }

    // Case "model_ptr_swap": ISOLATED model_ptr metadata cookie-only swap
    // (0x2001 -> 0x2002; same node, node_life, node_serial, source_rev, geometry).
    if (want_case("model_ptr_swap")) {
      (void)run_gpu_frame(cam_static, quad_b, pose1, native_node, 1005, 5, 1, 0x2001);
      const auto rb_base =
          run_gpu_frame(cam_static, quad_b, pose2, native_node, 1005, 5, 1, 0x2001);
      require(rb_base.validity[center_idx] == 255, "P3a model_ptr_swap baseline did not stabilize");
      const auto rb_mp =
          run_gpu_frame(cam_static, quad_b, pose1, native_node, 1005, 5, 1, 0x2002);
      require(rb_mp.validity[center_idx] == 0,
              "P3a isolated model_ptr swap did not invalidate for one frame");
      const auto rb_mp_rec =
          run_gpu_frame(cam_static, quad_b, pose2, native_node, 1005, 5, 1, 0x2002);
      require(rb_mp_rec.validity[center_idx] == 255,
              "P3a isolated model_ptr swap did not recover on the following frame");
    }

    // Case "reset": camera history reset invalidates moving GPU model motion.
    if (want_case("reset")) {
      (void)run_gpu_frame(cam_static, quad_a, pose1, native_node, 1006, 6, 1, 0x2001);
      const auto rb_base =
          run_gpu_frame(cam_static, quad_a, pose2, native_node, 1006, 6, 1, 0x2001);
      require(rb_base.validity[center_idx] == 255, "P3a reset baseline did not stabilize");
      renderer->reset_drawn_camera_history();
      const auto rb_rst =
          run_gpu_frame(cam_static, quad_a, pose1, native_node, 1006, 6, 1, 0x2001);
      require(rb_rst.validity[center_idx] == 0 && rb_rst.motion[center_idx][0] == 0.f &&
                  rb_rst.motion[center_idx][1] == 0.f,
              "P3a camera reset did not invalidate moving GPU model motion");
    }

    // Case "zoom": independent Main + Zoom moving GPU models, plus zoom close/reopen.
    if (want_case("zoom")) {
      const auto zoom_cam =
          temporal_camera_fixture(1, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, zoom_rect);
      const auto zpose1 = make_m2w({0.f, 0.f, 20.f}, 0.f);
      const auto zpose2 = make_m2w({-1.5f, 0.5f, 20.f}, 0.f);
      const std::size_t zoom_idx =
          std::size_t(zoom_rect.y + zoom_rect.height / 2) * kWidth +
          std::size_t(zoom_rect.x + zoom_rect.width / 2);
      const unsigned main_sample_x = unsigned(kWidth / 2 - 12);
      const unsigned main_sample_y = unsigned(kHeight / 2);
      const std::size_t main_left_idx =
          std::size_t(main_sample_y) * kWidth + std::size_t(main_sample_x);
      const auto rb_z1 = run_gpu_frame(cam_static, quad_a, pose1, native_node, 1007, 7, 1, 0x2001,
                                       false, false, &zoom_cam, &zpose1);
      require(rb_z1.validity[zoom_idx] == 0, "P3a zoom first frame was valid");
      const auto rb_z2 = run_gpu_frame(cam_static, quad_a, pose2, native_node, 1007, 7, 1, 0x2001,
                                       false, false, &zoom_cam, &zpose2);
      const auto jit_main = get_jitter(0);
      const auto jit_zoom = get_jitter(1);
      const auto o_main = moving_quad_oracle(cam_static, pose1, cam_static, pose2, main_sample_x,
                                             main_sample_y, kWidth, kHeight, jit_main);
      const auto o_zoom = moving_quad_oracle(
          zoom_cam, zpose1, zoom_cam, zpose2, unsigned(zoom_rect.x + zoom_rect.width / 2),
          unsigned(zoom_rect.y + zoom_rect.height / 2), kWidth, kHeight, jit_zoom);
      require(o_main.valid && o_zoom.valid && rb_z2.validity[main_left_idx] == 255 &&
                  rb_z2.validity[zoom_idx] == 255 &&
                  std::abs(rb_z2.motion[main_left_idx][0] - float(o_main.expected_dx)) < 0.15f &&
                  std::abs(rb_z2.motion[zoom_idx][0] - float(o_zoom.expected_dx)) < 0.15f &&
                  std::abs(rb_z2.motion[zoom_idx][1] - float(o_zoom.expected_dy)) < 0.15f,
              "P3a independent main+zoom moving GPU model motion diverged from oracle");
      // Close zoom for one frame, then reopen: zoom must restart INVALID while main stays VALID.
      (void)run_gpu_frame(cam_static, quad_a, pose1, native_node, 1007, 7, 1, 0x2001);
      const auto rb_reopen = run_gpu_frame(cam_static, quad_a, pose2, native_node, 1007, 7, 1,
                                           0x2001, false, false, &zoom_cam, &zpose1);
      require(rb_reopen.validity[main_left_idx] == 255 && rb_reopen.validity[zoom_idx] == 0,
              "P3a reopened zoom view did not restart invalid while main stayed valid");
    }
  }

  // Case "cockpit": a pass with the main camera but no producer view. It must share the main
  // view's jitter, and keep exact motion although the eye is far from the world origin, where
  // world coordinates can only be stored to about 2 mm.
  if (want_case("cockpit")) {
    local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
    local_light_test_env("MW34_TEMPORAL_JITTER", "1");
    sdlfe::CoreCriticalAssets assets{};
    assets.geometry = "partial";
    assets.lighting = "flat";
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->set_viewport(0, 0, kWidth, kHeight);
    const auto cockpit_quad = make_quad_resource(0x503a0c01ULL, 1.f, 1.f);
    const auto origin_cam =
        temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);

    // The pose is given relative to the camera, as a cockpit's is; the world pose follows from it.
    const auto run_frame = [&](const platform::DrawnCamera &cam,
                               const std::array<float, 12> &model_to_camera, bool main_camera,
                               float projection_offset = 0.f) {
      std::array<float, 12> model_to_world{}, world_to_camera{};
      const float *camera_to_world = cam.view.camera;
      for (unsigned row = 0; row < 4; ++row)
        for (unsigned column = 0; column < 3; ++column) {
          float sum = row == 3 ? camera_to_world[9 + column] : 0.f;
          for (unsigned i = 0; i < 3; ++i)
            sum += model_to_camera[row * 3 + i] * camera_to_world[i * 3 + column];
          model_to_world[row * 3 + column] = sum;
        }
      for (unsigned i = 0; i < 12; ++i)
        world_to_camera[i] = std::bit_cast<float>(cam.inverse[i]);
      auto ctx = make_model_context(cam, model_to_world, model_to_camera, world_to_camera,
                                    native_node, 1101, 11, 1, 0x2011);
      ctx.cx += projection_offset;
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      renderer->set_main_camera_pass(main_camera);
      require(renderer->submit_model_geometry(cockpit_quad, ctx, {mat_solid}, no_fog) ==
                  cc::geometry::Submission::submitted,
              "cockpit model submission failed");
      renderer->set_main_camera_pass(false);
      renderer->end_scene();
      renderer->end_gameplay_world();
      renderer->end_drawn_frame(true);
      return cc_mw3_re::testing::temporal_inputs_readback(*renderer);
    };

    const auto cam1 = temporal_camera_fixture(0, {30000.3f, 51.7f, 30000.9f}, 0.40f, kWidth,
                                              kHeight, main_rect);
    const auto cam2 = temporal_camera_fixture(0, {30001.5f, 52.1f, 30001.2f}, 0.34f, kWidth,
                                              kHeight, main_rect);
    const auto pose1 = make_m2w({0.02f, 0.01f, 1.6f}, 0.5f);
    const auto pose2 = make_m2w({0.05f, -0.01f, 1.6f}, 0.5f);
    const std::size_t center = std::size_t(kHeight / 2) * kWidth + std::size_t(kWidth / 2);
    (void)run_frame(cam1, pose1, true);
    (void)run_frame(cam1, pose1, true);
    const auto readback = run_frame(cam2, pose2, true);
    std::array<float, 2> jitter{};
    for (const auto &[view, pair] : renderer->camera_history_state().pairs())
      if (view.role == 0 && pair.current)
        jitter = pair.current->jitter;
    const auto expected =
        moving_quad_oracle(origin_cam, pose1, origin_cam, pose2, unsigned(kWidth / 2),
                           unsigned(kHeight / 2), kWidth, kHeight, jitter);
    std::fprintf(stderr,
                 "cockpit motion: (%.3f, %.3f), expected (%.3f, %.3f); depth %.6f, expected %.6f; "
                 "jitter (%.3f, %.3f)\n",
                 readback.motion[center][0], readback.motion[center][1], expected.expected_dx,
                 expected.expected_dy, readback.depth[center], expected.expected_depth, jitter[0],
                 jitter[1]);
    require(expected.valid && std::abs(jitter[0]) > 0.05f, "cockpit oracle is unusable");
    require(readback.validity[center] == 255,
            "a cockpit model had no trusted motion");
    require(std::abs(readback.motion[center][0] - float(expected.expected_dx)) < 0.02f &&
                std::abs(readback.motion[center][1] - float(expected.expected_dy)) < 0.02f,
            "cockpit motion diverged from the camera-relative oracle");
    require(std::abs(readback.depth[center] - float(expected.expected_depth)) < 1e-4f,
            "a cockpit model was not drawn with the main view's jitter");

    // A pass projected differently from the main view has no motion to offer.
    (void)run_frame(cam2, pose2, true);
    const auto other_projection = run_frame(cam2, pose2, true, 1.f);
    require(other_projection.validity[center] == 0,
            "a pass with another projection claimed the main view's motion");

    // The same draw without the pass marked stays untrusted.
    (void)run_frame(cam2, pose2, true);
    const auto unmarked = run_frame(cam2, pose2, false);
    require(unmarked.validity[center] == 0, "an unmarked pass claimed the main view's motion");
  }

  // Case "skinned": Prepared GPU skinned (BWMESH4 bone palette) motion &
  // isolated prepared skin-only and texture-only swaps.
  if (want_case("skinned")) {
    local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
    local_light_test_env("MW34_TEMPORAL_JITTER", "0");
    sdlfe::CoreCriticalAssets assets{};
    assets.geometry = "partial";
    assets.lighting = "flat";
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->set_viewport(0, 0, kWidth, kHeight);

    platform::prepared::Batch batch{};
    batch.color = 0xffffffffu;
    batch.vertices = {
        {-6.f, 6.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f},
        {6.f, 6.f, 0.f, 0.f, 0.f, -1.f, 1.f, 0.f},
        {6.f, -6.f, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f},
        {-6.f, 6.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f},
        {6.f, -6.f, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f},
        {-6.f, -6.f, 0.f, 0.f, 0.f, -1.f, 0.f, 1.f},
    };
    batch.donor_indices = {0u, 0u, 0u, 0u, 0u, 0u};

    platform::prepared::Image img_a{};
    img_a.width = img_a.height = 2;
    img_a.pixels.assign(4, 0xffffu);
    platform::prepared::Image img_b{};
    img_b.width = img_b.height = 2;
    img_b.pixels.assign(4, 0xf800u);

    const auto cam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    std::array<float, 12> w2c{};
    for (unsigned i = 0; i < 12; ++i)
      w2c[i] = std::bit_cast<float>(cam.inverse[i]);
    const auto m2w_static = make_m2w({0.f, 0.f, 20.f}, 0.f);
    const auto m2c_static = compose_m2c(m2w_static, cam);

    auto run_skinned_frame = [&](float bone_tx, float bone_ty,
                                 const platform::prepared::Image *tex, int32_t skin_index) {
      cc_mw3_re::PreparedBatchDraw draw{};
      draw.batch = &batch;
      draw.texture = tex;
      draw.world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 20, 0, 0, 0, 1};
      draw.camera = draw.world;
      mw34::skinning::Bone b0{};
      b0.world = {1.f, 0.f, 0.f, bone_tx, 0.f, 1.f, 0.f, bone_ty, 0.f, 0.f, 1.f, 0.f};
      b0.normal = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
      mw34::skinning::Bone b1{};
      b1.world = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
      b1.normal = b0.normal;
      draw.donor_bones = {b0, b1};
      draw.temporal_identity = {false, reinterpret_cast<std::uintptr_t>(&prepared_node), 8888ULL,
                                0u};

      auto ctx = make_model_context(cam, m2w_static, m2c_static, w2c, prepared_node, 8888ULL, 7u,
                                    1u, reinterpret_cast<std::uintptr_t>(&batch));
      ctx.temporal.prepared_skin = skin_index;

      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);
      renderer->begin_scene();
      auto tok = renderer->exchange_producer_view(cam.view);
      cc_mw3_re::testing::emit_prepared_batch_for_test(*renderer, draw, ctx);
      renderer->restore_producer_view(tok);
      renderer->end_scene();
      renderer->end_gameplay_world();
      renderer->end_drawn_frame(true);
      return cc_mw3_re::testing::temporal_inputs_readback(*renderer);
    };

    const std::size_t center_idx = std::size_t(kHeight / 2) * kWidth + std::size_t(kWidth / 2);
    // Frame 1: first spawn skinned model -> INVALID (no fabricated zero motion).
    const auto s1 = run_skinned_frame(0.f, 0.f, &img_a, 0);
    require(s1.validity[center_idx] == 0 && s1.motion[center_idx][0] == 0.f &&
                s1.motion[center_idx][1] == 0.f,
            "P3a first-spawn skinned GPU model was valid");

    // Frame 2: bone 0 moves (+1.5, +0.5, 0) while model_to_world & camera are static.
    const auto s2 = run_skinned_frame(1.5f, 0.5f, &img_a, 0);
    const float expected_dx = float(-1.5 * double(cam.view.projection.fx) / 20.0);
    const float expected_dy = float(-0.5 * double(cam.view.projection.fy) / 20.0);
    require(s2.validity[center_idx] == 255 &&
                std::abs(s2.motion[center_idx][0] - expected_dx) < 0.15f &&
                std::abs(s2.motion[center_idx][1] - expected_dy) < 0.15f,
            "P3a skinned GPU bone motion diverged from analytic displacement");

    // Frame 3: ISOLATED prepared_skin-only swap (0 -> 1, keeping same img_a).
    const auto s3 = run_skinned_frame(2.5f, 0.5f, &img_a, 1);
    require(s3.validity[center_idx] == 0,
            "P3a isolated prepared_skin index swap did not invalidate for one frame");

    // Frame 4: recovers with new skin index.
    const auto s4 = run_skinned_frame(3.5f, 0.5f, &img_a, 1);
    const float expected_dx4 = float(-1.0 * double(cam.view.projection.fx) / 20.0);
    require(s4.validity[center_idx] == 255 &&
                std::abs(s4.motion[center_idx][0] - expected_dx4) < 0.15f &&
                std::abs(s4.motion[center_idx][1]) < 0.15f,
            "P3a isolated prepared_skin index swap did not recover on the following frame");

    // Frame 5: ISOLATED prepared texture-only swap (img_a -> img_b, keeping same skin_index 1).
    const auto s5 = run_skinned_frame(2.5f, 0.5f, &img_b, 1);
    require(s5.validity[center_idx] == 0,
            "P3a isolated prepared texture swap did not invalidate for one frame");

    // Frame 6: recovers with new texture (+1.0 in X).
    const auto s6 = run_skinned_frame(1.5f, 0.5f, &img_b, 1);
    const float expected_dx6 = float(1.0 * double(cam.view.projection.fx) / 20.0);
    require(s6.validity[center_idx] == 255 &&
                std::abs(s6.motion[center_idx][0] - expected_dx6) < 0.15f &&
                std::abs(s6.motion[center_idx][1]) < 0.15f,
            "P3a isolated prepared texture swap did not recover on the following frame");
  }

  // Case "diagnostics": dev-only temporal dump diagnostics (#1199):
  // verifies per-view pixel ownership breakdown (static vs object vs no-owner),
  // producer path separation (cpu_tl vs native_gpu vs prepared_gpu_rigid vs
  // prepared_gpu_skinned), multi-flush accumulation within a frame, exact reset
  // across frames, and bounded per-node/model attribution without faking TL motion.
  if (want_case("diagnostics")) {
    mw34::temporal::ModelHistory diagnostic_history;
    mw34::temporal::ModelObjectKey diagnostic_key{};
    diagnostic_key.kind = 2;
    diagnostic_key.node = 3;
    diagnostic_key.node_life = 1;
    diagnostic_key.geometry_key = 1;
    diagnostic_key.model_ptr = 4;
    const std::array<float, 12> diagnostic_world{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    diagnostic_history.observe_and_lookup(diagnostic_key, diagnostic_world, {}, 0);
    diagnostic_history.commit(1, {true, false});
    ++diagnostic_key.skin_key;
    const auto *candidate =
        diagnostic_history.unique_previous_key_for_diagnostics(diagnostic_key);
    require(candidate && candidate->skin_key == 0 && diagnostic_history.pending_count() == 0,
            "P3a diagnostic key lookup missed a changed field or altered history");
    require(!diagnostic_history.observe_and_lookup(diagnostic_key, diagnostic_world, {}, 1),
            "P3a diagnostic candidate incorrectly authorized a pose");
    auto second_instance = diagnostic_key;
    ++second_instance.node_life;
    diagnostic_history.observe_and_lookup(second_instance, diagnostic_world, {}, 1);
    diagnostic_history.commit(2, {true, false});
    require(!diagnostic_history.unique_previous_key_for_diagnostics(diagnostic_key),
            "P3a diagnostic lookup guessed between multiple previous instances");

    // Live terrain exhausted the old cap before the mech was emitted. Shared
    // geometry must also retain separate instance and view attribution.
    mw34::temporal::TemporalFrameDiagnostics attribution{};
    using DiagPath = mw34::temporal::TemporalDrawPath;
    using DiagReason = mw34::temporal::TemporalKeyReason;
    for (unsigned i = 0; i < 256u; ++i)
      attribution.record(0, DiagPath::native_gpu, DiagReason::static_scenery,
                         1000u + i, 2000u + i, 3000u + i, "terrain");
    attribution.record(0, DiagPath::prepared_gpu_rigid, DiagReason::height,
                       7, 8, 9, "torso", 1, "mech_bushwacker.flt");
    attribution.record(0, DiagPath::prepared_gpu_rigid, DiagReason::height,
                       7, 18, 9, "torso", 1, "mech_bushwacker.flt");
    attribution.record(1, DiagPath::prepared_gpu_rigid, DiagReason::height,
                       7, 8, 9, "torso", 1, "mech_bushwacker.flt");
    require(attribution.groups.size() == 259u && attribution.dropped_groups == 0u,
            "P3a diagnostics lost late mech groups or merged distinct instances/views");
    unsigned mech_groups = 0;
    for (const auto &[key, entry] : attribution.groups)
      if (entry.source_asset == "mech_bushwacker.flt")
        ++mech_groups;
    require(mech_groups == 3u, "P3a diagnostics lost copied source asset labels");

    struct ScopedDiagDir {
      std::filesystem::path path;
      explicit ScopedDiagDir(std::filesystem::path p) : path(std::move(p)) {
        std::error_code ec;
        std::filesystem::create_directories(path, ec);
        require(!ec && std::filesystem::is_directory(path),
                "P3a diagnostics failed to create temp dump directory");
      }
      ~ScopedDiagDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
      }
    };
    ScopedDiagDir diag_dir(std::filesystem::temp_directory_path() /
                           ("mw3-temporal-diag-" + std::to_string(SDL_GetTicksNS()) + "-" +
                            (threaded_checks ? "rt" : "inline")));
    const std::string diag_dir_str = diag_dir.path.string();
    local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
    local_light_test_env("MW34_TEMPORAL_JITTER", "0");
    local_light_test_env("MW34_TEMPORAL_DUMP", "1,2,3");
    local_light_test_env("MW34_TEMPORAL_DUMP_DIR", diag_dir_str.c_str());

    sdlfe::CoreCriticalAssets assets{};
    assets.geometry = "partial";
    assets.lighting = "flat";
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->set_viewport(0, 0, kWidth, kHeight);

    zcls::Node player_node{};
    std::strcpy(reinterpret_cast<char *>(player_node.raw), "player_mech");
    zcls::Node nolife_node{};
    std::strcpy(reinterpret_cast<char *>(nolife_node.raw), "nolife_prop");

    platform::prepared::Batch rigid_batch{};
    rigid_batch.color = 0xffffffffu;
    rigid_batch.vertices = {
        {-3.f, 3.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f},
        {3.f, 3.f, 0.f, 0.f, 0.f, -1.f, 1.f, 0.f},
        {3.f, -3.f, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f},
    };
    platform::prepared::Batch skinned_batch = rigid_batch;
    skinned_batch.donor_indices = {0u, 0u, 0u};
    platform::prepared::Image diag_img{};
    diag_img.width = diag_img.height = 2;
    diag_img.pixels.assign(4, 0xffffu);

    const auto cam = temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    std::array<float, 12> w2c{};
    for (unsigned i = 0; i < 12; ++i)
      w2c[i] = std::bit_cast<float>(cam.inverse[i]);

    auto run_mixed_frame = [&](float x_offset, bool include_models) {
      renderer->begin_drawn_frame(42, 1);
      renderer->capture_drawn_camera(cam);
      renderer->begin_gameplay_world();
      renderer->clear(true, 0, 0, 0);

      // Flush 1: static TL terrain plane + non-static CPU/TL moving quad (top-left).
      renderer->begin_scene();
      draw_world_plane(*renderer, cam, 40.0, 0xff306090u, true);
      if (include_models) {
        auto tok = renderer->exchange_producer_view(cam.view);
        platform::DrawState tl_state{};
        tl_state.depth_write = true;
        tl_state.static_scenery = false;
        const platform::TLVertex tl_quad[4] = {
            {0.f, 0.f, 0.5f, 0.5f, 0xffff0000u, 0xff000000u, 0.f, 0.f},
            {24.f, 0.f, 0.5f, 0.5f, 0xffff0000u, 0xff000000u, 1.f, 0.f},
            {24.f, 24.f, 0.5f, 0.5f, 0xffff0000u, 0xff000000u, 1.f, 1.f},
            {0.f, 24.f, 0.5f, 0.5f, 0xffff0000u, 0xff000000u, 0.f, 1.f},
        };
        renderer->draw(platform::Primitive::kFan, tl_quad, 4, tl_state);
        renderer->restore_producer_view(tok);
      }
      renderer->end_scene();

      // Flush 2: native GPU (eligible + no_lifetime), prepared GPU rigid, prepared GPU skinned.
      if (include_models) {
        renderer->begin_scene();
        auto tok = renderer->exchange_producer_view(cam.view);
        const auto m2w = make_m2w({x_offset, 0.f, 20.f}, 0.f);
        const auto m2c = compose_m2c(m2w, cam);

        auto ctx_player = make_model_context(cam, m2w, m2c, w2c, player_node, 7001, 1, 1, 0x7001);
        ctx_player.temporal.node_name = player_node.name();
        require(renderer->submit_model_geometry(quad_a, ctx_player, {mat_solid}, no_fog) ==
                    cc::geometry::Submission::submitted,
                "P3a diagnostics native GPU submission failed");

        // Keep the intentionally invalid prop separate: an equal-depth replay
        // over the tracked quad would correctly erase its object ownership.
        const auto nolife_m2w = make_m2w({x_offset + 12.f, 0.f, 20.f}, 0.f);
        const auto nolife_m2c = compose_m2c(nolife_m2w, cam);
        auto ctx_nolife = make_model_context(cam, nolife_m2w, nolife_m2c, w2c, nolife_node,
                                             0, 0, 1, 0x7002);
        ctx_nolife.temporal.node_name = nolife_node.name();
        ctx_nolife.temporal.reject_reason =
            platform::ModelDrawContext::TemporalRejectReason::NoLifetime;
        require(renderer->submit_model_geometry(quad_a, ctx_nolife, {mat_solid}, no_fog) ==
                    cc::geometry::Submission::submitted,
                "P3a diagnostics no-lifetime native GPU submission failed");

        cc_mw3_re::PreparedBatchDraw pdraw_rigid{};
        pdraw_rigid.batch = &rigid_batch;
        pdraw_rigid.texture = &diag_img;
        pdraw_rigid.world = {1, 0, 0, x_offset, 0, 1, 0, 0, 0, 0, 1, 22, 0, 0, 0, 1};
        pdraw_rigid.camera = pdraw_rigid.world;
        pdraw_rigid.temporal_identity = {false, reinterpret_cast<std::uintptr_t>(&prepared_node),
                                         7002ULL, 0u};
        auto ctx_rigid = make_model_context(cam, m2w, m2c, w2c, prepared_node, 7002, 2, 1,
                                            reinterpret_cast<std::uintptr_t>(&rigid_batch));
        cc_mw3_re::testing::emit_prepared_batch_for_test(*renderer, pdraw_rigid, ctx_rigid);

        cc_mw3_re::PreparedBatchDraw pdraw_skinned = pdraw_rigid;
        pdraw_skinned.batch = &skinned_batch;
        mw34::skinning::Bone bone0{};
        bone0.world = {1.f, 0.f, 0.f, x_offset, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        bone0.normal = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        pdraw_skinned.donor_bones = {bone0};
        pdraw_skinned.temporal_identity = {false, reinterpret_cast<std::uintptr_t>(&prepared_node),
                                           7003ULL, 1u};
        auto ctx_skinned = make_model_context(cam, m2w, m2c, w2c, prepared_node, 7003, 3, 1,
                                              reinterpret_cast<std::uintptr_t>(&skinned_batch));
        cc_mw3_re::testing::emit_prepared_batch_for_test(*renderer, pdraw_skinned, ctx_skinned);

        renderer->restore_producer_view(tok);
        renderer->end_scene();
      }

      renderer->end_gameplay_world();
      renderer->end_drawn_frame(true);
      (void)renderer->camera_history_state();
    };

    run_mixed_frame(0.0f, true);  // Frame 1: first frame (no previous pose, invalid history)
    run_mixed_frame(1.0f, true);  // Frame 2: valid static + valid object + invalid CPU/TL
    // Capture Frame 2 readback before Frame 3 overwrites it: CPU/TL moving quad at (12, 12)
    // must remain invalid (never faked as valid motion).
    const auto rb2_diag = cc_mw3_re::testing::temporal_inputs_readback(*renderer);
    require(rb2_diag.validity[12u * kWidth + 12u] == 0u,
            "P3a diagnostics CPU/TL moving quad unexpectedly became valid");
    run_mixed_frame(1.0f, false); // Frame 3: single flush, static TL only (counters must reset)

    auto read_json = [&](std::uint64_t frame_num) {
      const auto p =
          diag_dir.path / ("temporal-" + std::to_string(frame_num) + "-main-validity.json");
      std::ifstream in(p, std::ios::binary);
      require(bool(in), "P3a diagnostics validity.json missing");
      return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    auto json_u64 = [](const std::string &json, const std::string &section,
                       const std::string &key) -> std::uint64_t {
      const std::size_t sec_pos =
          section.empty() ? 0u : json.find("\"" + section + "\":");
      require(sec_pos != std::string::npos, "P3a diagnostics missing JSON section");
      const std::string needle = "\"" + key + "\": ";
      const std::size_t pos = json.find(needle, sec_pos);
      require(pos != std::string::npos, "P3a diagnostics missing JSON key");
      const char *start = json.c_str() + pos + needle.size();
      char *end = nullptr;
      const unsigned long long val = std::strtoull(start, &end, 10);
      require(end != start, "P3a diagnostics malformed JSON integer");
      return std::uint64_t(val);
    };

    const std::string j1 = read_json(1);
    const std::string j2 = read_json(2);
    const std::string j3 = read_json(3);

    // Frame 1: multi-flush counts accumulated, GPU models rejected as no_previous_pose.
    require(json_u64(j1, "draw_diagnostics", "scene_flushes") == 2u,
            "P3a diagnostics frame 1 did not count both scene flushes");
    require(json_u64(j1, "reasons", "no_previous_pose") == 3u &&
                json_u64(j1, "reasons", "eligible_key") == 0u,
            "P3a diagnostics frame 1 did not record no_previous_pose for first-frame GPU models");
    require(json_u64(j1, "pixel_ownership", "valid_static") == 0u &&
                json_u64(j1, "pixel_ownership", "valid_object") == 0u &&
                json_u64(j1, "pixel_ownership", "invalid_history") > 0u,
            "P3a diagnostics frame 1 pixel ownership did not attribute invalid_history");

    // Frame 2: distinguishes valid_static vs valid_object vs invalid_no_owner (CPU/TL),
    // distinguishes CPU/TL from native_gpu / prepared_gpu_rigid / prepared_gpu_skinned,
    // and includes grouped node_name "player_mech".
    const std::uint64_t f2_valid_static = json_u64(j2, "pixel_ownership", "valid_static");
    const std::uint64_t f2_valid_object = json_u64(j2, "pixel_ownership", "valid_object");
    const std::uint64_t f2_inv_no_owner = json_u64(j2, "pixel_ownership", "invalid_no_owner");
    const std::uint64_t f2_inv_no_owner_zpos =
        json_u64(j2, "pixel_ownership", "invalid_no_owner_with_depth");
    const std::uint64_t f2_inv_other = json_u64(j2, "pixel_ownership", "invalid_other_view");
    const std::uint64_t f2_inv_unk = json_u64(j2, "pixel_ownership", "invalid_unknown_owner");
    const std::uint64_t f2_inv_hist = json_u64(j2, "pixel_ownership", "invalid_history");
    const std::uint64_t f2_inv_comp = json_u64(j2, "pixel_ownership", "invalid_computation");
    require(f2_valid_static > 0u && f2_valid_object > 0u && f2_inv_no_owner > 0u &&
                f2_inv_no_owner_zpos > 0u,
            "P3a diagnostics frame 2 did not distinguish static, object, and CPU/TL pixels");
    require(f2_valid_static + f2_valid_object + f2_inv_no_owner + f2_inv_other + f2_inv_unk +
                    f2_inv_hist + f2_inv_comp ==
                std::uint64_t(kWidth) * kHeight,
            "P3a diagnostics frame 2 pixel ownership buckets did not sum to total_pixels");
    require(json_u64(j2, "draw_diagnostics", "scene_flushes") == 2u &&
                json_u64(j2, "paths", "cpu_tl") == 2u &&
                json_u64(j2, "paths", "native_gpu") == 2u &&
                json_u64(j2, "paths", "prepared_gpu_rigid") == 1u &&
                json_u64(j2, "paths", "prepared_gpu_skinned") == 1u,
            "P3a diagnostics frame 2 path counters did not distinguish CPU/TL from GPU paths");
    require(json_u64(j2, "reasons", "eligible_key") == 3u &&
                json_u64(j2, "reasons", "static") == 1u &&
                json_u64(j2, "reasons", "no_lifetime") == 2u,
            "P3a diagnostics frame 2 reason counters mismatch");
    require(j2.find("\"node_name\": \"player_mech\"") != std::string::npos &&
                j2.find("\"node_name\": \"nolife_prop\"") != std::string::npos,
            "P3a diagnostics frame 2 missing grouped node_name attribution");

    // Frame 3: single flush, static TL only -> counters must reset cleanly across frames.
    require(json_u64(j3, "draw_diagnostics", "scene_flushes") == 1u &&
                json_u64(j3, "paths", "cpu_tl") == 1u &&
                json_u64(j3, "paths", "native_gpu") == 0u &&
                json_u64(j3, "paths", "prepared_gpu_rigid") == 0u &&
                json_u64(j3, "paths", "prepared_gpu_skinned") == 0u &&
                json_u64(j3, "reasons", "eligible_key") == 0u &&
                json_u64(j3, "reasons", "static") == 1u &&
                json_u64(j3, "pixel_ownership", "valid_object") == 0u &&
                json_u64(j3, "pixel_ownership", "valid_static") > 0u,
            "P3a diagnostics frame 3 did not reset counters cleanly across frames");

    local_light_test_env("MW34_TEMPORAL_DUMP", nullptr);
    local_light_test_env("MW34_TEMPORAL_DUMP_DIR", nullptr);
  }

  // Case "pom": Honest rigid POM temporal object motion (#1199).
  // Current production POM (sun_scene.frag / parallax_material.glsl) only
  // displaces UVs and never writes gl_FragDepth, so rigid POM shares exact
  // geometric depth and prevModel * inverse(currModel) * currWorld motion.
  if (want_case("pom")) {
    auto to_row_major_3x4 = [](const std::array<float, 12> &g) -> std::array<float, 12> {
      return {g[0], g[3], g[6], g[9], g[1], g[4], g[7], g[10], g[2], g[5], g[8], g[11]};
    };
    auto to_prepared_mat = [](const std::array<float, 12> &g) -> platform::prepared::Matrix {
      return {g[0], g[3], g[6], g[9], g[1], g[4], g[7], g[10],
              g[2], g[5], g[8], g[11], 0.0, 0.0,  0.0,  1.0};
    };

    // Shared authored 32x32 albedo, non-flat normal map, and ramp_u height map
    // (nonzero amplitude, nontrivial height, normal lighting; no mocks).
    std::vector<std::uint16_t> pom_albedo_px(32u * 32u);
    std::vector<std::uint32_t> pom_normal_px(32u * 32u);
    for (unsigned y = 0; y < 32u; ++y)
      for (unsigned x = 0; x < 32u; ++x) {
        pom_albedo_px[y * 32u + x] = std::uint16_t((x << 11) | ((y * 2u) << 5) | (31u - x));
        pom_normal_px[y * 32u + x] =
            (96u + 2u * x) | ((96u + 2u * y) << 8) | (240u << 16) | 0xff000000u;
      }
    mw34::materials::SurfaceMaterialRecord pom_mat{};
    pom_mat.height_image = 0u;
    pom_mat.height_amplitude = 0.25f;
    pom_mat.height_reference = 0.5f;
    pom_mat.uv_scale = {1.f, 1.f};
    pom_mat.uv_offset = {0.f, 0.f};
    pom_mat.address_mode_u = pom_mat.address_mode_v = mw34::materials::surface_address_wrap;
    pom_mat.atlas_rect = {0.f, 0.f, 1.f, 1.f};
    auto pom_budget = std::make_shared<mw34::materials::SurfaceDecodedBudget>();

    const auto cam_static =
        temporal_camera_fixture(0, {0.f, 0.f, 0.f}, 0.f, kWidth, kHeight, main_rect);
    std::array<float, 12> w2c_static{};
    for (unsigned i = 0; i < 12; ++i)
      w2c_static[i] = std::bit_cast<float>(cam_static.inverse[i]);

    const auto pose1 = make_m2w({0.f, 0.f, 20.f}, 0.0f);
    const auto pose2 = make_m2w({1.2f, -0.6f, 20.f}, 0.35f);
    const auto pose3 = make_m2w({2.2f, -0.2f, 21.0f}, 0.50f);
    const std::size_t center_idx = std::size_t(kHeight / 2) * kWidth + std::size_t(kWidth / 2);
    const unsigned px_left = unsigned(kWidth / 2 - 8);
    const unsigned px_right = unsigned(kWidth / 2 + 8);
    const unsigned py_mid = unsigned(kHeight / 2);

    // 1. Direct Renderer (Route::native style) production POM vs non-POM reference:
    // warm camera, first-spawn invalid, moving+rotating < 0.01px analytic oracle,
    // colour differs (real POM shading), exact depth equality across covered footprint,
    // occlusion & draw order / equal-depth ties, ambiguity, and skinned POM rejection.
    {
      auto quad_geom = std::make_shared<mw34::vkscene::ModelGeometry>();
      quad_geom->key = 0x503a9001ULL;
      quad_geom->vertices = quad_a->vertices;
      quad_geom->indices = quad_a->indices;
      quad_geom->hash = mw34::materials::normal_hash(
          quad_geom->vertices.data(), quad_geom->vertices.size() * sizeof(mw34::vkscene::ModelVertex));
      quad_geom->source = quad_a;

      auto skinned_geom = std::make_shared<mw34::vkscene::ModelGeometry>(*quad_geom);
      skinned_geom->key = 0x503a9002ULL;
      skinned_geom->bone_indices = {0u, 0u, 0u, 0u};

      const auto pom_binding = pom_checks::binding(
          quad_geom->vertices, pom_albedo_px, pom_normal_px, pom_checks::Height::ramp_u,
          pom_mat, pom_budget, false);

      mw34::sun::Settings pom_lighting{};
      pom_lighting.enabled = pom_lighting.normals = true;
      cc_mw3_re::RendererBridgeConfig pom_cfg{};
      pom_cfg.temporal_inputs = true;
      pom_cfg.temporal_jitter = true;
      pom_cfg.parallax_materials = true;
      pom_cfg.parallax_quality = 2;

      mw34::vkscene::Renderer pom_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                           {1, 1, 1, false}, true, pom_lighting, true, pom_cfg);
      mw34::vkscene::Renderer ref_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                           {1, 1, 1, false}, true, pom_lighting, true, pom_cfg);
      mw34::temporal::DrawnFrame pom_frame, ref_frame;

      mw34::vkscene::Clear full_clear{};
      full_clear.flags = 3;
      full_clear.color[3] = 1.f;
      full_clear.rects.push_back({{0, 0}, {kWidth, kHeight}});

      auto make_base_scene = [&](bool with_clear = true) {
        mw34::vkscene::Scene s{};
        s.width = kWidth;
        s.height = kHeight;
        s.has_depth = true;
        s.world_eye = {0.f, 0.f, 0.f};
        s.world_eye_valid = true;
        s.pom_diagnostic_mode = 0;
        s.pom_raw_readback = false;
        s.textures.push_back({1, 1, 32, 32, mw34::vkscene::TexFormat::rgb565, pom_albedo_px, {}});
        s.textures.push_back({2, 2, 32, 32, mw34::vkscene::TexFormat::rgba8888, {}, pom_normal_px});
        if (with_clear) {
          s.clears.push_back(full_clear);
          s.order.push_back({true, 0});
        }
        return s;
      };

      auto make_object_key = [&](std::uint64_t life, std::uint64_t geom_key,
                                 std::uint64_t geom_hash) {
        mw34::temporal::ModelObjectKey key{};
        key.view_role = 0u;
        key.kind = 1u;
        key.node = reinterpret_cast<std::uintptr_t>(&native_node);
        key.node_life = life;
        key.node_serial = 1u;
        key.source_revision = 1u;
        key.load_epoch = 1u;
        key.geometry_key = geom_key;
        key.geometry_hash = geom_hash;
        key.model_ptr = 0x503a9001u;
        key.sub_index = 0u;
        return key;
      };

      auto make_gpu_draw = [&](const std::array<float, 12> &m2w, bool with_pom,
                               const std::shared_ptr<mw34::vkscene::ModelGeometry> &geom,
                               const mw34::temporal::ModelObjectKey &key,
                               const std::shared_ptr<const mw34::skinning::Palette> &skin = {}) {
        const auto m2c = compose_m2c(m2w, cam_static);
        auto inst = std::make_shared<mw34::vkscene::ModelInstance>();
        inst->geometry = geom;
        inst->source = quad_a;
        inst->gpu_vertices = true;
        inst->sun_eligible = true;
        inst->camera = to_row_major_3x4(m2c);
        inst->sun_world = to_row_major_3x4(m2w);
        inst->world_to_camera = to_row_major_3x4(w2c_static);
        inst->has_world_to_camera = true;
        inst->sun_normal = {m2w[0], m2w[3], m2w[6], 0.f, m2w[1], m2w[4],
                            m2w[7], 0.f,    m2w[2], m2w[5], m2w[8], 0.f};
        inst->projection = {cam_static.view.projection.near_z,
                            cam_static.view.projection.fx_near,
                            cam_static.view.projection.fy_near,
                            cam_static.view.projection.cx - 0.5f,
                            cam_static.view.projection.cy - 0.5f,
                            cam_static.view.projection.far_z};
        inst->color = 0xffffffffu;
        inst->geometry_near = cam_static.view.projection.near_z;
        inst->temporal_identity = std::make_shared<mw34::temporal::ModelObjectKey>(key);
        inst->skin = skin;

        mw34::vkscene::Draw d{};
        d.count = 6;
        d.first = 0;
        d.texture = 0;
        d.normal_texture = 1;
        d.sampler = 3u | (1u << 4) | (1u << 8);
        d.key = {0, 5, 6, 1, 7, 1, 1, 0};
        d.scissor = {{0, 0}, {kWidth, kHeight}};
        d.push.target[0] = float(kWidth);
        d.push.target[1] = float(kHeight);
        d.push.mode[0] = 2u | 4u;
        d.push.mode[1] = 4u | (2u << 8);
        d.push.mode[2] = 2u;
        d.push.mode[3] = 0x80000000u;
        d.surface_eye = {0.f, 0.f, 0.f, 1.f};
        d.model = std::move(inst);
        if (with_pom)
          d.height_binding = pom_binding;
        d.producer_view = cam_static.view;
        return d;
      };

      auto step_scenes = [&](mw34::vkscene::Renderer &r, mw34::temporal::DrawnFrame &f,
                             std::initializer_list<mw34::vkscene::Scene *> scenes) {
        f.begin(42, 1);
        f.observe(cam_static);
        r.begin_gameplay_world(true);
        for (auto *s : scenes)
          r.render(*s, false, false);
        r.end_gameplay_world();
        r.complete_drawn_camera_frame(f.prepare());
        f.commit();
      };
      auto step_scene = [&](mw34::vkscene::Renderer &r, mw34::temporal::DrawnFrame &f,
                            mw34::vkscene::Scene &s) {
        step_scenes(r, f, {&s});
      };

      auto add_static_tl_rect = [&](mw34::vkscene::Scene &s, float x0, float y0, float x1,
                                    float y1, float sz) {
        const platform::TLVertex q[6]{
            {x0, y0, sz, sz, 0xff208040u, 0xff000000u, 0.f, 0.f},
            {x1, y0, sz, sz, 0xff208040u, 0xff000000u, 1.f, 0.f},
            {x1, y1, sz, sz, 0xff208040u, 0xff000000u, 1.f, 1.f},
            {x0, y0, sz, sz, 0xff208040u, 0xff000000u, 0.f, 0.f},
            {x1, y1, sz, sz, 0xff208040u, 0xff000000u, 1.f, 1.f},
            {x0, y1, sz, sz, 0xff208040u, 0xff000000u, 0.f, 1.f},
        };
        s.vertices.resize(sizeof(q));
        std::memcpy(s.vertices.data(), q, sizeof(q));
        mw34::vkscene::Draw td{};
        td.first = 0;
        td.count = 6;
        td.texture = -1;
        td.key = {0, 5, 6, 1, 7, 1, 1, 0};
        td.scissor = {{0, 0}, {kWidth, kHeight}};
        td.push.target[0] = float(kWidth);
        td.push.target[1] = float(kHeight);
        td.producer_view = cam_static.view;
        td.static_scenery = true;
        const unsigned idx = unsigned(s.draws.size());
        s.draws.push_back(td);
        s.order.push_back({false, idx});
      };

      const auto key_rigid = make_object_key(9001u, quad_geom->key, quad_geom->hash);

      // Warm camera for 2 frames without the model so camera pair is valid.
      for (unsigned w = 0; w < 2; ++w) {
        auto empty_p = make_base_scene();
        auto empty_r = make_base_scene();
        step_scene(pom_renderer, pom_frame, empty_p);
        step_scene(ref_renderer, ref_frame, empty_r);
      }
      require(pom_renderer.camera_history.pairs().begin()->second.valid() &&
                  ref_renderer.camera_history.pairs().begin()->second.valid(),
              "P3a POM warm camera fixture did not establish valid camera pair");

      // Frame 3: first spawn of rigid POM under warm camera -> MUST be INVALID.
      {
        auto sp = make_base_scene();
        sp.draws.push_back(make_gpu_draw(pose1, true, quad_geom, key_rigid));
        sp.order.push_back({false, 0});
        auto sr = make_base_scene();
        sr.draws.push_back(make_gpu_draw(pose1, false, quad_geom, key_rigid));
        sr.order.push_back({false, 0});
        step_scene(pom_renderer, pom_frame, sp);
        step_scene(ref_renderer, ref_frame, sr);
        const auto rb_p1 = pom_renderer.temporal_inputs_readback_for_test();
        require(pom_renderer.height_uploads > 0 && ref_renderer.height_uploads == 0,
                "P3a POM first spawn did not execute production height upload");
        require(rb_p1.validity[center_idx] == 0 && rb_p1.motion[center_idx][0] == 0.f &&
                    rb_p1.motion[center_idx][1] == 0.f,
                "P3a rigid POM first spawn under warm camera was valid or nonzero");
      }

      // Frame 4: moving + rotating rigid POM -> analytic oracle < 0.01px,
      // colour differs from non-POM, final depth bit-identical across covered footprint.
      {
        auto sp = make_base_scene();
        sp.draws.push_back(make_gpu_draw(pose2, true, quad_geom, key_rigid));
        sp.order.push_back({false, 0});
        auto sr = make_base_scene();
        sr.draws.push_back(make_gpu_draw(pose2, false, quad_geom, key_rigid));
        sr.order.push_back({false, 0});
        step_scene(pom_renderer, pom_frame, sp);
        step_scene(ref_renderer, ref_frame, sr);

        mw34::vkscene::Scene fetch_p{}, fetch_r{};
        fetch_p.width = fetch_r.width = kWidth;
        fetch_p.height = fetch_r.height = kHeight;
        fetch_p.color.resize(std::size_t(kWidth) * kHeight);
        fetch_p.depth.resize(std::size_t(kWidth) * kHeight);
        fetch_r.color.resize(std::size_t(kWidth) * kHeight);
        fetch_r.depth.resize(std::size_t(kWidth) * kHeight);
        pom_renderer.fetch_resident(fetch_p);
        ref_renderer.fetch_resident(fetch_r);
        require(fetch_p.color != fetch_r.color,
                "P3a rigid POM produced identical colour to non-POM reference (POM did not shade)");

        const auto rb_p2 = pom_renderer.temporal_inputs_readback_for_test();
        const auto rb_r2 = ref_renderer.temporal_inputs_readback_for_test();
        require(rb_p2.depth == rb_r2.depth,
                "P3a rigid POM final colour depth diverged from non-POM geometric depth");
        unsigned covered = 0;
        for (float z : rb_p2.depth)
          covered += (z > 0.f) ? 1u : 0u;
        require(covered > 50u, "P3a rigid POM covered footprint unexpectedly empty");

        const auto jit = pom_renderer.camera_history.pairs().begin()->second.current->jitter;
        for (const auto [px, py] : {std::pair{px_left, py_mid},
                                    std::pair{unsigned(kWidth / 2), unsigned(kHeight / 2)},
                                    std::pair{px_right, py_mid}}) {
          const auto oracle = moving_quad_oracle(cam_static, pose1, cam_static, pose2, px, py,
                                                 kWidth, kHeight, jit);
          require(oracle.valid, "P3a rigid POM analytic oracle invalid");
          const std::size_t idx = std::size_t(py) * kWidth + px;
          require(rb_p2.validity[idx] == 255 && rb_r2.validity[idx] == 255 &&
                      rb_p2.owner_mask[idx] == 64 && rb_r2.owner_mask[idx] == 64,
                  "P3a rigid POM or reference pixel was invalid or lacked object ownership");
          require(std::abs(rb_p2.motion[idx][0] - float(oracle.expected_dx)) < 0.01f &&
                      std::abs(rb_p2.motion[idx][1] - float(oracle.expected_dy)) < 0.01f &&
                      std::abs(rb_r2.motion[idx][0] - float(oracle.expected_dx)) < 0.01f &&
                      std::abs(rb_r2.motion[idx][1] - float(oracle.expected_dy)) < 0.01f,
                  "P3a rigid POM motion diverged from independent double oracle (> 0.01px)");
        }
        const auto mv_l = rb_p2.motion[std::size_t(py_mid) * kWidth + px_left];
        const auto mv_r = rb_p2.motion[std::size_t(py_mid) * kWidth + px_right];
        require(std::abs(mv_l[0] - mv_r[0]) > 0.35f,
                "P3a rotating rigid POM motion did not vary across pixels");
      }

      // 2. Occlusion & draw ordering / equal-depth ties:
      // POM behind an opaque static foreground never owns occluded pixels in either
      // draw order; equal-depth ties follow GREATEREQUAL (later draw wins).
      {
        // Both draw orderings: static foreground (depth 0.25) occluding right half of
        // rigid POM (at z=20, depth ~0.05).
        const auto occ_pose_prev = pose2;
        const auto occ_pose_curr = pose1;
        for (bool static_first : {true, false}) {
          // Seed previous pose cleanly so POM has valid object motion on the test frame.
          auto seed = make_base_scene();
          seed.draws.push_back(make_gpu_draw(occ_pose_prev, true, quad_geom, key_rigid));
          seed.order.push_back({false, 0});
          step_scene(pom_renderer, pom_frame, seed);

          auto occ = make_base_scene();
          if (static_first) {
            add_static_tl_rect(occ, float(kWidth / 2), 0.f, float(kWidth), float(kHeight), 0.25f);
            const unsigned idx = unsigned(occ.draws.size());
            occ.draws.push_back(make_gpu_draw(occ_pose_curr, true, quad_geom, key_rigid));
            occ.order.push_back({false, idx});
          } else {
            const unsigned idx = unsigned(occ.draws.size());
            occ.draws.push_back(make_gpu_draw(occ_pose_curr, true, quad_geom, key_rigid));
            occ.order.push_back({false, idx});
            add_static_tl_rect(occ, float(kWidth / 2), 0.f, float(kWidth), float(kHeight), 0.25f);
          }
          step_scene(pom_renderer, pom_frame, occ);
          const auto rb_occ = pom_renderer.temporal_inputs_readback_for_test();
          const std::size_t occluded_idx = std::size_t(py_mid) * kWidth + px_right;
          const std::size_t visible_idx = std::size_t(py_mid) * kWidth + px_left;
          require(rb_occ.validity[occluded_idx] == 255 && rb_occ.owner_mask[occluded_idx] == 128 &&
                      rb_occ.depth[occluded_idx] == 0.25f &&
                      std::abs(rb_occ.motion[occluded_idx][0]) < 1e-4f &&
                      std::abs(rb_occ.motion[occluded_idx][1]) < 1e-4f,
                  "P3a occluded rigid POM disturbed foreground static ownership or motion");
          const auto jit_occ = pom_renderer.camera_history.pairs().begin()->second.current->jitter;
          const auto o_vis = moving_quad_oracle(cam_static, occ_pose_prev, cam_static,
                                                occ_pose_curr, px_left, py_mid, kWidth, kHeight,
                                                jit_occ);
          require(o_vis.valid && rb_occ.validity[visible_idx] == 255 &&
                      rb_occ.owner_mask[visible_idx] == 64 &&
                      std::abs(rb_occ.motion[visible_idx][0] - float(o_vis.expected_dx)) < 0.01f &&
                      std::abs(rb_occ.motion[visible_idx][1] - float(o_vis.expected_dy)) < 0.01f,
                  "P3a unoccluded rigid POM lost object motion alongside static foreground");
        }

        // Equal-depth ties at z = 20 (depth = 0.05f, GREATEREQUAL): later draw wins.
        const auto tie_prev = make_m2w({-1.0f, 0.f, 20.f}, 0.f);
        const auto tie_curr = make_m2w({0.f, 0.f, 20.f}, 0.f);
        for (bool pom_second : {true, false}) {
          auto seed = make_base_scene();
          seed.draws.push_back(make_gpu_draw(tie_prev, true, quad_geom, key_rigid));
          seed.order.push_back({false, 0});
          step_scene(pom_renderer, pom_frame, seed);

          auto tie = make_base_scene();
          if (pom_second) {
            add_static_tl_rect(tie, 0.f, 0.f, float(kWidth), float(kHeight), 0.05f);
            const unsigned idx = unsigned(tie.draws.size());
            tie.draws.push_back(make_gpu_draw(tie_curr, true, quad_geom, key_rigid));
            tie.order.push_back({false, idx});
          } else {
            const unsigned idx = unsigned(tie.draws.size());
            tie.draws.push_back(make_gpu_draw(tie_curr, true, quad_geom, key_rigid));
            tie.order.push_back({false, idx});
            add_static_tl_rect(tie, 0.f, 0.f, float(kWidth), float(kHeight), 0.05f);
          }
          step_scene(pom_renderer, pom_frame, tie);
          const auto rb_tie = pom_renderer.temporal_inputs_readback_for_test();
          if (pom_second) {
            require(rb_tie.validity[center_idx] == 255 && rb_tie.owner_mask[center_idx] == 64 &&
                        std::abs(rb_tie.motion[center_idx][0]) > 1.0f,
                    "P3a equal-depth tie with POM drawn second did not give ownership to POM");
          } else {
            require(rb_tie.validity[center_idx] == 255 && rb_tie.owner_mask[center_idx] == 128 &&
                        std::abs(rb_tie.motion[center_idx][0]) < 1e-4f &&
                        std::abs(rb_tie.motion[center_idx][1]) < 1e-4f,
                    "P3a equal-depth tie with static drawn second did not give ownership to static");
          }
        }
      }

      // 3a. Ambiguous same key with different poses in one drawn frame:
      // table covering rigid POM, non-POM rigid, and non-POM skinned models across
      // near (z=19), far/occluded (z=21), and disjoint (scissored strip) conflicts
      // in both single-scene and separate-scene flushes, with unrelated static and
      // moving-object positive controls proving only the affected object ID is
      // rejected (no blanket view invalidation). For far/occluded and disjoint
      // conflicts, draw1 retains owner=64 at center_idx so rejection genuinely
      // proves temporal_motion.comp consulted objectValid[]. Followed by invalid
      // next frame and clean recovery.
      auto make_palette = [](float tx) {
        auto pal = std::make_shared<mw34::skinning::Palette>();
        mw34::skinning::Bone b{};
        b.world = {1.f, 0.f, 0.f, tx, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        b.normal = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        pal->current = {b};
        pal->previous = {b};
        return pal;
      };
      {
        enum class ConflictPlacement { near_overlap, far_occluded, disjoint_strip };
        struct AmbiguityCase {
          const char *name;
          bool with_pom;
          bool skinned;
          ConflictPlacement placement;
          bool separate_flushes;
        };
        constexpr std::array<AmbiguityCase, 18> kAmbiguityCases{{
            {"rigid-pom-same-scene-near", true, false, ConflictPlacement::near_overlap, false},
            {"rigid-pom-same-scene-far", true, false, ConflictPlacement::far_occluded, false},
            {"rigid-pom-same-scene-disjoint", true, false, ConflictPlacement::disjoint_strip, false},
            {"rigid-pom-sep-flush-near", true, false, ConflictPlacement::near_overlap, true},
            {"rigid-pom-sep-flush-far", true, false, ConflictPlacement::far_occluded, true},
            {"rigid-pom-sep-flush-disjoint", true, false, ConflictPlacement::disjoint_strip, true},
            {"rigid-nonpom-same-scene-near", false, false, ConflictPlacement::near_overlap, false},
            {"rigid-nonpom-same-scene-far", false, false, ConflictPlacement::far_occluded, false},
            {"rigid-nonpom-same-scene-disjoint", false, false, ConflictPlacement::disjoint_strip, false},
            {"rigid-nonpom-sep-flush-near", false, false, ConflictPlacement::near_overlap, true},
            {"rigid-nonpom-sep-flush-far", false, false, ConflictPlacement::far_occluded, true},
            {"rigid-nonpom-sep-flush-disjoint", false, false, ConflictPlacement::disjoint_strip, true},
            {"skinned-nonpom-same-scene-near", false, true, ConflictPlacement::near_overlap, false},
            {"skinned-nonpom-same-scene-far", false, true, ConflictPlacement::far_occluded, false},
            {"skinned-nonpom-same-scene-disjoint", false, true, ConflictPlacement::disjoint_strip, false},
            {"skinned-nonpom-sep-flush-near", false, true, ConflictPlacement::near_overlap, true},
            {"skinned-nonpom-sep-flush-far", false, true, ConflictPlacement::far_occluded, true},
            {"skinned-nonpom-sep-flush-disjoint", false, true, ConflictPlacement::disjoint_strip, true},
        }};
        const auto key_obj_ctrl = make_object_key(9004u, quad_geom->key, quad_geom->hash);
        const auto ctrl_pose_prev = make_m2w({-1.0f, 0.f, 18.0f}, 0.f);
        const auto ctrl_pose_curr = make_m2w({0.0f, 0.f, 18.0f}, 0.f);
        const VkRect2D ctrl_scissor{{int32_t(px_right - 4), 0}, {12u, kHeight}};
        const VkRect2D disjoint_scissor{{0, 0}, {12u, 12u}};
        const std::size_t static_ctrl_idx = std::size_t(py_mid) * kWidth + px_left;
        const std::size_t obj_ctrl_idx = std::size_t(py_mid) * kWidth + px_right;

        for (std::size_t ci = 0; ci < kAmbiguityCases.size(); ++ci) {
          const auto &tc = kAmbiguityCases[ci];
          const auto &geom = tc.skinned ? skinned_geom : quad_geom;
          const auto key_case =
              make_object_key(9100u + std::uint64_t(ci), geom->key, geom->hash);
          const std::shared_ptr<const mw34::skinning::Palette> pal_seed =
              tc.skinned ? make_palette(0.f) : std::shared_ptr<const mw34::skinning::Palette>{};
          const std::shared_ptr<const mw34::skinning::Palette> pal_curr =
              tc.skinned ? make_palette(0.5f) : std::shared_ptr<const mw34::skinning::Palette>{};
          const std::shared_ptr<const mw34::skinning::Palette> pal_ambig =
              tc.skinned ? make_palette(1.5f) : std::shared_ptr<const mw34::skinning::Palette>{};
          const std::shared_ptr<const mw34::skinning::Palette> pal_after =
              tc.skinned ? make_palette(0.25f) : std::shared_ptr<const mw34::skinning::Palette>{};
          const std::shared_ptr<const mw34::skinning::Palette> pal_rec =
              tc.skinned ? make_palette(0.75f) : std::shared_ptr<const mw34::skinning::Palette>{};

          auto seed = make_base_scene();
          seed.draws.push_back(make_gpu_draw(pose1, tc.with_pom, geom, key_case, pal_seed));
          seed.order.push_back({false, 0});
          auto ctrl_seed = make_gpu_draw(ctrl_pose_prev, tc.with_pom, quad_geom, key_obj_ctrl);
          ctrl_seed.scissor = ctrl_scissor;
          seed.draws.push_back(std::move(ctrl_seed));
          seed.order.push_back({false, 1});
          step_scene(pom_renderer, pom_frame, seed);

          const float conflict_z =
              tc.placement == ConflictPlacement::near_overlap ? 19.0f
              : tc.placement == ConflictPlacement::far_occluded ? 21.0f
                                                                : 20.0f;
          const auto pose_ambig = make_m2w({1.2f, -0.6f, conflict_z}, 0.0f);
          auto make_conflict_draw = [&] {
            auto d = make_gpu_draw(pose_ambig, tc.with_pom, geom, key_case, pal_ambig);
            if (tc.placement == ConflictPlacement::disjoint_strip)
              d.scissor = disjoint_scissor;
            return d;
          };

          auto ambig1 = make_base_scene();
          add_static_tl_rect(ambig1, 0.f, 0.f, float(px_left + 4), float(kHeight), 0.25f);
          {
            const unsigned idx = unsigned(ambig1.draws.size());
            ambig1.draws.push_back(make_gpu_draw(pose1, tc.with_pom, geom, key_case, pal_curr));
            ambig1.order.push_back({false, idx});
          }
          {
            const unsigned idx = unsigned(ambig1.draws.size());
            auto ctrl_curr = make_gpu_draw(ctrl_pose_curr, tc.with_pom, quad_geom, key_obj_ctrl);
            ctrl_curr.scissor = ctrl_scissor;
            ambig1.draws.push_back(std::move(ctrl_curr));
            ambig1.order.push_back({false, idx});
          }
          if (!tc.separate_flushes) {
            const unsigned idx = unsigned(ambig1.draws.size());
            ambig1.draws.push_back(make_conflict_draw());
            ambig1.order.push_back({false, idx});
            step_scene(pom_renderer, pom_frame, ambig1);
          } else {
            auto ambig2 = make_base_scene(/*with_clear=*/false);
            ambig2.draws.push_back(make_conflict_draw());
            ambig2.order.push_back({false, 0});
            step_scenes(pom_renderer, pom_frame, {&ambig1, &ambig2});
          }

          const auto rb_ambig = pom_renderer.temporal_inputs_readback_for_test();
          if (tc.placement != ConflictPlacement::near_overlap) {
            require(rb_ambig.owner_mask[center_idx] == 64,
                    (std::string("P3a ambiguity fixture draw1 owner=64 did not survive occlusion/disjoint: ") +
                     tc.name)
                        .c_str());
          }
          require(rb_ambig.validity[center_idx] == 0 && rb_ambig.motion[center_idx][0] == 0.f &&
                      rb_ambig.motion[center_idx][1] == 0.f,
                  (std::string("P3a ambiguous same-key differing-pose frame remained valid: ") +
                   tc.name)
                      .c_str());
          require(rb_ambig.validity[static_ctrl_idx] == 255 &&
                      rb_ambig.owner_mask[static_ctrl_idx] == 128 &&
                      rb_ambig.depth[static_ctrl_idx] == 0.25f &&
                      std::abs(rb_ambig.motion[static_ctrl_idx][0]) < 1e-4f &&
                      std::abs(rb_ambig.motion[static_ctrl_idx][1]) < 1e-4f,
                  (std::string("P3a object ambiguity invalidated unrelated static foreground: ") +
                   tc.name)
                      .c_str());
          require(rb_ambig.validity[obj_ctrl_idx] == 255 &&
                      rb_ambig.owner_mask[obj_ctrl_idx] == 64 &&
                      std::abs(rb_ambig.motion[obj_ctrl_idx][0]) > 1.0f,
                  (std::string("P3a object ambiguity invalidated unrelated moving object control: ") +
                   tc.name)
                      .c_str());

          auto after_ambig = make_base_scene();
          after_ambig.draws.push_back(
              make_gpu_draw(pose3, tc.with_pom, geom, key_case, pal_after));
          after_ambig.order.push_back({false, 0});
          step_scene(pom_renderer, pom_frame, after_ambig);
          const auto rb_after = pom_renderer.temporal_inputs_readback_for_test();
          require(
              rb_after.validity[center_idx] == 0 && rb_after.motion[center_idx][0] == 0.f &&
                  rb_after.motion[center_idx][1] == 0.f,
              (std::string("P3a frame immediately following ambiguous frame remained valid: ") +
               tc.name)
                  .c_str());

          auto recover = make_base_scene();
          recover.draws.push_back(make_gpu_draw(pose2, tc.with_pom, geom, key_case, pal_rec));
          recover.order.push_back({false, 0});
          step_scene(pom_renderer, pom_frame, recover);
          const auto rb_rec = pom_renderer.temporal_inputs_readback_for_test();
          require(rb_rec.validity[center_idx] == 255 && rb_rec.owner_mask[center_idx] == 64,
                  (std::string("P3a moving model did not recover after post-ambiguity re-seed: ") +
                   tc.name)
                      .c_str());
        }
      }

      // 3b. Skinned POM invalid even with manually supplied temporal_identity
      // (tests temporal_stage.inc gate directly; non-POM skinned control valid).
      {
        const auto key_skinned_pom =
            make_object_key(9002u, skinned_geom->key, skinned_geom->hash);
        const auto key_skinned_ctrl =
            make_object_key(9003u, skinned_geom->key, skinned_geom->hash);
        for (float tx : {0.f, 1.0f}) {
          auto sp = make_base_scene();
          sp.draws.push_back(
              make_gpu_draw(pose1, true, skinned_geom, key_skinned_pom, make_palette(tx)));
          sp.order.push_back({false, 0});
          step_scene(pom_renderer, pom_frame, sp);
        }
        const auto rb_spom = pom_renderer.temporal_inputs_readback_for_test();
        require(rb_spom.validity[center_idx] == 0 && rb_spom.motion[center_idx][0] == 0.f &&
                    rb_spom.motion[center_idx][1] == 0.f,
                "P3a skinned POM with manually supplied temporal_identity was admitted");

        for (float tx : {0.f, 1.0f}) {
          auto sc = make_base_scene();
          sc.draws.push_back(
              make_gpu_draw(pose1, false, skinned_geom, key_skinned_ctrl, make_palette(tx)));
          sc.order.push_back({false, 0});
          step_scene(pom_renderer, pom_frame, sc);
        }
        const auto rb_sctrl = pom_renderer.temporal_inputs_readback_for_test();
        require(rb_sctrl.validity[center_idx] == 255 && rb_sctrl.owner_mask[center_idx] == 64,
                "P3a non-POM skinned positive control lost temporal eligibility");
      }

      // 3c. Unlit gpu_vertices draws (sun_eligible = false, no temporal_identity)
      // in replay_temporal_draws(): must bind a compatible set 1 via
      // temporal_model_vert_ without Vulkan validation errors when following an
      // object-motion draw in the same pass, with an only-object control.
      {
        const auto key_unlit_obj = make_object_key(9020u, quad_geom->key, quad_geom->hash);
        const VkRect2D left_half{{0, 0}, {kWidth / 2, kHeight}};
        const VkRect2D right_half{{int32_t(kWidth / 2), 0}, {kWidth / 2, kHeight}};
        const std::size_t left_idx = std::size_t(py_mid) * kWidth + px_left;
        const std::size_t right_idx = std::size_t(py_mid) * kWidth + px_right;

        auto make_unlit_gpu_draw = [&](const std::array<float, 12> &m2w, VkRect2D sc) {
          auto d = make_gpu_draw(m2w, false, quad_geom, key_unlit_obj);
          auto mutable_model = std::make_shared<mw34::vkscene::ModelInstance>(*d.model);
          mutable_model->sun_eligible = false;
          mutable_model->temporal_identity.reset();
          d.model = std::move(mutable_model);
          d.scissor = sc;
          return d;
        };

        // (i) Only-object case (seed + moving frame).
        {
          auto s1 = make_base_scene();
          auto d1 = make_gpu_draw(pose1, false, quad_geom, key_unlit_obj);
          d1.scissor = left_half;
          s1.draws.push_back(std::move(d1));
          s1.order.push_back({false, 0});
          step_scene(pom_renderer, pom_frame, s1);

          auto s2 = make_base_scene();
          auto d2 = make_gpu_draw(pose2, false, quad_geom, key_unlit_obj);
          d2.scissor = left_half;
          s2.draws.push_back(std::move(d2));
          s2.order.push_back({false, 0});
          step_scene(pom_renderer, pom_frame, s2);
          const auto rb_only = pom_renderer.temporal_inputs_readback_for_test();
          require(rb_only.validity[left_idx] == 255 && rb_only.owner_mask[left_idx] == 64,
                  "P3a only-object control before unlit gpu_vertices check failed");
        }

        // (ii) Object-motion draw THEN unlit gpu_vertices (sun_eligible=false,
        // no temporal_identity) in the SAME temporal mask pass.
        {
          auto s_mix = make_base_scene();
          auto d_obj = make_gpu_draw(pose3, false, quad_geom, key_unlit_obj);
          d_obj.scissor = left_half;
          s_mix.draws.push_back(std::move(d_obj));
          s_mix.order.push_back({false, 0});
          s_mix.draws.push_back(make_unlit_gpu_draw(pose1, right_half));
          s_mix.order.push_back({false, 1});
          step_scene(pom_renderer, pom_frame, s_mix);
          const auto rb_mix = pom_renderer.temporal_inputs_readback_for_test();
          require(rb_mix.validity[left_idx] == 255 && rb_mix.owner_mask[left_idx] == 64,
                  "P3a object-motion draw before unlit gpu_vertices draw lost validity");
          require(rb_mix.validity[right_idx] == 0 && rb_mix.owner_mask[right_idx] == 0 &&
                      rb_mix.depth[right_idx] > 0.f,
                  "P3a unlit gpu_vertices draw after object-motion draw had unexpected mask/depth");
        }

      }

      // 3d. GPU one-frame absence and reappearance under active camera:
      // frame N-2 present -> frame N-1 absent -> frame N reappear MUST be invalid,
      // then frame N+1 recovers.
      {
        const auto key_absent = make_object_key(9021u, quad_geom->key, quad_geom->hash);
        auto s_present = make_base_scene();
        s_present.draws.push_back(make_gpu_draw(pose1, false, quad_geom, key_absent));
        s_present.order.push_back({false, 0});
        step_scene(pom_renderer, pom_frame, s_present);

        auto s_empty = make_base_scene();
        step_scene(pom_renderer, pom_frame, s_empty);

        auto s_reappear = make_base_scene();
        s_reappear.draws.push_back(make_gpu_draw(pose2, false, quad_geom, key_absent));
        s_reappear.order.push_back({false, 0});
        step_scene(pom_renderer, pom_frame, s_reappear);
        const auto rb_reappear = pom_renderer.temporal_inputs_readback_for_test();
        require(rb_reappear.validity[center_idx] == 0 &&
                    rb_reappear.motion[center_idx][0] == 0.f &&
                    rb_reappear.motion[center_idx][1] == 0.f,
                "P3a moving GPU model reappearing after 1-frame absence remained valid");

        auto s_recover = make_base_scene();
        s_recover.draws.push_back(make_gpu_draw(pose3, false, quad_geom, key_absent));
        s_recover.order.push_back({false, 0});
        step_scene(pom_renderer, pom_frame, s_recover);
        const auto rb_rec = pom_renderer.temporal_inputs_readback_for_test();
        require(rb_rec.validity[center_idx] == 255 && rb_rec.owner_mask[center_idx] == 64,
                "P3a moving GPU model did not recover on frame after reappearance");
      }
    }

    // 4. REAL prepared producer eligibility through emit_prepared_batch_for_test:
    // rigid POM admitted (< 0.01px oracle, colour differs, depth equal to non-POM);
    // skinned POM, morph-capable POM (context.morphing=false, reject_reason=Morphing),
    // and cycling POM all rejected; non-POM reference still eligible.
    {
      local_light_test_env("MW34_TEMPORAL_INPUTS", "1");
      local_light_test_env("MW34_TEMPORAL_JITTER", "1");
      sdlfe::CoreCriticalAssets prep_assets{};
      prep_assets.geometry = "partial";
      prep_assets.lighting = "normal";
      prep_assets.pom = true;
      auto prep_renderer = make_check_renderer(window, backend, {}, prep_assets);
      auto prep_ref_renderer = make_check_renderer(window, backend, {}, prep_assets);
      prep_renderer->set_viewport(0, 0, kWidth, kHeight);
      prep_ref_renderer->set_viewport(0, 0, kWidth, kHeight);

      platform::prepared::Batch prep_rigid_batch{};
      prep_rigid_batch.color = 0xffffffffu;
      prep_rigid_batch.vertices = {
          {-7.f, 7.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f},
          {7.f, 7.f, 0.f, 0.f, 0.f, -1.f, 1.f, 0.f},
          {7.f, -7.f, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f},
          {-7.f, 7.f, 0.f, 0.f, 0.f, -1.f, 0.f, 0.f},
          {7.f, -7.f, 0.f, 0.f, 0.f, -1.f, 1.f, 1.f},
          {-7.f, -7.f, 0.f, 0.f, 0.f, -1.f, 0.f, 1.f},
      };
      platform::prepared::Batch prep_skinned_batch = prep_rigid_batch;
      prep_skinned_batch.donor_indices = {0u, 0u, 0u, 0u, 0u, 0u};

      std::vector<mw34::vkscene::ModelVertex> prep_model_verts;
      for (const auto &v : prep_rigid_batch.vertices)
        prep_model_verts.push_back({v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]});
      const auto prep_height = pom_checks::binding(
          prep_model_verts, pom_albedo_px, pom_normal_px, pom_checks::Height::ramp_u,
          pom_mat, pom_budget, false);

      platform::prepared::Image prep_albedo{};
      prep_albedo.width = prep_albedo.height = 32;
      prep_albedo.pixels = pom_albedo_px;
      prep_albedo.hash =
          mw34::materials::normal_hash(pom_albedo_px.data(), pom_albedo_px.size() * 2u);
      platform::prepared::NormalImage prep_normal{};
      prep_normal.width = prep_normal.height = 32;
      prep_normal.pixels = pom_normal_px;
      prep_normal.hash =
          mw34::materials::normal_hash(pom_normal_px.data(), pom_normal_px.size() * 4u);

      auto run_prep_frame = [&](cc_mw3_re::VulkanFrameRenderer &r,
                                const platform::prepared::Batch *batch,
                                const std::array<float, 12> &m2w, bool with_pom,
                                bool skinned, std::uint64_t life,
                                platform::ModelDrawContext::TemporalRejectReason reject_reason,
                                bool temporal_animated_screen = false,
                                std::int32_t native_texture = -1, bool cockpit = false,
                                bool unlit = false) {
        const auto m2c = compose_m2c(m2w, cam_static);
        auto ctx = make_model_context(cam_static, m2w, m2c, w2c_static, prepared_node, life, 1u,
                                      1u, reinterpret_cast<std::uintptr_t>(batch));
        ctx.morphing = false;
        ctx.temporal.reject_reason = reject_reason;
        ctx.temporal.cockpit = cockpit;
        ctx.temporal.valid =
            (reject_reason == platform::ModelDrawContext::TemporalRejectReason::None);

        r.begin_drawn_frame(42, 1);
        r.capture_drawn_camera(cam_static);
        r.begin_gameplay_world();
        r.clear(true, 0, 0, 0);
        r.begin_scene();
        if (batch) {
          cc_mw3_re::PreparedBatchDraw pdraw{};
          pdraw.batch = batch;
          pdraw.texture = &prep_albedo;
          pdraw.normal = &prep_normal;
          pdraw.world = to_prepared_mat(m2w);
          pdraw.camera = to_prepared_mat(m2c);
          pdraw.native_texture = native_texture;
          pdraw.unlit = unlit;
          pdraw.temporal_animated_screen = temporal_animated_screen;
          if (cockpit) {
            pdraw.identity = {true, reinterpret_cast<std::uintptr_t>(&prepared_node), life, 0u};
          } else {
            pdraw.temporal_identity = {false, reinterpret_cast<std::uintptr_t>(&prepared_node),
                                       life, 0u};
          }
          if (with_pom) {
            pdraw.surface_material = &prep_height->material;
            pdraw.height_binding = prep_height;
          }
          if (skinned) {
            mw34::skinning::Bone b0{};
            b0.world = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
            b0.normal = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
            pdraw.donor_bones = {b0};
          }
          auto tok = r.exchange_producer_view(cam_static.view);
          cc_mw3_re::testing::emit_prepared_batch_for_test(r, pdraw, ctx);
          r.restore_producer_view(tok);
        }
        r.end_scene();
        r.end_gameplay_world();
        r.end_drawn_frame(true);
        return cc_mw3_re::testing::temporal_inputs_readback(r);
      };

      using Reject = platform::ModelDrawContext::TemporalRejectReason;
      // Warm camera on both prepared renderers without any model.
      for (unsigned w = 0; w < 2; ++w) {
        (void)run_prep_frame(*prep_renderer, nullptr, pose1, false, false, 9101u, Reject::None);
        (void)run_prep_frame(*prep_ref_renderer, nullptr, pose1, false, false, 9101u, Reject::None);
      }

      // (a) Rigid prepared POM: first spawn invalid, second frame valid < 0.01px,
      // colour differs from non-POM reference, depth equals non-POM reference.
      const auto pr1 =
          run_prep_frame(*prep_renderer, &prep_rigid_batch, pose1, true, false, 9101u, Reject::None);
      (void)run_prep_frame(*prep_ref_renderer, &prep_rigid_batch, pose1, false, false, 9101u,
                           Reject::None);
      require(pr1.validity[center_idx] == 0 && pr1.motion[center_idx][0] == 0.f &&
                  pr1.motion[center_idx][1] == 0.f,
              "P3a prepared rigid POM first spawn was valid");

      const auto pr2 =
          run_prep_frame(*prep_renderer, &prep_rigid_batch, pose2, true, false, 9101u, Reject::None);
      const auto pr2_ref = run_prep_frame(*prep_ref_renderer, &prep_rigid_batch, pose2, false,
                                          false, 9101u, Reject::None);
      std::vector<uint32_t> prep_pom_px, prep_ref_px;
      int pw = 0, ph = 0;
      require(prep_renderer->read_back(&prep_pom_px, &pw, &ph) &&
                  prep_ref_renderer->read_back(&prep_ref_px, &pw, &ph) &&
                  prep_pom_px != prep_ref_px,
              "P3a prepared rigid POM colour did not differ from non-POM reference");
      require(pr2.depth == pr2_ref.depth,
              "P3a prepared rigid POM depth diverged from non-POM reference");
      const auto prep_hist = prep_renderer->camera_history_state();
      std::array<float, 2> prep_jit{0.f, 0.f};
      for (const auto &[v, p] : prep_hist.pairs())
        if (v.role == 0u && p.current)
          prep_jit = p.current->jitter;
      for (const auto [px, py] : {std::pair{px_left, py_mid},
                                  std::pair{unsigned(kWidth / 2), unsigned(kHeight / 2)},
                                  std::pair{px_right, py_mid}}) {
        const auto o = moving_quad_oracle(cam_static, pose1, cam_static, pose2, px, py, kWidth,
                                          kHeight, prep_jit);
        const std::size_t idx = std::size_t(py) * kWidth + px;
        require(o.valid && pr2.validity[idx] == 255 && pr2_ref.validity[idx] == 255 &&
                    std::abs(pr2.motion[idx][0] - float(o.expected_dx)) < 0.01f &&
                    std::abs(pr2.motion[idx][1] - float(o.expected_dy)) < 0.01f,
                "P3a prepared rigid POM motion diverged from independent double oracle");
      }

      // (b) Skinned prepared POM -> INVALID across 2 frames.
      (void)run_prep_frame(*prep_renderer, &prep_skinned_batch, pose1, true, true, 9102u,
                           Reject::None);
      const auto pr_skin_pom = run_prep_frame(*prep_renderer, &prep_skinned_batch, pose2, true,
                                              true, 9102u, Reject::None);
      require(pr_skin_pom.validity[center_idx] == 0 && pr_skin_pom.motion[center_idx][0] == 0.f &&
                  pr_skin_pom.motion[center_idx][1] == 0.f,
              "P3a prepared skinned POM was wrongly admitted by producer guard");

      // (c) Morph-capable prepared POM (context.morphing == false, reject_reason == Morphing)
      // -> INVALID across 2 frames.
      (void)run_prep_frame(*prep_renderer, &prep_rigid_batch, pose1, true, false, 9103u,
                           Reject::Morphing);
      const auto pr_morph_pom = run_prep_frame(*prep_renderer, &prep_rigid_batch, pose2, true,
                                               false, 9103u, Reject::Morphing);
      require(pr_morph_pom.validity[center_idx] == 0 &&
                  pr_morph_pom.motion[center_idx][0] == 0.f &&
                  pr_morph_pom.motion[center_idx][1] == 0.f,
              "P3a morph-capable prepared POM (context.morphing=false) was wrongly admitted");

      // (d) Cycling prepared POM (context.morphing == false, reject_reason == Cycling)
      // -> INVALID across 2 frames.
      (void)run_prep_frame(*prep_renderer, &prep_rigid_batch, pose1, true, false, 9104u,
                           Reject::Cycling);
      const auto pr_cycle_pom = run_prep_frame(*prep_renderer, &prep_rigid_batch, pose2, true,
                                               false, 9104u, Reject::Cycling);
      require(pr_cycle_pom.validity[center_idx] == 0 &&
                  pr_cycle_pom.motion[center_idx][0] == 0.f &&
                  pr_cycle_pom.motion[center_idx][1] == 0.f,
              "P3a cycling prepared POM was wrongly admitted");

      // (e) Non-POM prepared reference remains eligible on the same renderer
      // (both Reject::None and Reject::NoLifetime when temporal_identity carries life).
      (void)run_prep_frame(*prep_renderer, &prep_rigid_batch, pose1, false, false, 9105u,
                           Reject::None);
      const auto pr_ctrl = run_prep_frame(*prep_renderer, &prep_rigid_batch, pose2, false, false,
                                          9105u, Reject::None);
      require(pr_ctrl.validity[center_idx] == 255,
              "P3a non-POM prepared reference lost temporal eligibility");
      (void)run_prep_frame(*prep_renderer, &prep_rigid_batch, pose1, false, false, 9106u,
                           Reject::NoLifetime);
      const auto pr_nolife_ok = run_prep_frame(*prep_renderer, &prep_rigid_batch, pose2, false,
                                               false, 9106u, Reject::NoLifetime);
      require(pr_nolife_ok.validity[center_idx] == 255,
              "P3a non-POM prepared draw with temporal_identity life and NoLifetime was rejected");

      // (f) Non-POM prepared draws must unconditionally reject every disallowed
      // TemporalRejectReason variant (Blended, Morphing, Overlay, Cycling, Height,
      // WrongView, Sky).
      constexpr std::array<Reject, 7> kDisallowedRejects{{
          Reject::Blended,
          Reject::Morphing,
          Reject::Overlay,
          Reject::Cycling,
          Reject::Height,
          Reject::WrongView,
          Reject::Sky,
      }};
      for (std::size_t ri = 0; ri < kDisallowedRejects.size(); ++ri) {
        const auto reason = kDisallowedRejects[ri];
        const std::uint64_t life = 9110u + std::uint64_t(ri);
        (void)run_prep_frame(*prep_renderer, &prep_rigid_batch, pose1, false, false, life, reason);
        const auto pr_rej =
            run_prep_frame(*prep_renderer, &prep_rigid_batch, pose2, false, false, life, reason);
        require(pr_rej.validity[center_idx] == 0 && pr_rej.motion[center_idx][0] == 0.f &&
                    pr_rej.motion[center_idx][1] == 0.f,
                "P3a non-POM prepared draw bypassed context.temporal.reject_reason guard");
      }

      // (g) Animated HD cockpit screen (temporal_animated_screen = true) rejected,
      // while a static native-texture prepared draw (e.g. static decal/screen)
      // stays valid when its texture version is unchanged and invalidates on an
      // in-place update_texture() version bump.
      {
        std::vector<std::uint8_t> tex_rgba_v1(4u * 4u * 4u, 0x80u);
        std::vector<std::uint8_t> tex_rgba_v2(4u * 4u * 4u, 0xc0u);
        const std::int32_t native_tex =
            prep_renderer->create_texture(4, 4, tex_rgba_v1.data(), 1u);
        require(native_tex >= 0, "P3a prepared native texture fixture creation failed");

        // Animated HD cockpit screen -> INVALID across 2 frames.
        (void)run_prep_frame(*prep_renderer, &prep_rigid_batch, pose1, false, false, 9120u,
                             Reject::None, /*temporal_animated_screen=*/true, native_tex,
                             /*cockpit=*/true);
        const auto pr_anim_screen = run_prep_frame(
            *prep_renderer, &prep_rigid_batch, pose2, false, false, 9120u, Reject::None,
            /*temporal_animated_screen=*/true, native_tex, /*cockpit=*/true);
        require(pr_anim_screen.validity[center_idx] == 0 &&
                    pr_anim_screen.motion[center_idx][0] == 0.f &&
                    pr_anim_screen.motion[center_idx][1] == 0.f,
                "P3a animated HD cockpit screen was wrongly admitted");

        // Static native-texture prepared draw: unchanged version -> VALID,
        // in-place update_texture() version bump -> INVALID, next unchanged -> VALID.
        (void)run_prep_frame(*prep_renderer, &prep_rigid_batch, pose1, false, false, 9121u,
                             Reject::None, /*temporal_animated_screen=*/false, native_tex,
                             /*cockpit=*/true);
        const auto pr_nat_ok = run_prep_frame(
            *prep_renderer, &prep_rigid_batch, pose2, false, false, 9121u, Reject::None,
            /*temporal_animated_screen=*/false, native_tex, /*cockpit=*/true);
        require(pr_nat_ok.validity[center_idx] == 255,
                "P3a static native-texture prepared draw with unchanged version was rejected");

        prep_renderer->update_texture(native_tex, 4, 4, tex_rgba_v2.data());
        const auto pr_nat_updated = run_prep_frame(
            *prep_renderer, &prep_rigid_batch, pose3, false, false, 9121u, Reject::None,
            /*temporal_animated_screen=*/false, native_tex, /*cockpit=*/true);
        require(pr_nat_updated.validity[center_idx] == 0 &&
                    pr_nat_updated.motion[center_idx][0] == 0.f &&
                    pr_nat_updated.motion[center_idx][1] == 0.f,
                "P3a in-place native texture version update did not invalidate prepared skin_key");

        const auto pr_nat_rec = run_prep_frame(
            *prep_renderer, &prep_rigid_batch, pose2, false, false, 9121u, Reject::None,
            /*temporal_animated_screen=*/false, native_tex, /*cockpit=*/true);
        require(pr_nat_rec.validity[center_idx] == 255,
                "P3a static native-texture prepared draw did not recover on unchanged new version");

        prep_renderer->release_texture(native_tex);
      }
    }
  }

  local_light_test_env("MW34_TEMPORAL_INPUTS", nullptr);
  local_light_test_env("MW34_TEMPORAL_JITTER", nullptr);
  std::fprintf(stderr, "temporal-inputs: P3a moving GPU model motion [%.*s] (%s) passed\n",
               int(selected_case.size()), selected_case.data(),
               threaded_checks ? "render-thread" : "inline");
}
#endif

} // namespace
