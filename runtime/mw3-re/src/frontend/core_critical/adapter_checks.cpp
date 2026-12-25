#include "frame_renderer.hpp"
#include "prepared_models.hpp"
#include "scenery_placeholder.hpp"
#include "renderer/device_diagnostics.hpp"

#include "frontend/sdl/sdl_child.h"
#include "frontend/sdl/sdl_platform.h"
#include "frontend/sdl/sun_test_option.h"
#include "gamez/zclass/cls_data.h"
#include "gamez/zclass/camera.h"
#include "gamez/zclass/cls_world.h"
#include "gamez/zclass/cls_util.h"
#include "gamez/zclass/cls_zbd.h"
#include "gamez/zclass/light.h"
#include "gamez/zclass/list.h"
#include "gamez/zclass/object3d.h"
#include "mech3/mech.h"
#include "gamez/zmodel/gmod_init.h"
#include "gamez/zmodel/gmod_matl.h"
#include "gamez/zmodel/gmod_cull.h"
#include "gamez/zclass/interp.h"
#include "gamez/zmodel/gmod_draw.h"
#include "gamez/zmodel/gmod_geometry.h"
#include "gamez/zmodel/gmod_light.h"
#include "gamez/zimage/zimg_library.h"
#include "gamez/zimage/zimg_texture.h"
#include "gamez/zinput/zinput.h"
#include "gamez/zmath/zmth_matrix.h"
#include "gamez/zmodel/gmod_const.h"
#include "gamez/zmodel/gmod_fog.h"
#include "gamez/zmodel/gmod_fogcalc.h"
#include "gamez/zutil/ztimer.h"
#include "gamez/zvideo/zvid_ddd3d.h"
#include "renderer/campaign_environment_policy.hpp"
#include "renderer/campaign_lighting.hpp"
#include "renderer/campaign_sun_settings.hpp"
#include "platform/terrain_tile.h"
#include "renderer/terrain_albedo.hpp"
#include "renderer/effect_light_observations.hpp"
#include "renderer/blast_tracker.hpp"
#include "renderer/blast_sheet_images.hpp"
#include "renderer/flame_brightness.hpp"
#include "renderer/effect_lighting_stage.inc"
#include "renderer/material_normals.hpp"
#include "renderer/native_surface_identity.hpp"
#include "renderer/native_fixture_geometry.hpp"
#include "renderer/native_fixture_sources.hpp"
#include "renderer/surface_detail.hpp"
#include "renderer/surface_detail_bindings.hpp"
#include "renderer/surface_materials.hpp"
#include "renderer/vk_scene.hpp"
#include "renderer/lens_flare.hpp"
#include "gamez/zrender/zrndr_flare.h"
#include "platform/frame_trace.h"
#include "frontend/sdl/frame_trace_output.h"
#include "frontend/core_critical/render_worker.hpp"
#include "renderer/vk_frame_trace.hpp"
#include "platform/sha256.hpp"
#include <sstream>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace mw34::materials {
void set_active_surface_key(const SurfaceKey &key);
void clear_active_surface_key();
bool get_active_surface_key(SurfaceKey *out);
} // namespace mw34::materials
#include "tests/prepared_visual_fixture.h"
#include <cfenv>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <random>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace cc_mw3_re::checks {
void check_scene_binding_slots();
}
// Win32 compatibility macros must not rewrite fixture variable names.
#ifdef near
#undef near
#endif
#ifdef far
#undef far
#endif

namespace {
bool threaded_checks = false;
std::unique_ptr<cc_mw3_re::VulkanFrameRenderer>
make_check_renderer(SDL_Window *window, sdlfe::RendererBackend backend,
                    const sdlfe::CoreCriticalQuality &quality = {},
                    sdlfe::CoreCriticalAssets assets = {},
                    std::optional<std::size_t> local_staging_budget = std::nullopt) {
    assets.render_thread = threaded_checks;
    if (local_staging_budget)
        return cc_mw3_re::testing::make_renderer_with_staging_budget(window, backend, quality,
                                                                     assets, *local_staging_budget);
    return cc_mw3_re::make_renderer(window, backend, quality, assets);
}

void require(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

// #521: the device fault report's printing, against a fake driver entry point
// (no GPU, no lost device), so every answer a driver can give is covered.
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
struct FakeFault {
  VkResult first = VK_SUCCESS, second = VK_SUCCESS;
  std::uint32_t addresses = 0, vendors = 0;
};
FakeFault fake_fault;
VKAPI_ATTR VkResult VKAPI_CALL fake_fault_info(VkDevice, VkDeviceFaultCountsEXT *counts,
                                                 VkDeviceFaultInfoEXT *info) {
  if (!info) {
    counts->addressInfoCount = fake_fault.addresses;
    counts->vendorInfoCount = fake_fault.vendors;
    return fake_fault.first;
  }
  std::snprintf(info->description, VK_MAX_DESCRIPTION_SIZE, "page fault");
  for (std::uint32_t i = 0; i < counts->addressInfoCount; ++i)
    info->pAddressInfos[i] = {VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT, 0x1000u * (i + 1), 16};
  for (std::uint32_t i = 0; i < counts->vendorInfoCount; ++i) {
    info->pVendorInfos[i] = {};
    std::snprintf(info->pVendorInfos[i].description, VK_MAX_DESCRIPTION_SIZE, "vendor %u", i);
  }
  return fake_fault.second;
}
#endif

std::vector<std::string> device_fault_lines(VkDevice device, mw34::vkscene::DeviceFaultInfoFn fn) {
  std::FILE *out = std::tmpfile();
  require(out != nullptr, "Device fault print check could not open a temporary file");
  mw34::vkscene::print_device_fault(out, device, fn);
  std::rewind(out);
  std::vector<std::string> lines;
  char line[512];
  while (std::fgets(line, sizeof line, out)) {
    std::string text(line);
    if (!text.empty() && text.back() == '\n')
      text.pop_back();
    lines.push_back(text);
  }
  std::fclose(out);
  return lines;
}

void check_device_fault_print() {
  const auto unsupported = device_fault_lines(VK_NULL_HANDLE, {});
  require(unsupported.size() == 1 && unsupported[0] == "mw3: device fault: not supported",
          "A device without VK_EXT_device_fault did not print only 'not supported'");
#ifdef VK_EXT_DEVICE_FAULT_EXTENSION_NAME
  const auto device = reinterpret_cast<VkDevice>(std::uintptr_t{1});  // never dereferenced by the fake
  fake_fault = {VK_SUCCESS, VK_SUCCESS, 1, 1};
  const auto full = device_fault_lines(device, fake_fault_info);
  require(full.size() == 3 && full[0] == "mw3: device fault: page fault; 1 addresses, 1 vendor faults" &&
              full[1].find("address=0x0000000000001000") != std::string::npos &&
              full[2].find("vendor 0") != std::string::npos,
          "A device fault report did not print its description, address and vendor lines");
  fake_fault = {VK_SUCCESS, VK_INCOMPLETE, 2, 0};
  const auto incomplete = device_fault_lines(device, fake_fault_info);
  require(!incomplete.empty() && incomplete[0].ends_with("(incomplete)"),
          "An incomplete device fault report did not say so");
  fake_fault = {VK_SUCCESS, VK_SUCCESS, 40, 40};
  require(device_fault_lines(device, fake_fault_info).size() == 1 + 32,
          "A device fault report printed more than 32 detail lines");
  fake_fault = {VK_ERROR_UNKNOWN, VK_SUCCESS, 0, 0};
  const auto failed = device_fault_lines(device, fake_fault_info);
  require(failed.size() == 1 && failed[0] == "mw3: device fault: query failed (-13)",
          "A failed device fault query did not print one 'query failed' line");
#endif
}

}  // namespace
#include "renderer/missile_exhaust.hpp"
#include "renderer/soft_sprite_edges.hpp"
#include "renderer/world_rain.hpp"
namespace {
#include "local_light_checks.inc"
#include "soft_edge_checks.inc"
#include "missile_exhaust_checks.inc"
#include "world_rain_checks.inc"
#include "native_fixture_checks.inc"
#include "owned_rigid_capture_checks.inc"

void quad(platform::Render3D &renderer, float low, float high, float depth,
          uint32_t color, const platform::DrawState &state = {}) {
  const platform::TLVertex vertices[] = {{low, low, depth, 1, color, 0, 0, 0},
                                         {high, low, depth, 1, color, 0, 1, 0},
                                         {high, high, depth, 1, color, 0, 1, 1},
                                         {low, high, depth, 1, color, 0, 0, 1}};
  renderer.draw(platform::Primitive::kFan, vertices, 4, state);
}

#include "local_light_gpu_checks.inc"
#include "frame_trace_checks.inc"

void check_menu_ripple_gpu(SDL_Window *window, sdlfe::RendererBackend backend) {
    auto renderer = make_check_renderer(window, backend);
    require(renderer->supports_gpu_menu_ripple(), "Vulkan menu ripple capability missing");
    renderer->prepare_menu_ripple(); // preflight before the first resident target exists
    std::uint64_t passes = 0;
    for (const auto size : {std::array{96, 80}, std::array{124, 96}}) {
        require(SDL_SetWindowSize(window, size[0], size[1]) && SDL_SyncWindow(window),
                SDL_GetError());
        const int width = size[0], height = size[1];
        // Nonzero viewport origin and unequal scales exercise adapter conversion.
        constexpr float origin_x = 7, origin_y = 11, scale_x = 2, scale_y = 1.5f;
        renderer->set_viewport(7, 11, width, height);
        auto rectangle = [&](float left, float top, float right, float bottom, uint32_t colour) {
            platform::DrawState state;
            state.depth_always = true;
            state.depth_write = false;
            const platform::TLVertex vertices[]{
                {left + origin_x, top + origin_y, 0, 1, colour, 0, 0, 0},
                {right + origin_x, top + origin_y, 0, 1, colour, 0, 0, 0},
                {right + origin_x, bottom + origin_y, 0, 1, colour, 0, 0, 0},
                {left + origin_x, bottom + origin_y, 0, 1, colour, 0, 0, 0}};
            renderer->draw(platform::Primitive::kFan, vertices, 4, state);
        };
        for (int scenario = 0; scenario < 3; ++scenario) {
            const bool clipped = scenario != 0;
            const bool inset = scenario == 2;
            const int clip_left = inset ? 20 : 0;
            int clip_top = clipped ? 17 : 0;
            int clip_right = clipped ? 30 : width;
            int clip_bottom = clipped ? 58 : height;
            if (inset) {
                clip_top = 16;
                clip_right = 68;
                clip_bottom = 60;
            }
            const float center_x = inset ? 22.5f : 3.5f;
            for (bool read_before : {false, true}) {
                auto background = [&] {
                    renderer->begin_canvas_scene();
                    if (inset) {
                        // Red can only enter the inset by sampling the surrounding sentinel.
                        renderer->clear(true, 255, 0, 255);
                        rectangle(float(clip_left), float(clip_top), float(clip_right),
                                  float(clip_bottom), 0xffa05000);
                        for (int x = clip_left; x < clip_right; x += 4)
                            rectangle(float(x), float(clip_top), float(x + 2), float(clip_bottom),
                                      0xff50dc00);
                        rectangle(float(clip_left), 23, 39, 46, 0xff30a000);
                    } else {
                        renderer->clear(true, 40, 80, 160);
                        for (int x = 0; x < width; x += 4)
                            rectangle(float(x), 0, float(x + 2), float(height), 0xff50dcf0);
                        rectangle(0, 23, 39, 46, 0xff30a050);
                    }
                };
                background();
                std::vector<uint32_t> baseline, result;
                int actual_width = 0, actual_height = 0;
                require(renderer->read_back(&baseline, &actual_width, &actual_height) &&
                            actual_width == width && actual_height == height,
                        "Ripple baseline dimensions changed");
                if (!read_before)
                    background(); // exercise attachment layout as well as readback layout
                sdlfe::MenuRipplePass pass;
                pass.center_x = origin_x + center_x;
                pass.center_y = origin_y + 36.5f;
                pass.scale_x = scale_x;
                pass.scale_y = scale_y;
                pass.inner = clipped ? 0.f : 4.f;
                pass.outer = 25;
                pass.amplitude = 5;
                pass.wavelength = 3;
                pass.phase = .7f;
                pass.has_clip = clipped;
                pass.clip_left = origin_x + clip_left;
                pass.clip_top = origin_y + clip_top;
                pass.clip_right = origin_x + clip_right;
                pass.clip_bottom = origin_y + clip_bottom;
                renderer->apply_menu_ripple(pass);
                require(renderer->read_back(&result, &actual_width, &actual_height) &&
                            result.size() == baseline.size(),
                        "Ripple readback failed");
                require(renderer->quality_statistics().menu_ripple_passes == ++passes,
                        "Ripple pass count lost a draw or resize");
                auto smooth = [](double a, double b, double value) {
                    const double t = std::clamp((value - a) / (b - a), 0.0, 1.0);
                    return t * t * (3 - 2 * t);
                };
                unsigned displaced = 0, edge_samples = 0;
                for (int y = 0; y < height; ++y) {
                    for (int x = 0; x < width; ++x) {
                        const size_t at = size_t(y) * width + x;
                        const double dx = (x + .5 - center_x) / scale_x;
                        const double dy = (y + .5 - 36.5) / scale_y;
                        const double radius = std::hypot(dx, dy);
                        const bool in_clip =
                            x >= clip_left && x < clip_right && y >= clip_top && y < clip_bottom;
                        if (inset && in_clip)
                            require((result[at] & 255) == 0,
                                    "Inset ripple sampled the red sentinel outside its clip");
                        if (!in_clip || radius <= pass.inner || radius >= pass.outer ||
                            radius <= 1e-4) {
                            require(result[at] == baseline[at],
                                    "Ripple changed a pixel outside its circular ring or clip");
                            continue;
                        }
                        const double t = (radius - pass.inner) / (pass.outer - pass.inner);
                        const double envelope = smooth(0, .25, t) * (1 - smooth(.75, 1, t));
                        const double guard = pass.inner <= 0 ? smooth(0, 6, radius) : 1;
                        const double wave = std::sin(radius / pass.wavelength + pass.phase) *
                                            pass.amplitude * envelope * guard;
                        const double sx = std::clamp(x + .5 + dx / radius * wave * scale_x,
                                                     clip_left + .5, clip_right - .5) -
                                          .5;
                        const double sy = std::clamp(y + .5 + dy / radius * wave * scale_y,
                                                     clip_top + .5, clip_bottom - .5) -
                                          .5;
                        const int x0 = int(std::floor(sx)), y0 = int(std::floor(sy));
                        const int x1 = std::min(x0 + 1, width - 1),
                                  y1 = std::min(y0 + 1, height - 1);
                        const double fx = sx - x0, fy = sy - y0;
                        for (unsigned shift : {0U, 8U, 16U}) {
                            auto channel = [&](int px, int py) {
                                return double((baseline[size_t(py) * width + px] >> shift) & 255);
                            };
                            const double expected =
                                (channel(x0, y0) * (1 - fx) + channel(x1, y0) * fx) * (1 - fy) +
                                (channel(x0, y1) * (1 - fx) + channel(x1, y1) * fx) * fy;
                            require(std::abs(double((result[at] >> shift) & 255) - expected) <= 2,
                                    "Ripple differed from smooth clamped bilinear displacement");
                        }
                        require((result[at] & 0x00ffffff) != 0,
                                "Ripple sampled black border garbage");
                        if (result[at] != baseline[at])
                            ++displaced;
                        if (x == clip_left)
                            ++edge_samples;
                    }
                }
                require(displaced > 20 && edge_samples > 0,
                        "Ripple fixture did not exercise displacement and left edge");
                // Later draws cover the rippled image, rather than becoming inputs to it.
                const int draw_left = inset ? 21 : 1;
                rectangle(float(draw_left), 30, float(draw_left + 6), 36, 0xffe03090);
                require(renderer->read_back(&result, &actual_width, &actual_height) &&
                            result[size_t(32) * width + draw_left + 2] == 0xffe03090,
                        "Draw after ripple lost command order");
            }
        }
    }
    std::puts("GPU menu ripple: circular bounds, smooth displacement, left edge, clip, order and "
              "resize passed");
}

void check_menu_background_gpu(SDL_Window *window, sdlfe::RendererBackend backend) {
  platform::MenuBackgroundImage image;
  image.width = image.height = 16;
  image.source_width = image.source_height = 8;
  image.rgb.resize(16 * 16 * 3);
  std::vector<uint32_t> hd_rgba(256);
  for (unsigned y = 0; y < 16; ++y) {
    for (unsigned x = 0; x < 16; ++x) {
      const size_t at = size_t(y) * 16 + x;
      const uint8_t red = uint8_t(30 + (x * 7 + y * 3) % 160);
      const uint8_t green = uint8_t(40 + (x * 3 + y * 9) % 150);
      const uint8_t blue = uint8_t(20 + (x * 5 + y * 5) % 170);
      image.rgb[at * 3] = red;
      image.rgb[at * 3 + 1] = green;
      image.rgb[at * 3 + 2] = blue;
      hd_rgba[at] = 0xff000000u | uint32_t(red) | uint32_t(green) << 8 | uint32_t(blue) << 16;
    }
  }
  // Integer and fractional output densities catch map filtering and half-texel
  // mistakes independently. Padding must never be interpreted as frame pixels.
  for (const auto size : {std::array<int, 2>{32, 32}, std::array<int, 2>{31, 27}}) {
    require(SDL_SetWindowSize(window, size[0], size[1]) && SDL_SyncWindow(window), SDL_GetError());
    auto renderer = make_check_renderer(window, backend);
    renderer->set_viewport(0, 0, 8, 8);
    const auto hd_texture = renderer->create_texture(16, 16,
        reinterpret_cast<const uint8_t*>(hd_rgba.data()), 1);
    require(hd_texture >= 0, "Could not upload synthetic HD menu background");
    // The real menu art both dims and brightens the background, and its added light can lower
    // red and blue. Each tint selects different map passes: 2/3 attenuation only, 3/2 one boost,
    // 7/3 both boosts (gain above 2), each with the same scroll wraps and overlay.
    struct Tint {
      int numerator, denominator;
      bool negative_added_light;
    };
    for (const Tint tint : {Tint{2, 3, false}, Tint{3, 2, true}, Tint{7, 3, true}}) {
    for (bool rgb565 : {true, false}) {
      for (int offset : {0, 7}) {
        constexpr int stride = 10;
        std::vector<uint16_t> source_pixels(8 * stride, 0xf81f);
        std::vector<uint16_t> frame(8 * stride, 0xf81f);
        const auto packed = [rgb565](int red, int green, int blue) {
          return uint16_t((red << (rgb565 ? 11 : 10)) | (green << 5) | blue);
        };
        // Brightened tints start darker so the tinted codes stay inside 5 (or 6) bits.
        const bool brighten = tint.numerator > tint.denominator;
        const int base_red = brighten ? 6 : 12, base_blue = brighten ? 6 : 12;
        const int base_green = brighten ? (rgb565 ? 12 : 6) : 20;
        for (int y = 0; y < 8; ++y)
          for (int x = 0; x < 8; ++x)
            source_pixels[size_t(y) * stride + x] =
                packed(base_red + x % 2, base_green + y % 3, base_blue + y % 2);
        const int offset_y = offset ? 6 : 0;
        for (int y = 0; y < 8; ++y) {
          for (int x = 0; x < 8; ++x) {
            const int sx = (x + offset) % 8, sy = (y + offset_y) % 8;
            frame[size_t(y) * stride + x] =
                packed((base_red + sx % 2) * tint.numerator / tint.denominator,
                       (base_green + sy % 3) * tint.numerator / tint.denominator,
                       (base_blue + sy % 2) * tint.numerator / tint.denominator);
          }
        }
        frame[0] = source_pixels[size_t(offset_y) * stride + offset];
        // A large green delta must be kind 2 rather than a uniformly tinted kind 1 pixel. This
        // also exercises saturation. With negative added light red and blue drop one code
        // (8.2 of 255, inside the classifier's -10 limit), which needs the subtract pass.
        const int glow_x = (1 + offset) % 8, glow_y = (1 + offset_y) % 8;
        const int glow_drop = tint.negative_added_light ? 1 : 0;
        frame[stride + 1] = packed(base_red + glow_x % 2 - glow_drop,
            base_green + glow_y % 3 + (rgb565 ? 24 : 10), base_blue + glow_y % 2 - glow_drop);
        frame[7 * stride + 7] = packed(31, 0, 31);
        zimg::Texture source{};
        source.width = source.height = 8;
        source.width_again = stride;
        source.pixels = source_pixels.data();
        std::vector<zrndr::MenuBackgroundBlit> blits;
        if (offset == 0) {
          blits = {{0, 0, 0, 0, 8, 8}};
        } else {
          blits = {{0, 0, 7, 6, 1, 2}, {1, 0, 0, 6, 7, 2},
                   {0, 2, 7, 0, 1, 6}, {1, 2, 0, 0, 7, 6}};
        }
        platform::PreparedMenuBackgroundComposer composer;
        platform::MenuBackgroundGpuLayers layers;
        require(composer.prepare_gpu(image, &source, blits, frame.data(), 8, 8, stride * 2,
                                     rgb565, &layers) &&
                    layers.status == platform::MenuBackgroundGpuStatus::kReady,
                "Synthetic GPU menu gain/glow/wrap fixture selected the fallback");
        require(layers.used[platform::kMenuGpuBoost] == brighten &&
                    layers.used[platform::kMenuGpuBoostHigh] == (tint.numerator > 2 * tint.denominator) &&
                    layers.used[platform::kMenuGpuSubtract] == tint.negative_added_light,
                "Synthetic GPU menu tint did not select the expected gain and added-light passes");
        sdlfe::MenuBackgroundGpuTextures maps{-1, -1, -1, -1, -1, -1};
        for (unsigned index = 0; index < platform::kMenuGpuMapCount; ++index) {
          if (!layers.used[index]) continue;
          maps[index] = renderer->create_texture(8, 8,
              reinterpret_cast<const uint8_t*>(layers.maps[index].data()), 1);
          require(maps[index] >= 0, "Could not upload synthetic menu maps");
        }
        renderer->clear(true, 0, 0, 0);
        sdlfe::draw_menu_background_gpu(*renderer, hd_texture, maps, layers, {0, 0, 8, 8});
        std::vector<uint32_t> gpu, cpu;
        int width = 0, height = 0;
        require(renderer->read_back(&gpu, &width, &height) && width == size[0] && height == size[1],
                "GPU menu readback lost output dimensions");
        require(platform::compose_menu_background(image, &source, blits, frame.data(), 8, 8,
                    stride * 2, rgb565, unsigned(width), unsigned(height), &cpu) && cpu.size() == gpu.size(),
                "CPU menu reference failed at the same output size");
        // CPU rounds the bilinear sample before gain; hardware rounds after
        // blending. Allow 4/255 per RGB channel for filtering precision, gain
        // UNORM quantization, delta rounding and render-target rounding.
        for (size_t at = 0; at < cpu.size(); ++at) {
          const uint32_t expected = (cpu[at] & 0xff00ff00u) |
              ((cpu[at] & 255u) << 16) | ((cpu[at] >> 16) & 255u);
          require((gpu[at] >> 24) == 255, "GPU menu lost opaque output alpha");
          for (unsigned shift : {0u, 8u, 16u})
            require(std::abs(int((gpu[at] >> shift) & 255u) - int((expected >> shift) & 255u)) <= 4,
                    "GPU/CPU menu pixel mismatch (gain, glow, native overlay or scroll wrap)");
        }
        if (size[0] == 31 && rgb565 && offset == 7 && !brighten) {
          auto flat_image = image;
          const std::vector<uint32_t> flat_rgba(256, 0xff208040u);
          for (size_t at = 0; at < 256; ++at) {
            flat_image.rgb[at * 3] = 64;
            flat_image.rgb[at * 3 + 1] = 128;
            flat_image.rgb[at * 3 + 2] = 32;
          }
          const int32_t flat_texture = renderer->create_texture(16, 16,
              reinterpret_cast<const uint8_t*>(flat_rgba.data()), 1);
          require(flat_texture >= 0, "Could not upload flat menu coverage fixture");
          // Original 1:1 frame aspect fits into 31x27 as a 27x27 rectangle.
          // Only the background extends into the two columns on either side.
          const platform::MenuBackgroundLayerRect fitted{2.f * 8 / 31, 0, 27.f * 8 / 31, 8};
          const platform::MenuBackgroundLayerRect covered{0, -2.f * 8 / 27, 8, 31.f * 8 / 27};
          renderer->clear(true, 0, 0, 0);
          sdlfe::draw_menu_background_gpu(*renderer, flat_texture, maps, layers, fitted, &covered);
          require(renderer->read_back(&gpu, &width, &height) && width == 31 && height == 27,
                  "Cover extension changed output dimensions");
          require(platform::compose_menu_background(flat_image, &source, blits, frame.data(),
                      8, 8, stride * 2, true, 27, 27, &cpu),
                  "CPU menu reference failed at the fitted output size");
          for (int y = 0; y < 27; ++y) {
            for (int x = 0; x < 31; ++x) {
              const uint32_t pixel = gpu[size_t(y) * 31 + x];
              if (x < 2 || x >= 29) {
                require(pixel == 0xff408020u, "Cover extension left a pillar or drew native artwork in it");
              } else {
                const uint32_t reference = cpu[size_t(y) * 27 + x - 2];
                const uint32_t expected = (reference & 0xff00ff00u) |
                    ((reference & 255u) << 16) | ((reference >> 16) & 255u);
                for (unsigned shift : {0u, 8u, 16u})
                  require(std::abs(int((pixel >> shift) & 255u) - int((expected >> shift) & 255u)) <= 4,
                          "Menu cover moved native artwork, lighting or control pixel correspondence");
              }
            }
          }
          renderer->release_texture(flat_texture);
        }
        for (int32_t map : maps)
          if (map >= 0) renderer->release_texture(map);
      }
    }
    }
    renderer->release_texture(hd_texture);
  }
  require(SDL_SetWindowSize(window, 32, 32) && SDL_SyncWindow(window), SDL_GetError());
}

void check_hemisphere_mid_scene_flush(SDL_Window *window, sdlfe::RendererBackend backend) {
  struct RestoreView {
    zmth::Projection projection = zmth::projection();
    zmth::Mat34 camera = zmth::view().camera;
    ~RestoreView() {
      zmth::projection() = projection;
      zmth::view().camera = camera;
    }
  } restore;
  const float world[] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
  const float camera[] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 3, 0};
  zmth::view().camera = {{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, -3, 0}};
  auto &projection = zmth::projection();
  projection = {};
  projection.near_z = 1;
  projection.far_z = 100;
  projection.fx_near = projection.fy_near = projection.cx = projection.cy = 16;
  // Two draws contribute 72 square units each. Only their combined area
  // qualifies, so losing either packet prevents publication.
  const float positions[] = {-6, 0, 10, 6, 0, 10, -6, 0, 22};
  const std::uint32_t corners[] = {2, 1, 0};
  const auto resource = cc::geometry::register_resource(
      positions, 3, nullptr, 0, {{3, corners}});
  // The blue packet has the same area, split between a two-sided fan and
  // an even strip in the same draw range. Both windings must contribute.
  const float merged_positions[] = {
      -6, 0, 10, 0, 0, 10, -6, 0, 22,
       0, 0, 10, 0, 0, 16,  6, 0, 10, 6, 0, 16,
  };
  const std::uint32_t strip_corners[] = {6, 5, 4, 3};
  const auto merged = cc::geometry::register_resource(
      merged_positions, 7, nullptr, 0,
      {{3, corners, nullptr, nullptr, false, true, 0},
       {4, strip_corners, nullptr, nullptr, true, true, 0}});
  require(merged->ranges.size() == 1 && merged->ranges[0].count == 9,
          "Hemisphere fixture must merge the fan and strip into one draw range");
  platform::ModelDrawContext context{};
  context.ordinary = true;
  context.opacity = 1;
  context.model_to_camera = camera;
  context.model_to_world = world;
  context.near_z = projection.near_z;
  context.clip_near = projection.near_z;
  context.far_z = projection.far_z;
  context.fx_near = context.fy_near = context.cx = context.cy = 16;
  for (const std::string_view mode : {"legacy", "partial", "gpu", "cpu-reference"}) {
    sdlfe::CoreCriticalAssets assets;
    assets.lighting = "flat";
    assets.geometry = mode;
    assets.dynamic_lighting_explicit = true;
    assets.dynamic_lighting = false;
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->mission_scene_changed({1, 1}, true);
    renderer->set_viewport(0, 0, 32, 32);
    const std::uint8_t red[] = {255, 0, 0, 255};
    const std::uint8_t blue[] = {0, 0, 255, 255};
    mw34::materials::set_active_surface_key({1, 1, 1, 1001});
    const int red_texture = renderer->create_named_texture("flush-red", 1, 1, red, 1);
    mw34::materials::set_active_surface_key({1, 1, 1, 1002});
    const int blue_texture = renderer->create_named_texture("flush-blue", 1, 1, blue, 1);
    mw34::materials::clear_active_surface_key();
    const auto draw = [&](int texture, const std::shared_ptr<const cc::geometry::Resource> &mesh) {
      if (mode == "legacy") {
        platform::TLVertex vertices[3]{};
        for (int index = 0; index < 3; ++index) {
          const auto *position = positions + 3 * index;
          const float depth = 1.f / position[2];
          vertices[index] = {16 + 16 * position[0] * depth, 16 + 16 * 3 * depth,
                             depth, depth, 0xffffffff, 0, 0, 0};
        }
        platform::DrawState state{};
        state.texture = texture;
        renderer->draw(platform::Primitive::kFan, vertices, 3, state);
      } else {
        require(renderer->submit_model_geometry(mesh, context, {{texture}}, {}) ==
                    cc::geometry::Submission::submitted,
                "Hemisphere fixture must use the native geometry handoff");
      }
    };
    renderer->begin_scene();
    draw(red_texture, resource);
    renderer->flush();
    draw(blue_texture, merged);
    require(!cc_mw3_re::testing::displayed_ground_albedo(*renderer),
            "A split scene must keep its current lighting until it ends");
    renderer->end_scene();
    const auto measured = cc_mw3_re::testing::displayed_ground_albedo(*renderer);
    require(measured && std::abs((*measured)[0] - .5f) < 1e-5 &&
                (*measured)[1] == 0 && std::abs((*measured)[2] - .5f) < 1e-5,
            "Both sides of a mid-scene flush must contribute the same world area in every mode");
  }
  std::fprintf(stderr, "check_hemisphere_mid_scene_flush: passed (4 geometry modes, render thread %s)\n",
               threaded_checks ? "on" : "off");
}

void check_scene(SDL_Window *window, sdlfe::RendererBackend backend) {
  auto renderer = make_check_renderer(window, backend);
  renderer->set_viewport(0, 0, 32, 32);
  renderer->clear(true, 0, 0, 255);
  renderer->begin_scene();
  quad(*renderer, 8, 24, .75f, 0xff00ff00);
  quad(*renderer, 4, 28, .25f, 0xffff0000);
  renderer->end_scene();
  auto pixel = [&](int x, int y) {
    std::vector<uint32_t> pixels;
    int width = 0, height = 0;
    require(renderer->read_back(&pixels, &width, &height) && width == 32 &&
                height == 32,
            "Could not read the Vulkan scene");
    return pixels.at(y * width + x);
  };
  require(pixel(16, 16) == 0xff00ff00 && pixel(6, 6) == 0xffff0000 &&
              pixel(2, 2) == 0xff0000ff,
          "Draw order or reversed depth changed");

  require(renderer->hold_frame(), "Could not hold the composed frame");
  renderer->clear(false, 0, 0, 0);
  const uint8_t yellow[] = {255, 255, 0, 255};
  const uint8_t cyan[] = {0, 255, 255, 255};
  const auto first = renderer->create_texture(1, 1, yellow, 1);
  platform::DrawState textured{};
  textured.texture = first;
  quad(*renderer, 12, 20, .125f, 0xffffffff, textured);
  renderer->release_texture(first);
  require(pixel(16, 16) == 0xffffff00 && pixel(6, 6) == 0xffff0000,
          "Depth-only clear changed color or a released texture lost its "
          "queued draw");
  textured.texture = renderer->create_texture(1, 1, cyan, 1);
  quad(*renderer, 12, 20, .5f, 0xffffffff, textured);
  renderer->release_texture(textured.texture);
  require(pixel(16, 16) == 0xff00ffff, "Reused slot kept stale texture pixels");
  require(renderer->restore_frame() && pixel(16, 16) == 0xff00ff00,
          "Restored frame lost its saved pixels");
  renderer->drop_frame();

  renderer->reset_scene_resources();
  renderer->clear(true, 0, 0, 0);
  textured.texture = renderer->create_texture(1, 1, cyan, 1);
  quad(*renderer, 12, 20, .5f, 0xffffffff, textured);
  renderer->release_texture(textured.texture);
  require(pixel(16, 16) == 0xff00ffff && pixel(6, 6) == 0xff000000,
          "A new scene inherited the previous color or texture");

  renderer->clear(true, 0, 0, 255);
  const uint8_t premultiplied_red[] = {128, 0, 0, 128};
  platform::DrawState hud{};
  hud.texture = renderer->create_texture(1, 1, premultiplied_red, 4);
  hud.address_u = hud.address_v = 3;
  hud.sharp = hud.blend = hud.depth_always = true;
  hud.depth_write = false;
  quad(*renderer, 0, 32, 0, 0xffffffff, hud);
  renderer->release_texture(hud.texture);
  require(pixel(16, 16) == 0xff80007f,
          "The sharp HUD layer lost its premultiplied color or alpha");

  // A cropped 4x1 resource drawn over 13x32 pixels has different X/Y
  // densities. A full-resource/window ratio incorrectly blurs this edge.
  const uint8_t cropped[] = {0, 255, 0, 255, 128, 0,   0, 128,
                             0, 0,   0, 0,   0,   255, 0, 255};
  hud.texture = renderer->create_texture(4, 1, cropped, 4);
  const platform::TLVertex sprite[] = {
      {.25f, 0, 0, 1, 0xffffffff, 0, .25f, 0},
      {13.25f, 0, 0, 1, 0xffffffff, 0, .75f, 0},
      {13.25f, 32, 0, 1, 0xffffffff, 0, .75f, 1},
      {.25f, 32, 0, 1, 0xffffffff, 0, .25f, 1}};
  renderer->clear(true, 0, 0, 255);
  renderer->draw(platform::Primitive::kFan, sprite, 4, hud);
  renderer->release_texture(hud.texture);
  require(pixel(5, 16) == 0xff80007f && pixel(6, 16) == 0xff60009f &&
              pixel(8, 16) == 0xff0000ff,
          "Sharp sprite density, crop or transparent-edge color changed");

  renderer->clear(true, 200, 100, 50);
  const uint8_t shadow_color[] = {128, 255, 128, 128};
  platform::DrawState shadow{};
  shadow.texture = renderer->create_texture(1, 1, shadow_color, 4);
  shadow.multiply = true;
  quad(*renderer, 0, 32, .5f, 0xffffffff, shadow);
  renderer->release_texture(shadow.texture);
  require(pixel(16, 16) == 0xff646419,
          "The multiply blend changed stock color or alpha");

  // Vary reciprocal W so a screen-linear shader would give a different sample.
  platform::TLVertex triangle[] = {{0, 0, .5f, 1, 0xffff0000, 0xff000000, 0, 0},
                                   {32, 0, .5f, .25f, 0xff0000ff, 0, 0, 0},
                                   {0, 32, .5f, .25f, 0xff0000ff, 0, 0, 0}};
  renderer->clear(true, 0, 0, 0);
  renderer->draw(platform::Primitive::kFan, triangle, 3, {});
  require(pixel(8, 8) == 0xffc70038,
          "Diffuse interpolation lost perspective correction");
  for (auto &vertex : triangle)
    vertex.diffuse = 0xffffffff;
  renderer->clear(true, 0, 0, 0);
  platform::DrawState fogged{};
  fogged.fog = true;
  renderer->set_fog_color(0, 0, 0);
  renderer->draw(platform::Primitive::kFan, triangle, 3, fogged);
  require(pixel(8, 8) == 0xffc7c7c7,
          "Fog interpolation lost perspective correction");

  const auto ready =
      "cc-adapter-ready-" + std::to_string(SDL_GetPerformanceCounter());
  require(!std::filesystem::exists(ready), "Ready marker path already exists");
  sdlfe::set_ready_file(ready);
  renderer->present();
  sdlfe::set_ready_file("");
  require(!std::filesystem::remove(ready),
          "A hidden frame signaled first presentation");
  require(renderer->presentation_count() == 0,
          "A hidden frame counted as a presentation");

  if (backend == sdlfe::RendererBackend::core_critical_wsi) {
    require(SDL_ShowWindow(window) && SDL_SyncWindow(window), SDL_GetError());
    require(SDL_MinimizeWindow(window) && SDL_SyncWindow(window),
            SDL_GetError());
    SDL_PumpEvents();
    require((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0,
            "The test window did not minimize");
    sdlfe::set_ready_file(ready);
    renderer->present();
    require(!std::filesystem::exists(ready),
            "A minimized frame signaled first presentation");
    require(renderer->presentation_count() == 0,
            "A minimized frame counted as a presentation");
    require(SDL_RestoreWindow(window) && SDL_SyncWindow(window),
            SDL_GetError());
    for (int i = 0; i < 30 && !std::filesystem::exists(ready); ++i) {
      SDL_PumpEvents();
      renderer->present();
      SDL_Delay(10);
    }
    sdlfe::set_ready_file("");
    require(std::filesystem::remove(ready),
            "A restored Vulkan window did not present");
    require(renderer->presentation_count() > 0,
            "A restored frame did not count as a presentation");
    for (int size : {64, 48, 32}) {
      require(SDL_SetWindowSize(window, size, size) && SDL_SyncWindow(window),
              SDL_GetError());
      SDL_PumpEvents();
      const auto before = renderer->presentation_count();
      // Allow transient OUT_OF_DATE results while the window changes size.
      for (int i = 0; i < 30 && renderer->presentation_count() == before; ++i) {
        renderer->present();
        SDL_PumpEvents();
        SDL_Delay(10);
      }
      require(renderer->presentation_count() > before,
              "A resized Vulkan window did not complete a presentation");
    }
    require(pixel(8, 8) == 0xffc7c7c7,
            "Swapchain resizing changed the resident scene");
  }
}

void check_fullscreen_resize(SDL_Window *window,
                             sdlfe::RendererBackend backend) {
  auto renderer = make_check_renderer(window, backend);
  require(SDL_ShowWindow(window) && SDL_SyncWindow(window), SDL_GetError());

  // Draws a scene at the window's current size and waits until it is
  // presented, so each stage rebuilds the frame targets for the new extent
  // as well as the presentation target.
  auto draw_and_present = [&](const char *stage) {
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(window, &width, &height);
    renderer->set_viewport(0, 0, width, height);
    renderer->clear(true, 0, 0, 0);
    renderer->begin_scene();
    quad(*renderer, 0, 32, .5f, 0xff204080);
    renderer->end_scene();
    const auto before = renderer->presentation_count();
    for (int attempt = 0;
         attempt < 30 && renderer->presentation_count() == before; ++attempt) {
      SDL_PumpEvents();
      renderer->present();
      SDL_Delay(10);
    }
    require(renderer->presentation_count() > before, stage);
  };

  // A windowed frame first, so the fullscreen switch resizes a presentation
  // target that is already bound rather than creating the first one.
  draw_and_present("The windowed Vulkan presentation target did not present");

  // Match SdlWindow::switch_fullscreen: finish renderer work before SDL can
  // synchronously resize the window and its Vulkan/DXGI presentation target.
  renderer->drain();
  require(SDL_SetWindowFullscreen(window, true) && SDL_SyncWindow(window),
          SDL_GetError());
  SDL_PumpEvents();
  int fullscreen_width = 0, fullscreen_height = 0;
  SDL_GetWindowSizeInPixels(window, &fullscreen_width, &fullscreen_height);
  require((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0 &&
              fullscreen_width > 64 && fullscreen_height > 48,
          "The fullscreen fixture did not reach a desktop-sized drawable");
  draw_and_present("The fullscreen Vulkan presentation target did not present");

  renderer->drain();
  require(SDL_SetWindowFullscreen(window, false) &&
              SDL_SetWindowSize(window, 64, 48) && SDL_SyncWindow(window),
          SDL_GetError());
  SDL_PumpEvents();
  require((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) == 0,
          "The fullscreen fixture did not return to windowed mode");
  draw_and_present("The restored window's Vulkan presentation target did not present");
}

} // namespace

namespace {
void check_quality(SDL_Window *window, sdlfe::RendererBackend backend,
                   const sdlfe::CoreCriticalQuality &quality) {
  require(SDL_SetWindowSize(window, 64, 64) && SDL_SyncWindow(window),
          SDL_GetError());
  for (const auto invalid : {sdlfe::CoreCriticalQuality{"smaa", "1"},
                             sdlfe::CoreCriticalQuality{"fsr4", "1"},
                             sdlfe::CoreCriticalQuality{"off", "0"},
                             sdlfe::CoreCriticalQuality{"off", "3"},
                             sdlfe::CoreCriticalQuality{"off", "16junk"}}) {
    bool rejected = false;
    try {
      auto unsupported = make_check_renderer(window, backend, invalid);
    } catch (const std::exception &error) {
      rejected = std::string_view(error.what()).find("--cc-") == 0;
    }
    require(rejected, "An unsupported quality request was silently accepted");
  }
  auto original = make_check_renderer(window, backend);
  original->set_viewport(0, 0, 64, 64);
  original->clear(true, 0, 0, 0);
  std::vector<uint32_t> original_pixels;
  int original_width = 0, original_height = 0;
  require(
      original->read_back(&original_pixels, &original_width, &original_height),
      "The original-quality renderer did not initialize");
  auto renderer = make_check_renderer(window, backend, quality);
  renderer->set_viewport(0, 0, 64, 64);
  renderer->clear(true, 0, 0, 0);
  std::vector<uint8_t> checker(64 * 64 * 4, 255);
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x)
      for (int channel = 0; channel < 3; ++channel)
        checker[(y * 64 + x) * 4 + channel] = ((x + y) & 1) ? 255 : 0;
  platform::DrawState filtered{};
  filtered.texture = renderer->create_texture(64, 64, checker.data(), 1);
  const platform::TLVertex tiled[] = {{0, 0, .5f, 1, 0xffffffff, 0, 0, 0},
                                      {64, 0, .5f, 1, 0xffffffff, 0, 16, 0},
                                      {64, 64, .5f, 1, 0xffffffff, 0, 16, 16},
                                      {0, 64, .5f, 1, 0xffffffff, 0, 0, 16}};
  renderer->draw(platform::Primitive::kFan, tiled, 4, filtered);
  renderer->release_texture(filtered.texture);
  std::vector<uint32_t> pixels;
  int width = 0, height = 0;
  require(renderer->read_back(&pixels, &width, &height) && width == 64 &&
              height == 64,
          "Quality readback changed game-facing output dimensions");
  if (quality.anisotropy != "1") {
    const auto value = pixels[32 * 64 + 32] & 255U;
    require(value >= 120 && value <= 135,
            "AF failed to filter the minified checker texture");
    const auto stats = renderer->quality_statistics();
    require(
        stats.anisotropic_samplers > 0 && stats.mip_levels >= 6,
        "World filtering did not create anisotropic samplers and mip levels");
  }

  renderer->clear(true, 0, 0, 0);
  const platform::TLVertex diagonal[] = {{33, 1, .5f, 1, 0xffffffff, 0, 0, 0},
                                         {63, 56, .5f, 1, 0xffffffff, 0, 0, 0},
                                         {33, 63, .5f, 1, 0xffffffff, 0, 0, 0}};
  renderer->draw(platform::Primitive::kFan, diagonal, 3, {});
  renderer->end_scene();
  // A rasterized opaque glyph over the left half must stay byte-exact after AA.
  std::vector<uint8_t> glyph(64 * 64 * 4);
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 32; ++x) {
      glyph[(y * 64 + x) * 4 + 1] = x + y / 2 < 28 ? 255 : 0;
      glyph[(y * 64 + x) * 4 + 3] = 255;
    }
  platform::DrawState hud{};
  hud.texture = renderer->create_texture(64, 64, glyph.data(), 4);
  hud.sharp = hud.blend = hud.depth_always = true;
  hud.depth_write = false;
  hud.address_u = hud.address_v = 3;
  quad(*renderer, 0, 64, 0, 0xffffffff, hud);
  renderer->release_texture(hud.texture);
  require(renderer->read_back(&pixels, &width, &height),
          "Quality frame did not read back");
  unsigned intermediate = 0;
  for (int y = 0; y < 64; ++y)
    for (int x = 0; x < 64; ++x) {
      const auto pixel = pixels[y * 64 + x];
      if (x < 32)
        require(pixel == (x + y / 2 < 28 ? 0xff00ff00U : 0xff000000U),
                "World antialiasing changed sharp HUD pixels");
      else if ((pixel & 255U) > 0 && (pixel & 255U) < 255)
        ++intermediate;
    }
  if (quality.antialiasing != "off")
    require(intermediate > 0,
            "World antialiasing did not smooth the authored diagonal");
  if (quality.antialiasing == "fxaa")
    require(renderer->quality_statistics().fxaa_passes >= 2,
            "World FXAA pass did not execute");
  original->clear(true, 1, 2, 3);
  require(
      original->read_back(&original_pixels, &original_width,
                          &original_height) &&
          original_width == 64 && original_height == 64 &&
          original_pixels[0] == 0xff010203,
      "Another renderer's quality changed the original renderer's readback");
  require(original->quality_statistics().fxaa_passes == 0 &&
              original->quality_statistics().anisotropic_samplers == 0,
          "Quality settings leaked between renderer instances");
  original.reset();
  require(renderer->hold_frame(), "Could not hold an antialiased frame");
  renderer->clear(true, 0, 0, 0);
  require(renderer->restore_frame(), "Could not restore an antialiased frame");
  std::vector<uint32_t> restored;
  require(renderer->read_back(&restored, &width, &height) && pixels == restored,
          "Held quality frame did not preserve its resolved pixels");
  const auto hud_passes = renderer->quality_statistics().fxaa_passes;
  renderer->clear_depth_rect(0, 0, 16, 16);
  renderer->end_scene();
  require(
      renderer->read_back(&restored, &width, &height) && pixels == restored &&
          renderer->quality_statistics().fxaa_passes == hud_passes,
      "A depth-only batch after HUD composition dirtied or filtered its color");
  for (const uint8_t alpha : {uint8_t(128), uint8_t(0)}) {
    const uint8_t translucent[] = {64, 32, 16, alpha};
    platform::DrawState straight{};
    straight.texture = renderer->create_texture(1, 1, translucent, 4);
    renderer->clear(true, 0, 0, 0);
    quad(*renderer, 0, 64, .5f, 0xffffffff, straight);
    renderer->release_texture(straight.texture);
    require(renderer->read_back(&restored, &width, &height) &&
                restored[32 * 64 + 32] == (uint32_t(alpha) << 24 | 0x00402010U),
            "The straight-alpha held-frame input was not preserved");
    require(renderer->hold_frame(), "Could not hold straight-alpha pixels");
    renderer->clear(true, 0, 0, 0);
    require(renderer->restore_frame(),
            "Could not restore straight-alpha pixels");
    std::vector<uint32_t> copied;
    require(renderer->read_back(&copied, &width, &height) && copied == restored,
            "Held-frame restore changed straight-alpha or alpha-zero RGB");
  }

  auto depth_clear_case = [&](bool clear_depth) {
    const auto before = renderer->quality_statistics().fxaa_passes;
    renderer->clear(true, 0, 0, 0);
    renderer->draw(platform::Primitive::kFan, diagonal, 3, {});
    renderer->end_scene();
    if (clear_depth)
      renderer->clear_depth_rect(0, 0, 16, 16);
    quad(*renderer, 0, 4, .5f, 0xff000000);
    std::vector<uint32_t> result;
    require(renderer->read_back(&result, &width, &height),
            "Depth-clear frame did not read back");
    if (quality.antialiasing == "fxaa")
      require(renderer->quality_statistics().fxaa_passes - before == 1,
              "A depth-only clear triggered extra world FXAA");
    return result;
  };
  const auto without_depth_clear = depth_clear_case(false);
  require(depth_clear_case(true) == without_depth_clear,
          "A depth-only rectangle clear changed unaffected color pixels");
  const auto previous_stats = renderer->quality_statistics();
  renderer->reset_scene_resources();
  renderer->clear(true, 10, 20, 30);
  require(renderer->read_back(&restored, &width, &height) &&
              restored[0] == 0xff0a141e,
          "A quality scene reload retained old pixels");
  require(renderer->quality_statistics().fxaa_passes >=
              previous_stats.fxaa_passes,
          "Quality counters were lost during scene reload");
  require(SDL_ShowWindow(window) && SDL_SyncWindow(window), SDL_GetError());
  for (const auto size : {std::array{64, 64}, std::array{48, 72}}) {
    require(SDL_SetWindowSize(window, size[0], size[1]) &&
                SDL_SyncWindow(window),
            SDL_GetError());
    SDL_PumpEvents();
    renderer->clear(true, 10, 20, 30);
    const auto before = renderer->presentation_count();
    for (int i = 0; i < 30 && renderer->presentation_count() == before; ++i) {
      renderer->present();
      SDL_PumpEvents();
      SDL_Delay(10);
    }
    require(renderer->presentation_count() > before,
            "Quality presentation did not survive resize");
    require(renderer->read_back(&restored, &width, &height) &&
                width == size[0] && height == size[1],
            "Quality resize changed game-facing readback dimensions");
  }
}
} // namespace

namespace {
std::string surface_metadata(const char *asset, const char *material,
                             uint64_t mesh_hash, float roughness = .7f,
                             float reflectivity = .04f, float metallic = 0.f,
                             bool bound = true) {
  prepared_fixture::Bytes metadata;
  metadata.value.assign("BWSFM1", 6);
  metadata.value.append(2, char(0));
  metadata.u32(1);
  metadata.u32(1);
  metadata.u32(1);
  metadata.u32(0);
  metadata.u64(mesh_hash);
  metadata.u32(bound ? 0 : mw34::materials::no_surface_material);
  auto text = [&](const char *value) {
    metadata.u32(uint32_t(std::strlen(value)));
    metadata.value += value;
  };
  text(asset);
  text(material);
  metadata.u32(0xffffffffU);
  metadata.u32(0xffffffffU);
  metadata.f32(0);
  metadata.f32(0);
  metadata.f32(0);
  metadata.u32(1);
  metadata.f32(1);
  metadata.f32(1);
  metadata.f32(0);
  metadata.f32(0);
  metadata.u32(1);
  metadata.u32(1);
  metadata.f32(0);
  metadata.f32(0);
  metadata.f32(1);
  metadata.f32(1);
  metadata.f32(0);
  metadata.f32(1);
  metadata.f32(1);
  metadata.f32(1);
  metadata.f32(0);
  metadata.f32(0);
  metadata.f32(roughness);
  metadata.f32(reflectivity);
  metadata.f32(metallic);
  return metadata.value;
}

void check_terrain_surface_normals(SDL_Window *window,
                                   sdlfe::RendererBackend backend) {
  const auto folder = std::filesystem::temp_directory_path() /
                      ("cc-terrain-normal-check-" +
                       std::to_string(SDL_GetPerformanceCounter()));
  require(std::filesystem::create_directory(folder),
          "Terrain normal fixture directory already exists");
  struct Files {
    std::filesystem::path folder;
    ~Files() {
      std::error_code error;
      std::filesystem::remove_all(folder, error);
#if defined(_WIN32)
      _putenv_s("MW34_WORLD_NORMALS", "");
#else
      unsetenv("MW34_WORLD_NORMALS");
#endif
    }
  } files{folder};

  // Model fixture so PreparedModels admits per-pixel lighting
  std::ofstream(folder / "mesh.bin", std::ios::binary)
      << prepared_fixture::mesh(2, 0xffff0000);
  std::ofstream(folder / "textures.bin", std::ios::binary)
      << prepared_fixture::textures();
  std::ofstream(folder / "normals.bin", std::ios::binary)
      << prepared_fixture::normals(0xffd980d9);

  // Primary t1m1 ground terrain tile SurfaceKey: ggter1, 128x128, format 1
  // (RGB565), hash 0x6335d0d1f5c866
  const mw34::materials::SurfaceKey t1m1_terrain_key{128, 128, 1,
                                                     0x6335d0d1f5c866ULL};
  const auto page_path = folder / "page-0.bin";
  const auto world_path = folder / "world.txt";

  // Build valid BWSNR2 page containing t1m1_terrain_key and non-neutral normal
  // (0xffd980d9)
  {
    prepared_fixture::Bytes out;
    out.value.assign("BWSNR2\0\0", 8);
    out.u32(1); // 1 key
    out.u32(t1m1_terrain_key.width);
    out.u32(t1m1_terrain_key.height);
    out.u32(t1m1_terrain_key.format);
    out.u32(uint32_t(t1m1_terrain_key.hash & 0xffffffff));
    out.u32(uint32_t(t1m1_terrain_key.hash >> 32));
    out.name("terrain0");

    out.value.append("BWNRM2\0\0", 8);
    out.u32(1); // batches
    out.u32(1); // images count
    out.u32(0); // binding: batch 0 -> image 0
    out.name("terrain0");
    out.u32(1); // width 1
    out.u32(1); // height 1
    uint64_t hash = 0xcbf29ce484222325ULL;
    const uint32_t normal_pixel = 0xffd980d9;
    for (unsigned shift = 0; shift < 32; shift += 8) {
      hash ^= uint8_t(normal_pixel >> shift);
      hash *= 0x100000001b3ULL;
    }
    out.u64(hash);
    out.u32(normal_pixel);

    std::ofstream pf(page_path, std::ios::binary);
    pf.write(out.value.data(), out.value.size());
  }

  // Build manifest
  {
    std::ofstream wf(world_path);
    wf << "MW34SNP1\npage-0.bin\n";
  }

#if defined(_WIN32)
  _putenv_s("MW34_WORLD_NORMALS", world_path.string().c_str());
#else
  setenv("MW34_WORLD_NORMALS", world_path.string().c_str(), 1);
#endif

  sdlfe::CoreCriticalAssets options;
  options.textures = (folder / "textures.bin").u8string();
  options.models.push_back(
      {"authored", "0", (folder / "mesh.bin").u8string(), options.textures});
  options.normals.push_back(
      {"authored", "0", (folder / "normals.bin").u8string()});
  options.lighting = "normal";
  // The screen-aligned fixture faces -Z. Light that face so perturbations
  // affect direct illumination rather than comparing two ambient-only images.
  options.sun_azimuth = "-90";

  auto renderer = make_check_renderer(window, backend, {}, options);
  require(renderer->asset_statistics().world_normal_decoded_bytes == 0,
          "World pages decoded before first material lookup");
#if defined(_WIN32)
  _putenv_s("MW34_WORLD_NORMALS", (folder / "missing.txt").string().c_str());
#else
  setenv("MW34_WORLD_NORMALS", (folder / "missing.txt").string().c_str(), 1);
#endif
  renderer->set_viewport(0, 0, 64, 64);
  renderer->clear(true, 0, 0, 0);

  // Producer active surface key channel
  mw34::materials::set_active_surface_key(t1m1_terrain_key);
  std::vector<uint8_t> green_data(128 * 128 * 4);
  for (size_t i = 0; i < 128 * 128; ++i) {
    green_data[i * 4 + 0] = 34;
    green_data[i * 4 + 1] = 139;
    green_data[i * 4 + 2] = 34;
    green_data[i * 4 + 3] = 255;
  }
  const auto tex =
      renderer->create_named_texture("ggter1", 128, 128, green_data.data(), 1);
  mw34::materials::clear_active_surface_key();
  // Issue 461: admission only marks the mission preload pending; reading pages
  // in texture arrival order re-read pages once a mission outgrew the limit.
  require(renderer->asset_statistics().world_normal_decoded_bytes == 0 &&
              renderer->asset_statistics().world_normal_loaded_pages == 0 &&
              renderer->asset_statistics().world_normal_page_loads == 0,
          "Authenticated texture admission read its world normal page before the mission preload");

  // The post-load mission callback (empty MissionIdentity covers Instant Action
  // as well) reads the matching page once and uploads its GPU normal texture
  // before the first draw.
  renderer->mission_changed(platform::MissionIdentity{});
  require(renderer->asset_statistics().world_normal_decoded_bytes == 4 &&
              renderer->asset_statistics().world_normal_peak_decoded_bytes == 4 &&
              renderer->asset_statistics().world_normal_loaded_pages == 1 &&
              renderer->asset_statistics().world_normal_page_loads == 1,
          "Mission normal preload did not read the matching world normal page exactly once");
  renderer->clear(true, 0, 0, 0);

  platform::DrawState state{};
  state.texture = tex;
  quad(*renderer, 0, 64, .5f, 0xffffffff, state);
  std::vector<uint32_t> pixels;
  int width = 0, height = 0;
  require(renderer->read_back(&pixels, &width, &height),
          "Could not read back terrain normal frame");

  const auto normal_pixels = pixels;
  auto stats = renderer->asset_statistics();
  require(stats.normal_draws > 0, "Terrain surface normal binding test failed "
                                  "with 0 matched normal bindings");
  require(stats.world_normal_decoded_bytes == 4 &&
              stats.world_normal_peak_decoded_bytes == 4 &&
              stats.world_normal_loaded_pages == 1,
          "World page decoded-byte/loaded-page accounting is incorrect");
  // Issue 461: the first world scene and its draws reuse the normal uploaded by
  // the mission preload instead of reading the page again.
  require(stats.world_normal_page_loads == 1,
          "First world scene or draw re-read an already-uploaded world normal page");

  // Test3: reject stale bindings on same-handle texture updates
  const auto base_draws = stats.normal_draws;
  require(base_draws > 0, "base normal_draws > 0");
  const auto saved_green = green_data;
  green_data[0] ^= 0xFF;
  green_data[1] ^= 0xFF;
  green_data[2] ^= 0xFF; // edited RGBA
  auto bad_key = t1m1_terrain_key;
  bad_key.hash ^= 1;
  mw34::materials::set_active_surface_key(bad_key);
  renderer->update_texture(tex, 128, 128, green_data.data());
  mw34::materials::clear_active_surface_key();
  renderer->clear(true, 0, 0, 0);
  quad(*renderer, 0, 64, .5f, 0xffffffff, state);
  require(renderer->read_back(&pixels, &width, &height),
          "Could not read back updated surface");
  require(renderer->asset_statistics().normal_draws == base_draws,
          "altered-key same-handle update rejected");
  mw34::materials::clear_active_surface_key();
  renderer->update_texture(tex, 128, 128, green_data.data());
  mw34::materials::clear_active_surface_key();
  renderer->clear(true, 0, 0, 0);
  quad(*renderer, 0, 64, .5f, 0xffffffff, state);
  require(renderer->read_back(&pixels, &width, &height),
          "Could not read back updated surface");
  require(renderer->asset_statistics().normal_draws == base_draws,
          "unauthenticated update rejected");
  green_data = saved_green; // restore original RGBA
  mw34::materials::set_active_surface_key(t1m1_terrain_key);
  renderer->update_texture(tex, 128, 128, green_data.data());
  mw34::materials::clear_active_surface_key();
  renderer->clear(true, 0, 0, 0);
  quad(*renderer, 0, 64, .5f, 0xffffffff, state);
  require(renderer->read_back(&pixels, &width, &height),
          "Could not read back updated surface");
  require(renderer->asset_statistics().normal_draws > base_draws,
          "authenticated update accepted");
  require(pixels == normal_pixels, "pixels equal normal_pixels");

  stats = renderer->asset_statistics();

  // Verify reset_scene_resources invalidates epoch and stale texture slot
  // bindings
  renderer->reset_scene_resources();
  require(renderer->asset_statistics().world_normal_decoded_bytes == 0 &&
              renderer->asset_statistics().world_normal_loaded_pages == 0,
          "Scene reset retained decoded world pages");
  renderer->clear(true, 0, 0, 0);
  quad(*renderer, 0, 64, .5f, 0xffffffff, state);
  require(renderer->read_back(&pixels, &width, &height),
          "Could not read back after reset_scene_resources");
  require(renderer->asset_statistics().normal_draws == stats.normal_draws,
          "Scene reset reused a stale surface normal binding");
  require(renderer->asset_statistics().world_normal_decoded_bytes == 0,
          "Stale texture caused a world-page decode after reset");

  // Recreated native textures must acquire the new epoch and reload the
  // catalog.
  mw34::materials::set_active_surface_key(t1m1_terrain_key);
  state.texture =
      renderer->create_named_texture("ggter1", 128, 128, green_data.data(), 1);
  mw34::materials::clear_active_surface_key();
  renderer->mission_changed(platform::MissionIdentity{});
  renderer->clear(true, 0, 0, 0);
  quad(*renderer, 0, 64, .5f, 0xffffffff, state);
  require(renderer->read_back(&pixels, &width, &height) &&
              pixels == normal_pixels &&
              renderer->asset_statistics().normal_draws > stats.normal_draws &&
              renderer->asset_statistics().world_normal_decoded_bytes == 4,
          "New-epoch texture did not reload its world normal page");

  {
    bool rejected = false;
    try {
      auto missing_renderer = make_check_renderer(window, backend, {}, options);
    } catch (const std::runtime_error &) {
      rejected = true;
    }
    require(rejected, "Configured missing world catalog was not rejected "
                      "before mission callbacks");
#if defined(_WIN32)
    _putenv_s("MW34_WORLD_NORMALS", world_path.string().c_str());
#else
    setenv("MW34_WORLD_NORMALS", world_path.string().c_str(), 1);
#endif
    auto repaired_renderer = make_check_renderer(window, backend, {}, options);
    require(repaired_renderer->asset_statistics().world_normal_decoded_bytes ==
                0,
            "Catalog admission decoded pixels before a material lookup");
  }

  std::vector<uint32_t> flat_pixels;
  std::vector<uint32_t> flat_blended_pixels;
  std::vector<uint32_t> flat_additive_pixels;
  // Flat sun lighting control: normal maps are disabled, but the sun is on.
  {
    auto flat_options = options;
    flat_options.lighting = "flat";
    auto flat_renderer = make_check_renderer(window, backend, {}, flat_options);
    flat_renderer->set_viewport(0, 0, 64, 64);
    flat_renderer->clear(true, 0, 0, 0);
    mw34::materials::set_active_surface_key(t1m1_terrain_key);
    const auto flat_tex = flat_renderer->create_named_texture(
        "ggter1", 128, 128, green_data.data(), 1);
    mw34::materials::clear_active_surface_key();
    platform::DrawState flat_state{};
    flat_state.texture = flat_tex;
    quad(*flat_renderer, 0, 64, .5f, 0xffffffff, flat_state);
    require(flat_renderer->read_back(&pixels, &width, &height),
            "Could not read back flat terrain frame");
    flat_pixels = pixels;
    require(pixels != normal_pixels,
            "Visible terrain normal fixture did not differ from flat lighting");
    require(flat_renderer->asset_statistics().normal_draws == 0,
            "Flat lighting produced non-zero normal draws");
    require(flat_renderer->asset_statistics().world_normal_decoded_bytes == 0,
            "Flat lighting decoded a world normal page");

    auto blended_state = flat_state;
    blended_state.blend = true;
    flat_renderer->clear(true, 0x20, 0x40, 0x60);
    quad(*flat_renderer, 0, 64, .5f, 0xffffffff, blended_state);
    require(flat_renderer->read_back(&flat_blended_pixels, &width, &height),
            "Could not read back blended effect fixture");
    require(flat_blended_pixels[32 * width + 32] == 0xff228b22,
            "Blended effect did not preserve its bright texture colour");

    auto additive_state = flat_state;
    additive_state.blend = true;
    additive_state.additive = true;
    flat_renderer->clear(true, 0x20, 0x40, 0x60);
    quad(*flat_renderer, 0, 64, .5f, 0xffffffff, additive_state);
    require(flat_renderer->read_back(&flat_additive_pixels, &width, &height),
            "Could not read back additive effect fixture");
    require(flat_additive_pixels != flat_blended_pixels,
            "Additive effect blend did not preserve ONE/ONE output");
    require(flat_additive_pixels[32 * width + 32] == 0xff42cb82,
            "Additive effect did not retain its bright ONE/ONE colour");
  }

  // Off lighting control: normal_draws == 0
  {
    sdlfe::CoreCriticalAssets off_options;
    off_options.lighting = "off";
    auto off_renderer = make_check_renderer(window, backend, {}, off_options);
    off_renderer->set_viewport(0, 0, 64, 64);
    off_renderer->clear(true, 0, 0, 0);
    mw34::materials::set_active_surface_key(t1m1_terrain_key);
    const auto off_tex = off_renderer->create_named_texture(
        "ggter1", 128, 128, green_data.data(), 1);
    mw34::materials::clear_active_surface_key();
    platform::DrawState off_state{};
    off_state.texture = off_tex;
    quad(*off_renderer, 0, 64, .5f, 0xffffffff, off_state);
    require(off_renderer->read_back(&pixels, &width, &height),
            "Could not read back off terrain frame");
    require(off_renderer->asset_statistics().normal_draws == 0,
            "Off lighting produced non-zero normal draws");
    require(off_renderer->asset_statistics().world_normal_decoded_bytes == 0,
            "Off lighting decoded a world normal page");

    auto blended_state = off_state;
    blended_state.blend = true;
    off_renderer->clear(true, 0x20, 0x40, 0x60);
    quad(*off_renderer, 0, 64, .5f, 0xffffffff, blended_state);
    require(off_renderer->read_back(&pixels, &width, &height),
            "Could not read back unlit blended effect fixture");
    require(pixels == flat_blended_pixels,
            "Flat sun lighting changed translucent effect colour");

    auto additive_state = off_state;
    additive_state.blend = true;
    additive_state.additive = true;
    off_renderer->clear(true, 0x20, 0x40, 0x60);
    quad(*off_renderer, 0, 64, .5f, 0xffffffff, additive_state);
    require(off_renderer->read_back(&pixels, &width, &height),
            "Could not read back unlit additive effect fixture");
    require(pixels == flat_additive_pixels,
            "Flat sun lighting changed additive effect colour");
  }

  // Exercise the normal-enabled sun path too. The opaque control must be
  // visibly lit so these comparisons cannot pass with lighting disabled.
  {
    const auto before_lit = renderer->asset_statistics();
    renderer->clear(true, 0x20, 0x40, 0x60);
    quad(*renderer, 0, 64, .5f, 0xffffffff, state);
    require(renderer->read_back(&pixels, &width, &height),
            "Could not read back sun-lit opaque control");
    const auto lit_control = renderer->asset_statistics();
    require(lit_control.lit_draws > before_lit.lit_draws &&
                lit_control.normal_draws > before_lit.normal_draws &&
                pixels != flat_blended_pixels,
            "Opaque control did not exercise visible sun and normal lighting");

    auto blended_state = state;
    blended_state.blend = true;
    renderer->clear(true, 0x20, 0x40, 0x60);
    quad(*renderer, 0, 64, .5f, 0xffffffff, blended_state);
    require(renderer->read_back(&pixels, &width, &height) &&
                pixels == flat_blended_pixels,
            "Normal-enabled sun lighting changed translucent effect colour");

    blended_state.additive = true;
    renderer->clear(true, 0x20, 0x40, 0x60);
    quad(*renderer, 0, 64, .5f, 0xffffffff, blended_state);
    require(renderer->read_back(&pixels, &width, &height) &&
                pixels == flat_additive_pixels,
            "Normal-enabled sun lighting changed additive effect colour");
    const auto after_effects = renderer->asset_statistics();
    require(after_effects.lit_draws == lit_control.lit_draws &&
                after_effects.normal_draws == lit_control.normal_draws,
            "Blended effects entered the sun lighting pipeline");
  }
  // Optional content absent: normal mode is neutral, not a synthetic pack.
#if defined(_WIN32)
  _putenv_s("MW34_WORLD_NORMALS", "");
#else
  unsetenv("MW34_WORLD_NORMALS");
#endif
  {
    auto neutral_renderer = make_check_renderer(window, backend, {}, options);
    neutral_renderer->set_viewport(0, 0, 64, 64);
    neutral_renderer->clear(true, 0, 0, 0);
    mw34::materials::set_active_surface_key(t1m1_terrain_key);
    platform::DrawState neutral_state{};
    neutral_state.texture = neutral_renderer->create_named_texture(
        "ggter1", 128, 128, green_data.data(), 1);
    mw34::materials::clear_active_surface_key();
    quad(*neutral_renderer, 0, 64, .5f, 0xffffffff, neutral_state);
    require(
        neutral_renderer->read_back(&pixels, &width, &height) &&
            pixels == flat_pixels &&
            neutral_renderer->asset_statistics().normal_draws == 0 &&
            neutral_renderer->asset_statistics().world_normal_decoded_bytes ==
                0,
        "Missing optional world pack did not remain neutral");
  }
  // A real source model/material scope, authenticated by an authored BWSFM1
  // expectation rather than a first-observed UV cache entry.
  {
    struct NativeEnvironment {
      ~NativeEnvironment() {
#if defined(_WIN32)
        _putenv_s("MW34_NATIVE_MATERIALS", "");
        _putenv_s("MW34_NATIVE_MATERIAL_ID", "");
#else
        unsetenv("MW34_NATIVE_MATERIALS");
        unsetenv("MW34_NATIVE_MATERIAL_ID");
#endif
      }
    } native_environment;
    float positions[]{0, 0, 2, 2, 0, 2, 0, 2, 2};
    float uvs[]{0, 0, 1, 0, 0, 1};
    uint32_t indices[]{0, 1, 2};
    zmod::Material material{};
    material.flags = 1;
    zimg::TextureEntry source_texture{};
    std::strcpy(source_texture.name, "ggter1");
    zvid::D3DTexture device_texture{};
    source_texture.surface = &device_texture;
    material.texture = &source_texture;
    zmod::Polygon polygon{};
    polygon.flags = 3;
    polygon.vertex_indices = indices;
    polygon.uvs = uvs;
    polygon.material = &material;
    zmod::Model source_model{};
    const uint32_t one = 1, three = 3;
    std::memcpy(source_model.header + 0x10, &one, 4);
    std::memcpy(source_model.header + 0x14, &three, 4);
    source_model.polygons = &polygon;
    source_model.vertices = positions;
    const auto native_hash = cc_mw3_re::native_mesh_uv_hash(source_model);
    require(native_hash.has_value(),
            "Authored native source hash was unavailable");
    struct Batch {
      std::vector<std::array<float, 8>> vertices;
    };
    std::vector<Batch> canonical(1);
    for (unsigned corner = 0; corner < 3; ++corner)
      canonical[0].vertices.push_back({positions[corner * 3],
                                       positions[corner * 3 + 1],
                                       positions[corner * 3 + 2], 0, 0, 0,
                                       uvs[corner * 2], uvs[corner * 2 + 1]});
    require(*native_hash ==
                mw34::materials::compute_mesh_uv_hash(canonical, 0, 1),
            "Native source hash does not match the canonical BWSFM1 stream");
    uvs[2] = .75f;
    require(
        cc_mw3_re::native_mesh_uv_hash(source_model) != native_hash,
        "Changed live UV coordinates did not change native source identity");
    uvs[2] = 1;
    indices[0] = 3;
    require(!cc_mw3_re::native_mesh_uv_hash(source_model),
            "Native source hash accepted an out-of-range vertex");
    indices[0] = 0;

    const auto metadata =
        surface_metadata("native:fixture", "ggter1", *native_hash);
    const auto metadata_path = folder / "native-material.bin";
    std::ofstream(metadata_path, std::ios::binary)
        .write(metadata.data(), metadata.size());
#if defined(_WIN32)
    _putenv_s("MW34_WORLD_NORMALS", world_path.string().c_str());
    _putenv_s("MW34_NATIVE_MATERIALS", metadata_path.string().c_str());
    _putenv_s("MW34_NATIVE_MATERIAL_ID", "native:fixture");
#else
    setenv("MW34_WORLD_NORMALS", world_path.string().c_str(), 1);
    setenv("MW34_NATIVE_MATERIALS", metadata_path.string().c_str(), 1);
    setenv("MW34_NATIVE_MATERIAL_ID", "native:fixture", 1);
#endif
    auto checked_renderer = make_check_renderer(window, backend, {}, options);
    checked_renderer->set_viewport(0, 0, 64, 64);
    mw34::materials::set_active_surface_key(t1m1_terrain_key);
    device_texture.handle = checked_renderer->create_named_texture(
        "ggter1", 128, 128, green_data.data(), 1);
    mw34::materials::clear_active_surface_key();
    zcls::Node node{};
    std::strcpy(reinterpret_cast<char *>(node.raw), "nativefixture");
    node.model = &source_model;
    platform::ModelDrawContext model_context;
    model_context.node = &node;
    model_context.ordinary = true;
    platform::MaterialDrawContext material_context;
    material_context.model = &source_model;
    material_context.material = &material;
    material_context.texture_entry = &source_texture;
    auto draw_native = [&] {
      checked_renderer->clear(true, 0, 0, 0);
      checked_renderer->begin_model_draw(model_context);
      checked_renderer->begin_material_draw(material_context);
      platform::DrawState native_state;
      native_state.texture = device_texture.handle;
      const platform::TLVertex triangle[] = {
          {0, 0, .5f, 1, 0xffffffff, 0, 0, 0},
          {64, 0, .5f, 1, 0xffffffff, 0, 1, 0},
          {0, 64, .5f, 1, 0xffffffff, 0, 0, 1}};
      checked_renderer->draw(platform::Primitive::kFan, triangle, 3,
                             native_state);
      checked_renderer->end_material_draw();
      checked_renderer->end_model_draw();
      require(checked_renderer->read_back(&pixels, &width, &height),
              "Could not read native UV fixture");
    };
    draw_native();
    const auto qualified = checked_renderer->asset_statistics();
    require(qualified.normal_draws > 0 &&
                qualified.binding_rejected_mismatch == 0,
            "Correct authored native UV binding was rejected");
    uvs[2] = .75f;
    draw_native();
    require(checked_renderer->asset_statistics().normal_draws ==
                    qualified.normal_draws &&
                checked_renderer->asset_statistics().binding_rejected_mismatch >
                    0,
            "Wrong native mesh_uv_hash was accepted");
    uvs[2] = 1;
    material_context.texture_entry = nullptr;
    draw_native();
    require(checked_renderer->asset_statistics().normal_draws ==
                qualified.normal_draws,
            "Mismatched texture-entry identity was accepted");
    material_context.texture_entry = &source_texture;
    draw_native();
    require(checked_renderer->asset_statistics().normal_draws >
                qualified.normal_draws,
            "Restored authored native UV binding was not usable");
    struct DeferredBackendScope {
      platform::Render3D *renderer = zvid::render3d();
      zvid::DrawBuffers buffers = zvid::draw_buffers();
      ~DeferredBackendScope() {
        zvid::set_render3d(renderer);
        zvid::draw_buffers() = buffers;
      }
    } deferred_backend;
    zvid::set_render3d(checked_renderer.get());
    platform::TLVertex deferred_vertices[] = {
        {0, 0, .5f, 1, 0xffffffff, 0, 0, 0},
        {64, 0, .5f, 1, 0xffffffff, 0, 1, 0},
        {0, 64, .5f, 1, 0xffffffff, 0, 0, 1}};
    zvid::draw_buffers().tl =
        reinterpret_cast<zvid::TLVertex *>(deferred_vertices);
    zvid::device_state().primitive = 6;
    require(zvid::transparent_queue().count == 0 &&
                zvid::overlay_list().count == 0,
            "Native deferred fixtures require empty queues");
    checked_renderer->clear(true, 0, 0, 0);
    const auto before_deferred = checked_renderer->asset_statistics();
    checked_renderer->begin_model_draw(model_context);
    checked_renderer->begin_material_draw(material_context);
    for (int i = 0; i < 4; ++i)
      zvid::draw_textured_white(3, &device_texture, 0, .5f, i & 1);
    const auto admission = checked_renderer->asset_statistics();
    require(admission.native_fingerprint_evaluations ==
                before_deferred.native_fingerprint_evaluations + 1,
            "Native model fingerprint was recomputed per polygon");
    auto receipt = checked_renderer->capture_deferred_material_binding(
        device_texture.handle);
    checked_renderer->end_material_draw();
    checked_renderer->end_model_draw();
    zvid::flush_transparent();
    require(checked_renderer->read_back(&pixels, &width, &height),
            "Transparent readback failed");
    const auto after_transparent = checked_renderer->asset_statistics();
    require(after_transparent.deferred_material_admissions >
                    before_deferred.deferred_material_admissions &&
                after_transparent.normal_draws == before_deferred.normal_draws &&
                after_transparent.binding_rejected_mismatch ==
                    before_deferred.binding_rejected_mismatch,
            "Transparent queue lost qualified material admission");
    zvid::flush_overlay();
    require(checked_renderer->read_back(&pixels, &width, &height),
            "Overlay readback failed");
    const auto after_deferred = checked_renderer->asset_statistics();
    // Overlay draws are blended too, so (like the transparent queue above) they keep their
    // receipt but are deliberately not sun-lit; admission is what normal_draws cannot show.
    require(after_deferred.deferred_material_admissions >
                    after_transparent.deferred_material_admissions &&
                after_deferred.binding_rejected_mismatch ==
                    before_deferred.binding_rejected_mismatch,
            "Overlay queue lost qualified material admission");
    platform::DrawState receipt_state;
    receipt_state.texture = device_texture.handle;
    checked_renderer->clear(true, 0, 0, 0);
    checked_renderer->begin_deferred_material_draw(receipt);
    checked_renderer->draw(platform::Primitive::kFan, deferred_vertices, 3,
                           receipt_state);
    checked_renderer->end_deferred_material_draw();
    require(checked_renderer->read_back(&pixels, &width, &height),
            "Opaque deferred admission readback failed");
    const auto after_opaque = checked_renderer->asset_statistics();
    require(after_opaque.deferred_material_admissions ==
                after_deferred.deferred_material_admissions + 1,
            "Opaque draw was excluded from deferred material admissions");
    // Same handle after an upload cannot reuse a previously admitted receipt.
    mw34::materials::set_active_surface_key(t1m1_terrain_key);
    checked_renderer->update_texture(device_texture.handle, 128, 128,
                                     green_data.data());
    mw34::materials::clear_active_surface_key();
    checked_renderer->begin_deferred_material_draw(receipt);
    checked_renderer->draw(platform::Primitive::kFan, deferred_vertices, 3,
                           receipt_state);
    checked_renderer->end_deferred_material_draw();
    require(checked_renderer->read_back(&pixels, &width, &height),
            "Stale admission readback failed");
    require(checked_renderer->asset_statistics().normal_draws ==
                    after_opaque.normal_draws &&
                checked_renderer->asset_statistics().binding_rejected_mismatch >
                    after_opaque.binding_rejected_mismatch,
            "Deferred admission survived a same-handle upload");
    // A source mutation inside a model scope explicitly invalidates its hash.
    checked_renderer->begin_model_draw(model_context);
    checked_renderer->begin_material_draw(material_context);
    checked_renderer->capture_deferred_material_binding(device_texture.handle);
    const auto before_mutation = checked_renderer->asset_statistics();
    uvs[2] = .75f;
    checked_renderer->invalidate_material_geometry();
    checked_renderer->capture_deferred_material_binding(device_texture.handle);
    require(
        checked_renderer->asset_statistics().native_fingerprint_evaluations ==
                before_mutation.native_fingerprint_evaluations + 1 &&
            checked_renderer->asset_statistics().binding_rejected_mismatch >
                before_mutation.binding_rejected_mismatch,
        "In-scope source UV mutation did not invalidate authentication");
    uvs[2] = 1;
    checked_renderer->end_material_draw();
    checked_renderer->end_model_draw();
    // The first admission after reset must reload catalogs before its lookup.
    checked_renderer->reset_scene_resources();
    mw34::materials::set_active_surface_key(t1m1_terrain_key);
    checked_renderer->update_texture(device_texture.handle, 128, 128,
                                     green_data.data());
    mw34::materials::clear_active_surface_key();
    checked_renderer->begin_model_draw(model_context);
    checked_renderer->begin_material_draw(material_context);
    auto reloaded_receipt = checked_renderer->capture_deferred_material_binding(
        device_texture.handle);
    require(bool(reloaded_receipt),
            "First deferred material after reset was not admitted");
    checked_renderer->end_material_draw();
    checked_renderer->end_model_draw();
    const auto before_reloaded = checked_renderer->asset_statistics();
    checked_renderer->begin_deferred_material_draw(reloaded_receipt);
    checked_renderer->draw(platform::Primitive::kFan, deferred_vertices, 3,
                           receipt_state);
    checked_renderer->end_deferred_material_draw();
    require(checked_renderer->read_back(&pixels, &width, &height),
            "Reloaded admission readback failed");
    require(
        checked_renderer->asset_statistics().normal_draws >
                before_reloaded.normal_draws &&
            checked_renderer->asset_statistics().binding_rejected_mismatch ==
                before_reloaded.binding_rejected_mismatch,
        "First deferred material after reset lost normal binding");
    const auto before_old_epoch = checked_renderer->asset_statistics();
    checked_renderer->begin_deferred_material_draw(receipt);
    checked_renderer->draw(platform::Primitive::kFan, deferred_vertices, 3,
                           receipt_state);
    checked_renderer->end_deferred_material_draw();
    require(checked_renderer->read_back(&pixels, &width, &height),
            "Old-epoch admission readback failed");
    require(checked_renderer->asset_statistics().normal_draws ==
                    before_old_epoch.normal_draws &&
                checked_renderer->asset_statistics().binding_rejected_mismatch >
                    before_old_epoch.binding_rejected_mismatch,
            "Deferred admission survived scene resource reset");
#include "native_material_only_checks.inc"
  }
}

// Authored TL geometry only: each planar face has an independent diagonal.
// A real current-epoch keyed upload is essential: unkeyed sky never reached
// the defective ordinary-surface branch and would give a false RED control.
void check_native_sky_unlit(SDL_Window *window,
                            sdlfe::RendererBackend backend) {
  using Hook = cc_mw3_re::testing::RigidCaptureTestHook;
  struct Restore {
    zmth::Projection projection = zmth::projection();
    zmth::View view = zmth::view();
    mw34::materials::SurfaceKey key{};
    bool had_key = mw34::materials::get_active_surface_key(&key);
    std::fenv_t fp{};
    SDL_Window *window;
    int width{}, height{};
    explicit Restore(SDL_Window *w) : window(w) {
      std::fegetenv(&fp);
      SDL_GetWindowSize(window, &width, &height);
    }
    ~Restore() {
      zmth::projection() = projection;
      zmth::view() = view;
      if (had_key)
        mw34::materials::set_active_surface_key(key);
      else
        mw34::materials::clear_active_surface_key();
      SDL_SetWindowSize(window, width, height);
      SDL_SyncWindow(window);
      std::fesetenv(&fp);
    }
  } restore(window);
  std::vector<uint32_t> checker(64);
  for (int y = 0; y < 8; ++y)
    for (int x = 0; x < 8; ++x)
      checker[y * 8 + x] = ((x / 2 + y / 2) & 1) ? 0xffe0e0e0 : 0xff303030;
  const mw34::materials::SurfaceKey key{
      8, 8, 1, mw34::materials::normal_hash(checker.data(), checker.size() * 4)};
  require(key.hash != 0, "Sky fixture has no surface identity");
  unsigned cases = 0;
  for (const auto extent : {std::array<int, 2>{64, 48},
                            std::array<int, 2>{86, 36}}) {
    const int width = extent[0], height = extent[1];
    require(SDL_SetWindowSize(window, width, height) && SDL_SyncWindow(window),
            SDL_GetError());
    // A tiny field of view that a check can aim at one sky ray (issue #1175).
    const int narrow_view = 3;
    struct NarrowSkyView {
      float fx = 0.0f;
      float fy = 0.0f;
      float cx = 0.0f;
      float cy = 0.0f;
    } narrow_sky_view;
    // Both view axes vary, including yaw/pitch; projection variant 2 differs
    // ONLY in projection, to catch incomplete adjacent-draw compatibility.
    auto set_view = [&](int variant) {
      zmth::projection() = {};
      auto &p = zmth::projection();
      p.near_z = 1;
      p.far_z = 100;
      p.fx_near = float(width) * (variant == 2 ? .24f : .7f);
      p.fy_near = float(height) * (variant == 2 ? 1.1f : .7f);
      p.cx = float(width) * .5f;
      p.cy = float(height) * (variant == 2 ? .2f : .5f);
      zmth::view().camera = {{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};
      if (variant == 1)
        zmth::view().camera = {{.8f, .36f, -.48f, 0, .8f, .6f,
                               .6f, -.48f, .64f, 3, 4, 5}};
      else if (variant == narrow_view) {
        p.fx_near = narrow_sky_view.fx;
        p.fy_near = narrow_sky_view.fy;
        p.cx = narrow_sky_view.cx;
        p.cy = narrow_sky_view.cy;
        zmth::view().camera = {{-1, 0, 0, 0, 1, 0, 0, 0, -1, 0, 0, 0}};
      }
    };
    auto poison_view = [&] {
      set_view(1);
      zmth::projection().cx = -1000;
      zmth::view().camera.m[9] = 900;
    };
    auto face = [&](int side, bool white) {
      const float left = float(width) * (side ? .5f : .08f);
      const float right = float(width) * (side ? .92f : .5f);
      const float top = float(height) * .12f, bottom = float(height) * .88f;
      const float a = side ? .25f : .125f, b = side ? .1f : .25f;
      const uint32_t colors[] = {0xff80c060, 0xffc080a0,
                                 0xff6080c0, 0xffc0a080};
      auto color = [&](int vertex) {
        return white ? 0xffffffffu : colors[(vertex + side) % 4];
      };
      return std::array<platform::TLVertex, 4>{{
          {left, top, a, a, color(0), 0xff000000, 0, 0},
          {right, top, b, b, color(1), 0xd0000000, 1, 0},
          {right, bottom, b, b, color(2), 0xb0000000, 1, 1},
          {left, bottom, a, a, color(3), 0xe0000000, 0, 1}}};
    };
    const uint32_t background = 0xff07111b;
    std::vector<uint32_t> first_terrain_sun;
    for (int sun = 0; sun != 2; ++sun) {
      struct Mode {
        std::unique_ptr<cc_mw3_re::VulkanFrameRenderer> renderer;
        int texture;
      } modes[3];
      const char *names[] = {"off", "flat", "normal"};
      for (int m = 0; m != 3; ++m) {
        sdlfe::CoreCriticalAssets assets;
        assets.lighting = names[m];
        assets.sun_azimuth = sun ? "90" : "-90";
        assets.sun_elevation = "35";
        assets.sun_explicit = true;
        modes[m].renderer = make_check_renderer(window, backend, {}, assets);
        auto &r = *modes[m].renderer;
        r.set_viewport(0, 0, width, height);
        mw34::materials::set_active_surface_key(key);
        modes[m].texture = r.create_named_texture(
            "authored-unlit-sky", 8, 8,
            reinterpret_cast<const uint8_t *>(checker.data()), 1);
        mw34::materials::clear_active_surface_key();
        // Actual normal-cache admission; the ordinary companion must use it.
        mw34::materials::WorldNormalCache::TextureRecord normal{};
        normal.name = "authored-sky-companion-normal";
        normal.width = normal.height = 1;
        normal.pixels32 = {0xffd980d9};
        normal.hash = mw34::materials::normal_hash(normal.pixels32.data(), 4);
        Hook::seed_authored_normal(r, key, std::move(normal));
        require(Hook::group_epoch(r) != 0,
                "Sky fixture has no current texture epoch");
      }
      const platform::MissionIdentity training{5, 1};
      // A negative face index omits that side. Separate submissions are also
      // the independent reference for combined, differently viewed sky draws.
      auto render = [&](int mode, bool sky, bool textured, int diagonal,
                        int left_view, int right_view, bool white = false,
                        platform::MissionIdentity mission = {},
                        bool poison = true) {
        auto &r = *modes[mode].renderer;
        r.mission_changed(mission);
        set_view(0);
        r.clear(true, 7, 17, 27);
        r.begin_scene();
        for (int side = 0; side != 2; ++side) {
          const int view = side ? right_view : left_view;
          if (view < 0)
            continue;
          set_view(view);
          auto vertices = face(side, white);
          platform::DrawState state;
          state.texture = textured ? modes[mode].texture : -1;
          state.native_sky = sky;
          state.address_u = state.address_v = 3;
          // Fog factor/alpha are deliberately present in the TL bytes; the
          // identity comparisons cover the same fixed-function operations.
          state.fog = true;
          state.alpha_modulate = sky;
          const int order[2][4] = {{0, 1, 2, 3}, {1, 2, 3, 0}};
          platform::TLVertex ordered[4];
          for (int i = 0; i != 4; ++i)
            ordered[i] = vertices[order[diagonal][i]];
          platform::TLVertex original[4];
          std::memcpy(original, ordered, sizeof ordered);
          r.draw(platform::Primitive::kFan, ordered, 4, state);
          require(!std::memcmp(ordered, original, sizeof ordered),
                  "Sky submission changed authored TL vertices");
          if (poison)
            poison_view();
        }
        const bool has_sky_profile = mission.number != 0;
        if (has_sky_profile && left_view >= 0 && right_view >= 0 &&
            left_view != right_view) {
          const auto observation = r.scene_binding_statistics();
          require(observation.supported && observation.draws == 2,
                  "Differently viewed adjacent sky draws merged");
        }
        r.end_scene();
        std::vector<uint32_t> pixels;
        int w{}, h{};
        require(r.read_back(&pixels, &w, &h) && w == width && h == height &&
                    pixels.size() == std::size_t(width * height),
                "Native unlit sky readback failed");
        ++cases;
        return pixels;
      };
      for (int camera = 0; camera != 2; ++camera) {
        for (int diagonal = 0; diagonal != 2; ++diagonal) {
          const auto off = render(0, true, true, diagonal, camera, camera);
          const auto flat = render(1, true, true, diagonal, camera, camera);
          const auto normal = render(2, true, true, diagonal, camera, camera);
          require(off == flat && off == normal,
                  "Native unlit sky acquired ordinary surface sun/normal lighting");
          require(modes[2].renderer->asset_statistics().normal_draws == 0,
                  "Native sky bound an ordinary surface normal map");
          const auto white =
              render(0, true, true, diagonal, camera, camera, true);
          require(off != white, "Sky off reference lost nonwhite vertex RGB");
          // Analytic barycentric witnesses use the actual chosen diagonal,
          // perspective rhw and UV, without reproducing a lighting shader.
          unsigned bright_count = 0, dark_count = 0;
          unsigned long bright_sum = 0, dark_sum = 0;
          for (int side = 0; side != 2; ++side) {
            const auto v = face(side, false);
            const int triangles[2][6] = {{0, 1, 2, 0, 2, 3},
                                         {1, 2, 3, 1, 3, 0}};
            for (int y = 2; y < height - 2; ++y)
              for (int x = 2; x < width - 2; ++x)
                for (int t = 0; t != 2; ++t) {
                  const auto &a = v[triangles[diagonal][t * 3]];
                  const auto &b = v[triangles[diagonal][t * 3 + 1]];
                  const auto &c = v[triangles[diagonal][t * 3 + 2]];
                  // The native TL shader applies the D3D half-pixel offset:
                  // framebuffer pixel (x,y) samples original TL (x,y).
                  const float px = float(x), py = float(y);
                  const float area = (b.sy - c.sy) * (a.sx - c.sx) +
                                     (c.sx - b.sx) * (a.sy - c.sy);
                  const float wa = ((b.sy - c.sy) * (px - c.sx) +
                                    (c.sx - b.sx) * (py - c.sy)) / area;
                  const float wb = ((c.sy - a.sy) * (px - c.sx) +
                                    (a.sx - c.sx) * (py - c.sy)) / area;
                  const float wc = 1 - wa - wb;
                  if (std::min({wa, wb, wc}) < .08f)
                    continue;
                  const float q = wa * a.rhw + wb * b.rhw + wc * c.rhw;
                  const float u = (wa * a.rhw * a.tu + wb * b.rhw * b.tu +
                                   wc * c.rhw * c.tu) / q;
                  const float z = (wa * a.rhw * a.tv + wb * b.rhw * b.tv +
                                   wc * c.rhw * c.tv) / q;
                  const float cell_u = u * 4, cell_v = z * 4;
                  const float fu = cell_u - int(cell_u), fv = cell_v - int(cell_v);
                  if (fu < .3f || fu > .7f || fv < .3f || fv > .7f)
                    continue;
                  const uint32_t pixel = off[y * width + x];
                  require(pixel != background,
                          "Sky analytic interior witness is blank");
                  const unsigned sum = (pixel & 255) + ((pixel >> 8) & 255) +
                                       ((pixel >> 16) & 255);
                  if ((int(cell_u) + int(cell_v)) & 1) {
                    ++bright_count;
                    bright_sum += sum;
                  } else {
                    ++dark_count;
                    dark_sum += sum;
                  }
                }
          }
          require(bright_count && dark_count &&
                      bright_sum / bright_count > dark_sum / dark_count + 80,
                  "Native sky checker UV/coverage witness failed");
        }
      }
      const auto normal_draws_before =
          modes[2].renderer->asset_statistics().normal_draws;
      const auto terrain_flat = render(1, false, true, 0, 0, 0, true);
      const auto terrain_normal = render(2, false, true, 0, 0, 0, true);
      require(modes[2].renderer->asset_statistics().normal_draws >
                  normal_draws_before,
              "Ordinary companion lost its normal-map binding");
      if (sun == 0)
        require(terrain_flat != terrain_normal,
                "Ordinary companion lost actual normal-map illumination");
      if (sun == 0)
        first_terrain_sun = terrain_flat;
      else
        require(first_terrain_sun != terrain_flat,
                "Ordinary terrain became insensitive to sun direction");
      if (sun == 0) {
        for (int mode : {1, 2}) {
          for (bool textured : {true, false}) {
            const auto neutral = render(mode, true, textured, 0, 0, 0);
            const auto profile = render(mode, true, textured, 0, 0, 0, false, training);
            require(profile != neutral,
                    "Intentional campaign sky-only profile no longer shades sky");
            for (int second_view : {1, 2}) {
              const auto left = render(mode, true, textured, 0, 0, -1, false, training);
              const auto right =
                  render(mode, true, textured, 0, -1, second_view, false, training);
              const auto right_base =
                  render(mode, true, textured, 0, -1, 0, false, training);
              require(right != right_base,
                      "Profile sky view/projection pixel witness is insensitive");
              const auto combined =
                  render(mode, true, textured, 0, 0, second_view, false, training);
              const auto unpoisoned =
                  render(mode, true, textured, 0, 0, second_view, false, training, false);
              require(combined == unpoisoned,
                      "Sky retained a borrowed producer view after submission");
              for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                  require(combined[y * width + x] ==
                              (x < width / 2 ? left : right)[y * width + x],
                          "Combined sky views differ from isolated profile "
                          "references");
            }
          }
        }
        // Procedural sky depends only on the view ray, so every mode, texture and
        // triangle split must match the first one drawn at the same pixels. The
        // outer pixels are skipped because raster coverage may differ there.
        auto require_same_sky = [&](const std::vector<uint32_t> &reference,
                                    const std::vector<uint32_t> &sample,
                                    const char *failure) {
          for (int y = 2; y < height - 2; ++y)
            for (int x = 2; x < width - 2; ++x)
              for (unsigned shift : {0u, 8u, 16u}) {
                const int expected = (reference[y * width + x] >> shift) & 255;
                const int actual = (sample[y * width + x] >> shift) & 255;
                require(std::abs(actual - expected) <= 1, failure);
              }
        };
        const platform::MissionIdentity comm_array{2, 6};  // c3m6, CloudyNight
        const platform::MissionIdentity procedural_missions[] = {
            {2, 1},      // c3m1, ClearDay
            {0, 1},      // c1m1, Twilight
            {2, 5},      // c3m5, ClearNight
            {1, 3},      // c2m3, DustHaze
            comm_array};
        for (const auto mission : procedural_missions) {
          for (int camera : {0, 1}) {
            const auto reference =
                render(1, true, true, 0, camera, camera, false, mission);
            for (int mode : {1, 2})
              for (bool textured : {true, false})
                for (int diagonal : {0, 1})
                  require_same_sky(reference,
                                   render(mode, true, textured, diagonal, camera,
                                          camera, false, mission),
                                   "Procedural sky depends on the surface carrying it");
          }
        }

        // Issue #1175: the cloudy-night clouds must stay continuous across the
        // corners of their noise grid. Four narrow views, one in each cell around
        // a corner, use the same screen pixels so the dither pattern cancels out.
        auto aim_at_cloud_grid = [&](double grid_x, double grid_z) {
          // Copies of the constants in cloudyNightCover (sun_scene.frag), which
          // samples its first octave at first_octave * ray.xz / (ray.y + horizon_bias).
          const double first_octave = 2.6;
          const double horizon_bias = 0.35;
          const double cloud_x = grid_x / first_octave;
          const double cloud_z = grid_z / first_octave;
          // ray.xz = cloud * (y + bias) and |ray| = 1 give a quadratic in y:
          // (s + 1) y^2 + 2 s bias y + (s bias^2 - 1) = 0, with s = |cloud|^2.
          const double s = cloud_x * cloud_x + cloud_z * cloud_z;
          const double a = s + 1.0;
          const double b = 2.0 * s * horizon_bias;
          const double c = s * horizon_bias * horizon_bias - 1.0;
          const double ray_y = (-b + std::sqrt(b * b - 4.0 * a * c)) / (2.0 * a);
          const double ray_x = cloud_x * (ray_y + horizon_bias);
          const double ray_z = cloud_z * (ray_y + horizon_bias);
          // The narrow view's camera looks along negative z.
          require(ray_y > 0.0 && ray_z < 0.0, "Cloud grid corner is out of view");
          // At this focal length the sampled pixels stay within the aimed cell.
          const double focal = 30000.0;
          narrow_sky_view.fx = narrow_sky_view.fy = float(focal);
          narrow_sky_view.cx = float(width * 0.5 - focal * ray_x / ray_z);
          narrow_sky_view.cy = float(height * 0.5 + focal * ray_y / ray_z);
        };
        // Cloud cover here is neither 0 nor 1, so a wrong corner value shows.
        const std::array<double, 2> grid_corners[] = {{-4.0, -2.0}, {-2.0, -2.0}};
        const double cell_offset = 0.003;
        double largest_step = 0.0;
        for (int mode : {1, 2}) {
          for (bool textured : {true, false}) {
            for (int diagonal : {0, 1}) {
              for (const auto &corner : grid_corners) {
                double darkest = 255.0, brightest = 0.0;
                for (double side_x : {-cell_offset, cell_offset}) {
                  for (double side_z : {-cell_offset, cell_offset}) {
                    aim_at_cloud_grid(corner[0] + side_x, corner[1] + side_z);
                    const auto sky = render(mode, true, textured, diagonal, narrow_view,
                                            narrow_view, false, comm_array);
                    unsigned long blue_sum = 0;
                    unsigned count = 0;
                    for (int y = height / 2 - 8; y <= height / 2 + 8; ++y) {
                      for (int x = width / 2 - 10; x <= width / 2 + 10; ++x) {
                        if (x == width / 2)  // The two faces meet in this column.
                          continue;
                        const uint32_t pixel = sky[y * width + x];
                        require(pixel != background, "Cloudy-night sky is blank");
                        blue_sum += pixel & 255u;
                        ++count;
                      }
                    }
                    const double mean_blue = double(blue_sum) / double(count);
                    darkest = std::min(darkest, mean_blue);
                    brightest = std::max(brightest, mean_blue);
                  }
                }
                largest_step = std::max(largest_step, brightest - darkest);
              }
            }
          }
        }
        std::fprintf(stderr, "[NATIVE_SKY_CLOUD_CORNERS] largest_step=%.3f\n",
                     largest_step);
        require(largest_step <= 0.5,
                "Cloudy-night sky has a discontinuity across a noise grid corner");

        // A sky overlay must blend by its alpha. c1m2 keeps its original cloud
        // artwork, so the overlay differs from the sky below it. On a procedural
        // sky both layers have the same colour, which would hide a blending error.
        const platform::MissionIdentity original_clouds{0, 2};
        auto render_overlay = [&](bool base, int overlay_alpha) {
          auto &r = *modes[1].renderer;
          r.mission_changed(original_clouds);
          set_view(0);
          r.clear(true, 7, 17, 27);
          r.begin_scene();
          platform::DrawState state;
          state.native_sky = true;
          state.address_u = state.address_v = 3;
          state.alpha_modulate = true;
          for (int side = 0; side != 2; ++side) {
            auto vertices = face(side, false);
            if (base) {
              state.texture = -1;
              state.blend = false;
              r.draw(platform::Primitive::kFan, vertices.data(), 4, state);
            }
            if (overlay_alpha >= 0) {
              for (auto &vertex : vertices)
                vertex.diffuse = (vertex.diffuse & 0x00ffffffu) | (uint32_t(overlay_alpha) << 24);
              state.texture = modes[1].texture;
              state.blend = true;
              r.draw(platform::Primitive::kFan, vertices.data(), 4, state);
            }
          }
          r.end_scene();
          std::vector<uint32_t> pixels;
          int read_width = 0, read_height = 0;
          require(r.read_back(&pixels, &read_width, &read_height) &&
                      read_width == width && read_height == height,
                  "Sky overlay readback failed");
          ++cases;
          return pixels;
        };
        const auto base = render_overlay(true, -1);
        const auto opaque_overlay = render_overlay(false, 255);
        require(base != opaque_overlay, "Original cloud artwork is not visible");
        require_same_sky(base, render_overlay(true, 0),
                         "A transparent sky overlay changed the sky below it");
        require_same_sky(opaque_overlay, render_overlay(true, 255),
                         "An opaque sky overlay lost its own colour");
        const auto half_overlay = render_overlay(true, 128);
        for (int y = 2; y < height - 2; ++y)
          for (int x = 2; x < width - 2; ++x)
            for (unsigned shift : {0u, 8u, 16u}) {
              const int below = (base[y * width + x] >> shift) & 255;
              const int overlay = (opaque_overlay[y * width + x] >> shift) & 255;
              const int blended = (half_overlay[y * width + x] >> shift) & 255;
              // Dither and rounding can each move the average by one step.
              require(std::abs(blended - (below + overlay) / 2) <= 2,
                      "A half-transparent sky overlay did not blend evenly");
            }
      }
    }
  }
  std::fprintf(stderr, "[NATIVE_SKY_UNLIT] pixel_cases=%u\n", cases);
}

// A briefing loads its mission before the Mech Lab opens. The Lab preview must use
// the configured stock lighting, not the mission's campaign profile: Operation 3's
// red sky tint (c3m3) turned every paint orange and hid the selected skin.
void check_lab_preview_lighting(SDL_Window *window, sdlfe::RendererBackend backend) {
  sdlfe::CoreCriticalAssets assets;
  assets.lighting = "normal";
  auto renderer = make_check_renderer(window, backend, {}, assets);
  require(cc_mw3_re::testing::display_lighting_is_stock(*renderer),
          "Renderer without a mission did not start on stock lighting");
  const platform::MissionIdentity fuel_depot{2, 3};  // c3m3
  renderer->mission_changed(fuel_depot);
  require(!cc_mw3_re::testing::display_lighting_is_stock(*renderer),
          "c3m3 campaign profile was not applied in the mission");
  renderer->set_lab_preview_lighting(true);
  require(cc_mw3_re::testing::display_lighting_is_stock(*renderer),
          "Lab preview kept the mission's campaign lighting");
  // A mission change while the Lab is up (not expected, but possible from a debug
  // start) must not leak its profile into the preview either.
  renderer->mission_changed({0, 1});
  require(cc_mw3_re::testing::display_lighting_is_stock(*renderer),
          "Mission change during the Lab preview restored campaign lighting");
  renderer->mission_changed(fuel_depot);
  renderer->set_lab_preview_lighting(false);
  require(!cc_mw3_re::testing::display_lighting_is_stock(*renderer),
          "Closing the Lab did not restore the mission's campaign lighting");
  std::fprintf(stderr, "[LAB_PREVIEW_LIGHTING] stock in Lab, c3m3 profile restored after\n");
}

void check_sealed_environment(SDL_Window *window,
                              sdlfe::RendererBackend backend) {
  struct RestoreView {
    zmth::Projection projection = zmth::projection();
    zmth::View view = zmth::view();
    ~RestoreView() {
      zmth::projection() = projection;
      zmth::view() = view;
    }
  } restore_view;
  zmth::projection() = {};
  zmth::view().camera = {{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};
  require(SDL_SetWindowSize(window, 32, 32) && SDL_SyncWindow(window),
          SDL_GetError());
  const uint8_t green[4] = {0, 255, 0, 255};
  for (const char *mode : {"flat", "off"}) {
    sdlfe::CoreCriticalAssets assets;
    assets.lighting = mode;
    auto renderer = make_check_renderer(window, backend, {}, assets);
    renderer->set_viewport(0, 0, 32, 32);
    auto read = [&]() {
      std::vector<uint32_t> px;
      int w = 0, h = 0;
      require(renderer->read_back(&px, &w, &h),
              "Sealed environment readback failed");
      require(w == 32 && h == 32 && px.size() == 1024,
              "Sealed environment size mismatch");
      return px;
    };
    auto px_at = [&](const std::vector<uint32_t> &px, int x, int y) {
      return px[y * 32 + x];
    };
    const platform::MissionIdentity sealed_ids[] = {{1, 2}, {1, 4}};
    for (auto id : sealed_ids) {
      renderer->mission_changed(id);
      renderer->clear(true, 37, 89, 143);
      renderer->begin_scene();
      renderer->end_scene();
      auto px = read();
      uint32_t expected = (mode[0] == 'f') ? 0xFF000000 : 0xFF25598F;
      require(px_at(px, 30, 2) == expected, "sealed clear");
      renderer->begin_scene();
      quad(*renderer, 0.0f, 32.0f, 0.0001f, 0xFFFF0000);
      auto green_handle = renderer->create_texture(1, 1, green, 4);
      platform::DrawState ds;
      ds.texture = green_handle;
      quad(*renderer, 8.0f, 24.0f, 0.00015f, 0xFFFFFFFF, ds);
      platform::DrawState hud;
      hud.sharp = true;
      hud.depth_write = false;
      hud.depth_always = true;
      quad(*renderer, 0.0f, 6.0f, 0.0f, 0xFF0000FF, hud);
      renderer->end_scene();
      px = read();
      uint32_t sky_expected = (mode[0] == 'f') ? 0xFF000000 : 0xFFFF0000;
      require(px_at(px, 30, 2) == sky_expected, "sealed sky");
      require(px_at(px, 16, 16) == 0xFF00FF00, "terrain");
      require(px_at(px, 2, 2) == 0xFF0000FF, "hud");
      renderer->clear(false, 255, 0, 0);
      renderer->begin_scene();
      renderer->end_scene();
      auto px2 = read();
      require(px_at(px2, 16, 16) == 0xFF00FF00, "depth clear preserve");
      renderer->release_texture(green_handle);
    }
    const platform::MissionIdentity outdoor_ids[] = {{5, 1}, {9, 1}, {}};
    for (auto id : outdoor_ids) {
      renderer->mission_changed(id);
      renderer->clear(true, 37, 89, 143);
      renderer->begin_scene();
      renderer->end_scene();
      auto px = read();
      require(px_at(px, 30, 2) == 0xFF25598F, "outdoor clear");
      renderer->begin_scene();
      platform::DrawState sky_state;
      sky_state.native_sky = true;
      quad(*renderer, 0.0f, 32.0f, 0.0001f, 0xFFFF0000, sky_state);
      renderer->end_scene();
      auto px2 = read();
      // The exact profile pixel reflects native sky's captured producer view.
      const uint32_t outdoor_sky_expected =
          (mode[0] == 'f' && id.world_index == 5 && id.number == 1)
              ? 0xFFBD8884
              : 0xFFFF0000;
      require(px_at(px2, 30, 2) == outdoor_sky_expected, "outdoor sky");
    }
    renderer->mission_changed({1, 2});
    renderer->reset_scene_resources();
    renderer->clear(true, 37, 89, 143);
    renderer->begin_scene();
    renderer->end_scene();
    auto px = read();
    require(px_at(px, 30, 2) == 0xFF25598F, "reset clear");
  }
}

// 16-bit TexFormat payloads reach the card widened by texture_staging's table
// copy, the same way through a mission preload and through a played frame (#518).
void check_16bit_texture_staging() {
  using namespace mw34::vkscene;
  const std::array<TexFormat, 3> formats{TexFormat::rgb565, TexFormat::argb1555,
                                         TexFormat::argb4444};
  // Values that set every channel to a different level, so a swapped channel
  // or format shows up in the read-back pixels.
  const std::vector<std::uint16_t> values{0x0000, 0xffff, 0x7bef, 0x8421};
  for (unsigned staging_format = 0; staging_format < formats.size(); ++staging_format) {
    std::vector<std::uint32_t> expected;
    for (const auto value : values)
      expected.push_back(mw34::texture_staging::expand(value, staging_format));
    const TextureRef texture{200 + staging_format, 1, 2, 2, formats[staging_format], values,
                             {}};

    Renderer preloaded(Renderer::ColorTarget::rgba8, {}, {1, 1, 2, false}, true);
    preloaded.begin_preload();
    require(preloaded.preload_texture(texture), "A 16-bit preload texture was rejected");
    preloaded.finalize_preload();
    preloaded.end_preload();
    require(preloaded.texture_pixels_for_test(texture.key) == expected,
            "A preloaded 16-bit texture did not reach the card as the table copy widens it");

    Renderer played(Renderer::ColorTarget::rgba8, {}, {1, 1, 2, false}, true);
    Scene scene{};
    scene.width = 4;
    scene.height = 4;
    scene.color.resize(16);
    scene.depth.resize(16);
    scene.textures.push_back(texture);
    played.render(scene);
    require(played.texture_pixels_for_test(texture.key) == expected,
            "A played 16-bit texture did not reach the card as the table copy widens it");
  }
}

// The frontend trusts the game's upload key for a texture's 16-bit format
// (#518), so the game's own decode must produce exactly that format's widened
// values: every 16-bit value through texture_rgba, in each mode the upload key
// tells apart, keyed by zvid::upload_format as create_texture and
// reload_texture key it (1 opaque RGB565, 2 ARGB1555 with or without an alpha
// plane, 3 ARGB4444 from an alpha plane).
void check_upload_format_matches_decode() {
  namespace staging = mw34::texture_staging;
  using staging::Pack16;
  const auto widen = [](unsigned value, unsigned bits) {
    unsigned widened = 0, filled = 0;
    while (filled < 8) {
      widened = widened << bits | value;
      filled += bits;
    }
    return (widened >> (filled - 8)) & 0xff;
  };
  // The texel the card samples for a packed value, widened back by repetition.
  const auto unpack = [&](std::uint16_t packed, Pack16 format) {
    unsigned red = 0, green = 0, blue = 0, alpha = 255;
    if (format == Pack16::r5g6b5) {
      red = widen(packed >> 11, 5), green = widen((packed >> 5) & 63, 6);
      blue = widen(packed & 31, 5);
    } else if (format == Pack16::a1r5g5b5) {
      red = widen((packed >> 10) & 31, 5), green = widen((packed >> 5) & 31, 5);
      blue = widen(packed & 31, 5), alpha = (packed >> 15) ? 255 : 0;
    } else {
      blue = widen(packed >> 12, 4), green = widen((packed >> 8) & 15, 4);
      red = widen((packed >> 4) & 15, 4), alpha = widen(packed & 15, 4);
    }
    return std::uint32_t(red | green << 8 | blue << 16 | alpha << 24);
  };
  std::vector<std::uint16_t> values(65536);
  std::vector<std::uint8_t> plane(65536);
  for (unsigned value = 0; value < 65536; ++value) {
    values[value] = std::uint16_t(value);
    plane[value] = std::uint8_t(value * 37 >> 8);
  }
  auto &display = zvid::display();
  const auto saved_alpha_4444 = display.alpha_4444;
  struct Restore {
    zvid::Display &display;
    std::int32_t alpha_4444;
    ~Restore() { display.alpha_4444 = alpha_4444; }
  } restore{display, saved_alpha_4444};
  struct Mode {
    std::int32_t alpha, alpha_4444;
    bool with_plane;
    const char *what;
  };
  for (const Mode mode : {Mode{0, 1, false, "opaque RGB565"},
                          Mode{1, 1, false, "one-bit alpha without a plane"},
                          Mode{1, 0, true, "an alpha plane without ARGB4444"},
                          Mode{1, 1, true, "an alpha plane as ARGB4444"}}) {
    display.alpha_4444 = mode.alpha_4444;
    zimg::Texture image{};
    image.width = image.height = 256;
    image.pixel_count = 65536;
    image.flags = mode.alpha ? 2 : 0;
    image.pixels = values.data();
    image.alpha = mode.with_plane ? plane.data() : nullptr;
    std::vector<std::uint32_t> rgba(65536);
    zvid::texture_rgba(image, mode.alpha, reinterpret_cast<std::uint8_t *>(rgba.data()));
    // The format code create_texture and reload_texture key this upload with.
    const Pack16 format =
        staging::pack16_for_upload_format(zvid::upload_format(image, mode.alpha));
    if (format == Pack16::none)
      throw std::runtime_error(std::string("The game's upload of ") + mode.what +
                               " names no 16-bit format");
    for (const auto texel : rgba)
      if (unpack(staging::pack16_texel(texel, format), format) != texel)
        throw std::runtime_error(std::string("The game's decode of ") + mode.what +
                                 " is not exact in the format its upload key names");
  }
}

// A game texture uploaded under the game's upload key reaches the card in the
// key's 16-bit format; one uploaded with no key stays RGBA8 (#518).
void check_upload_key_formats(SDL_Window *window, sdlfe::RendererBackend backend) {
  using cc_mw3_re::testing::is_texture_gpu_resident;
  using cc_mw3_re::testing::texture_format;
  using mw34::texture_staging::Pack16;
  auto renderer = make_check_renderer(window, backend);
  renderer->set_viewport(0, 0, 64, 64);
  // Red, green, blue and white; the cutout's first texel is clear.
  const std::uint8_t opaque[16] = {255, 0, 0, 255, 0, 255, 0, 255,
                                   0, 0, 255, 255, 255, 255, 255, 255};
  const std::uint8_t cutout[16] = {0, 0, 0, 0, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
  const auto upload = [&](std::uint32_t key_format, const std::uint8_t *pixels) {
    if (key_format)
      mw34::materials::set_active_surface_key({2, 2, key_format, 0x51800000ULL + key_format});
    const auto handle = renderer->create_texture(2, 2, pixels, 1);
    mw34::materials::clear_active_surface_key();
    return handle;
  };
  const auto draw = [&](std::int32_t handle) {
    renderer->clear(true, 0, 0, 0);
    platform::DrawState state{};
    state.texture = handle;
    quad(*renderer, 0, 64, .1f, 0xffffffff, state);
    std::vector<std::uint32_t> pixels;
    int width = 0, height = 0;
    require(renderer->read_back(&pixels, &width, &height), "Upload key fixture did not draw");
    return pixels;
  };
  // Within one step of 256 per channel, for the card's filtering precision.
  const auto same_picture = [](const std::vector<std::uint32_t> &first,
                               const std::vector<std::uint32_t> &second) {
    if (first.size() != second.size())
      return false;
    for (std::size_t index = 0; index < first.size(); ++index)
      for (const unsigned shift : {0u, 8u, 16u, 24u})
        if (std::abs(int((first[index] >> shift) & 255) - int((second[index] >> shift) & 255)) >
            1)
          return false;
    return true;
  };
  const auto format_of = [&](std::int32_t handle) {
    for (const bool sharp : {false, true})
      if (is_texture_gpu_resident(*renderer, handle, sharp))
        return texture_format(*renderer, handle, sharp);
    throw std::runtime_error("Upload key fixture texture never reached the card");
  };
  const auto opaque_handle = upload(1, opaque);
  const auto cutout_handle = upload(2, cutout);
  const auto unkeyed_handle = upload(0, opaque);
  const auto unkeyed_cutout_handle = upload(0, cutout);
  const auto opaque_picture = draw(opaque_handle);
  const auto cutout_picture = draw(cutout_handle);
  require(same_picture(opaque_picture, draw(unkeyed_handle)) &&
              same_picture(cutout_picture, draw(unkeyed_cutout_handle)),
          "A texture stored at 16 bits drew differently from its RGBA8 copy");
  require(format_of(opaque_handle) == Pack16::r5g6b5 &&
              format_of(cutout_handle) == Pack16::a1r5g5b5 &&
              format_of(unkeyed_handle) == Pack16::none,
          "A game texture did not reach the card in its upload key's 16-bit format");
  // During play an image never changes 16-bit format: new content under
  // another key makes it RGBA8, and it draws that content.
  mw34::materials::set_active_surface_key({2, 2, 2, 0x51800012ULL});
  renderer->update_texture(opaque_handle, 2, 2, cutout);
  mw34::materials::clear_active_surface_key();
  require(same_picture(draw(opaque_handle), cutout_picture) &&
              format_of(opaque_handle) == Pack16::none,
          "A game texture reloaded under another upload key did not become RGBA8");
}

// 16-bit storage on the device (#518): which textures are stored at 16 bits,
// what reaches the card, how the format changes in each path, and what the
// device mask and the mip chain do.
void check_16bit_texture_storage() {
  using namespace mw34::vkscene;
  namespace staging = mw34::texture_staging;
  using staging::Pack16;
  // 2x2 contents: exact in each format, and one no format holds.
  const std::vector<std::uint32_t> opaque{0xff000000, 0xffffffff, 0xff0000ff, 0xff00ff00};
  const std::vector<std::uint32_t> cutout{0x00000000, 0xffffffff, 0xff0000ff, 0x00ff0000};
  const std::vector<std::uint32_t> four_bit{0x11223344, 0x8899aabb, 0xffeeddcc, 0x00112233};
  const std::vector<std::uint32_t> eight_bit{0xff010203, 0xff040506, 0xff070809, 0xff0a0b0c};
  // Each content's 16-bit format, as the frontend would name it.
  const auto content_of = [&](const std::vector<std::uint32_t> &pixels) {
    if (pixels == opaque)
      return Pack16::r5g6b5;
    if (pixels == cutout)
      return Pack16::a1r5g5b5;
    if (pixels == four_bit)
      return Pack16::b4g4r4a4;
    return Pack16::none;
  };
  const auto reference = [&](std::uint64_t key, std::uint64_t hash,
                             const std::vector<std::uint32_t> &pixels,
                             TextureSource source = TextureSource::guest) {
    TextureRef texture{key, hash, 2, 2, TexFormat::rgba8888, {}, pixels};
    texture.source = source;
    texture.pack16 = content_of(pixels);
    return texture;
  };
  const auto packed = [](const std::vector<std::uint32_t> &pixels, Pack16 format) {
    std::vector<std::uint32_t> values;
    for (const auto texel : pixels)
      values.push_back(staging::pack16_texel(texel, format));
    return values;
  };
  // B4G4R4A4 is optional for the blits that build mip chains (an RTX 5070
  // lacks them), so 4-bit content follows what the renderer's device allows.
  const auto four_bit_format = [](const Renderer &renderer) {
    return (renderer.pack16_allowed_for_test() & staging::pack16_bit(Pack16::b4g4r4a4))
               ? Pack16::b4g4r4a4
               : Pack16::none;
  };
  const auto four_bit_texels = [&](const Renderer &renderer) {
    return four_bit_format(renderer) == Pack16::none ? four_bit
                                                     : packed(four_bit, Pack16::b4g4r4a4);
  };

  // Mission preload, with anisotropy so each image has a mip chain. Cut-out
  // content stays RGBA8 there: blitted A1R5G5B5 mips would round its alpha.
  Renderer preloaded(Renderer::ColorTarget::rgba8, {}, {1, 1, 2, false}, true);
  preloaded.begin_preload();
  require(preloaded.preload_texture(reference(1, 1, opaque)) &&
              preloaded.preload_texture(reference(2, 1, cutout)) &&
              preloaded.preload_texture(reference(3, 1, four_bit)) &&
              preloaded.preload_texture(reference(4, 1, eight_bit)) &&
              preloaded.preload_texture(reference(5, 1, opaque, TextureSource::normal)) &&
              preloaded.preload_texture(reference(6, 1, opaque, TextureSource::prepared_skin)),
          "16-bit preload fixtures were rejected");
  preloaded.finalize_preload();
  preloaded.end_preload();
  require(preloaded.texture_format_for_test(1) == Pack16::r5g6b5 &&
              preloaded.texture_format_for_test(2) == Pack16::none &&
              preloaded.texture_format_for_test(3) == four_bit_format(preloaded) &&
              preloaded.texture_format_for_test(4) == Pack16::none &&
              preloaded.texture_format_for_test(5) == Pack16::none &&
              preloaded.texture_format_for_test(6) == Pack16::r5g6b5,
          "Preload stored a texture in the wrong format for its content or source");
  require(preloaded.texture_pixels_for_test(1) == packed(opaque, Pack16::r5g6b5) &&
              preloaded.texture_pixels_for_test(2) == cutout &&
              preloaded.texture_pixels_for_test(3) == four_bit_texels(preloaded) &&
              preloaded.texture_pixels_for_test(4) == eight_bit,
          "Preloaded textures did not reach the card as their texels");
  require(preloaded.texture_levels_for_test(1) == 2 && preloaded.texture_levels_for_test(6) == 2,
          "A 16-bit image has no mip chain under anisotropy");
  // Tiny images can share one allocation size, so compare two 64x64 ones.
  const auto large = [](std::uint64_t key, std::uint32_t texel, Pack16 content) {
    TextureRef texture{key, 1, 64, 64, TexFormat::rgba8888, {},
                       std::vector<std::uint32_t>(64 * 64, texel)};
    texture.pack16 = content;
    return texture;
  };
  preloaded.begin_preload();
  require(preloaded.preload_texture(large(7, 0xff0000ff, Pack16::r5g6b5)) &&
              preloaded.preload_texture(large(8, 0xff010203, Pack16::none)),
          "64x64 preload fixtures were rejected");
  preloaded.finalize_preload();
  preloaded.end_preload();
  require(preloaded.texture_format_for_test(7) == Pack16::r5g6b5 &&
              preloaded.texture_memory_for_test(7)[1] < preloaded.texture_memory_for_test(8)[1],
          "A 16-bit image takes no less memory than an RGBA8 one of the same size");

  // A later preload of new content moves an image to the content's format
  // where that strands no memory. Key 1 is 16-bit and must widen for 8-bit
  // content. Key 4 is RGBA8 and shares its memory block with the others, so
  // narrowing it would keep its old slice allocated beside the new copy: it
  // stays RGBA8 in place, holding its 16-bit content exactly. Key 8 gets a new
  // size, so it is remade anyway and narrows.
  const auto key4_memory = preloaded.texture_memory_for_test(4);
  TextureRef resized_opaque{8, 2, 32, 32, TexFormat::rgba8888, {},
                            std::vector<std::uint32_t>(32 * 32, 0xff0000ff)};
  resized_opaque.pack16 = Pack16::r5g6b5;
  preloaded.begin_preload();
  require(preloaded.preload_texture(reference(4, 2, opaque)) &&
              preloaded.preload_texture(reference(1, 2, eight_bit)) &&
              preloaded.preload_texture(resized_opaque),
          "Format-changing preload was rejected");
  preloaded.finalize_preload();
  preloaded.end_preload();
  require(preloaded.texture_format_for_test(1) == Pack16::none &&
              preloaded.texture_pixels_for_test(1) == eight_bit,
          "Preload did not widen a 16-bit image for 8-bit content");
  require(preloaded.texture_format_for_test(4) == Pack16::none &&
              preloaded.texture_pixels_for_test(4) == opaque &&
              preloaded.texture_memory_for_test(4) == key4_memory,
          "Preload remade an image in a shared memory block to narrow it");
  require(preloaded.texture_format_for_test(8) == Pack16::r5g6b5 &&
              preloaded.texture_pixels_for_test(8) ==
                  packed(resized_opaque.pixels32, Pack16::r5g6b5),
          "Preload did not narrow an image it remade for a new size");
  require(preloaded.texture_resident(2) && preloaded.texture_resident(3) &&
              preloaded.texture_pixels_for_test(2) == cutout &&
              preloaded.texture_pixels_for_test(3) == four_bit_texels(preloaded),
          "Remaking one preloaded image disturbed the others in its memory block");

  // An image alone in its block gives the whole block back when remade, so a
  // later preload narrows it, and one block remains.
  Renderer alone(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, false}, true);
  alone.begin_preload();
  require(alone.preload_texture(reference(1, 1, eight_bit)), "Lone preload fixture was rejected");
  alone.finalize_preload();
  alone.end_preload();
  alone.begin_preload();
  require(alone.preload_texture(reference(1, 2, opaque)),
          "Lone format-changing preload was rejected");
  alone.finalize_preload();
  alone.end_preload();
  require(alone.texture_format_for_test(1) == Pack16::r5g6b5 &&
              alone.texture_pixels_for_test(1) == packed(opaque, Pack16::r5g6b5) &&
              alone.preload_memory_block_count_for_test() == 1,
          "Preload did not narrow an image alone in its memory block, or kept its old block");

  // Without anisotropy there are no mip blits, so B4G4R4A4 needs only what
  // Vulkan requires of every device, and cut-out content is stored as A1R5G5B5.
  Renderer flat(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, false}, true);
  flat.begin_preload();
  require(flat.preload_texture(reference(3, 1, four_bit)) &&
              flat.preload_texture(reference(2, 1, cutout)),
          "Preload without mip chains was rejected");
  flat.finalize_preload();
  flat.end_preload();
  require(flat.texture_format_for_test(3) == four_bit_format(flat) &&
              flat.texture_pixels_for_test(3) == four_bit_texels(flat),
          "4-bit content was not stored as the device allows without mip chains");
  require(flat.texture_format_for_test(2) == Pack16::a1r5g5b5 &&
              flat.texture_pixels_for_test(2) == packed(cutout, Pack16::a1r5g5b5),
          "Cut-out content was not stored as A1R5G5B5 without mip chains");

  // The checks' mask: every format off, then only B4G4R4A4 off.
  Renderer masked(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, false}, true);
  masked.set_pack16_disabled_for_test(staging::kAllPack16);
  masked.begin_preload();
  require(masked.preload_texture(reference(1, 1, opaque)), "Masked preload was rejected");
  masked.finalize_preload();
  masked.end_preload();
  require(masked.texture_format_for_test(1) == Pack16::none,
          "A texture was stored at 16 bits with every format switched off");
  masked.set_pack16_disabled_for_test(staging::pack16_bit(Pack16::b4g4r4a4));
  masked.begin_preload();
  require(masked.preload_texture(reference(2, 1, four_bit)) &&
              masked.preload_texture(reference(3, 1, opaque)),
          "Masked preload was rejected");
  masked.finalize_preload();
  masked.end_preload();
  require(masked.texture_format_for_test(2) == Pack16::none &&
              masked.texture_format_for_test(3) == Pack16::r5g6b5,
          "Switching B4G4R4A4 off did not keep only 4-bit content at RGBA8");

  // Play path: new images follow their content; later content only keeps or widens.
  Renderer played(Renderer::ColorTarget::rgba8, {}, {1, 1, 2, false}, true);
  const auto render = [&played](std::vector<TextureRef> textures) {
    Scene scene{};
    scene.width = 4;
    scene.height = 4;
    scene.color.resize(16);
    scene.depth.resize(16);
    scene.textures = std::move(textures);
    played.render(scene);
  };
  render({reference(11, 1, opaque), reference(12, 1, cutout), reference(13, 1, four_bit),
          reference(14, 1, eight_bit), reference(15, 1, opaque, TextureSource::normal)});
  require(played.texture_format_for_test(11) == Pack16::r5g6b5 &&
              played.texture_format_for_test(12) == Pack16::none &&
              played.texture_pixels_for_test(12) == cutout &&
              played.texture_format_for_test(13) == four_bit_format(played) &&
              played.texture_format_for_test(14) == Pack16::none &&
              played.texture_format_for_test(15) == Pack16::none &&
              played.texture_pixels_for_test(11) == packed(opaque, Pack16::r5g6b5) &&
              played.texture_levels_for_test(11) == 2,
          "Play stored a new texture in the wrong format for its content or source");
  const auto memory_before = played.texture_memory_for_test(11);
  // A cached key whose reference carries no pixels changes nothing.
  render({TextureRef{11, 1, 2, 2, TexFormat::rgba8888, {}, {}}});
  require(played.texture_format_for_test(11) == Pack16::r5g6b5 &&
              played.texture_memory_for_test(11) == memory_before,
          "A reference without pixels changed or remade a cached texture");
  // New content exact only in another 16-bit format widens to RGBA8; 8-bit
  // content too; an RGBA8 image given exact content stays RGBA8.
  render({reference(11, 2, cutout), reference(13, 2, eight_bit), reference(14, 2, opaque)});
  require(played.texture_format_for_test(11) == Pack16::none &&
              played.texture_pixels_for_test(11) == cutout &&
              played.texture_format_for_test(13) == Pack16::none &&
              played.texture_pixels_for_test(13) == eight_bit &&
              played.texture_format_for_test(14) == Pack16::none &&
              played.texture_pixels_for_test(14) == opaque,
          "Play narrowed an image or kept a 16-bit format its new content does not fit");
  // A play-time image has its own allocation, so a later preload narrows it.
  played.begin_preload();
  require(played.preload_texture(reference(14, 3, opaque)),
          "Preload over a play-time image was rejected");
  played.finalize_preload();
  played.end_preload();
  require(played.texture_format_for_test(14) == Pack16::r5g6b5 &&
              played.texture_pixels_for_test(14) == packed(opaque, Pack16::r5g6b5),
          "Preload did not narrow a play-time image with its own memory");
  // A size change and a format change in one upload: the new image is RGBA8.
  // Key 14 is R5G6B5 after the preload above.
  const TextureRef resized{14, 4, 4, 4, TexFormat::rgba8888, {},
                           std::vector<std::uint32_t>(16, 0xff010203)};
  render({resized});
  require(played.texture_format_for_test(14) == Pack16::none &&
              played.texture_pixels_for_test(14) == resized.pixels32,
          "A resized texture with 8-bit content kept its 16-bit format");
  // A canvas image stays RGBA8 even when given exact content.
  played.prepare_canvas_textures({reference(16, 1, {}, TextureSource::canvas)});
  render({reference(16, 1, opaque, TextureSource::canvas)});
  require(played.texture_format_for_test(16) == Pack16::none,
          "A canvas texture was stored at 16 bits");
  // A key first drawn as a 16-bit guest texture is remade as RGBA8 when it
  // becomes a canvas, at canvas setup rather than in a later frame.
  render({reference(17, 1, opaque)});
  require(played.texture_format_for_test(17) == Pack16::r5g6b5,
          "Canvas fixture did not start as a 16-bit texture");
  played.prepare_canvas_textures({reference(17, 2, {}, TextureSource::canvas)});
  require(played.texture_format_for_test(17) == Pack16::none,
          "Canvas setup kept a 16-bit image for a canvas");
  const std::vector<TextureRef> hud_refs{reference(17, 2, {}, TextureSource::canvas)};
  require(played.reserve_hud(1, hud_refs) && played.hud_protected(17), "Canvas reserve failed");
  played.retire_hud(2);
  require(played.hud_protected(17), "Stale retirement unpinned canvas");
  render({reference(17, 2, opaque, TextureSource::canvas)});
  render({});
  played.free_unused_textures_for_test(0);
  require(!played.texture_awaiting_pixels(17) && played.texture_pixels_for_test(17) == opaque,
          "Active HUD storage evicted");
  played.retire_hud(1);
  played.free_unused_textures_for_test(0);
  require(played.texture_awaiting_pixels(17), "Retired HUD storage remained pinned");
  require(!played.hud_protected(17), "Canvas still protected");
  require(!played.reserve_hud(3, {reference(9000, 2, {}, TextureSource::canvas)}), "Missing canvas admitted");
}

// The texture memory line prints once per mission, after the first world
// scene's preload; teardown before that scene, and later scenes, print none (#518).
void check_texture_memory_line(SDL_Window *window, sdlfe::RendererBackend backend) {
  using cc_mw3_re::testing::texture_memory_log_count;
  auto renderer = make_check_renderer(window, backend, {}, {});
  renderer->set_viewport(0, 0, 64, 64);
  const auto scene = [&] {
    renderer->begin_scene();
    renderer->end_scene();
  };
  scene();
  require(texture_memory_log_count(*renderer) == 0,
          "A scene before any mission printed the texture memory line");
  renderer->mission_changed({});
  scene();
  require(texture_memory_log_count(*renderer) == 1,
          "A mission's first scene did not print one texture memory line");
  scene();
  require(texture_memory_log_count(*renderer) == 1,
          "A mission's second scene printed the texture memory line again");
  renderer->mission_changed({});
  renderer->reset_scene_resources();
  scene();
  require(texture_memory_log_count(*renderer) == 1,
          "A mission torn down before its first scene still printed the texture memory line");
}

void check_prepared(SDL_Window *window, sdlfe::RendererBackend backend,
                    const sdlfe::CoreCriticalQuality &quality,
                    bool materials = false) {
  const auto folder =
      std::filesystem::temp_directory_path() /
      ("cc-prepared-check-" + std::to_string(SDL_GetPerformanceCounter()));
  require(std::filesystem::create_directory(folder),
          "Authored fixture directory already exists");
  struct Files {
    std::filesystem::path folder;
    ~Files() {
      std::error_code error;
      std::filesystem::remove(folder / "mesh.bin", error);
      std::filesystem::remove(folder / "textures.bin", error);
      std::filesystem::remove(folder / "replacement_colors.bin", error);
      std::filesystem::remove(folder / "normals.bin", error);
      std::filesystem::remove(folder / "materials.bin", error);
      std::filesystem::remove(folder / "other_textures.bin", error);
      std::filesystem::remove(folder / "other_normals.bin", error);
      std::filesystem::remove(folder / "absent_normals.bin", error);
      std::filesystem::remove(folder / "mixed_mesh.bin", error);
      std::filesystem::remove(folder, error);
    }
  } files{folder};
  // Diagnostic red must not tint the bound green albedo a second time.
  std::ofstream(folder / "mesh.bin", std::ios::binary)
      << prepared_fixture::mesh(2, 0xffff0000);
  std::ofstream(folder / "textures.bin", std::ios::binary)
      << prepared_fixture::textures();
  // Resource-selection checks use normals even when the draw control leaves
  // normal lighting disabled.
  std::ofstream(folder / "normals.bin", std::ios::binary)
      << prepared_fixture::normals(0xffd980d9);
  sdlfe::CoreCriticalAssets options;
  options.textures = (folder / "textures.bin").u8string();
  options.models.push_back(
      {"authored", "0", (folder / "mesh.bin").u8string(), options.textures});
  if (materials) {
    options.normals.push_back(
        {"authored", "0", (folder / "normals.bin").u8string()});
    options.lighting = "normal";
    std::istringstream mesh_input(prepared_fixture::mesh(2, 0xffff0000),
                                  std::ios::binary);
    const auto mesh = ::platform::prepared::read_mesh(mesh_input);
    const auto hash = mw34::materials::compute_mesh_uv_hash(
        mesh.batches, 0, mesh.batches.size());
    const auto metadata = surface_metadata("authored:close", "authored", hash,
                                           .7f, .04f, 0.f, false);
    const auto path = folder / "materials.bin";
    options.materials.push_back({"authored", "0", path.u8string()});
    auto wrong = metadata;
    wrong[24] ^= 1;
    std::ofstream(path, std::ios::binary).write(wrong.data(), wrong.size());
    bool rejected = false;
    try {
      auto invalid = make_check_renderer(window, backend, quality, options);
    } catch (const std::runtime_error &) {
      rejected = true;
    }
    require(rejected,
            "Prepared renderer accepted mismatched authored mesh_uv_hash");
    std::ofstream(path, std::ios::binary)
        .write(metadata.data(), metadata.size());
  }
  {
    std::ofstream(folder / "other_textures.bin", std::ios::binary)
        << prepared_fixture::textures();
    std::ofstream(folder / "other_normals.bin", std::ios::binary)
        << prepared_fixture::normals(0xffd980d9);
    std::ofstream(folder / "absent_normals.bin", std::ios::binary)
        << prepared_fixture::normals(0, true);
    std::ofstream(folder / "mixed_mesh.bin", std::ios::binary)
        << prepared_fixture::build_valid_v4_mesh(
               "ltoe01", "control", "panel", .5, .2, -.1, "", true);
    sdlfe::CoreCriticalAssets selection_options;
    selection_options.lighting = "normal";
    selection_options.models.push_back(
        {"authored", "0", (folder / "mesh.bin").u8string(),
         (folder / "textures.bin").u8string()});
    selection_options.models.push_back(
        {"other", "1", (folder / "mesh.bin").u8string(),
         (folder / "other_textures.bin").u8string()});
    selection_options.models.push_back(
        {"nonormal", "0", (folder / "mesh.bin").u8string(),
         (folder / "textures.bin").u8string()});
    selection_options.normals.push_back(
        {"authored", "0", (folder / "normals.bin").u8string()});
    selection_options.normals.push_back(
        {"other", "1", (folder / "other_normals.bin").u8string()});
    selection_options.normals.push_back(
        {"nonormal", "0", (folder / "absent_normals.bin").u8string()});

    selection_options.models.push_back(
        {"mixed", "0", (folder / "mixed_mesh.bin").u8string(),
         (folder / "textures.bin").u8string()});
    selection_options.normals.push_back(
        {"mixed", "0", (folder / "normals.bin").u8string()});

    const cc_mw3_re::PreparedModels selection_models(selection_options);
    const auto unmatched = selection_models.resources_for_assets(
        {"", "mech_unmatched.flt", "building_tower.flt"});
    require(unmatched.matched_source_assets == 0 &&
                unmatched.textures.empty() && unmatched.normals.empty() &&
                unmatched.rigid_batches.empty(),
            "Unmatched source assets selected prepared texture resources");

    const auto authored_exact =
        selection_models.resources_for_assets({"mech_authored.flt"});
    require(authored_exact.matched_source_assets == 1 &&
                authored_exact.textures.size() == 1 &&
                authored_exact.normals.size() == 1 &&
                authored_exact.textures[0] != nullptr &&
                authored_exact.normals[0] != nullptr &&
                authored_exact.rigid_batches.size() == 1,
            "Exact prepared source asset did not select expected texture and "
            "normal pointers");

    // Repeated source asset names and cross-LOD fallback to the same selected
    // model must deduplicate both model identity and image pointers.
    const auto authored_deduped = selection_models.resources_for_assets(
        {"mech_authored.flt", "mech_authored.flt", "mech_authored_1.flt",
         "mech_unmatched.flt"});
    require(authored_deduped.matched_source_assets == 2 &&
                authored_deduped.textures == authored_exact.textures &&
                authored_deduped.normals == authored_exact.normals &&
                authored_deduped.rigid_batches == authored_exact.rigid_batches,
            "Repeated or cross-LOD fallback source assets duplicated prepared "
            "resource pointers");

    // Mixed-bone geometry stays dynamic while authored images remain selectable.
    const auto mixed_resources =
        selection_models.resources_for_assets({"mech_mixed.flt"});
    require(mixed_resources.matched_source_assets == 1 &&
                mixed_resources.rigid_batches.empty() &&
                mixed_resources.textures.size() == 1 &&
                mixed_resources.normals.size() == 1,
            "Mixed-bone geometry warmup changed authored image selection");

    const auto other_fallback =
        selection_models.resources_for_assets({"mech_other.flt"});
    require(other_fallback.matched_source_assets == 1 &&
                other_fallback.textures.size() == 1 &&
                other_fallback.normals.size() == 1 &&
                other_fallback.textures[0] != authored_exact.textures[0] &&
                other_fallback.normals[0] != authored_exact.normals[0],
            "Distance-to-close LOD fallback did not select the other model's "
            "distinct resource pointers");

    // Explicit no_normal bindings must not select a normal image pointer.
    const auto absent_normal =
        selection_models.resources_for_assets({"mech_nonormal.flt"});
    require(absent_normal.matched_source_assets == 1 &&
                absent_normal.textures.size() == 1 &&
                absent_normal.normals.empty(),
            "Explicit no_normal binding selected a prepared normal resource");
  }
  require(SDL_SetWindowSize(window, 64, 64) && SDL_SyncWindow(window),
          SDL_GetError());
  std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> root(
      zcls::object3d_create(), zcls::tree_destroy);
  auto *control = zcls::object3d_create(), *panel = zcls::object3d_create();
  require(root && control && panel,
          "Authored native nodes could not be created");
  require(zcls::object3d_add_child(root.get(), control) == 0 &&
              zcls::object3d_add_child(control, panel) == 0,
          "Authored native hierarchy could not be linked");
  zcls::node_set_name(root.get(), "actor");
  zcls::node_set_name(control, "control");
  zcls::node_set_name(panel, "panel");
  auto identity = std::make_shared<zcls::SourceAsset>();
  identity->name = "mech_authored.flt";
  identity->nodes = {{"actor", 1}, {"control", 1}, {"panel", 1}};
  root->source_asset = control->source_asset = panel->source_asset = identity;
  root->source_asset_root = true;
  // A valid native source makes accidental warming of the replaced mesh visible.
  float source_positions[]{-1, -1, 2, 1, -1, 2, 0, 1, 2};
  std::uint32_t source_indices[]{2, 1, 0};
  zmod::Material source_material{};
  source_material.alpha = 255;
  zmod::Polygon source_polygon{};
  source_polygon.flags = 3;
  source_polygon.vertex_indices = source_indices;
  source_polygon.material = &source_material;
  zmod::Model source_model{};
  source_model.vertices = source_positions;
  source_model.polygons = &source_polygon;
  const uint32_t source_count = 3, source_polygon_count = 1;
  std::memcpy(source_model.header + 0x14, &source_count, sizeof source_count);
  std::memcpy(source_model.header + 0x10, &source_polygon_count,
              sizeof source_polygon_count);
  panel->model = &source_model;
  panel->source_model_vertices = source_count;
  struct ModelPointer {
    zcls::Node *node;
    ~ModelPointer() { node->model = nullptr; }
  } model_pointer{panel};
  {
    auto warmup_quality = quality;
    warmup_quality.anisotropy = "16";
    auto warmup_renderer =
        make_check_renderer(window, backend, warmup_quality, options);
    const auto mips_before = warmup_renderer->quality_statistics().mip_levels;
    warmup_renderer->mission_changed(platform::MissionIdentity{});
    require(warmup_renderer->quality_statistics().mip_levels > mips_before,
            "Prepared albedo was not preloaded or mip-generated at mission boundary");

    // Verify late native source admission after mission boundary: create a 2x2
    // RGBA native texture while a nonzero unmatched SurfaceKey is active.
    // Must remain CPU-cold until begin_scene triggers scene-boundary warmup.
    const mw34::materials::SurfaceKey late_native_surface_key{2, 2, 1,
                                                              0x11223344ULL};
    mw34::materials::set_active_surface_key(late_native_surface_key);
    const uint8_t late_native_rgba[16] = {
        255, 0, 0, 255,   0, 255, 0, 255,
        0, 0, 255, 255,   255, 255, 0, 255};
    const auto late_native_handle =
        warmup_renderer->create_texture(2, 2, late_native_rgba, 1);
    mw34::materials::clear_active_surface_key();

    const auto mip_levels_after_creation =
        warmup_renderer->quality_statistics().mip_levels;
    warmup_renderer->begin_scene();
    require(warmup_renderer->quality_statistics().mip_levels ==
                mip_levels_after_creation,
            "Unreferenced late native albedo consumed preload VRAM");
    warmup_renderer->end_scene();
    const auto mip_levels_after_warmup =
        warmup_renderer->quality_statistics().mip_levels;
    mw34::materials::set_active_surface_key(late_native_surface_key);
    warmup_renderer->update_texture(late_native_handle, 2, 2, late_native_rgba);
    mw34::materials::clear_active_surface_key();
    warmup_renderer->begin_scene();
    require(warmup_renderer->quality_statistics().mip_levels ==
                mip_levels_after_warmup,
            "Runtime texture update repeated bulk mission preload");
    platform::DrawState late_native_state{};
    late_native_state.texture = late_native_handle;
    quad(*warmup_renderer, 0, 64, .5f, 0xffffffff, late_native_state);
    std::vector<uint32_t> late_native_pixels;
    int late_native_width = 0, late_native_height = 0;
    require(warmup_renderer->read_back(&late_native_pixels, &late_native_width,
                                     &late_native_height) &&
                warmup_renderer->quality_statistics().mip_levels >
                    mip_levels_after_warmup,
            "Runtime texture update did not upload through its normal draw");
    warmup_renderer->end_scene();
    warmup_renderer->release_texture(late_native_handle);
  }
  auto renderer = make_check_renderer(window, backend, quality, options);
  // Preload live-node prepared resources at the mission boundary before the
  // first draw (covering both normal-disabled and normal-enabled runs).
  renderer->mission_changed(platform::MissionIdentity{});
  struct RenderBinding {
    platform::Render3D *previous = zvid::render3d();
    ~RenderBinding() { zvid::set_render3d(previous); }
  } binding;
  zvid::set_render3d(renderer.get());
  renderer->set_viewport(0, 0, 64, 64);
  float matrix[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
  platform::ModelDrawContext context;
  context.node = panel;
  context.model_to_camera = context.model_to_world = matrix;
  context.near_z = context.clip_near = .1f;
  context.far_z = 100;
  context.fx_near = context.fy_near = 320;
  context.cx = context.cy = 32;
  context.ordinary = true;
  auto frame = [&](cc_mw3_re::VulkanFrameRenderer *target = nullptr,
                   bool read = true, bool early = false) {
    auto *active = target ? target : renderer.get();
    RenderBinding active_binding;
    zvid::set_render3d(active);
    active->clear(true, 0, 0, 0);
    std::fenv_t saved;
    require(std::fegetenv(&saved) == 0,
            "Cannot save authored floating-point environment");
    std::feclearexcept(FE_ALL_EXCEPT);
    std::feraiseexcept(FE_DIVBYZERO);
    const auto rounding = std::fegetround();
    if (early)
      require(active->submit_prepared_geometry(context, {}) ==
                  cc::geometry::Submission::submitted,
              "Material response did not reach early prepared submission");
    else
      active->begin_model_draw(context);
    const auto flags = std::fetestexcept(FE_ALL_EXCEPT);
    const auto next_rounding = std::fegetround();
    std::fesetenv(&saved);
    require(flags == FE_DIVBYZERO && rounding == next_rounding,
            "Visual rendering changed the native floating-point environment");
    if (!early) {
      require(active->replaces_model_geometry(),
              "Prepared model did not admit its authored source");
      const auto queued = zvid::transparent_queue().count;
      require(zvid::queue_transparent(6, 3, nullptr) == nullptr &&
                  zvid::transparent_queue().count == queued,
              "Deferred source geometry escaped its replacement scope");
      quad(*active, 0, 64, .9f, 0xffff00ff);
      active->end_model_draw();
      require(!active->replaces_model_geometry(),
              "Prepared model scope did not end");
    }
    if (!read)
      return std::vector<uint32_t>{};
    std::vector<uint32_t> pixels;
    int width = 0, height = 0;
    require(active->read_back(&pixels, &width, &height) && width == 64 &&
                height == 64,
            "Prepared model did not render at the output extent");
    return pixels;
  };
  {
    // Load-time upload must be reused by the first real prepared draw.
    auto warmed_options = options;
    warmed_options.geometry = "gpu";
    auto warmed_renderer =
        make_check_renderer(window, backend, quality, warmed_options);
    warmed_renderer->set_viewport(0, 0, 64, 64);
    // Leave a frame queued when the mission loads. With --render-thread its
    // present packet is still on the worker, so the load-time upload has to wait
    // for it instead of using the shared Vulkan objects at the same time. The
    // scene stays empty because strict GPU geometry rejects CPU 3D draws.
    warmed_renderer->begin_scene();
    warmed_renderer->end_scene();
    warmed_renderer->mission_changed({});
    require(!source_model.render_geometry,
            "Prepared-owned native geometry was warmed unnecessarily");
    require(warmed_renderer->asset_statistics().geometry_uploads == 1,
            "First warmup should upload geometry");
    warmed_renderer->begin_scene();
    warmed_renderer->end_scene();
    require(warmed_renderer->asset_statistics().geometry_uploads == 1,
            "Late warmup should not upload geometry again");
    const auto warmed_pixels = frame(warmed_renderer.get(), true, true);
    require(!warmed_pixels.empty(), "Warmed frame should produce pixels");
    require(warmed_renderer->asset_statistics().gpu_model_draws > 0,
            "Warmed frame should have GPU model draws");
    require(warmed_renderer->asset_statistics().geometry_uploads == 1,
            "First real draw should reuse warm upload");
    // Tearing the scene down clears the first-world warmup. If it stayed armed,
    // the next scene would upload the old mission's geometry again right after
    // its buffers were retired.
    warmed_renderer->reset_scene_resources();
    warmed_renderer->begin_scene();
    warmed_renderer->end_scene();
    require(warmed_renderer->asset_statistics().geometry_uploads == 1,
            "Scene reset left the first-world preload armed");
  }
  {
    // A selected skin replaces the primary albedos at draw time. Its textures are
    // warmed at mission load as well, so the first skinned draw uploads nothing.
    // Index 0 is the control: it stages only the primary set. The fixture
    // images are too small for mip counts to show a missed upload, so the
    // staged-byte comparison is what detects an unwarmed skin.
    std::uint64_t primary_staged_bytes = 0;
    auto skin_options = options;
    skin_options.geometry = "gpu";
    skin_options.skins.push_back({"authored", "0", options.textures, 1});
    struct SkinIndex {
      zcls::Node *node;
      ~SkinIndex() { node->prepared_skin_index = 0; }
    } skin_index{panel};
    for (const int32_t index : {0, 1}) {
      panel->prepared_skin_index = index;
      auto skinned = make_check_renderer(window, backend, quality, skin_options);
      skinned->set_viewport(0, 0, 64, 64);
      skinned->mission_changed({});
      const auto staged_bytes =
          cc_mw3_re::testing::preload_test_state(*skinned).prepared_staged_bytes;
      if (index == 0)
        primary_staged_bytes = staged_bytes;
      else
        require(staged_bytes > primary_staged_bytes,
                "Selected skin textures were not staged at mission load");
      const auto loaded_mips = skinned->quality_statistics().mip_levels;
      require(!frame(skinned.get(), true, true).empty(), "Skinned frame produced no pixels");
      require(skinned->quality_statistics().mip_levels == loaded_mips,
              index ? "First skinned draw uploaded textures again"
                    : "First primary draw uploaded textures again");
    }
  }
  const auto first = frame();
  {
    using namespace cc_mw3_re::testing;
    using mw34::vkscene::PreloadStopReason;
    constexpr std::uint64_t gib = 1024ULL * 1024ULL * 1024ULL;
    const auto exact = mw34::vkscene::evaluate_preload_budget(8 * gib, 6 * gib - 256, 256);
    require(exact.admitted && exact.headroom_bytes == 2 * gib &&
                !mw34::vkscene::evaluate_preload_budget(8 * gib, 6 * gib - 256, 257).admitted &&
                !mw34::vkscene::evaluate_preload_budget(8 * gib, ~std::uint64_t{}, 1).admitted &&
                !mw34::vkscene::evaluate_preload_budget(gib, 0, 1).admitted,
            "Preload budget boundary, minimum reserve or overflow protection changed");
    {
      constexpr std::uint64_t mib = 1024ULL * 1024ULL;
      mw34::vkscene::HeapReservationLedger ledger{};

      // Exact boundary and one-over rejection with pending reservation.
      require(ledger.reserve(0, 256 * mib) && ledger.pending_bytes(0) == 256 * mib,
              "Heap reservation ledger failed to record initial reservation");
      require(ledger.fits_budget(0, 4 * gib, 1 * gib, 1 * gib, 2 * gib, true,
                                 768 * mib) &&
                  !ledger.fits_budget(0, 4 * gib, 1 * gib, 1 * gib, 2 * gib, true,
                                      768 * mib + 1),
              "Heap reservation budget boundary or one-over check failed");

      // Arithmetic overflow and out-of-range heap index protection.
      constexpr unsigned invalid_heap =
          static_cast<unsigned>(mw34::vkscene::HeapReservationLedger::kMaxHeaps);
      require(!ledger.reserve(0, ~std::uint64_t{}) &&
                  !ledger.reserve(0, (~std::uint64_t{} - 256 * mib) + 1) &&
                  ledger.pending_bytes(0) == 256 * mib &&
                  !mw34::vkscene::heap_allocation_fits_budget(
                      ~std::uint64_t{}, ~std::uint64_t{}, 1, 0) &&
                  !mw34::vkscene::heap_allocation_fits_budget(
                      2 * gib, 1 * gib, 256 * mib, ~std::uint64_t{}) &&
                  !mw34::vkscene::heap_allocation_fits_budget(
                      2 * gib, ~std::uint64_t{}, 0, 1) &&
                  !ledger.reserve(invalid_heap, 1) &&
                  !ledger.consume(invalid_heap, 1) &&
                  !ledger.cancel(invalid_heap, 1) &&
                  ledger.pending_bytes(invalid_heap) == 0,
              "Heap reservation overflow or bounds protection failed");

      // Independent accounting across two device-local heaps.
      require(ledger.reserve(1, 64 * mib) && ledger.pending_bytes(1) == 64 * mib &&
                  ledger.pending_bytes(0) == 256 * mib &&
                  !ledger.fits_budget(0, 2 * gib, 1 * gib, 1 * gib, 2 * gib, true,
                                      900 * mib) &&
                  ledger.fits_budget(1, 2 * gib, 1 * gib, 1 * gib, 2 * gib, true,
                                     900 * mib),
              "Heap reservation accounting leaked across heaps");

      // Conservative usage and budget clamping against stale driver figures.
      require(ledger.fits_budget(0, 4 * gib, 1500 * mib, 500 * mib, 2 * gib, true,
                                 292 * mib) &&
                  !ledger.fits_budget(0, 4 * gib, 1500 * mib, 500 * mib, 2 * gib, true,
                                      293 * mib) &&
                  ledger.fits_budget(0, 4 * gib, 500 * mib, 1500 * mib, 2 * gib, true,
                                     292 * mib) &&
                  !ledger.fits_budget(0, 4 * gib, 500 * mib, 1500 * mib, 2 * gib, true,
                                      293 * mib) &&
                  ledger.fits_budget(0, 1 * gib, 512 * mib, 0, 4 * gib, true, 256 * mib) &&
                  !ledger.fits_budget(0, 1 * gib, 512 * mib, 0, 4 * gib, true,
                                      256 * mib + 1) &&
                  ledger.fits_budget(0, 1 * gib, 512 * mib, 4 * gib, 0, false, 256 * mib) &&
                  !ledger.fits_budget(0, 1 * gib, 512 * mib, 4 * gib, 0, false,
                                      256 * mib + 1),
              "Conservative heap usage or driver budget clamping failed on stale figures");

      // Repeated reservations, checked consume/cancel, and release restoring room.
      require(ledger.reserve(0, 128 * mib) && ledger.reserve(0, 64 * mib) &&
                  ledger.pending_bytes(0) == 448 * mib &&
                  !ledger.consume(0, 448 * mib + 1) &&
                  !ledger.cancel(0, 448 * mib + 1) &&
                  ledger.pending_bytes(0) == 448 * mib &&
                  ledger.consume(0, 192 * mib) &&
                  ledger.pending_bytes(0) == 256 * mib &&
                  !ledger.fits_budget(0, 1 * gib, 512 * mib, 512 * mib, 1 * gib, true,
                                      384 * mib) &&
                  ledger.cancel(0, 128 * mib) &&
                  ledger.pending_bytes(0) == 128 * mib &&
                  ledger.fits_budget(0, 1 * gib, 512 * mib, 512 * mib, 1 * gib, true,
                                     384 * mib) &&
                  ledger.cancel(0, 128 * mib) && ledger.pending_bytes(0) == 0 &&
                  ledger.reserve(0, 32 * mib) && ledger.pending_bytes(0) == 32 * mib &&
                  ledger.pending_bytes(1) == 64 * mib,
              "Heap reservation repeated reserve, consume or cancel semantics failed");
    }

    // Inspect the backend before and after the fence; completed frontend
    // mission calls alone cannot expose prematurely published cache state.
    {
      using namespace mw34::vkscene;
      ModelGeometry geometry;
      geometry.key = 0x4241544348000001ULL;
      geometry.hash = 1;
      geometry.vertices.resize(3);
      const auto texture = [](std::uint64_t key) {
        return TextureRef{key, 1, 2, 2, TexFormat::rgba8888, {},
                          {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff}};
      };
      Renderer mixed(Renderer::ColorTarget::rgba8, {}, {1, 1, 2, false}, true);
      mixed.set_preload_batch_cap_for_test(256);
      mixed.begin_preload();
      require(mixed.preload_model_geometry(geometry) &&
                  mixed.preload_texture(texture(11)) && mixed.preload_texture(texture(12)) &&
                  mixed.preload_texture(texture(13)) && mixed.preload_texture(texture(11)),
              "Mixed preload batch rejected a small resource");
      require(mixed.preload_pending_count() == 4 && mixed.preload_batch_submissions() == 0 &&
                  mixed.uploads == 0 && mixed.model_uploads == 0 &&
                  mixed.mip_levels_uploaded == 0 && !mixed.model_uploaded(geometry.key) &&
                  !mixed.texture_resident(11) && !mixed.texture_resident(12),
              "Queued preload work published completion before its batch fence");
      mixed.finalize_preload();
      mixed.end_preload();
      const auto mixed_image_memory = mixed.texture_memory_for_test(11);
      const auto mixed_model_memory = mixed.model_memory_for_test(geometry.key);
      require(mixed_image_memory[3] == 64 * 1024 * 1024 &&
                  mixed_model_memory[3] == 64 * 1024 * 1024 &&
                  mixed_model_memory[0] % mixed_model_memory[2] == 0 &&
                  mixed.model_texture_memory_separate_for_test(geometry.key, 11) &&
                  mixed.preload_memory_block_count() == 2 &&
                  mixed.preload_allocation_attempts() == 3,
              "Mixed preload did not share staging and use separate image/linear memory blocks");
      require(mixed.preload_batch_submissions() == 1 && mixed.preload_pending_count() == 0 &&
                  mixed.preload_peak_pending() == 4 && mixed.preload_peak_bytes() == 144 &&
                  mixed.uploads == 3 && mixed.model_uploads == 1 &&
                  mixed.mip_levels_uploaded == 3 && mixed.model_uploaded(geometry.key) &&
                  mixed.texture_resident(11) && mixed.texture_resident(12) &&
                  mixed.texture_resident(13),
              "Many geometry and texture uploads did not complete in one real submission");
      mixed.begin_preload();
      require(mixed.preload_model_geometry(geometry) && mixed.preload_texture(texture(11)),
              "Completed immutable resources were not reusable");
      mixed.finalize_preload();
      mixed.end_preload();
      require(mixed.preload_batch_submissions() == 1 && mixed.uploads == 3 &&
                  mixed.model_uploads == 1,
              "Resident preload resources repeated an upload or empty submission");

      Renderer pooled;
      pooled.set_preload_batch_cap_for_test(256);
      pooled.begin_preload();
      const auto initial_allocations = pooled.live_allocation_count();
      require(pooled.preload_texture(texture(101)) && pooled.preload_texture(texture(102)) &&
                  pooled.preload_texture(texture(103)),
              "Could not queue pooled image fixtures");
      const auto first_memory = pooled.texture_memory_for_test(101);
      const auto second_memory = pooled.texture_memory_for_test(102);
      const auto third_memory = pooled.texture_memory_for_test(103);
      require(first_memory[3] == 64 * 1024 * 1024 &&
                  pooled.texture_memory_shared_for_test(101, 102) &&
                  pooled.texture_memory_shared_for_test(101, 103) &&
                  first_memory[0] % first_memory[2] == 0 &&
                  second_memory[0] % second_memory[2] == 0 &&
                  third_memory[0] % third_memory[2] == 0 &&
                  second_memory[0] >= first_memory[0] + first_memory[1] &&
                  third_memory[0] >= second_memory[0] + second_memory[1] &&
                  third_memory[0] + third_memory[1] <= third_memory[3] &&
                  pooled.preload_allocation_attempts() == 2 &&
                  // Shared staging replaces init's existing 8-byte allocation;
                  // only the new image block increases the live allocation count.
                  pooled.live_allocation_count() == initial_allocations + 1,
              "Pooled images overlapped, lost alignment or repeated native allocations");
      pooled.finalize_preload();
      pooled.end_preload();
      const auto bytes_with_block = pooled.tracked_device_local_bytes();
      const auto allocations_with_block = pooled.live_allocation_count();
      pooled.discard_texture_for_test(101);
      require(pooled.tracked_device_local_bytes() == bytes_with_block &&
                  pooled.live_allocation_count() == allocations_with_block &&
                  pooled.preload_memory_block_count() == 1,
              "Releasing a pooled slice freed memory still owned by other textures");
      pooled.begin_preload();
      require(pooled.preload_texture(texture(104)), "Could not reuse a live image block tail");
      const auto fourth_memory = pooled.texture_memory_for_test(104);
      require(fourth_memory[0] >= third_memory[0] + third_memory[1],
              "A pooled allocation reused a released slice in a still-live block");
      pooled.finalize_preload();
      pooled.end_preload();
      pooled.discard_texture_for_test(102);
      pooled.discard_texture_for_test(103);
      require(pooled.tracked_device_local_bytes() == bytes_with_block,
              "A shared block was freed before its final texture release");
      pooled.discard_texture_for_test(104);
      require(pooled.preload_memory_block_count() == 0 &&
                  pooled.tracked_device_local_bytes() + first_memory[3] == bytes_with_block &&
                  pooled.live_allocation_count() + 1 == allocations_with_block,
              "Final pooled texture release did not free and untrack the complete block");

      // #496: freeing old textures during play releases a shared block only
      // whole; freeing part of one would return no memory.
      Renderer shared_block;
      shared_block.set_preload_batch_cap_for_test(256);
      shared_block.begin_preload();
      require(shared_block.preload_texture(texture(121)) &&
                  shared_block.preload_texture(texture(122)),
              "Could not queue the shared-block freeing fixture");
      shared_block.finalize_preload();
      shared_block.end_preload();
      require(shared_block.texture_memory_shared_for_test(121, 122) &&
                  shared_block.preload_memory_block_count() == 1,
              "Shared-block freeing fixture did not share one block");
      shared_block.advance_render_frames_for_test(301);
      shared_block.mark_texture_used_for_test(122);
      shared_block.free_unused_textures_for_test(300);
      require(shared_block.texture_resident(121) && shared_block.texture_resident(122) &&
                  shared_block.preload_memory_block_count() == 1 &&
                  !shared_block.texture_awaiting_pixels(121),
              "An old texture was freed from a block another texture still uses");
      shared_block.advance_render_frames_for_test(301);
      shared_block.free_unused_textures_for_test(300);
      require(!shared_block.texture_resident(121) && !shared_block.texture_resident(122) &&
                  shared_block.preload_memory_block_count() == 0 &&
                  shared_block.texture_awaiting_pixels(121) &&
                  shared_block.texture_awaiting_pixels(122),
              "A shared block whose textures were all old was not freed whole");

      // #496: a retained shadow caster keeps a pointer to its texture across
      // frames; freeing the texture must drop the caster from both caster lists.
      Renderer caster_texture;
      caster_texture.begin_preload();
      require(caster_texture.preload_texture(texture(131)),
              "Could not queue the shadow caster fixture texture");
      caster_texture.finalize_preload();
      caster_texture.end_preload();
      caster_texture.plant_fixture_caster_for_test(131);
      require(caster_texture.fixture_casters_using_texture_for_test(131) == 2,
              "Shadow caster fixture was not planted in both lists");
      caster_texture.advance_render_frames_for_test(301);
      caster_texture.free_unused_textures_for_test(300);
      require(!caster_texture.texture_resident(131) &&
                  caster_texture.fixture_casters_using_texture_for_test(131) == 0,
              "A freed texture left a shadow caster pointing at it");

      // #496: the same whole-block rule for preloaded models.
      Renderer shared_models(Renderer::ColorTarget::rgba8, {}, {1, 1, 2, false}, true);
      auto first_model = geometry, second_model = geometry;
      first_model.key = 0x4960000000000001ULL;
      second_model.key = 0x4960000000000002ULL;
      shared_models.begin_preload();
      require(shared_models.preload_model_geometry(first_model) &&
                  shared_models.preload_model_geometry(second_model),
              "Could not queue the shared-block model fixture");
      shared_models.finalize_preload();
      shared_models.end_preload();
      require(shared_models.preload_memory_block_count() == 1,
              "Shared-block model fixture did not share one block");
      shared_models.advance_render_frames_for_test(301);
      shared_models.mark_model_used_for_test(second_model.key);
      shared_models.free_unused_model_buffers_for_test(300);
      require(shared_models.model_uploaded(first_model.key) &&
                  shared_models.model_uploaded(second_model.key),
              "An old model was freed from a block another model still uses");
      shared_models.advance_render_frames_for_test(301);
      shared_models.free_unused_model_buffers_for_test(300);
      require(!shared_models.model_uploaded(first_model.key) &&
                  !shared_models.model_uploaded(second_model.key) &&
                  shared_models.preload_memory_block_count() == 0,
              "A shared block whose models were all old was not freed whole");

      // Size the test block from the actual driver requirements, rather than
      // assuming an image has a fixed allocation size or alignment on all GPUs.
      const auto stride = ((first_memory[1] + first_memory[2] - 1) / first_memory[2]) * first_memory[2];
      require(stride && stride * 2 <= 64 * 1024 * 1024,
              "Small image requirements exceed the authored pool fixture bound");
      Renderer crossing;
      crossing.set_preload_batch_cap_for_test(256);
      crossing.set_preload_memory_block_cap_for_test(stride * 2);
      crossing.begin_preload();
      require(crossing.preload_texture(texture(111)) && crossing.preload_texture(texture(112)) &&
                  crossing.preload_texture(texture(113)) &&
                  crossing.texture_memory_shared_for_test(111, 112) &&
                  !crossing.texture_memory_shared_for_test(111, 113) &&
                  crossing.preload_memory_block_count() == 2 &&
                  crossing.preload_allocation_attempts() == 3,
              "Crossing a memory block bound did not allocate a separate bounded block");
      crossing.finalize_preload();
      crossing.end_preload();
      for (const auto key : {111ULL, 112ULL, 113ULL})
        crossing.discard_texture_for_test(key);
      require(crossing.preload_memory_block_count() == 0,
              "Cross-block texture teardown retained pooled device memory");

      Renderer block_budget;
      block_budget.set_preload_memory_block_cap_for_test(stride * 2);
      block_budget.begin_preload();
      const auto initial_block_budget_bytes = block_budget.tracked_device_local_bytes();
      const auto initial_block_budget_allocations = block_budget.live_allocation_count();
      PreloadFaultInjection block_cap{};
      block_cap.override_budget = true;
      block_cap.synthetic_heap_budget_bytes = kMinimumPreloadHeadroomBytes;
      block_budget.set_preload_fault(block_cap);
      const bool block_admitted = block_budget.preload_texture(texture(131));
      // With no queued work, failed preload releases the initialization staging
      // allocation. The denied image block must never enter the live ledger.
      require(!block_admitted && block_budget.preload_stopped() &&
                  block_budget.preload_stop_info().reason == PreloadStopReason::budget_denied &&
                  block_budget.preload_stop_info().requested_bytes == stride * 2 &&
                  block_budget.preload_memory_block_count() == 0 &&
                  block_budget.live_allocation_count() + 1 == initial_block_budget_allocations &&
                  block_budget.preload_allocation_attempts() == 1 &&
                  block_budget.preload_allocation_successes() == 0 &&
                  block_budget.tracked_device_local_bytes() == initial_block_budget_bytes &&
                  !block_budget.partial_texture(131),
              "Pool admission did not account for the complete block before allocating it");
      block_budget.finalize_preload();
      block_budget.end_preload();

      for (const auto result : {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY}) {
        Renderer pool_oom;
        pool_oom.set_preload_batch_cap_for_test(256);
        pool_oom.set_preload_memory_block_cap_for_test(stride * 2);
        pool_oom.begin_preload();
        PreloadFaultInjection fault{};
        fault.override_budget = true;
        fault.synthetic_heap_budget_bytes = 16 * gib;
        fault.fail_on_allocation_attempt = 3; // New block after two queued image slices.
        fault.injected_result = result;
        pool_oom.set_preload_fault(fault);
        require(pool_oom.preload_texture(texture(121)) && pool_oom.preload_texture(texture(122)) &&
                    !pool_oom.preload_texture(texture(123)) && pool_oom.preload_stopped() &&
                    pool_oom.preload_memory_block_count() == 1 &&
                    pool_oom.preload_pending_count() == 2 &&
                    pool_oom.preload_allocation_attempts() == 3 &&
                    pool_oom.preload_allocation_successes() == 2 &&
                    !pool_oom.partial_texture(123) && !pool_oom.texture_resident(121),
                "Pool-growth OOM damaged queued slices or published success before completion");
        pool_oom.finalize_preload();
        pool_oom.end_preload();
        require(pool_oom.texture_resident(121) && pool_oom.texture_resident(122) &&
                    !pool_oom.texture_resident(123) && pool_oom.uploads == 2 &&
                    pool_oom.preload_batch_submissions() == 1,
                "Pool-growth OOM did not safely complete earlier queued texture slices");
        pool_oom.discard_texture_for_test(121);
        pool_oom.discard_texture_for_test(122);
        require(pool_oom.preload_memory_block_count() == 0,
                "Pool-growth OOM left a shared memory block after final owner release");
      }

      Renderer limited;
      limited.set_preload_batch_cap_for_test(32);
      limited.set_preload_memory_block_cap_for_test(1);
      limited.begin_preload();
      require(limited.preload_texture(texture(21)) && limited.preload_texture(texture(22)) &&
                  limited.preload_texture(texture(23)),
              "Small batch cap rejected resources that fit individually");
      require(limited.preload_batch_submissions() == 1 && limited.uploads == 2 &&
                  limited.preload_pending_count() == 1 && limited.texture_resident(21) &&
                  !limited.texture_resident(23),
              "Crossing the batch byte cap did not flush only the earlier resources");
      limited.finalize_preload();
      limited.end_preload();
      require(limited.preload_batch_submissions() == 2 && limited.uploads == 3 &&
                  limited.preload_peak_bytes() <= 32 && limited.texture_staging_size() == 32 &&
                  limited.preload_pending_count() == 0,
              "Preload staging or queued payload exceeded the hard byte cap");
      limited.begin_preload();
      TextureRef oversized{24, 1, 4, 4, TexFormat::rgba8888, {},
                           std::vector<std::uint32_t>(16, 0xffffffff)};
      require(!limited.preload_texture(oversized) && limited.preload_stopped() &&
                  !limited.partial_texture(24) && !limited.texture_resident(24) &&
                  limited.preload_allocation_attempts() == 4,
              "Oversized optional texture exceeded the cap or left a partial cache entry");
      require(limited.preload_stop_info().reason == PreloadStopReason::oversized_upload &&
                  limited.preload_stop_info().requested_bytes > 32,
              "Oversized optional texture was not reported as an oversized upload");
      limited.finalize_preload();
      limited.end_preload();

      for (const auto result : {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY}) {
        Renderer interrupted(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, false}, true);
        interrupted.set_preload_batch_cap_for_test(256);
        // Force resource allocations to the dedicated path so this fixture
        // injects native OOM after earlier resources were queued. Pool-growth
        // OOM and shared-block lifetime are checked separately below.
        interrupted.set_preload_memory_block_cap_for_test(1);
        interrupted.begin_preload();
        PreloadFaultInjection fault{};
        fault.override_budget = true;
        fault.synthetic_heap_budget_bytes = 16 * gib;
        // Geometry local memory, shared staging and the first image succeed.
        fault.fail_on_allocation_attempt = 4;
        fault.injected_result = result;
        interrupted.set_preload_fault(fault);
        require(interrupted.preload_model_geometry(geometry) &&
                    interrupted.preload_texture(texture(31)) &&
                    interrupted.preload_pending_count() == 2 &&
                    !interrupted.model_uploaded(geometry.key) && !interrupted.texture_resident(31),
                "OOM fixture did not queue both resource kinds before failure");
        require(!interrupted.preload_texture(texture(32)) && interrupted.preload_stopped() &&
                    interrupted.preload_allocation_attempts() == 4 &&
                    interrupted.preload_allocation_successes() == 3 &&
                    interrupted.preload_pending_count() == 2 &&
                    interrupted.preload_batch_submissions() == 0 &&
                    interrupted.texture_staging_mapped() &&
                    interrupted.texture_staging_size() == 256 &&
                    !interrupted.partial_texture(32) && !interrupted.texture_resident(32) &&
                    !interrupted.model_uploaded(geometry.key) && !interrupted.texture_resident(31),
                "Midbatch OOM freed queued staging or published a failed upload");
        interrupted.finalize_preload();
        interrupted.end_preload();
        require(interrupted.preload_batch_submissions() == 1 &&
                    interrupted.preload_pending_count() == 0 && interrupted.uploads == 1 &&
                    interrupted.model_uploads == 1 && interrupted.model_uploaded(geometry.key) &&
                    interrupted.texture_resident(31) && !interrupted.texture_resident(32),
                "Midbatch OOM did not safely complete earlier queued uploads");
      }

      Renderer abandoned;
      abandoned.set_preload_batch_cap_for_test(32);
      abandoned.begin_preload();
      require(abandoned.preload_texture(texture(41)), "Could not queue abandonment fixture");
      Scene empty_scene;
      bool rejected_render = false;
      try {
        abandoned.render(empty_scene);
      } catch (const std::runtime_error &) {
        rejected_render = true;
      }
      require(rejected_render, "Rendering was allowed to reset an open preload command buffer");
      abandoned.end_preload();
      require(abandoned.preload_batch_submissions() == 0 &&
                  abandoned.preload_pending_count() == 0 && !abandoned.partial_texture(41) &&
                  !abandoned.texture_resident(41) && abandoned.uploads == 0,
              "Noexcept cleanup submitted abandoned commands or leaked a success state");
      abandoned.begin_preload();
      require(abandoned.preload_texture(texture(41)), "Abandoned preload could not be retried");
      abandoned.finalize_preload();
      abandoned.end_preload();
      require(abandoned.preload_batch_submissions() == 1 && abandoned.texture_resident(41),
              "Retry did not reset abandoned preload recording state");
    }

    // Insert farther native resources before nearer ones, plus an unused CPU
    // albedo. Selection must follow live player/proximity, not load/list order.
    zmod::Model far_model = source_model, near_model = source_model;
    zmod::Material far_material = source_material, near_material = source_material;
    zmod::Polygon far_polygon = source_polygon, near_polygon = source_polygon;
    far_polygon.material = &far_material;
    near_polygon.material = &near_material;
    far_model.polygons = &far_polygon;
    near_model.polygons = &near_polygon;
    std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> far_node(
        zcls::object3d_create(), zcls::tree_destroy);
    std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> near_node(
        zcls::object3d_create(), zcls::tree_destroy);
    require(far_node && near_node, "Could not create preload priority nodes");
    struct ClearModels {
      zcls::Node *far_node, *near_node;
      ~ClearModels() { far_node->model = near_node->model = nullptr; }
    } clear_models{far_node.get(), near_node.get()};
    far_node->model = &far_model;
    near_node->model = &near_model;
    auto far_asset = std::make_shared<zcls::SourceAsset>();
    auto near_asset = std::make_shared<zcls::SourceAsset>();
    far_asset->name = "unmatched_far.flt";
    near_asset->name = "unmatched_near.flt";
    far_node->source_asset = far_asset;
    near_node->source_asset = near_asset;
    zcls::object3d_set_translation(far_node.get(), 100, 0, 0);
    zcls::object3d_set_translation(near_node.get(), 10, 0, 0);
    mech3::Mech player{};
    player.target_node = root.get();
    struct PlayerBinding {
      mech3::Mech *previous_player = mech3::world().player;
      mech3::Mech *previous_mission_player = mech3::world().mission_player;
      ~PlayerBinding() {
        mech3::world().player = previous_player;
        mech3::world().mission_player = previous_mission_player;
      }
    } player_binding;
    mech3::world().player = mech3::world().mission_player = &player;
    const uint8_t native_pixels[16] = {0, 255, 0, 255, 0, 255, 0, 255,
                                       0, 255, 0, 255, 0, 255, 0, 255};
    zimg::TextureEntry far_texture{}, near_texture{};
    zvid::D3DTexture far_surface{}, near_surface{};
    far_texture.surface = &far_surface;
    near_texture.surface = &near_surface;
    far_material.flags = near_material.flags = 1;
    far_material.texture = &far_texture;
    near_material.texture = &near_texture;

    // Match the recovery path's GPU submission and lighting. The fixture's
    // earlier reference can use CPU geometry, and native albedos are lit.
    auto recovery_options = options;
    recovery_options.geometry = "partial";
    auto recovery_control = make_check_renderer(window, backend, quality, recovery_options);
    recovery_control->set_viewport(0, 0, 64, 64);
    mw34::materials::set_active_surface_key({2, 2, 1, 0x11223344ULL});
    const auto control_native_handle = recovery_control->create_texture(2, 2, native_pixels, 1);
    mw34::materials::clear_active_surface_key();
    recovery_control->mission_changed({});
    const auto expected_recovered = frame(recovery_control.get(), true, true);
    platform::DrawState control_native_state{};
    control_native_state.texture = control_native_handle;
    quad(*recovery_control, 0, 64, .1f, 0xffffffff, control_native_state);
    std::vector<uint32_t> expected_native;
    int control_width = 0, control_height = 0;
    require(recovery_control->read_back(&expected_native, &control_width, &control_height) &&
                control_width == 64 && control_height == 64 && !expected_native.empty(),
            "Clean lazy draw control did not render at the fixture extent");

    // Geometry local memory and shared staging are allocations 1 and 2.
    // Image allocation 3 is prepared albedo; material runs also allocate its
    // normal before native images. Failing the far native image retains the
    // completed nearby image, regardless of that earlier allocation count.
    for (const auto result : {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY}) {
      for (std::size_t attempt : {2U, 3U, 4U, 5U}) {
        auto failure_options = options;
        failure_options.geometry = "partial";
        auto failure_renderer = make_check_renderer(window, backend, quality, failure_options);
        set_preload_memory_block_cap(*failure_renderer, 1);
        failure_renderer->set_viewport(0, 0, 64, 64);
        mw34::materials::set_active_surface_key({2, 2, 1, 0x11223344ULL});
        const auto unused = failure_renderer->create_texture(2, 2, native_pixels, 1);
        far_surface.handle = failure_renderer->create_texture(2, 2, native_pixels, 1);
        near_surface.handle = failure_renderer->create_texture(2, 2, native_pixels, 1);
        mw34::materials::clear_active_surface_key();
        mw34::vkscene::PreloadFaultInjection fault{};
        fault.override_budget = true;
        fault.synthetic_heap_budget_bytes = 16 * gib;
        fault.fail_on_allocation_attempt = attempt;
        fault.injected_result = result;
        set_preload_fault_injection(*failure_renderer, fault);
        failure_renderer->mission_changed({});
        const auto stopped = preload_test_state(*failure_renderer);
        const std::size_t nearby_native_attempt = materials ? 5U : 4U;
        const bool nearby_native_completed = attempt > nearby_native_attempt;
        const std::uint64_t expected_native_bytes =
            nearby_native_completed ? sizeof(native_pixels) : 0;
        require(stopped.last_preload_stopped && stopped.stop_log_lines == 1 &&
                    stopped.preload_allocation_attempts == attempt &&
                    stopped.preload_allocation_successes == attempt - 1 &&
                    stopped.stop_info.reason == (result == VK_ERROR_OUT_OF_DEVICE_MEMORY
                        ? PreloadStopReason::out_of_device_memory : PreloadStopReason::out_of_host_memory),
                "Mid-preload allocation failure did not stop optional warming once");
        require(!stopped.ordered_prepared_assets.empty() &&
                    stopped.ordered_prepared_assets.front() == "mech_authored.flt" &&
                    stopped.ordered_native_handles ==
                        std::vector<int32_t>{near_surface.handle, far_surface.handle} &&
                    stopped.native_staged_bytes == expected_native_bytes &&
                    is_texture_gpu_resident(*failure_renderer, near_surface.handle) ==
                        nearby_native_completed &&
                    has_texture_receipt(*failure_renderer, near_surface.handle) ==
                        nearby_native_completed &&
                    !is_texture_gpu_resident(*failure_renderer, far_surface.handle) &&
                    !has_texture_receipt(*failure_renderer, far_surface.handle) &&
                    !is_texture_gpu_resident(*failure_renderer, unused) &&
                    !has_texture_receipt(*failure_renderer, unused),
                "Preload priority or exclusion of unreferenced native albedos changed");
        require(!has_partial_model_buffer_entry(*failure_renderer, 0x4343000000000001ULL),
                "Failed geometry allocation poisoned the immutable buffer cache");
        if (stopped.failed_texture_handle >= 0) {
          require(!has_partial_texture_cache_entry(*failure_renderer, stopped.failed_texture_handle) &&
                      !is_texture_gpu_resident(*failure_renderer, stopped.failed_texture_handle) &&
                      !has_texture_receipt(*failure_renderer, stopped.failed_texture_handle) &&
                      shared_texture_staging_size(*failure_renderer) <= 64 * 1024 * 1024,
                  "Failed texture/staging allocation leaked a cache entry or success receipt");
        }
        require(stopped.pending_count == 0 && stopped.peak_batch_bytes <= 64 * 1024 * 1024,
                "Stopped preload left queued resources or exceeded its byte cap");
        if (attempt >= 4) {
          require(stopped.batch_submissions == 1 && stopped.peak_pending_count >= 2 &&
                      stopped.pending_texture_receipt_observations > 0 &&
                      stopped.premature_texture_receipts == 0 &&
                      stopped.prepared_staged_bytes > 0 &&
                      is_model_geometry_gpu_uploaded(*failure_renderer, 0x4343000000000001ULL),
                  "Frontend OOM did not finalize earlier queued geometry and texture receipts");
          require(!stopped.completed_texture_handles.empty(),
                  "Earlier queued prepared texture lost its completed receipt");
          for (const auto handle : stopped.completed_texture_handles)
            require(has_texture_receipt(*failure_renderer, handle) &&
                        is_texture_gpu_resident(*failure_renderer, handle),
                    "Frontend published a receipt for an incomplete preload image");
        }
        failure_renderer->begin_scene();
        failure_renderer->end_scene();
        require(preload_test_state(*failure_renderer).preload_allocation_attempts == attempt &&
                    preload_test_state(*failure_renderer).stop_log_lines == 1,
                "First-world pass repeated a stopped mission preload");
        const auto recovered = frame(failure_renderer.get(), true, true);
        require(recovered == expected_recovered && failure_renderer->asset_statistics().geometry_uploads == 1,
                "A real lazy draw failed after preload interruption or repeated warm geometry");
        platform::DrawState native_state{};
        native_state.texture = near_surface.handle;
        quad(*failure_renderer, 0, 64, .1f, 0xffffffff, native_state);
        std::vector<uint32_t> lazy_pixels;
        int lazy_width = 0, lazy_height = 0;
        require(failure_renderer->read_back(&lazy_pixels, &lazy_width, &lazy_height) &&
                    is_texture_gpu_resident(*failure_renderer, near_surface.handle) &&
                    lazy_width == control_width && lazy_height == control_height &&
                    lazy_pixels == expected_native,
                "Deferred native albedo did not upload lazily and draw after preload OOM");
      }
    }
    auto capped = make_check_renderer(window, backend, quality, recovery_options);
    capped->set_viewport(0, 0, 64, 64);
    mw34::vkscene::PreloadFaultInjection cap{};
    cap.override_budget = true;
    cap.synthetic_heap_budget_bytes = mw34::vkscene::kMinimumPreloadHeadroomBytes;
    set_preload_fault_injection(*capped, cap);
    capped->mission_changed({});
    const auto capped_state = preload_test_state(*capped);
    require(capped_state.last_preload_stopped &&
                capped_state.stop_info.reason == PreloadStopReason::budget_denied &&
                capped_state.stop_info.heap_budget_bytes == capped_state.stop_info.headroom_bytes &&
                capped_state.prepared_staged_bytes == 0 && capped_state.native_staged_bytes == 0,
            "Actual preload allocations crossed the synthetic budget cap");
    require(frame(capped.get(), true, true) == expected_recovered,
            "Budget-denied resources did not render through the ordinary lazy path");

    // #496: a model buffer that doesn't fit during play must not end the game.
    // Without a mission preload the prepared model uploads lazily in render().
    constexpr std::uint64_t play_model_key = 0x4343000000000001ULL;
    auto play_model_fault = [&](std::size_t failures) {
      auto renderer_with_fault = make_check_renderer(window, backend, quality, recovery_options);
      renderer_with_fault->set_viewport(0, 0, 64, 64);
      mw34::vkscene::PreloadFaultInjection fault{};
      fault.fail_next_play_model_allocations = failures;
      fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      set_preload_fault_injection(*renderer_with_fault, fault);
      return renderer_with_fault;
    };
    {
      // (a) One failure: old buffers are freed, the retry succeeds, the model draws.
      auto retried = play_model_fault(1);
      require(frame(retried.get(), true, true) == expected_recovered &&
                  is_model_geometry_gpu_uploaded(*retried, play_model_key) &&
                  video_memory_full_log_count(*retried) == 1,
              "A play-time model allocation failure was not retried");
    }
    {
      // (b) Two failures: the model is left out of this frame (draw and shadow)
      // without an exception, isn't tried again for 30 render frames, then draws.
      auto skipped = play_model_fault(2);
      const auto without_model = frame(skipped.get(), true, true);
      const auto failed_at = scene_render_frame(*skipped);
      require(without_model != expected_recovered &&
                  !is_model_geometry_gpu_uploaded(*skipped, play_model_key) &&
                  !has_partial_model_buffer_entry(*skipped, play_model_key) &&
                  video_memory_full_log_count(*skipped) == 1,
              "A model that still didn't fit was not skipped cleanly");
      require(frame(skipped.get(), true, true) == without_model &&
                  !is_model_geometry_gpu_uploaded(*skipped, play_model_key),
              "A skipped model was tried again before its back-off ended");
      while (scene_render_frame(*skipped) + 1 < failed_at + 30)
        frame(skipped.get(), true, true);
      require(frame(skipped.get(), true, true) == expected_recovered &&
                  is_model_geometry_gpu_uploaded(*skipped, play_model_key) &&
                  video_memory_full_log_count(*skipped) == 1,
              "A skipped model did not draw once its back-off ended");
    }
    {
      // (c) Only models unused for more than the age limit are freed, and a
      // freed model uploads again from its geometry the next time it is drawn.
      auto aging = play_model_fault(0);
      require(frame(aging.get(), true, true) == expected_recovered,
              "Aging fixture did not draw its model");
      const auto drawn_at = scene_render_frame(*aging);
      auto render_without_model = [&](std::uint64_t until_frame) {
        while (scene_render_frame(*aging) < until_frame) {
          aging->clear(true, 0, 0, 0);
          quad(*aging, 0, 64, .1f, 0xffffffff);
          std::vector<uint32_t> ignored;
          int ignored_width = 0, ignored_height = 0;
          require(aging->read_back(&ignored, &ignored_width, &ignored_height),
                  "Aging fixture frame did not render");
        }
      };
      render_without_model(drawn_at + 300);
      free_unused_model_buffers(*aging, 300);
      require(is_model_geometry_gpu_uploaded(*aging, play_model_key),
              "A model used within the age limit was freed");
      render_without_model(drawn_at + 301);
      free_unused_model_buffers(*aging, 300);
      require(!is_model_geometry_gpu_uploaded(*aging, play_model_key),
              "A model unused past the age limit was not freed");
      require(frame(aging.get(), true, true) == expected_recovered &&
                  is_model_geometry_gpu_uploaded(*aging, play_model_key),
              "A freed model did not upload again when drawn");
    }

    // #496: a texture that doesn't fit during play must not end the game either.
    auto play_texture_fault = [&](std::size_t texture_failures, std::size_t model_failures) {
      auto renderer_with_fault = make_check_renderer(window, backend, quality, recovery_options);
      renderer_with_fault->set_viewport(0, 0, 64, 64);
      mw34::vkscene::PreloadFaultInjection fault{};
      fault.fail_next_play_texture_allocations = texture_failures;
      fault.fail_next_play_model_allocations = model_failures;
      fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      set_preload_fault_injection(*renderer_with_fault, fault);
      return renderer_with_fault;
    };
    auto draw_texture = [&](cc_mw3_re::VulkanFrameRenderer &target, int32_t handle) {
      target.clear(true, 0, 0, 0);
      platform::DrawState state{};
      state.texture = handle;
      quad(target, 0, 64, .1f, 0xffffffff, state);
      std::vector<uint32_t> pixels;
      int pixels_width = 0, pixels_height = 0;
      require(target.read_back(&pixels, &pixels_width, &pixels_height) && pixels_width == 64 &&
                  pixels_height == 64,
              "Texture fault fixture did not render at the fixture extent");
      return pixels;
    };
    // Untextured frames, to age a texture without drawing it.
    auto age_to = [&](cc_mw3_re::VulkanFrameRenderer &target, std::uint64_t until_frame) {
      while (scene_render_frame(target) < until_frame)
        draw_texture(target, -1);
    };
    auto texture_control = play_texture_fault(0, 0);
    const auto plain_texture = texture_control->create_texture(2, 2, native_pixels, 1);
    const auto expected_texture = draw_texture(*texture_control, plain_texture);
    const auto expected_white = draw_texture(*texture_control, -1);
    require(expected_texture != expected_white,
            "Texture fault fixture can't tell its texture from white");
    // A renderer whose mission preload uploaded the nearby native albedo, so the
    // frontend holds a receipt for it and stops sending its pixels.
    auto preloaded_texture_renderer = [&](std::size_t model_failures) {
      auto preloaded = play_texture_fault(0, model_failures);
      mw34::materials::set_active_surface_key({2, 2, 1, 0x11223344ULL});
      far_surface.handle = preloaded->create_texture(2, 2, native_pixels, 1);
      near_surface.handle = preloaded->create_texture(2, 2, native_pixels, 1);
      mw34::materials::clear_active_surface_key();
      preloaded->mission_changed({});
      require(has_texture_receipt(*preloaded, near_surface.handle) &&
                  is_texture_gpu_resident(*preloaded, near_surface.handle),
              "Texture fault fixture's preload left no receipt for the nearby albedo");
      return preloaded;
    };
    {
      // (d) One failure: old resources are freed, the retry succeeds, it draws.
      auto retried = play_texture_fault(1, 0);
      const auto handle = retried->create_texture(2, 2, native_pixels, 1);
      require(draw_texture(*retried, handle) == expected_texture &&
                  is_texture_gpu_resident(*retried, handle) &&
                  video_memory_full_log_count(*retried) == 1,
              "A play-time texture allocation failure was not retried");
    }
    {
      // (e) Two failures: white without an exception, not tried again for 30
      // render frames, then its pixels (asked for again if needed).
      auto stand_in = play_texture_fault(2, 0);
      const auto handle = stand_in->create_texture(2, 2, native_pixels, 1);
      require(draw_texture(*stand_in, handle) == expected_white &&
                  !is_texture_gpu_resident(*stand_in, handle) &&
                  !has_partial_texture_cache_entry(*stand_in, handle) &&
                  texture_awaiting_pixels(*stand_in, handle) &&
                  video_memory_full_log_count(*stand_in) == 1,
              "A texture that still didn't fit did not draw white cleanly");
      const auto failed_at = scene_render_frame(*stand_in);
      require(draw_texture(*stand_in, handle) == expected_white &&
                  !is_texture_gpu_resident(*stand_in, handle),
              "A texture was tried again before its back-off ended");
      while (scene_render_frame(*stand_in) < failed_at + 30)
        draw_texture(*stand_in, handle);
      // The frame that ends the back-off may lack the pixels; the next brings them.
      draw_texture(*stand_in, handle);
      require(draw_texture(*stand_in, handle) == expected_texture &&
                  is_texture_gpu_resident(*stand_in, handle) &&
                  !texture_awaiting_pixels(*stand_in, handle),
              "A texture that didn't fit did not draw once its pixels came back");
    }
    {
      // #521: two textures that don't fit (three failed allocations): the
      // per-heap memory table prints once for the session, and every heap's
      // reported use fits its size.
      auto twice = play_texture_fault(3, 0);
      const auto first = twice->create_texture(2, 2, native_pixels, 1);
      const auto second = twice->create_texture(2, 2, native_pixels, 1);
      draw_texture(*twice, first);
      draw_texture(*twice, second);
      std::size_t heaps = 0;
      const auto within = memory_report_heaps_within_size(*twice, heaps);
      require(memory_table_log_count(*twice) == 1 && heaps > 0 && within == heaps,
              "Two play allocation failures did not print the memory table exactly once");
    }
    {
      // #521: the device fault report follows the live renderer. Destroying an
      // older one leaves the newer registered; destroying that clears it. The
      // report never throws, with or without VK_EXT_device_fault (asked on a
      // working device, the driver may answer with an error, printed as one line).
      auto older = play_texture_fault(0, 0);
      draw_texture(*older, -1);
      auto newer = play_texture_fault(0, 0);
      draw_texture(*newer, -1);
      require(is_device_fault_owner(*newer), "The newest renderer is not the device fault owner");
      std::printf("Device fault report: VK_EXT_device_fault %s\n",
                  device_fault_enabled(*newer) ? "on" : "not supported");
      older.reset();
      require(is_device_fault_owner(*newer), "Destroying an older renderer cleared the newer one's registration");
      newer.reset();
      require(!any_device_fault_owner(), "Destroying the last renderer left a device fault owner");
      check_device_fault_print();
    }
    {
      // #521: a scene reset builds a new backend Renderer, which reports into
      // the same session, so the setup header block printed once stays printed.
      // Its one recovered allocation stays in the health line's session total.
      auto resets = play_texture_fault(1, 0);
      draw_texture(*resets, resets->create_texture(2, 2, native_pixels, 1));
      const auto session = health_session_of(*resets);
      require(renderer_header_printed(*resets), "The first renderer did not print the setup header");
      resets->reset_scene_resources();
      draw_texture(*resets, -1);
      require(health_session_of(*resets) == session && renderer_header_printed(*resets),
              "A scene reset's new renderer did not keep the session's header state");
      sdlfe::HealthSnapshot totals;
      require(resets->health(totals) && totals.mem_recoveries == 1,
              "The health line's memory recoveries did not survive a scene reset");
      auto fresh = play_texture_fault(0, 0);
      draw_texture(*fresh, -1);
      require(health_session_of(*fresh) != session && renderer_header_printed(*fresh),
              "A second frame renderer did not get its own session");
      std::puts("#521 health session, memory table and device fault checks passed");
    }
    {
      // (f) Only textures unused past the age limit are freed, and a freed one
      // draws its pixels again on its next use.
      auto aging = play_texture_fault(0, 0);
      const auto handle = aging->create_texture(2, 2, native_pixels, 1);
      require(draw_texture(*aging, handle) == expected_texture, "Aging texture did not draw");
      const auto drawn_at = scene_render_frame(*aging);
      age_to(*aging, drawn_at + 300);
      free_unused_textures(*aging, 300);
      require(is_texture_gpu_resident(*aging, handle),
              "A texture used within the age limit was freed");
      age_to(*aging, drawn_at + 301);
      free_unused_textures(*aging, 300);
      require(!is_texture_gpu_resident(*aging, handle),
              "A texture unused past the age limit was not freed");
      require(draw_texture(*aging, handle) == expected_texture &&
                  is_texture_gpu_resident(*aging, handle),
              "A freed texture did not draw its pixels again");
    }
    {
      // (g) A freed texture the frontend holds a receipt for gets its pixels
      // sent again: white only for frames already queued, then its pixels.
      auto preloaded = preloaded_texture_renderer(0);
      require(draw_texture(*preloaded, near_surface.handle) == expected_texture,
              "Preloaded texture did not draw");
      age_to(*preloaded, scene_render_frame(*preloaded) + 301);
      free_unused_textures(*preloaded, 300);
      require(!is_texture_gpu_resident(*preloaded, near_surface.handle),
              "Preloaded texture was not freed");
      const auto first = draw_texture(*preloaded, near_surface.handle);
      require(first == expected_texture || first == expected_white,
              "A freed preloaded texture drew neither its pixels nor white");
      require(draw_texture(*preloaded, near_surface.handle) == expected_texture &&
                  is_texture_gpu_resident(*preloaded, near_surface.handle) &&
                  !texture_awaiting_pixels(*preloaded, near_surface.handle),
              "A freed preloaded texture did not draw its pixels again");
      require(has_texture_receipt(*preloaded, near_surface.handle),
              "A re-sent texture's receipt was not restored, so its pixels are copied every frame");
    }
    {
      // #496: a wholly clipped draw can restore a receipt without sending pixels.
      sdlfe::CoreCriticalAssets clipped_options;
      clipped_options.models = options.models;
      auto clipped = make_check_renderer(window, backend, quality, clipped_options);
      clipped->set_viewport(0, 0, 64, 64);
      frame(clipped.get());
      const auto handles = preload_test_state(*clipped).completed_texture_handles;
      require(handles.size() == 1, "Clipped draw fixture did not bind exactly one texture");
      const auto handle = handles.front();
      const auto expected_clipped_texture = draw_texture(*clipped, handle);
      require(expected_clipped_texture != expected_white,
              "Clipped draw fixture can't tell its texture from white");

      age_to(*clipped, scene_render_frame(*clipped) + 301);
      free_unused_textures(*clipped, 300);
      require(!is_texture_gpu_resident(*clipped, handle) &&
                  texture_awaiting_pixels(*clipped, handle),
              "Clipped draw fixture's texture was not freed");
      const auto before_clip = scene_render_frame(*clipped);
      auto clipped_context = context;
      clipped_context.clip_near = context.far_z / 2;
      clipped->begin_model_draw(clipped_context);
      clipped->end_model_draw();
      clipped->flush();
      require(scene_render_frame(*clipped) == before_clip &&
                  has_texture_receipt(*clipped, handle) &&
                  !is_texture_gpu_resident(*clipped, handle),
              "Clipped draw did not leave a stale texture receipt");

      bool recovered = false;
      for (int attempt = 0; attempt < 3 && !recovered; ++attempt)
        recovered = draw_texture(*clipped, handle) == expected_clipped_texture &&
                    is_texture_gpu_resident(*clipped, handle);
      require(recovered, "Texture stayed white after a clipped draw left a stale receipt");
    }
    {
      // (h) A model failure never frees a texture the same frame draws, however
      // old: this one has a receipt, so a freed copy couldn't come back in-frame.
      auto preloaded = preloaded_texture_renderer(0);
      require(draw_texture(*preloaded, near_surface.handle) == expected_texture,
              "Preloaded texture did not draw");
      age_to(*preloaded, scene_render_frame(*preloaded) + 301);
      mw34::vkscene::PreloadFaultInjection model_fault{};
      model_fault.fail_next_play_model_allocations = 1;
      model_fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      free_unused_model_buffers(*preloaded, 0);
      set_preload_fault_injection(*preloaded, model_fault);
      frame(preloaded.get(), false, true);
      platform::DrawState state{};
      state.texture = near_surface.handle;
      quad(*preloaded, 0, 64, .1f, 0xffffffff, state);
      std::vector<uint32_t> ignored;
      int ignored_width = 0, ignored_height = 0;
      require(preloaded->read_back(&ignored, &ignored_width, &ignored_height) &&
                  video_memory_full_log_count(*preloaded) == 1 &&
                  is_texture_gpu_resident(*preloaded, near_surface.handle) &&
                  !texture_awaiting_pixels(*preloaded, near_surface.handle),
              "A model failure freed a texture drawn in the same frame");
    }
  }
  require((first[20 * 64 + 23] & 0xff00) != 0 &&
              (first[20 * 64 + 23] & 255) == 0,
          "Prepared geometry/materials were not drawn or source geometry drew "
          "twice");
  const auto initial = renderer->asset_statistics();
  require(initial.gpu_model_draws > 0 && initial.geometry_uploads == 1,
          "Prepared rigid geometry did not use an immutable Vulkan upload");
  if (materials && threaded_checks) {
    // Compare an evolving worker-backed renderer against fresh-renderer GPU
    // baselines. Read the previous pending frame immediately after
    // notification: removing the drain or moving the settings update before it
    // changes that image, even if a later full-frame clear would conceal the
    // ordering bug.
    const platform::MissionIdentity missions[] = {
        {5, 1}, {0, 1}, {1, 2}, {9, 1}};
    std::vector<std::vector<uint32_t>> automatic_profiles;
    for (unsigned variant = 0; variant < 3; ++variant) {
      auto configured = options;
      configured.sun_explicit = variant == 1;
      configured.sun_azimuth = "45";
      configured.sun_elevation = "35";
      if (variant == 2)
        configured.lighting = "off";
      auto evolving = make_check_renderer(window, backend, quality, configured);
      evolving->set_viewport(0, 0, 64, 64);
      auto baseline = [&](platform::MissionIdentity mission) {
        auto fresh = make_check_renderer(window, backend, quality, configured);
        fresh->set_viewport(0, 0, 64, 64);
        fresh->mission_changed(mission);
        return frame(fresh.get());
      };
      const auto configured_pixels = baseline({});
      auto previous_pixels = frame(evolving.get());
      require(previous_pixels == configured_pixels,
              "Initial live lighting differs from fresh configuration");
      bool profile_changed = false, explicit_angle_changed = false;
      std::size_t mission_index = 0;
      for (const auto mission : missions) {
        const auto expected = baseline(mission);
        frame(evolving.get(), false);
        evolving->mission_changed(mission);
        std::vector<uint32_t> pending;
        int pending_width = 0, pending_height = 0;
        require(
            evolving->read_back(&pending, &pending_width, &pending_height) &&
                pending == previous_pixels,
            "Mission transition relit a pending frame or failed to drain the "
            "render worker");
        const auto actual = frame(evolving.get());
        require(actual == expected, "Live backend lighting update differs from "
                                    "a fresh-renderer baseline");
        profile_changed = profile_changed || actual != configured_pixels;
        if (variant == 2)
          require(actual == configured_pixels,
                  "Off-mode live renderer inherited a mission profile");
        if (variant == 0)
          automatic_profiles.push_back(actual);
        if (variant == 1)
          explicit_angle_changed =
              explicit_angle_changed ||
              actual != automatic_profiles.at(mission_index);
        ++mission_index;
        previous_pixels = actual;
      }
      if (variant == 1)
        require(explicit_angle_changed,
                "Explicit sun angles did not affect live profile lighting");
      if (variant != 2)
        require(
            profile_changed,
            "Live mission profile fixture produced no visible lighting change");
      evolving->mission_changed({0, 1});
      const auto known_before_reset = frame(evolving.get());
      if (variant != 2)
        require(
            known_before_reset != configured_pixels,
            "Reset control must start from distinct known-profile lighting");
      frame(evolving.get(), false);
      evolving->reset_scene_resources();
      require(frame(evolving.get()) == configured_pixels,
              "Scene reset retained previous mission lighting");
    }
  }
  matrix[9] = .5f;
  require(zcls::object3d_set_matrix(control, matrix) == 0,
          "Authored control pose could not change");
  const auto moved = frame();
  require(moved != first && (moved[20 * 64 + 23] & 0xffffff) == 0 &&
              renderer->asset_statistics().geometry_uploads == 1,
          "Native control motion did not move the prepared geometry or "
          "reuploaded its vertices");
  matrix[2] = 1;
  matrix[9] = 0;
  matrix[11] = -1.5f;
  require(zcls::object3d_set_matrix(control, matrix) == 0,
          "Authored clipped pose could not change");
  const auto clipped = frame();
  require(
      renderer->asset_statistics().cpu_clipped_triangles > 0 &&
          std::any_of(clipped.begin(), clipped.end(),
                      [](uint32_t value) { return (value & 0xffffff) != 0; }),
      "Prepared near-plane clipping did not produce visible bounded triangles");
  const uint8_t original[] = {64, 64, 64, 128};
  platform::DrawState named{};
  named.texture = renderer->create_named_texture("authored", 1, 1, original, 4);
  renderer->clear(true, 0, 0, 0);
  quad(*renderer, 0, 64, .5f, 0xffffffff, named);
  std::vector<uint32_t> named_pixels;
  int width = 0, height = 0;
  require(renderer->read_back(&named_pixels, &width, &height) &&
              (named_pixels[32 * 64 + 32] >> 24) == 128 &&
              (named_pixels[32 * 64 + 32] & 255) == 0,
          "Prepared named texture did not retain its source alpha mask");
  const uint8_t transparent[] = {64, 64, 64, 0};
  renderer->update_texture(named.texture, 1, 1, transparent);
  renderer->clear(true, 0, 0, 0);
  quad(*renderer, 0, 64, .5f, 0xffffffff, named);
  require(
      renderer->read_back(&named_pixels, &width, &height) &&
          named_pixels[32 * 64 + 32] == 0,
      "Prepared texture reload lost transparent pixels or retained old alpha");
  renderer->release_texture(named.texture);
  require(renderer->asset_statistics().named_textures == 2,
          "Named texture replacement was not recorded");

  // The 16-bit format the frontend tags a named texture's texels with (#518),
  // on creation and on reload, under each upload key the game sets: a pack
  // replacement is RGB565 only where the game texture was opaque (key format 1).
  const auto keyed_tags = [&](const char *name, unsigned size, const uint8_t *source) {
    std::vector<mw34::texture_staging::Pack16> tags;
    for (std::uint32_t key_format = 1; key_format <= 3; ++key_format) {
      mw34::materials::ScopedUploadKey key(
          mw34::materials::SurfaceKey{size, size, key_format, 0x51800020ULL + key_format});
      const auto handle = renderer->create_named_texture(name, int(size), int(size), source, 1);
      tags.push_back(cc_mw3_re::testing::named_texture_state(*renderer, handle).pack16);
      renderer->update_texture(handle, int(size), int(size), source);
      tags.push_back(cc_mw3_re::testing::named_texture_state(*renderer, handle).pack16);
      renderer->release_texture(handle);
    }
    return tags;
  };
  {
    using mw34::texture_staging::Pack16;
    require(keyed_tags("authored", 1, original) ==
                std::vector<Pack16>{Pack16::r5g6b5, Pack16::r5g6b5, Pack16::none, Pack16::none,
                                    Pack16::none, Pack16::none},
            "A pack replacement was tagged with a 16-bit format other than RGB565 under an "
            "opaque game texture's key");

  }
  // A pack replacement stored at 16 bits keeps exactly the pack's own RGB565
  // colors: its RGBA8 copy, staged as the renderer stages it, gives back the
  // pack's texels. The two colors are mid-range and differ in every channel,
  // so a change to the replacement's widening that dropping the low bits no
  // longer undoes (a color adjustment, swapped channels) fails here; the
  // all-values round trip of the shared widening is in
  // tests/test_texture_storage.cpp.
  {
    using mw34::texture_staging::Pack16;
    constexpr std::uint16_t first_color = 0xa505;  // red 20, green 40, blue 5
    constexpr std::uint16_t second_color = 0x1e5b; // red 3, green 50, blue 27
    auto pack = prepared_fixture::textures();
    pack.replace(pack.size() - 4, 4,
                 std::string{char(first_color & 0xff), char(first_color >> 8),
                             char(second_color & 0xff), char(second_color >> 8)});
    std::ofstream(folder / "replacement_colors.bin", std::ios::binary) << pack;
    auto colors_assets = sdlfe::CoreCriticalAssets{};
    colors_assets.textures = (folder / "replacement_colors.bin").u8string();
    auto colors_renderer = make_check_renderer(window, backend, {}, colors_assets);
    const uint8_t opaque[] = {64, 64, 64, 255};
    mw34::materials::ScopedUploadKey key(mw34::materials::SurfaceKey{1, 1, 1, 0x51800030ULL});
    const auto handle = colors_renderer->create_named_texture("authored", 1, 1, opaque, 1);
    const auto state = cc_mw3_re::testing::named_texture_state(*colors_renderer, handle);
    colors_renderer->release_texture(handle);
    require(state.pack16 == Pack16::r5g6b5 && state.pixels.size() == 2,
            "A pack replacement under an opaque game texture's key was not tagged RGB565 at "
            "its own size");
    std::vector<std::uint16_t> stored(state.pixels.size());
    mw34::texture_staging::stage_rgba8(reinterpret_cast<unsigned char *>(stored.data()),
                                       state.pixels.data(), state.pixels.size(), state.pack16);
    require(stored == std::vector<std::uint16_t>{first_color, second_color},
            "A pack replacement stored at 16 bits did not keep the pack's own RGB565 colors");
  }

  renderer->reset_scene_resources();
  matrix[2] = matrix[9] = matrix[11] = 0;
  require(zcls::object3d_set_matrix(control, matrix) == 0,
          "Authored pose could not reset");
  require(frame() == first &&
              renderer->asset_statistics().geometry_uploads == 2,
          "Prepared scene reload reused stale geometry or changed its pixels");
  if (!materials)
    return;
  require(renderer->asset_statistics().lit_draws > 0 &&
              renderer->asset_statistics().normal_draws > 0,
          "Prepared materials did not reach a per-pixel normal-map draw");

  // Use a white albedo so lighting has a direct numeric oracle independent of
  // UV filtering.
  auto albedo = prepared_fixture::textures();
  albedo.replace(albedo.size() - 4, 4, std::string(4, char(0xff)));
  std::ofstream(folder / "textures.bin", std::ios::binary) << albedo;
  auto render_material = [&](const char *mode, uint32_t normal,
                             bool absent = false, bool mirror = false,
                             bool degenerate = false,
                             std::array<float, 3> source_normal = {0, 0, 1},
                             bool rank_one_uv = false, float roughness = -1.f,
                             float reflectivity = .04f, float metallic = 0.f) {
    zvid::set_render3d(nullptr);
    renderer.reset();
    std::ofstream(folder / "mesh.bin", std::ios::binary)
        << prepared_fixture::mesh(2, 0xffffffff, source_normal, mirror,
                                  degenerate, rank_one_uv);
    // Each deliberate UV/basis variant has its own authored compatibility hash.
    std::ifstream geometry(folder / "mesh.bin", std::ios::binary);
    const auto mesh = ::platform::prepared::read_mesh(geometry);
    const auto hash = mw34::materials::compute_mesh_uv_hash(
        mesh.batches, 0, mesh.batches.size());
    const auto metadata = surface_metadata(
        "authored:close", "authored", hash, roughness >= 0 ? roughness : .7f,
        reflectivity, metallic, roughness >= 0);
    std::ofstream(folder / "materials.bin", std::ios::binary)
        .write(metadata.data(), metadata.size());
    std::ofstream(folder / "normals.bin", std::ios::binary)
        << prepared_fixture::normals(normal, absent);
    options.lighting = mode;
    renderer = make_check_renderer(window, backend, quality, options);
    renderer->set_viewport(0, 0, 64, 64);
    zvid::set_render3d(renderer.get());
    return frame(nullptr, true,
                 options.geometry == "gpu" ||
                     options.geometry == "cpu-reference");
  };
  {
    // Measure the authored BRDF profile without the SDR display curve.
    const auto properties = SDL_GetWindowProperties(window);
    const auto hdr_property = SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN;
    const bool hdr_enabled = SDL_GetBooleanProperty(properties, hdr_property, false);
    require(SDL_SetBooleanProperty(properties, hdr_property, true),
            "Cannot isolate the BWSFM fixture from the SDR curve");
    const auto azimuth = options.sun_azimuth;
    const auto elevation = options.sun_elevation;
    const auto focal_x = context.fx_near, focal_y = context.fy_near;
    context.fx_near = context.fy_near = 2000;
    options.sun_azimuth = "270";
    options.sun_elevation = "1";
    auto response = [&](const char *mode, float roughness,
                        float reflectivity = .04f, float metallic = 1.f) {
      return render_material(mode, 0xffff8080, false, false, false, {0, 0, -1},
                             false, roughness, reflectivity, metallic);
    };
    const auto smooth = response("normal", .1f);
    const auto medium = response("normal", .7f);
    const auto rough = response("normal", 1.f);
    require(smooth != medium && medium != rough && smooth != rough,
            "BWSFM roughness did not change directional response");
    auto profile = [](const std::vector<uint32_t> &pixels) {
      int peak = 0, width = 0;
      for (int x = 0; x < 64; ++x)
        peak = std::max(peak, int(pixels[32 * 64 + x] & 255));
      const float half = 77.f + float(peak - 77) * .5f;
      for (int x = 0; x < 64; ++x)
        width += float(pixels[32 * 64 + x] & 255) >= half;
      return std::array<int, 2>{peak, width};
    };
    const auto smooth_profile = profile(smooth);
    const auto medium_profile = profile(medium);
    const auto rough_profile = profile(rough);
    std::fprintf(stderr,
                 "[BWSFM_PROFILE] roughness=.1 peak=%d width=%d; "
                 ".7 peak=%d width=%d; 1 peak=%d width=%d\n",
                 smooth_profile[0], smooth_profile[1], medium_profile[0],
                 medium_profile[1], rough_profile[0], rough_profile[1]);
    // The LDR smooth peak can saturate; the finite panel also bounds width.
    require(smooth_profile[0] > medium_profile[0] &&
                medium_profile[0] > rough_profile[0] &&
                smooth_profile[1] < medium_profile[1] &&
                medium_profile[1] <= rough_profile[1],
            "BWSFM highlight peak/width did not track roughness");
    require(response("flat", .1f) == response("flat", 1.f),
            "BWSFM response leaked into flat mode");
    require(response("off", .1f) == response("off", 1.f),
            "BWSFM response leaked into off mode");
    require(response("normal", .7f, 0.f, 0.f) !=
                response("normal", .7f, .5f, 0.f),
            "BWSFM reflectivity did not affect dielectric response");
    require(response("normal", .7f, .04f, 0.f) != medium,
            "BWSFM metallic did not affect response");
    require(response("normal", -1.f) != medium,
            "Missing BWSFM record enabled material response");
    const auto geometry_mode = options.geometry;
    for (const char *mode : {"gpu", "cpu-reference"}) {
      options.geometry = mode;
      const auto actual = response("normal", .7f);
      for (size_t pixel = 0; pixel < actual.size(); ++pixel)
        for (unsigned shift : {0U, 8U, 16U})
          require(std::abs(int((actual[pixel] >> shift) & 255) -
                           int((medium[pixel] >> shift) & 255)) <= 2,
                  "BWSFM GPU/reference response differs from prepared TL");
    }
    options.geometry = geometry_mode;
    options.sun_azimuth = azimuth;
    options.sun_elevation = elevation;
    context.fx_near = focal_x;
    context.fy_near = focal_y;
    require(SDL_SetBooleanProperty(properties, hdr_property, hdr_enabled),
            "Cannot restore display mode after BWSFM check");
  }
  const auto flat = render_material("flat", 0xffd980d9);
  require(render_material("normal", 0xffff8080) == flat,
          "Neutral BWNRM2 map changed flat material lighting");
  require(render_material("normal", 0, true) == flat,
          "Explicit absent normal map changed flat material lighting");
  require(render_material("normal", 0xff808080) == flat,
          "Zero tangent vector produced invalid material lighting");
  const auto normal = render_material("normal", 0xffd980d9);
  const auto mirrored = render_material("normal", 0xffd980d9, false, true);
  const size_t centre = 32 * 64 + 32;
  require(int(normal[centre] & 255) > int(mirrored[centre] & 255) + 30 &&
              normal != flat,
          "Mirrored UV handedness or tangent normal response was lost");
  require(render_material("normal", 0xffd980d9, false, false, true) == flat,
          "Degenerate UVs did not retain the geometric normal");
  require(render_material("normal", 0xff80ff80, false, false, false, {0, 0, 1},
                          true) == flat,
          "Rank-one UVs did not retain finite geometric lighting");
  require(render_material("normal", 0xffd980d9, false, false, false, {0, 0, 1},
                          true) == flat,
          "Rank-one UVs accepted tangent perturbation");
  const auto off = render_material("off", 0xffd980d9);
  render_material("normal", 0xffd980d9);
  require(render_material("off", 0xffd980d9) == off,
          "Material mode leaked across renderer instances");

  matrix[0] = 1.7f;
  matrix[4] = .8f;
  matrix[8] = .5f;
  require(zcls::object3d_set_matrix(control, matrix) == 0,
          "Cannot stage nonuniform source scale");
  options.sun_azimuth = "-45";
  const auto scaled =
      render_material("flat", 0xffff8080, false, false, false, {1, 1, 1});
  const double nx = 1.0 / 1.7, ny = 1.0 / .8, nz = 1.0 / .5;
  const double len = std::hypot(nx, ny, nz);
  const double radians = 3.14159265358979323846 / 180;
  const double direct = std::max(
      0.0, ((nx - nz) * std::cos(35 * radians) * std::cos(45 * radians) +
            ny * std::sin(35 * radians)) /
               len);
  const bool hdr_enabled = SDL_GetBooleanProperty(
      SDL_GetWindowProperties(window), SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN,
      false);
  const double ambient = hdr_enabled ? .30 : .36;
  const auto display_red = [hdr_enabled](double red) {
    red = std::clamp(red, 0.0, 1.0);
    return int(std::lround(
        red * (hdr_enabled ? 1.0 : 1.0 + .78 * (1.0 - red)) * 255));
  };
  const int expected = display_red(ambient + .85 * direct);
  require(
      std::abs(int((scaled[centre] >> 16) & 255) - expected) <= 1,
      "Nonuniform source scale did not use inverse-transpose material normals");
  options.sun_azimuth = "90";
  const auto scaled_map = render_material("normal", 0xffd980d9);
  // The native XY scale gives the cotangent frame a 0.8/1.7 axis ratio.
  // Transforming positions with the normal matrix would invert that ratio.
  const double ratio = .8 / 1.7;
  const double mapped_z = 1.0 / std::sqrt(1 + ratio * ratio);
  const int mapped_expected =
      display_red(ambient + .85 * std::cos(35 * radians) * mapped_z);
  require(
      std::abs(int((scaled_map[centre] >> 16) & 255) - mapped_expected) <= 1,
      "Tangent basis used normal coordinates instead of true world positions");

  matrix[0] = matrix[4] = matrix[8] = 1;
  matrix[2] = 1;
  matrix[11] = -1.5f;
  require(zcls::object3d_set_matrix(control, matrix) == 0,
          "Cannot stage clipped material source");
  options.sun_azimuth = "45";
  const auto clipped_flat =
      render_material("flat", 0xffff8080, false, false, false, {1, 0, 1});
  const auto clipped_normal =
      render_material("normal", 0xffd980d9, false, false, false, {1, 0, 1});
  const int clipped_expected = display_red(
      ambient + .85 * std::cos(35 * radians) * std::sin(45 * radians));
  require(
      std::abs(int((clipped_flat[centre] >> 16) & 255) - clipped_expected) <= 1,
      "Clipped geometry lost its authored smooth normals");
  require(clipped_normal != clipped_flat &&
              renderer->asset_statistics().normal_draws > 0 &&
              renderer->asset_statistics().cpu_clipped_triangles > 0,
          "Clipped prepared geometry lost per-pixel normal response");

  // Black albedo isolates native fog from the lighting equation. Geometry has
  // varying depth, so this catches interpolation changes and accidental sky
  // dithering.
  const auto saved_fog = zmod::fog();
  auto &fog = zmod::fog();
  fog = {};
  fog.on = 1;
  fog.far_range = 10;
  fog.far_sq = 100;
  fog.inv_range = .1f;
  fog.alt_low = 1;
  fog.alt_high = 100;
  fog.inv_alt = 1.f / 99;
  fog.color[0] = .13f;
  fog.color[1] = .37f;
  fog.color[2] = .61f;
  albedo.replace(albedo.size() - 4, 4, std::string(4, char(0)));
  std::ofstream(folder / "textures.bin", std::ios::binary) << albedo;
  const auto clipped_fog = render_material("off", 0xffff8080);
  require(render_material("normal", 0xffff8080) == clipped_fog,
          "Clipped material lighting changed native fog");
  matrix[11] = 2.5f;
  require(zcls::object3d_set_matrix(control, matrix) == 0,
          "Cannot stage varying-depth fog source");
  const auto gpu_fog = render_material("off", 0xffff8080);
  require(render_material("normal", 0xffff8080) == gpu_fog,
          "Rigid material lighting changed native fog");
  platform::DrawState hud;
  hud.sharp = hud.depth_always = true;
  quad(*renderer, 0, 16, .5f, 0xff112233, hud);
  std::vector<uint32_t> composed;
  require(renderer->read_back(&composed, &width, &height) &&
              composed[8 * 64 + 8] == 0xff112233 &&
              composed[centre] == gpu_fog[centre],
          "Prepared lighting changed sharp HUD composition or existing world "
          "color");
  zmod::fog() = saved_fog;
  if (materials) {
    check_terrain_surface_normals(window, backend);
    check_native_sky_unlit(window, backend);
  }
}
} // namespace

#include "world_promotion_checks.inc"
void check_terrain_tile_indices() {
    constexpr double low = -2147483648.0, high = 2147483647.0;

    // Valid inputs
    require(::platform::terrain_tile_index(low * 40, 40) == low, "Low bound input did not map to low bound");
    require(::platform::terrain_tile_index((high + 0.5) * 40, 40) == high, "High bound input did not map to high bound");
    require(::platform::terrain_tile_index(-0.1, 40) == -1, "Negative input did not map to -1");
    require(::platform::terrain_tile_index(0, 40) == 0, "Zero input did not map to zero");
    require(::platform::terrain_tile_index(40, 40) == 1, "Positive input did not map to 1");

    // Invalid inputs
    for (double value : {(low - 1.0) * 40.0, (high + 1.0) * 40.0, -1e300, 1e300, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
        bool refused = false;
        try {
            (void)::platform::terrain_tile_index(value, 40.0);
        } catch (const std::runtime_error &) {
            refused = true;
        }
        require(refused, "Invalid terrain tile input was accepted");
    }
}

#include "geometry_checks.inc"
#include "scene_binding_checks.inc"
#include "producer_view_checks.inc"
#include "parallax_checks.inc"
#include "platform_checks.inc"
#include "prepared_gpu_checks.inc"
#include "prepared_cockpit_checks.inc"
#include "ultrawide_checks.inc"
#include "lens_flare_checks.inc"
#include "fsr_probe_checks.inc"

void check_hemisphere_colours() {
  using namespace mw34::campaign;
  // c1m1: w = (30 - 7) / 25 = .92, sky mix = .15 + .3 * .92 = .426.
  // c1m2: w = (30 - 25) / 25 = .2, sky mix = .15 + .3 * .2 = .21.
  // Neutral sun RGB is (1, .96, .86); expected values use double arithmetic
  // from the authored mission inputs, independently of the tint helper.
  const std::array<double, 3> dusk_tint{
      .42 + (1.0 - .42) * .426,
      .32 + (.45 / .96 - .32) * .426,
      .55 + (.20 / .86 - .55) * .426};
  const std::array<double, 3> night_tint{
      .18 + (.46 - .18) * .21,
      .22 + (.56 / .96 - .22) * .21,
      .32 + (.74 / .86 - .32) * .21};
  const double dusk_luminance = .2126 * .42 + .7152 * .32 + .0722 * .55;
  const double night_luminance = .2126 * .18 + .7152 * .22 + .0722 * .32;
  const double dusk_scale = dusk_luminance /
      (.2126 * dusk_tint[0] + .7152 * dusk_tint[1] + .0722 * dusk_tint[2]);
  const double night_scale = night_luminance /
      (.2126 * night_tint[0] + .7152 * night_tint[1] + .0722 * night_tint[2]);
  // sin(7 degrees) = .12186934340514748; sin(25 degrees) = .42261826174069944.
  // Linear albedo (.25, .50, .75) reflects uncapped sun plus the computed sky.
  // Test ambient and sky gain feed both fills; ground gain scales the reflection.
  const struct {
    const char *mission_id;
    mw34::sun::TestOverride test_override;
    float sky_gain, ground_gain;
    std::array<double, 3> sky, ground;
    double up_luminance;
  } cases[] = {
      {"c1m1", {true, 1.80f, .15f, 2.f}, 1.f, 1.f,
       {1.0 * dusk_tint[0] * dusk_scale * .15,
        1.0 * dusk_tint[1] * dusk_scale * .15,
        1.0 * dusk_tint[2] * dusk_scale * .15},
       {1.0 * .25 * (1.0 * 1.80 * .12186934340514748 +
            1.0 * dusk_tint[0] * dusk_scale * .15),
        1.0 * .50 * (.45 * 1.80 * .12186934340514748 +
            1.0 * dusk_tint[1] * dusk_scale * .15),
        1.0 * .75 * (.20 * 1.80 * .12186934340514748 +
            1.0 * dusk_tint[2] * dusk_scale * .15)},
       .15 * dusk_luminance},
      {"c1m2", {true, .60f, .09f, 2.f}, 1.f, 1.f,
       {1.0 * night_tint[0] * night_scale * .09,
        1.0 * night_tint[1] * night_scale * .09,
        1.0 * night_tint[2] * night_scale * .09},
       {1.0 * .25 * (.46 * .60 * .42261826174069944 +
            1.0 * night_tint[0] * night_scale * .09),
        1.0 * .50 * (.56 * .60 * .42261826174069944 +
            1.0 * night_tint[1] * night_scale * .09),
        1.0 * .75 * (.74 * .60 * .42261826174069944 +
            1.0 * night_tint[2] * night_scale * .09)},
       .09 * night_luminance},
      {"c1m1", {true, 1.80f, .15f, 2.f}, .5f, .25f,
       {.5 * dusk_tint[0] * dusk_scale * .15,
        .5 * dusk_tint[1] * dusk_scale * .15,
        .5 * dusk_tint[2] * dusk_scale * .15},
       {.25 * .25 * (1.0 * 1.80 * .12186934340514748 +
            .5 * dusk_tint[0] * dusk_scale * .15),
        .25 * .50 * (.45 * 1.80 * .12186934340514748 +
            .5 * dusk_tint[1] * dusk_scale * .15),
        .25 * .75 * (.20 * 1.80 * .12186934340514748 +
            .5 * dusk_tint[2] * dusk_scale * .15)},
       .5 * .15 * dusk_luminance}};
  mw34::sun::Settings base{};
  base.enabled = true;
  const std::array<float, 12> identity_normal{
      1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
  for (const auto &test : cases) {
    auto settings = mission_sun_settings(base, resolve_mission_lighting(test.mission_id),
                                         true, false, nullptr, test.mission_id);
    require(mw34::sun::apply_test_override(settings, test.test_override,
                                           test.mission_id, true),
            "Hemisphere check must use the mission's test override");
    settings.hemisphere = true;
    settings.hemisphere_sky_gain = test.sky_gain;
    settings.hemisphere_ground_gain = test.ground_gain;
    settings.ground_albedo_known = true;
    settings.ground_albedo = {.25f, .50f, .75f};
    mw34::sun::hemisphere_colours(settings);
    require(settings.hemisphere, "Outdoor known-albedo fill must remain enabled");
    const auto uniform = mw34::sun::uniform(identity_normal, settings);
    for (unsigned channel = 0; channel < 3; ++channel) {
      require(std::abs(settings.hemisphere_sky[channel] - test.sky[channel]) < 1e-6 &&
                  std::abs(settings.hemisphere_ground[channel] - test.ground[channel]) < 1e-6,
              "Hemisphere colours differ from hand-computed c1m1/c1m2 values");
      require(uniform.ambient[channel] == settings.hemisphere_sky[channel] &&
                  uniform.hemisphere[channel] == settings.hemisphere_ground[channel],
              "Hemisphere uniform must carry sky and ground without rescaling");
    }
    require(uniform.ambient[3] == 0.f && uniform.hemisphere[3] == 1.f,
            "Hemisphere packing must preserve ambient debug state and enable the fill");
    const double up_luminance = .2126 * uniform.ambient[0] +
        .7152 * uniform.ambient[1] + .0722 * uniform.ambient[2];
    require(std::abs(up_luminance - test.up_luminance) < 1e-6,
            "Up-facing hemisphere luminance must follow test ambient and sky gain");
  }
  {
    auto settings = mission_sun_settings(base, resolve_mission_lighting("c1m1"),
                                         true, false, nullptr, "c1m1");
    settings.hemisphere = true;
    settings.ground_albedo_known = true;
    settings.ground_albedo = {.25f, .50f, .75f};
    require(mw34::sun::apply_test_override(settings, {true, 5.20f, .005f, 4.f},
                                           "c1m1", true),
            "Low-ambient hemisphere check must apply the sun test override");
    mw34::sun::hemisphere_colours(settings);
    auto unit_strength = settings;
    unit_strength.strength = 1.f;
    mw34::sun::hemisphere_colours(unit_strength);
    require(settings.hemisphere_sky == unit_strength.hemisphere_sky,
            "Sun strength must not change the hemisphere sky");
    for (unsigned channel = 0; channel < 3; ++channel) {
      const double expected_bounce_delta =
          double(settings.hemisphere_ground_gain) * settings.ground_albedo[channel] *
          settings.color[channel] * (5.20 - 1.0) * .12186934340514748;
      require(std::abs(settings.hemisphere_ground[channel] -
                       unit_strength.hemisphere_ground[channel] - expected_bounce_delta) < 1e-6,
              "Ground bounce must scale with uncapped sun strength");
    }
    auto higher_ambient = settings;
    higher_ambient.ambient = .25f;
    mw34::sun::hemisphere_colours(higher_ambient);
    for (unsigned channel = 0; channel < 3; ++channel) {
      require(settings.hemisphere_sky[channel] < higher_ambient.hemisphere_sky[channel] &&
                  settings.hemisphere_ground[channel] < higher_ambient.hemisphere_ground[channel],
              "Low test ambient must lower both hemisphere sky and ground");
    }
  }
  std::fprintf(stderr, "check_hemisphere_colours: passed\n");
}

void check_hemisphere_interior() {
  using namespace mw34::campaign;
  mw34::sun::Settings base{};
  base.enabled = true;
  for (const char *mission_id : {"c1m1", "c2m2", "c2m4"}) {
    auto settings = mission_sun_settings(base, resolve_mission_lighting(mission_id),
                                         true, false, nullptr, mission_id);
    // An outdoor profile with an Interior source isolates the source gate
    // from the sealed missions' zero directional strength.
    if (std::string_view(mission_id) == "c1m1")
      settings.sky_source = static_cast<float>(SkySource::Interior);
    require(settings.sky_source == static_cast<float>(SkySource::Interior),
            "Interior hemisphere check requires an Interior sky source");
    settings.hemisphere = true;
    settings.ground_albedo_known = true;
    settings.ground_albedo = {.25f, .50f, .75f};
    mw34::sun::hemisphere_colours(settings);
    const auto uniform = mw34::sun::uniform({}, settings);
    const std::array<float, 4> expected_ambient{
        settings.ambient * settings.ambient_color[0],
        settings.ambient * settings.ambient_color[1],
        settings.ambient * settings.ambient_color[2], 0.f};
    require(!settings.hemisphere && uniform.ambient == expected_ambient &&
                uniform.hemisphere == std::array<float, 4>{},
            "Interior and sealed missions must keep flat ambient with the request on");
  }
  std::fprintf(stderr, "check_hemisphere_interior: passed\n");
}

void check_hemisphere_sealed_missions() {
  using namespace mw34::campaign;
  mw34::sun::Settings base{};
  base.enabled = true;
  require(mw34::sun::hemisphere_mission_requested(true, true, "c1m1") &&
              !mw34::sun::hemisphere_mission_requested(false, true, "c1m1") &&
              !mw34::sun::hemisphere_mission_requested(true, false, "c1m1"),
          "Hemisphere mission admission must require the flag and a campaign profile");
  for (const char *mission_id : {"c2m2", "c2m4"}) {
    require(sealed_mission(mission_id), "Sealed hemisphere fixture must use a sealed id");
    auto settings = mission_sun_settings(base, resolve_mission_lighting(mission_id),
                                         true, false, nullptr, mission_id);
    // An outdoor sky and known albedo isolate identity protection from the
    // Interior-source gate, including packs that try to reopen a sealed map.
    settings.sky_source = static_cast<float>(SkySource::ClearDay);
    settings.ground_albedo_known = true;
    settings.ground_albedo = {.25f, .50f, .75f};
    settings.hemisphere = mw34::sun::hemisphere_mission_requested(true, true, mission_id);
    mw34::sun::hemisphere_colours(settings);
    const auto uniform = mw34::sun::uniform({}, settings);
    const std::array<float, 4> flat_ambient{
        settings.ambient * settings.ambient_color[0],
        settings.ambient * settings.ambient_color[1],
        settings.ambient * settings.ambient_color[2], 0.f};
    require(!settings.hemisphere && uniform.hemisphere == std::array<float, 4>{} &&
                uniform.ambient == flat_ambient,
            "All sealed ids must retain flat ambient with the flag on");
  }
  std::fprintf(stderr, "check_hemisphere_sealed_missions: passed\n");
}

void check_hemisphere_albedo() {
  mw34::sun::TerrainAlbedo measurement;
  // RGBA8 red occupies the low byte. The black texel has zero alpha so the
  // fixture also pins that albedo averaging does not use coverage weighting.
  struct TestTexture {
    std::uint64_t version;
    std::vector<std::uint32_t> pixels;
  };
  const TestTexture first_texture{1, {0xffff0a80u, 0x00000000u}};
  const TestTexture second_texture{1, {0xff0a80ffu}};
  unsigned texture_reads = 0;
  const auto pixels = [&](int handle) -> const TestTexture & {
    ++texture_reads;
    require(handle == 1 || handle == 2, "Down-facing texture must never contribute");
    return handle == 1 ? first_texture : second_texture;
  };
  const std::array<float, 3> origin{};
  for (int frame = 0; frame < 4; ++frame) {
    measurement.add_triangle(1, 1, origin, {0.f, 0.f, 8.f}, {10.f, 0.f, 0.f});
    require(measurement.area() == 40. && !measurement.freeze(pixels) &&
                measurement.area() == 0. && !measurement.frozen() && texture_reads == 0,
            "Repeated sub-threshold scenes must not accumulate area or read texels");
  }
  measurement.add_triangle(1, 1, origin, {0.f, 0.f, 8.f}, {10.f, 0.f, 0.f});
  measurement.add_triangle(3, 1, origin, {100.f, 0.f, 0.f}, {0.f, 0.f, 100.f});
  measurement.add_triangle(3, 1, origin, {0.f, 0.f, 8.f}, {10.f, 20.f, 0.f});
  measurement.add_triangle(3, 1, origin, origin, origin);
  require(measurement.area() == 40. && measurement.texture_count() == 1,
          "Down-facing, steep and degenerate triangles must contribute no area");
  // The slope has 120 square units of horizontal area and 144.22 of surface
  // area: a 1:3 weight distinguishes projection from full triangle area.
  measurement.add_triangle(2, 1, origin, {0.f, 0.f, 8.f}, {30.f, 20.f, 0.f});
  require(measurement.area() == 160. && measurement.texture_count() == 2 &&
              measurement.freeze(pixels) && measurement.frozen(),
          "Sufficient up-facing projected area must freeze the two-texture average");
  // Independent IEC sRGB values: 128/255 -> .21586050011389926 and
  // 10/255 -> .003035269835488375 (the linear segment).
  const std::array<double, 3> expected{
      (.21586050011389926 * .5 + 3.) / 4.,
      (.003035269835488375 * .5 + 3. * .21586050011389926) / 4.,
      (.5 + 3. * .003035269835488375) / 4.};
  for (unsigned channel = 0; channel < 3; ++channel)
    require(std::abs(measurement.albedo()[channel] - expected[channel]) < 1e-6,
            "Albedo must average linear texels, then weight each texture by projected area");
  const auto frozen_albedo = measurement.albedo();
  const unsigned reads_at_freeze = texture_reads;
  measurement.add_triangle(2, 1, origin, {0.f, 0.f, 100.f}, {100.f, 0.f, 0.f});
  require(!measurement.freeze(pixels) && measurement.area() == 160. &&
              measurement.albedo() == frozen_albedo && texture_reads == reads_at_freeze,
          "Frozen albedo must neither rescan texels nor accept later geometry");
  mw34::sun::TerrainAlbedo boundary;
  boundary.add_triangle(1, 1, origin, {0.f, 0.f, 10.f}, {20.f, 0.f, 0.f});
  require(boundary.area() == mw34::sun::TerrainAlbedo::minimum_area &&
              !boundary.freeze(pixels),
          "Albedo freeze requires area strictly above the threshold");
  boundary.add_triangle(1, 1, origin, {0.f, 0.f, 10.f}, {21.f, 0.f, 0.f});
  require(boundary.freeze(pixels), "Albedo must freeze once the threshold is crossed");
  // A released, reused or updated slot no longer owns the sampled upload.
  const TestTexture current_upload{2, {0xff0a80ffu}};
  const TestTexture reused_slot{3, {0xff000000u}};
  const TestTexture released_slot{};
  const auto current_pixels = [&](int handle) -> const TestTexture & {
    if (handle == 2)
      return current_upload;
    return handle == 4 ? reused_slot : released_slot;
  };
  mw34::sun::TerrainAlbedo changed;
  changed.add_triangle(2, 1, origin, {0.f, 0.f, 10.f}, {30.f, 0.f, 0.f});
  changed.add_triangle(4, 1, origin, {0.f, 0.f, 10.f}, {30.f, 0.f, 0.f});
  changed.add_triangle(5, 1, origin, {0.f, 0.f, 10.f}, {30.f, 0.f, 0.f});
  require(!changed.freeze(current_pixels) && changed.area() == 0.,
          "Stale texture uploads must not satisfy the area floor");
  changed.add_triangle(2, 1, origin, {0.f, 0.f, 10.f}, {30.f, 0.f, 0.f});
  changed.add_triangle(2, 2, origin, {0.f, 0.f, 10.f}, {30.f, 0.f, 0.f});
  const std::array<double, 3> second_texture_linear{1., .21586050011389926,
                                                    .003035269835488375};
  require(changed.freeze(current_pixels) && changed.texture_count() == 1 &&
              changed.area() == 150.,
          "Only current texture uploads must count toward frozen area");
  for (unsigned channel = 0; channel < 3; ++channel)
    require(std::abs(changed.albedo()[channel] - second_texture_linear[channel]) < 1e-6,
            "Stale upload area must not dilute the surviving texture average");

  // Compare the original split triangle's winding against the unsplit order.
  for (int count : {4, 5}) {
    for (int third = count - 1; third >= 2; --third) {
      const int odd = (count - third) & 1;
      const std::array<int, 3> split{third - odd - 1, odd + third - 2, third};
      require(mw34::sun::native_strip_triangle(third - 2, count) == split,
              "Unsplit strip must preserve the native split triangle winding");
    }
  }
  std::fprintf(stderr, "check_hemisphere_albedo: passed\n");
}

void check_hemisphere_display_ambient() {
  using namespace mw34::campaign;
  mw34::sun::Settings base{};
  base.enabled = true;
  const struct {
    const char *mission_id;
    float multiplier;
    float shadow_lift;
  } cases[] = {{"c1m1", 1.f, .78f}, {"c1m2", .8333333f, 0.f}, {"c1m3", .8333333f, 0.f}};
  for (const auto &[mission_id, multiplier, shadow_lift] : cases) {
    auto settings = mission_sun_settings(base, resolve_mission_lighting(mission_id),
                                         true, false, nullptr, mission_id);
    settings.hemisphere = true;
    settings.ground_albedo_known = true;
    settings.ground_albedo = {.25f, .50f, .75f};
    mw34::sun::hemisphere_colours(settings);
    const auto sdr = mw34::sun::display_ambient(settings, true, false);
    const auto hdr = mw34::sun::display_ambient(settings, true, true);
    const auto lighting_off = mw34::sun::display_ambient(settings, false, false);
    auto direct_only = settings;
    direct_only.ambient = 0.f;
    mw34::sun::hemisphere_colours(direct_only);
    const auto direct_sdr = mw34::sun::display_ambient(direct_only, true, false);
    require(direct_only.hemisphere_ground == direct_sdr.hemisphere_ground,
            "SDR must preserve direct sun bounce without sky fill");
    for (unsigned channel = 0; channel < 3; ++channel) {
      const float sky_bounce = sdr.hemisphere_sky[channel] * settings.ground_albedo[channel];
      require(sdr.hemisphere_sky[channel] ==
                  settings.hemisphere_sky[channel] * 1.2f * multiplier &&
                  std::abs(sdr.hemisphere_ground[channel] -
                           (direct_only.hemisphere_ground[channel] + sky_bounce)) < 1e-6f,
              "SDR must scale sky fill and its bounce while preserving direct sun bounce");
    }
    require(sdr.ambient == settings.ambient * 1.2f * multiplier &&
                sdr.sdr_shadow_lift == shadow_lift &&
                sdr.sdr_extra_shadow_lift == settings.sdr_extra_shadow_lift,
            "Hemisphere SDR must apply the calibrated flat ambient gain and shadow lift");
    require(hdr.hemisphere_sky == settings.hemisphere_sky &&
                hdr.hemisphere_ground == settings.hemisphere_ground &&
                hdr.ambient == settings.ambient &&
                lighting_off.hemisphere_sky == settings.hemisphere_sky &&
                lighting_off.hemisphere_ground == settings.hemisphere_ground,
            "HDR and lighting-off must retain both authored hemisphere colours");
  }
  std::fprintf(stderr, "check_hemisphere_display_ambient: passed\n");
}

void check_hemisphere_uniform_layout() {
  require(sizeof(mw34::sun::Uniform) == 1104 &&
              offsetof(mw34::sun::Uniform, skin) == 1072 &&
              offsetof(mw34::sun::Uniform, hemisphere) == 1056,
          "Hemisphere ground fill must append one std140 vec4 to the sun uniform");
  std::fprintf(stderr, "check_hemisphere_uniform_layout: passed\n");
}

void check_campaign_lighting_and_policy() {
  using namespace mw34::campaign;
  mw34::sun::Settings base{};
  base.enabled = true;
  // Owner-approved outdoor defaults, tuned with hemisphere gains 1/1 on 2026-12-04.
  const struct {
    const char *id;
    float sun, fill;
  } defaults[] = {
      {"c1m1", 3.20f, .40f}, {"c1m2", .90f, .16f}, {"c1m3", .50f, .45f},
      {"c1m4", 2.15f, .42f}, {"c2m1", 2.50f, .39f}, {"c2m3", 1.26f, .65f},
      {"c3m1", 1.80f, .32f}, {"c3m2", 1.78f, .42f}, {"c3m3", 2.41f, .43f},
      {"c3m4", .99f, .27f}, {"c3m5", .90f, .25f}, {"c3m6", .90f, .25f},
      {"c4m1", .30f, .31f},
      {"c4m2", .60f, .38f}, {"c4m3", .75f, .35f}, {"c4m4", 2.40f, .34f},
      {"c4m5", 2.89f, .35f}, {"c4m6", 2.64f, .39f}, {"t1m1", 2.40f, .40f},
      {"t1m2", 2.30f, .42f}, {"t1m3", .65f, .60f}, {"t1m4", 2.65f, .40f}};
  for (const auto &expected : defaults) {
    const auto resolved = resolve_mission_lighting(expected.id);
    const auto settings = mission_sun_settings(base, resolved, true, false,
                                              nullptr, expected.id);
    require(resolved.environment &&
                resolved.environment->sun_strength == expected.sun &&
                resolved.environment->ambient_strength == expected.fill &&
                resolved.environment->disc_width == 4.f &&
                settings.strength == expected.sun && settings.ambient == expected.fill &&
                settings.disc_width == 4.f,
            "Outdoor profile and effective default sun, fill or disc mismatched");
    platform::prepared::EnvironmentSelection pack{};
    pack.mission_ambient.emplace(expected.id,
        platform::prepared::MissionAmbientOverride{
            resolved.environment->ambient_color, expected.fill});
    const auto packed = mission_sun_settings(base, resolved, true, false,
                                            &pack, expected.id);
    require(packed.strength == settings.strength && packed.ambient == settings.ambient &&
                packed.disc_width == settings.disc_width,
            "Matching pack fill must retain the outdoor defaults");
  }
  const auto sdr = mw34::sun::display_ambient(base, true, false);
  require(sdr.ambient == base.ambient * 1.2f && sdr.color == base.color &&
              sdr.strength == base.strength && sdr.sdr_shadow_lift == .78f,
          "SDR should boost only ambient light");
  require(mw34::sun::display_ambient(base, true, true).ambient == base.ambient &&
              mw34::sun::display_ambient(base, false, false).ambient == base.ambient,
          "HDR and lighting-off should retain authored ambient");
  const auto c1m2_lift =
      mission_sun_settings(base, resolve_mission_lighting("c1m2"), true, false,
                           nullptr, "c1m2");
  const auto c1m1_lift =
      mission_sun_settings(base, resolve_mission_lighting("c1m1"), true, false,
                           nullptr, "c1m1");
  require(c1m2_lift.sdr_extra_shadow_lift > 0.f &&
              c1m1_lift.sdr_extra_shadow_lift == 0.f &&
              base.sdr_extra_shadow_lift == 0.f,
          "C1M2 SDR tuning leaked into other missions");
  {
    constexpr double pi = 3.14159265358979323846;
    const std::array<float, 12> identity_normal{
        1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    auto same_other_settings = [](const mw34::sun::Settings &a,
                                  const mw34::sun::Settings &b) {
      return a.enabled == b.enabled && a.normals == b.normals &&
             a.shadows == b.shadows && a.shadow_debug == b.shadow_debug &&
             a.weather_enabled == b.weather_enabled && a.azimuth == b.azimuth &&
             a.elevation == b.elevation &&
             a.normal_strength == b.normal_strength &&
             a.ground_normal_strength == b.ground_normal_strength &&
             a.shadow_range == b.shadow_range &&
             a.shadow_bias == b.shadow_bias &&
             a.shadow_darkness == b.shadow_darkness &&
             a.shadow_size == b.shadow_size && a.color == b.color &&
             a.ambient_color == b.ambient_color && a.sky_tint == b.sky_tint &&
             a.haze_scale == b.haze_scale && a.haze_color == b.haze_color &&
             a.sky_active == b.sky_active && a.haze_active == b.haze_active &&
             a.haze_manual == b.haze_manual && a.sky_manual == b.sky_manual &&
             a.sky_shading == b.sky_shading &&
             a.suppress_sky == b.suppress_sky &&
             a.sky_source == b.sky_source &&
             a.sky_brightness == b.sky_brightness &&
             a.glow_strength == b.glow_strength &&
             a.glow_focus == b.glow_focus &&
             a.anti_brightness == b.anti_brightness &&
             a.anti_saturation == b.anti_saturation &&
             a.anti_haze == b.anti_haze && a.horizon_low == b.horizon_low &&
             a.horizon == b.horizon && a.glow_color == b.glow_color &&
             a.rain_wetness == b.rain_wetness &&
             a.dust_intensity == b.dust_intensity &&
             a.heat_shimmer == b.heat_shimmer && a.lava_glow == b.lava_glow &&
             a.valley_fog_density == b.valley_fog_density &&
             a.valley_fog_altitude == b.valley_fog_altitude &&
             a.night_world_gain == b.night_world_gain &&
             a.sdr_shadow_lift == b.sdr_shadow_lift &&
             a.sdr_extra_shadow_lift == b.sdr_extra_shadow_lift &&
             a.sdr_ambient_multiplier == b.sdr_ambient_multiplier &&
             a.sdr_shadow_lift_enabled == b.sdr_shadow_lift_enabled &&
             a.hemisphere == b.hemisphere &&
             a.ground_albedo_known == b.ground_albedo_known &&
             a.hemisphere_sky_gain == b.hemisphere_sky_gain &&
             a.hemisphere_ground_gain == b.hemisphere_ground_gain &&
             a.ground_albedo == b.ground_albedo &&
             a.hemisphere_sky == b.hemisphere_sky &&
             a.hemisphere_ground == b.hemisphere_ground;
    };
    auto same_all_settings = [&](const mw34::sun::Settings &a,
                                 const mw34::sun::Settings &b) {
      return same_other_settings(a, b) && a.strength == b.strength &&
             a.ambient == b.ambient && a.disc_width == b.disc_width;
    };
    auto same_uniform_except_disc_radius = [](const mw34::sun::Uniform &a,
                                              const mw34::sun::Uniform &b) {
      return a.normal == b.normal && a.direction == b.direction &&
             a.color[0] == b.color[0] && a.color[1] == b.color[1] &&
             a.color[2] == b.color[2] && a.ambient == b.ambient &&
             a.projection == b.projection && a.extra == b.extra &&
             a.surface_parameters == b.surface_parameters &&
             a.surface_eye == b.surface_eye && a.world == b.world &&
             a.shadow == b.shadow && a.shadow_params == b.shadow_params &&
             a.sky_eye == b.sky_eye && a.sky_tint == b.sky_tint &&
             a.sky_glow == b.sky_glow && a.sky_grade == b.sky_grade &&
             a.sky_blend == b.sky_blend && a.detail == b.detail &&
             a.detail_motion == b.detail_motion && a.weather == b.weather &&
             a.weather_fog == b.weather_fog &&
             a.emission_params == b.emission_params &&
             a.emission_regions == b.emission_regions &&
             a.geometry_fog0 == b.geometry_fog0 &&
             a.geometry_fog1 == b.geometry_fog1 &&
             a.tiled_lights == b.tiled_lights &&
             a.pom_params == b.pom_params && a.pom_uv == b.pom_uv &&
             a.pom_atlas == b.pom_atlas && a.pom_policy == b.pom_policy &&
             a.hemisphere == b.hemisphere;
    };

    require(base.hemisphere_sky_gain == 1.f && base.hemisphere_ground_gain == 1.f,
            "Hemisphere gains must default to one");
    auto changed_gain = base;
    changed_gain.hemisphere_sky_gain = .5f;
    require(!same_all_settings(base, changed_gain),
            "Settings equality must detect a changed sky gain");
    changed_gain = base;
    changed_gain.hemisphere_ground_gain = .25f;
    require(!same_all_settings(base, changed_gain),
            "Settings equality must detect a changed ground gain");

    const auto default_uniform = mw34::sun::uniform(identity_normal, base);
    require(default_uniform.color[3] == 0.f,
            "Default disc width must pack zero angular radius");
    auto disc_two = base;
    disc_two.disc_width = 2.f;
    const auto uniform_two = mw34::sun::uniform(identity_normal, disc_two);
    require(std::abs(uniform_two.color[3] - float(pi / 180.0)) < 1e-6f &&
                same_uniform_except_disc_radius(default_uniform, uniform_two),
            "2-degree disc width must pack pi/180 radius without altering "
            "other uniform fields");
    auto disc_ten = base;
    disc_ten.disc_width = 10.f;
    const auto uniform_ten = mw34::sun::uniform(identity_normal, disc_ten);
    require(std::abs(uniform_ten.color[3] - float(pi / 36.0)) < 1e-6f &&
                same_uniform_except_disc_radius(default_uniform, uniform_ten),
            "10-degree disc width must pack pi/36 radius without altering "
            "other uniform fields");

    const mw34::sun::TestOverride test_override{true, 2.25f, 0.45f, 3.5f};
    for (const auto &profile : builtin_mission_database()) {
      const std::string_view accepted_id = profile.id;
      const auto resolved = resolve_mission_lighting(accepted_id);
      if (resolved.policy.inside || resolved.policy.suppress_sun) {
        continue;
      }
      const auto before =
          mission_sun_settings(base, resolved, true, false, nullptr,
                               std::string(accepted_id));
      auto after = before;
      const bool applied = mw34::sun::apply_test_override(
          after, test_override, accepted_id,
          resolved.has_profile && resolved.environment != nullptr);
      require(applied && after.strength == test_override.strength &&
                  after.ambient == test_override.ambient &&
                  after.disc_width == test_override.disc_width &&
                  same_other_settings(before, after),
              "Test override must replace only strength, ambient and "
              "disc_width on every profiled outdoor mission");
    }

    const mw34::sun::TestOverride disabled_override{false, 2.25f, 0.45f, 3.5f};
    {
      auto unchanged = c1m1_lift;
      require(!mw34::sun::apply_test_override(unchanged, disabled_override,
                                              "c1m1", true) &&
                  same_all_settings(unchanged, c1m1_lift),
              "Disabled test override must not alter settings");
      require(!mw34::sun::apply_test_override(unchanged, test_override, "c1m1",
                                              false) &&
                  same_all_settings(unchanged, c1m1_lift),
              "Inactive profile must not accept test override");
      auto lighting_off = c1m1_lift;
      lighting_off.enabled = false;
      const auto lighting_off_before = lighting_off;
      require(!mw34::sun::apply_test_override(lighting_off, test_override,
                                              "c1m1", true) &&
                  same_all_settings(lighting_off, lighting_off_before),
              "Disabled lighting must not accept test override");
      for (const std::string_view rejected_id :
           {"", "unknown", "c2m2", "c2m4"}) {
        const auto resolved = resolve_mission_lighting(rejected_id);
        const auto before =
            mission_sun_settings(base, resolved, true, false, nullptr,
                                 std::string(rejected_id));
        auto candidate = before;
        require(!mw34::sun::apply_test_override(
                    candidate, test_override, rejected_id,
                    resolved.has_profile && resolved.environment != nullptr) &&
                    same_all_settings(candidate, before),
                "Unsupported mission id must ignore test override");
      }
      auto interior_mission = resolve_mission_lighting("c1m1");
      interior_mission.policy = resolve_environment_policy("c1m1", true);
      const auto interior_before = mission_sun_settings(
          base, interior_mission, true, false, nullptr, "c1m1");
      auto interior = interior_before;
      require(!mw34::sun::apply_test_override(interior, test_override, "c1m1",
                                             true) &&
                  same_all_settings(interior, interior_before),
              "Interior policy on an outdoor id must ignore test override");
    }

    // Fresh mission resolution across transitions must never leak disc_width.
    {
      const auto r1 = resolve_mission_lighting("c1m1");
      auto s1 = mission_sun_settings(base, r1, true, false, nullptr, "c1m1");
      require(mw34::sun::apply_test_override(s1, test_override, "c1m1", true) &&
                  s1.disc_width == test_override.disc_width,
              "c1m1 should accept test override in transition sequence");
      const auto r2 = resolve_mission_lighting("c1m2");
      auto s2 = mission_sun_settings(base, r2, true, false, nullptr, "c1m2");
      require(s2.disc_width == 4.f &&
                  mw34::sun::apply_test_override(s2, test_override, "c1m2",
                                                 true) &&
                  s2.disc_width == test_override.disc_width,
              "c1m2 should start fresh before accepting test override");
      for (const std::string_view next_id : {"c2m2", "unknown"}) {
        const auto rn = resolve_mission_lighting(next_id);
        auto sn = mission_sun_settings(base, rn, true, false, nullptr,
                                       std::string(next_id));
        require(!mw34::sun::apply_test_override(
                    sn, test_override, next_id,
                    rn.has_profile && rn.environment != nullptr) &&
                    sn.disc_width == 0.f,
                "Sealed or unknown transition must not carry a disc forward");
      }
    }

    // c1m2 override preserves colour, angles, night_world_gain, ambient_color,
    // and SDR tuning multipliers.
    {
      const auto r_c1m2 = resolve_mission_lighting("c1m2");
      const auto c1m2_before =
          mission_sun_settings(base, r_c1m2, true, false, nullptr, "c1m2");
      auto c1m2_overridden = c1m2_before;
      require(mw34::sun::apply_test_override(c1m2_overridden, test_override,
                                             "c1m2", true),
              "c1m2 must accept test override");
      require(c1m2_overridden.color == c1m2_before.color &&
                  c1m2_overridden.azimuth == c1m2_before.azimuth &&
                  c1m2_overridden.elevation == c1m2_before.elevation &&
                  c1m2_overridden.night_world_gain ==
                      c1m2_before.night_world_gain &&
                  c1m2_overridden.ambient_color == c1m2_before.ambient_color &&
                  c1m2_overridden.sdr_extra_shadow_lift == .9f &&
                  c1m2_overridden.sdr_ambient_multiplier == .8333333f &&
                  !c1m2_overridden.sdr_shadow_lift_enabled,
              "c1m2 override altered preserved mission fields or SDR tuning");
      const auto c1m2_sdr =
          mw34::sun::display_ambient(c1m2_overridden, true, false);
      const auto c1m2_hdr =
          mw34::sun::display_ambient(c1m2_overridden, true, true);
      require(std::abs(c1m2_sdr.ambient - test_override.ambient) < 1e-6f &&
                  c1m2_hdr.ambient == test_override.ambient &&
                  c1m2_sdr.sdr_shadow_lift == 0.f,
              "c1m2 override SDR/HDR ambient scaling mismatched");
    }

    // Pin c1m1 no-override result and uniform against independent expectations.
    {
      const auto r_c1m1 = resolve_mission_lighting("c1m1");
      auto c1m1_plain =
          mission_sun_settings(base, r_c1m1, true, false, nullptr, "c1m1");
      require(!mw34::sun::apply_test_override(c1m1_plain, disabled_override,
                                              "c1m1", true),
              "Disabled override should not modify c1m1");
      require(c1m1_plain.enabled && !c1m1_plain.normals &&
                  !c1m1_plain.shadows && !c1m1_plain.shadow_debug &&
                  c1m1_plain.weather_enabled && c1m1_plain.azimuth == 245.f &&
                  c1m1_plain.elevation == 7.f &&
                  c1m1_plain.color == std::array<float, 3>{1.f, .45f, .20f} &&
                  c1m1_plain.strength == 3.20f &&
                  c1m1_plain.ambient_color ==
                      std::array<float, 3>{.42f, .32f, .55f} &&
                  c1m1_plain.ambient == .40f &&
                  c1m1_plain.normal_strength == 1.f &&
                  c1m1_plain.ground_normal_strength == 1.f &&
                  c1m1_plain.shadow_range == 200.f &&
                  c1m1_plain.shadow_bias == .05f &&
                  c1m1_plain.shadow_darkness == 1.f &&
                  c1m1_plain.shadow_size == 4096u &&
                  c1m1_plain.sky_source == 3.f &&
                  c1m1_plain.sky_tint ==
                      std::array<float, 3>{.65f, .38f, .60f} &&
                  c1m1_plain.sky_brightness == .75f &&
                  c1m1_plain.glow_color ==
                      std::array<float, 3>{1.f, .50f, .20f} &&
                  c1m1_plain.glow_strength == .90f &&
                  c1m1_plain.glow_focus == 2.5f &&
                  c1m1_plain.anti_brightness == .55f &&
                  c1m1_plain.anti_saturation == .45f &&
                  c1m1_plain.anti_haze == .65f &&
                  c1m1_plain.horizon_low == .02f &&
                  c1m1_plain.horizon == .25f &&
                  c1m1_plain.haze_color ==
                      std::array<float, 3>{.28f, .18f, .25f} &&
                  c1m1_plain.haze_scale == std::array<float, 3>{1.f, 1.f, 1.f} &&
                  c1m1_plain.sky_active && c1m1_plain.haze_active &&
                  c1m1_plain.haze_manual && !c1m1_plain.sky_manual &&
                  c1m1_plain.sky_shading && !c1m1_plain.suppress_sky &&
                  c1m1_plain.rain_wetness == 0.f &&
                  c1m1_plain.dust_intensity == 0.f &&
                  c1m1_plain.heat_shimmer == 0.f &&
                  c1m1_plain.lava_glow == 0.f &&
                  c1m1_plain.valley_fog_density == 0.f &&
                  c1m1_plain.valley_fog_altitude == 0.f &&
                  c1m1_plain.night_world_gain == 1.f &&
                  c1m1_plain.sdr_shadow_lift == 0.f &&
                  c1m1_plain.sdr_extra_shadow_lift == 0.f &&
                  c1m1_plain.sdr_ambient_multiplier == 1.f &&
                  c1m1_plain.disc_width == 4.f,
              "c1m1 no-override settings drifted from expected baseline");
      c1m1_plain.hemisphere = false;
      mw34::sun::hemisphere_colours(c1m1_plain);
      require(!c1m1_plain.hemisphere,
              "Flag-off c1m1 must retain flat ambient after derivation");
      const auto u = mw34::sun::uniform(identity_normal, c1m1_plain);
      const double az_rad = 245.0 * pi / 180.0;
      const double el_rad = 7.0 * pi / 180.0;
      const std::array<float, 4> expected_direction{
          float(std::cos(el_rad) * std::cos(az_rad)), float(std::sin(el_rad)),
          float(std::cos(el_rad) * std::sin(az_rad)), 3.20f};
      const std::array<float, 4> expected_ambient{
          .40f * .42f, .40f * .32f, .40f * .55f, 0.f};
      const std::array<float, 4> zero4{};
      const std::array<float, 12> zero12{};
      const std::array<std::uint32_t, 4> zero_u4{};
      const std::array<std::array<float, 4>, 32> zero_regions{};
      require(u.normal == identity_normal &&
                  u.direction == expected_direction &&
                  u.color == std::array<float, 4>{1.f, .45f, .20f,
                                                   float(4.0 * pi / 180.0 * .5)} &&
                  u.ambient == expected_ambient && u.projection == zero4 &&
                  u.extra == std::array<float, 4>{0.f, 1.f, 0.f, 0.f} &&
                  u.surface_parameters == zero4 && u.surface_eye == zero4 &&
                  u.world == zero12 && u.shadow == zero12 &&
                  u.shadow_params == zero4 && u.sky_eye == zero4 &&
                  u.sky_tint == std::array<float, 4>{.65f, .38f, .60f, 3.f} &&
                  u.sky_glow == std::array<float, 4>{1.f, .50f, .20f, .90f} &&
                  u.sky_grade == std::array<float, 4>{.75f, .55f, .45f, 2.5f} &&
                  u.sky_blend == std::array<float, 4>{.02f, .25f, .65f, 0.f} &&
                  u.detail == zero4 && u.detail_motion == zero4 &&
                  u.weather == zero4 && u.weather_fog == zero4 &&
                  u.emission_params == zero4 &&
                  u.emission_regions == zero_regions &&
                  u.geometry_fog0 == zero4 && u.geometry_fog1 == zero4 &&
                  u.tiled_lights == zero_u4 && u.pom_params == zero4 &&
                  u.pom_uv == zero4 && u.pom_atlas == zero4 &&
                  u.pom_policy == zero_u4 && u.hemisphere == zero4,
              "c1m1 flag-off uniform drifted from expected baseline");
    }

    // CoreCriticalAssets emptiness and configure_bridge() --cc-sun-test validation.
    {
      const sdlfe::CoreCriticalAssets default_assets{};
      require(default_assets.empty() && default_assets.hemisphere &&
                  default_assets.hemisphere_sky_gain == 1.f &&
                  default_assets.hemisphere_ground_gain == 1.f,
              "Default CoreCriticalAssets must remain empty with unit hemisphere gains");
      for (const auto mode : {sdlfe::DisplayMode::hdr, sdlfe::DisplayMode::sdr}) {
        auto display_assets = default_assets;
        display_assets.display_mode = mode;
        require(!display_assets.empty(), "Forced display lighting requires Core Critical");
      }
      auto world_scale_assets = default_assets;
      world_scale_assets.world_scale_percent = 75;
      require(!world_scale_assets.empty(), "A reduced world scale requires Core Critical");
      auto explicit_defaults = default_assets;
      explicit_defaults.hemisphere_explicit = true;
      require(!explicit_defaults.empty(), "Explicit hemisphere on requires Core Critical");
      explicit_defaults = default_assets;
      explicit_defaults.hemisphere_gains_explicit = true;
      require(!explicit_defaults.empty(), "Explicit unit hemisphere gains require Core Critical");
      auto off_assets = default_assets;
      off_assets.hemisphere = false;
      require(!off_assets.empty() &&
                  !mw34::sun::hemisphere_mission_requested(
                      off_assets.hemisphere, true, "c1m1"),
              "Explicit hemisphere off must remain an effective override");
      auto gain_assets = default_assets;
      gain_assets.hemisphere_sky_gain = .5f;
      require(!gain_assets.empty(), "A sky gain override must make assets non-empty");
      gain_assets = default_assets;
      gain_assets.hemisphere_ground_gain = .25f;
      require(!gain_assets.empty(), "A ground gain override must make assets non-empty");
      sdlfe::CoreCriticalAssets explicit_zero_assets{};
      explicit_zero_assets.sun_test_explicit = true;
      explicit_zero_assets.sun_test_strength = "0";
      explicit_zero_assets.sun_test_ambient = "0";
      explicit_zero_assets.sun_test_disc_degrees = "0";
      require(!explicit_zero_assets.empty(),
              "Explicit all-zero --cc-sun-test must make CoreCriticalAssets "
              "non-empty");

      const std::array<std::array<const char *, 3>, 5> valid_triples{{
          {"0", "0", "0"},
          {"4", "1", "10"},
          {"1.5", "0.25", "2.5"},
          {"+1.5", "2.5e-1", "0.01"},
          {"-0", "-0", "-0"},
      }};
      for (const auto &triple : valid_triples) {
        sdlfe::CoreCriticalAssets assets{};
        assets.sun_test_explicit = true;
        assets.sun_test_strength = triple[0];
        assets.sun_test_ambient = triple[1];
        assets.sun_test_disc_degrees = triple[2];
        (void)cc_mw3_re::configure_bridge(
            sdlfe::RendererBackend::core_critical_dxgi,
            sdlfe::CoreCriticalQuality{}, assets);
      }

      const auto zero = sdlfe::parse_sun_test_values({"-0", "-0", "-0"});
      require(zero && zero->strength == 0.f && zero->ambient == 0.f && zero->disc_degrees == 0.f &&
                  !std::signbit(zero->strength) && !std::signbit(zero->ambient) &&
                  !std::signbit(zero->disc_degrees),
              "Sun test must normalize negative zero in every slot");
      require(!sdlfe::parse_sun_test_values({}) && !sdlfe::parse_sun_test_values({"1"}) &&
                  !sdlfe::parse_sun_test_values({"1", "0.5"}) &&
                  !sdlfe::parse_sun_test_values({"1", "0.5", "1", "2"}),
              "Sun test must require exactly three values");

      const auto require_invalid = [](const std::array<const char *, 3> &triple) {
        sdlfe::CoreCriticalAssets assets{};
        assets.sun_test_explicit = true;
        assets.sun_test_strength = triple[0];
        assets.sun_test_ambient = triple[1];
        assets.sun_test_disc_degrees = triple[2];
        bool rejected_with_diagnostic = false;
        try {
          (void)cc_mw3_re::configure_bridge(
              sdlfe::RendererBackend::core_critical_dxgi,
              sdlfe::CoreCriticalQuality{}, assets);
        } catch (const std::runtime_error &error) {
          rejected_with_diagnostic =
              std::string_view(error.what()).find("--cc-sun-test") !=
              std::string_view::npos;
        }
        require(rejected_with_diagnostic,
                "Invalid --cc-sun-test values must be rejected with a "
                "--cc-sun-test diagnostic");
      };
      for (const char *bad : {"", "nan", "inf", "-inf", "1x", " 1", "1 ", "0x1p0", "1e-100",
                              "1e-40", "1e100", "--mission", "-0.01", "+-0"}) {
        for (std::size_t slot = 0; slot < 3; ++slot) {
          std::array<const char *, 3> triple{"1", "0.5", "1"};
          triple[slot] = bad;
          require_invalid(triple);
        }
      }
      require_invalid({"4.01", "0.5", "1"});
      require_invalid({"1", "1.01", "1"});
      require_invalid({"1", "0.5", "10.01"});
      require_invalid({"1", "0.5", "0.009"});
      require_invalid({"1", "0.5", "2e-36"});
    }
  }
  check_hemisphere_colours();
  check_hemisphere_interior();
  check_hemisphere_sealed_missions();
  check_hemisphere_albedo();
  check_hemisphere_display_ambient();
  check_hemisphere_uniform_layout();
  const struct {
    std::string_view id;
    float multiplier;
    float shadow_lift;
  } sdr_missions[] = {
      {"c1m2", .8333333f, 0.f}, {"c1m3", .8333333f, 0.f}, {"c2m2", 1.4f, .78f},
      {"c2m4", 1.4f, .78f}, {"c3m5", .8333333f, 0.f}, {"c3m6", .8333333f, 0.f},
      {"c4m1", .2717f, .78f}, {"c4m2", .1237f, .78f}};
  for (const auto &[id, multiplier, shadow_lift] : sdr_missions) {
      const auto mission = resolve_mission_lighting(id);
      const auto authored = mission_sun_settings(base, mission, true, false);
      const auto adjusted = mw34::sun::display_ambient(authored, true, false);
      require(std::abs(adjusted.ambient - authored.ambient * 1.2f * multiplier) < 1e-6f &&
                  adjusted.sdr_shadow_lift == shadow_lift &&
                  adjusted.ambient_color == authored.ambient_color &&
                  adjusted.strength == authored.strength,
              "Night or interior mission did not receive its calibrated SDR ambient");
      require(mw34::sun::display_ambient(authored, true, true).ambient == authored.ambient &&
                  mw34::sun::display_ambient(authored, false, false).ambient == authored.ambient,
              "Extra SDR ambient reached HDR or lighting-off mode");
  }
  const auto daytime = mission_sun_settings(base, resolve_mission_lighting("c3m1"), true, false);
  require(mw34::sun::display_ambient(daytime, true, false).ambient == daytime.ambient * 1.2f,
          "Extra SDR ambient reached a daytime mission");
  platform::prepared::EnvironmentSelection low_light_pack{};
  low_light_pack.mission_ambient.emplace(
      "c2m4", platform::prepared::MissionAmbientOverride{{.2f, .3f, .4f}, .25f});
  const auto packed_interior = mission_sun_settings(base, resolve_mission_lighting("c2m4"), true,
                                                    false, &low_light_pack, "c2m4");
  require(std::abs(mw34::sun::display_ambient(packed_interior, true, false).ambient -
                   (.25f * 1.2f * 1.4f)) < 1e-6f &&
              packed_interior.strength == 0.f,
          "Sealed interior SDR ambient did not scale the pack override or gained directional light");
  const auto bridgehead = mission_sun_settings(base, resolve_mission_lighting("c1m3"), true, false);
  require(bridgehead.strength == .50f, "Bridgehead moonlight intensity changed");
  const auto training = resolve_mission_lighting("t1m1");
  const auto lit = mission_sun_settings(base, training, true, false);
  require(lit.azimuth == 95.f && lit.elevation == 6.f && lit.strength == 2.40f,
          "Training lighting was not applied");
  const auto manual = mission_sun_settings(base, training, true, true);
  require(manual.azimuth == 45.f && manual.elevation == 35.f,
          "Explicit default sun angles were overwritten");
  const auto off = mission_sun_settings(base, training, false, false);
  require(off.strength == base.strength && off.color == base.color &&
              off.azimuth == base.azimuth,
          "Off-mode inherited campaign lighting");
  const auto restored = mission_sun_settings(
      base, resolve_mission_lighting("unknown"), true, false);
  require(restored.color == base.color && restored.ambient == base.ambient,
          "Unknown mission inherited stale lighting");
  require(
      mission_sun_settings(base, resolve_mission_lighting("c2m2"), true, false)
              .strength == 0.f,
      "Sealed mission retained directional sun");
  {
    const auto campaign_identity =
        platform::make_mission_identity(1, 1, 2, true);
    require(campaign_identity.world_index == 1 && campaign_identity.number == 2,
            "Campaign identity must retain coordinates");
    const auto training_identity =
        platform::make_mission_identity(4, 5, 1, true);
    require(training_identity.world_index == 5 && training_identity.number == 1,
            "Training identity must retain coordinates");
    const auto campaign_sun = mission_sun_settings(
        base,
        resolve_mission_lighting(canonical_mission_id(
            campaign_identity.world_index, campaign_identity.number)),
        true, false);
    require(campaign_sun.strength == 0.f, "Campaign c2m2 must be sealed");
    for (const auto identity :
         {platform::make_mission_identity(2, 1, 2, true),
          platform::make_mission_identity(3, 1, 2, true),
          platform::make_mission_identity(9, 1, 2, true),
          platform::make_mission_identity(1, 1, 2, false)}) {
      require(identity.world_index == -1 && identity.number == 0,
              "Non-campaign or failed load identity must be empty");
      const auto id =
          canonical_mission_id(identity.world_index, identity.number);
      require(id.empty(), "Non-campaign load acquired a campaign profile");
      const auto settings =
          mission_sun_settings(base, resolve_mission_lighting(id), true, false);
      require(settings.strength == base.strength &&
                  settings.color == base.color &&
                  settings.ambient == base.ambient,
              "Non-campaign or failed load must restore configured lighting");
    }
  }
  {
    platform::prepared::EnvironmentSelection selection{};
    selection.mission_ambient.emplace(
        "c1m1", platform::prepared::MissionAmbientOverride{
                    {0.18f, 0.22f, 0.32f}, 0.14f});
    auto resolve_sequence = [&](const platform::MissionIdentity &identity,
                                bool enabled, bool explicit_angles = false) {
      const auto id =
          canonical_mission_id(identity.world_index, identity.number);
      ResolvedMissionLighting resolved{};
      if (!id.empty())
        resolved = resolve_mission_lighting(id);
      return mission_sun_settings(base, resolved, enabled, explicit_angles,
                                  &selection, id);
    };
    const auto c1m1_overridden =
        resolve_sequence(platform::make_mission_identity(1, 0, 1, true), true);
    require(c1m1_overridden.ambient_color ==
                    std::array<float, 3>{0.18f, 0.22f, 0.32f} &&
                c1m1_overridden.ambient == 0.14f &&
                c1m1_overridden.azimuth == 245.0f &&
                c1m1_overridden.elevation == 7.0f &&
                c1m1_overridden.color ==
                    std::array<float, 3>{1.0f, 0.45f, 0.2f} &&
                c1m1_overridden.strength == 3.20f &&
                c1m1_overridden.night_world_gain == 1.0f &&
                !c1m1_overridden.suppress_sky,
            "c1m1 pack ambient override or untouched directional/policy fields "
            "mismatched");
    const auto c1m1_manual = resolve_sequence(
        platform::make_mission_identity(1, 0, 1, true), true, true);
    require(c1m1_manual.azimuth == base.azimuth &&
                c1m1_manual.elevation == base.elevation &&
                c1m1_manual.ambient_color ==
                    std::array<float, 3>{0.18f, 0.22f, 0.32f} &&
                c1m1_manual.ambient == 0.14f && c1m1_manual.strength == 3.20f,
            "Explicit sun angles with pack ambient override failed");
    const auto c1m2_builtin =
        resolve_sequence(platform::make_mission_identity(1, 0, 2, true), true);
    require(c1m2_builtin.ambient_color ==
                    std::array<float, 3>{0.18f, 0.22f, 0.32f} &&
                c1m2_builtin.ambient == 0.16f &&
                c1m2_builtin.azimuth == 65.0f &&
                c1m2_builtin.elevation == 25.0f &&
                c1m2_builtin.color ==
                    std::array<float, 3>{0.46f, 0.56f, 0.74f} &&
                c1m2_builtin.strength == 0.90f &&
                c1m2_builtin.night_world_gain == 0.24f &&
                !c1m2_builtin.suppress_sky,
            "Absent c1m2 pack entry did not restore c1m2 built-in ambient and "
            "directional fields");
    selection.mission_ambient["c1m1"] = {{0.85f, 0.65f, 0.35f}, 0.45f};
    const auto c1m1_distinct =
        resolve_sequence(platform::make_mission_identity(1, 0, 1, true), true);
    require(c1m1_distinct.ambient_color ==
                    std::array<float, 3>{0.85f, 0.65f, 0.35f} &&
                c1m1_distinct.ambient == 0.45f &&
                c1m1_distinct.strength == 3.20f,
            "Adjusted c1m1 pack ambient override was not applied");
    const auto c1m2_after_distinct =
        resolve_sequence(platform::make_mission_identity(1, 0, 2, true), true);
    require(c1m2_after_distinct.ambient_color ==
                    std::array<float, 3>{0.18f, 0.22f, 0.32f} &&
                c1m2_after_distinct.ambient == 0.16f &&
                c1m2_after_distinct.strength == 0.90f,
            "Transition to absent c1m2 leaked previous c1m1 pack ambient");
    for (const auto invalid_identity :
         {platform::MissionIdentity{},
          platform::make_mission_identity(1, 0, 1, false),
          platform::make_mission_identity(2, 0, 1, true)}) {
      const auto reset_settings = resolve_sequence(invalid_identity, true);
      require(reset_settings.ambient_color == base.ambient_color &&
                  reset_settings.ambient == base.ambient &&
                  reset_settings.color == base.color &&
                  reset_settings.strength == base.strength &&
                  reset_settings.azimuth == base.azimuth &&
                  reset_settings.elevation == base.elevation,
              "Invalid or reset mission identity did not return base settings");
    }
    const auto off_settings =
        resolve_sequence(platform::make_mission_identity(1, 0, 1, true), false);
    require(off_settings.ambient_color == base.ambient_color &&
                off_settings.ambient == base.ambient &&
                off_settings.color == base.color &&
                off_settings.strength == base.strength &&
                off_settings.azimuth == base.azimuth &&
                off_settings.elevation == base.elevation,
            "Lighting off did not ignore pack ambient override and return base");
    auto disabled_base = base;
    disabled_base.enabled = false;
    const auto base_off_settings = mission_sun_settings(
        disabled_base, resolve_mission_lighting("c1m1"), true, false,
        &selection, "c1m1");
    require(base_off_settings.ambient_color == disabled_base.ambient_color &&
                base_off_settings.ambient == disabled_base.ambient &&
                base_off_settings.strength == disabled_base.strength,
            "Disabled base lighting did not ignore pack ambient override");
  }
  unsigned identities = 0;
  for (int world = 0; world < 6; ++world)
    for (int number = 0; number <= 7; ++number) {
      const auto id = canonical_mission_id(world, number);
      if (!id.empty()) {
        ++identities;
        require(resolve_mission_lighting(id).has_profile,
                "Native mission identity failed profile lookup");
      }
    }
  require(identities == 24 && canonical_mission_id(4, 4) == "c4m4" &&
              canonical_mission_id(-1, 1).empty(),
          "Native mission mapping has wrong bounds");

  // 1. All 24 real mission IDs distinct and findable
  static constexpr const char *const kAllMissionIds[24] = {
      "t1m1", "t1m2", "t1m3", "t1m4", "c1m1", "c1m2", "c1m3", "c1m4",
      "c2m1", "c2m2", "c2m3", "c2m4", "c3m1", "c3m2", "c3m3", "c3m4",
      "c3m5", "c3m6", "c4m1", "c4m2", "c4m3", "c4m4", "c4m5", "c4m6"};

  const auto *fuel_depot = find_builtin_environment("c3m3");
  require(fuel_depot &&
              fuel_depot->sky_tint == std::array<float, 3>{2.60f, .70f, .35f} &&
              fuel_depot->sky_brightness == 1.15f &&
              fuel_depot->sky_grade == std::array<float, 3>{.78f, .75f, .60f},
          "Fuel Depot must use current authored mission sky values");
  const auto &db = builtin_mission_database();
  require(db.size() == 24,
          "Builtin mission database must contain exactly 24 profiles");

  for (size_t i = 0; i < 24; ++i) {
    const char *id = kAllMissionIds[i];
    const MissionEnvironment *env = find_builtin_environment(id);
    require(env != nullptr,
            "Mission profile must be found in builtin database");
    require(std::string_view(env->id) == id, "Mission environment ID mismatch");

    const auto resolved = resolve_mission_lighting(id);
    require(resolved.has_profile == true,
            "Resolved mission lighting must indicate has_profile == true");
    require(resolved.environment == env,
            "Resolved environment pointer mismatch");

    // Verify distinctness across database entries
    for (size_t j = i + 1; j < 24; ++j) {
      require(std::string_view(kAllMissionIds[i]) != kAllMissionIds[j],
              "Mission IDs must be distinct");
      require(find_builtin_environment(kAllMissionIds[i]) !=
                  find_builtin_environment(kAllMissionIds[j]),
              "Mission environment pointers must be distinct");
    }
  }

  // 2. Unknown case explicit fallback (no profile, stock fallback, no crash/log
  // spam)
  for (const char *unknown_id : {"", "unknown", "c0m0", "c9m9", "t2m1"}) {
    require(find_builtin_environment(unknown_id) == nullptr,
            "Unknown mission ID must return nullptr");
    const auto unk = resolve_mission_lighting(unknown_id);
    require(unk.has_profile == false,
            "Unknown mission must yield has_profile == false");
    require(unk.environment == nullptr,
            "Unknown mission must yield null environment");
    require(unk.policy.inside == false,
            "Unknown mission must default inside == false");
    require(unk.policy.suppress_sun == false,
            "Unknown mission must default suppress_sun == false");
    require(unk.policy.suppress_sky == false,
            "Unknown mission must default suppress_sky == false");
    require(unk.policy.sky_source == SkySource::OriginalClouds,
            "Unknown mission must default to SkySource::OriginalClouds");
  }

  // 3. Sealed policy independent of potentially contradictory profile input
  // Sealed missions: c2m2, c2m4
  for (const char *sealed_id : {"c2m2", "c2m4"}) {
    require(sealed_mission(sealed_id) == true,
            "Expected sealed mission identity");
    const auto sealed_res = resolve_mission_lighting(sealed_id);
    require(sealed_res.policy.inside == true,
            "Sealed mission must enforce inside == true");
    require(sealed_res.policy.suppress_sun == true,
            "Sealed mission must suppress sun");
    require(sealed_res.policy.suppress_sky == true,
            "Sealed mission must suppress sky");
    require(sealed_res.policy.sky_source == SkySource::Interior,
            "Sealed mission must resolve to SkySource::Interior");

    // Independent of contradictory profile input: even if profile_interior ==
    // false
    const auto forced_ext = resolve_environment_policy(sealed_id, false);
    require(forced_ext.inside == true,
            "Sealed policy must override contradictory exterior flag");
    require(forced_ext.suppress_sun == true,
            "Sealed policy must override contradictory sun flag");
    require(forced_ext.suppress_sky == true,
            "Sealed policy must override contradictory sky flag");
    require(forced_ext.sky_source == SkySource::Interior,
            "Sealed policy must override contradictory sky source");
  }

  // Unsealed mission with profile_interior == true gets inside policy
  const auto unsealed_interior = resolve_environment_policy("c1m1", true);
  require(unsealed_interior.inside == true,
          "Profile interior flag must set inside == true");
  require(unsealed_interior.suppress_sun == true,
          "Profile interior flag must suppress sun");
  require(unsealed_interior.suppress_sky == true,
          "Profile interior flag must suppress sky");
  require(unsealed_interior.sky_source == SkySource::Interior,
          "Profile interior flag must set Interior sky");

  // Normal unsealed mission (c1m1)
  const auto c1m1_res = resolve_mission_lighting("c1m1");
  require(c1m1_res.policy.inside == false, "c1m1 must not be inside");
  require(c1m1_res.policy.suppress_sun == false, "c1m1 must not suppress sun");
  require(c1m1_res.policy.suppress_sky == false, "c1m1 must not suppress sky");
  require(c1m1_res.policy.sky_source == SkySource::Twilight,
          "c1m1 must have Twilight sky");

  // 4. Expected sky categories
  // ClearDay: t1m2, c2m1, c3m1, c3m2, c4m6
  for (const char *id : {"t1m2", "c2m1", "c3m1", "c3m2", "c4m6"}) {
    require(mission_sky_source(id) == SkySource::ClearDay,
            "Expected ClearDay sky source");
  }
  // Twilight: t1m1, t1m4, c1m1, c3m3, c3m4, c4m3, c4m4, c4m5
  for (const char *id :
       {"t1m1", "t1m4", "c1m1", "c3m3", "c3m4", "c4m3", "c4m4", "c4m5"}) {
    require(mission_sky_source(id) == SkySource::Twilight,
            "Expected Twilight sky source");
  }
  // ClearNight: c3m5
  require(mission_sky_source("c3m5") == SkySource::ClearNight,
          "c3m5 must be ClearNight");
  // CloudyNight: c3m6
  require(mission_sky_source("c3m6") == SkySource::CloudyNight,
          "c3m6 must be CloudyNight");
  // DustHaze: c2m3
  require(mission_sky_source("c2m3") == SkySource::DustHaze,
          "c2m3 must be DustHaze");
  // Interior: c2m2, c2m4
  for (const char *id : {"c2m2", "c2m4"}) {
    require(mission_sky_source(id) == SkySource::Interior,
            "Expected Interior sky source");
  }
  // OriginalClouds: t1m3, c1m2, c1m3, c1m4, c4m1, c4m2
  for (const char *id : {"t1m3", "c1m2", "c1m3", "c1m4", "c4m1", "c4m2"}) {
    require(mission_sky_source(id) == SkySource::OriginalClouds,
            "Expected OriginalClouds sky source");
  }

  // 5. Representative authored numeric values
  const auto *t1m1 = find_builtin_environment("t1m1");
  require(t1m1 && t1m1->azimuth == 95.0f && t1m1->elevation == 6.0f,
          "t1m1 sun angle mismatch");
  require(t1m1->sun_strength == 2.40f && t1m1->fog_distance == 1100.0f,
          "t1m1 metrics mismatch");

  const auto *t1m2 = find_builtin_environment("t1m2");
  require(t1m2 && t1m2->heat_shimmer == 0.70f && t1m2->azimuth == 115.0f,
          "t1m2 metrics mismatch");

  const auto *t1m3 = find_builtin_environment("t1m3");
  require(t1m3 && t1m3->rain_intensity == 0.70f && !t1m3->shadows,
          "t1m3 metrics mismatch");

  const auto *c1m1 = find_builtin_environment("c1m1");
  require(c1m1 && c1m1->azimuth == 245.0f && c1m1->elevation == 7.0f,
          "c1m1 sun angle mismatch");
  require(c1m1->sun_strength == 3.20f && c1m1->shadow_range == 300.0f,
          "c1m1 metrics mismatch");

  const auto *c1m2 = find_builtin_environment("c1m2");
  require(c1m2 && c1m2->env_lights.size() == 4 && c1m2->rain_intensity == 0.35f,
          "c1m2 light emitters mismatch");
  require(c1m2->azimuth == 65.0f && c1m2->elevation == 25.0f,
          "c1m2 moonlight angle mismatch");

  const auto *c1m3 = find_builtin_environment("c1m3");
  require(c1m3 && c1m3->has_lightning && c1m3->rain_intensity == 0.95f,
          "c1m3 storm metrics mismatch");

  const auto *c2m2 = find_builtin_environment("c2m2");
  require(c2m2 && c2m2->is_interior && c2m2->sun_strength == 0.0f,
          "c2m2 interior metrics mismatch");

  const auto *c3m5 = find_builtin_environment("c3m5");
  const auto c3m5_res = resolve_mission_lighting("c3m5");
  const auto c3m5_settings =
      mission_sun_settings(base, c3m5_res, true, false, nullptr, "c3m5");
  require(c3m5 && !sealed_mission("c3m5") && !c3m5->is_interior &&
              c3m5->env_lights.size() == 4 && c3m5->azimuth == 140.0f &&
              c3m5->elevation == 38.0f && c3m5->disc_width == 4.0f &&
              c3m5->rain_intensity == 0.0f && c3m5->wet_reflection == 0.0f &&
              !c3m5_res.policy.inside && !c3m5_res.policy.suppress_sun &&
              !c3m5_res.policy.suppress_sky &&
              c3m5_res.policy.sky_source == SkySource::ClearNight &&
              c3m5_settings.azimuth == 140.0f &&
              c3m5_settings.elevation == 38.0f &&
              c3m5_settings.disc_width == 4.0f &&
              c3m5_settings.sky_source ==
                  static_cast<float>(SkySource::ClearNight),
          "c3m5 clear-night outdoor profile or light emitters mismatch");

  const auto *c3m6 = find_builtin_environment("c3m6");
  const auto c3m6_res = resolve_mission_lighting("c3m6");
  const auto c3m6_settings =
      mission_sun_settings(base, c3m6_res, true, false, nullptr, "c3m6");
  require(c3m6 && !c3m6->is_interior && c3m6->azimuth == 140.0f &&
              c3m6->elevation == 77.0f && c3m6->disc_width == 4.0f &&
              c3m6->rain_intensity == 0.55f && c3m6->wet_reflection == 0.0f &&
              c3m6_res.policy.sky_source == SkySource::CloudyNight &&
              c3m6_settings.azimuth == 140.0f &&
              c3m6_settings.elevation == 77.0f &&
              c3m6_settings.disc_width == 4.0f &&
              c3m6_settings.sky_source ==
                  static_cast<float>(SkySource::CloudyNight),
          "c3m6 cloudy-night rain profile mismatch");

  const auto *c4m1 = find_builtin_environment("c4m1");
  require(c4m1 && c4m1->env_lights.size() == 3 && c4m1->volcanic_ash == 0.75f &&
              c4m1->lava_glow == 0.85f,
          "c4m1 volcanic metrics mismatch");

  const auto *c4m6 = find_builtin_environment("c4m6");
  require(c4m6 && c4m6->azimuth == 110.0f && c4m6->elevation == 28.0f &&
              c4m6->sun_strength == 2.64f,
          "c4m6 metrics mismatch");

  std::fprintf(stderr, "check_campaign_lighting_and_policy: passed (24 mission "
                       "profiles, sealed maps, sky categories)\n");
}

void check_renderer_bridge_config() {
  mw34::materials::SurfaceNormals catalog;
  const mw34::materials::SurfaceKey water_key{64, 64, 1, 0x1234};
  catalog.bindings.emplace(water_key, 0);
  catalog.pack.images.push_back({"water", 1, 1, 0x5678, {}});
  mw34::detail::Bindings detail_bindings;
  mw34::detail::register_catalog(detail_bindings, catalog, 1, 7);
  const mw34::materials::SurfaceKey surf_key{32, 32, 1, 0x2345};
  mw34::materials::SurfaceNormals surf_catalog;
  surf_catalog.bindings.emplace(surf_key, 0);
  surf_catalog.pack.images.push_back({"surf", 1, 1, 0x6789, {}});
  mw34::detail::register_catalog(detail_bindings, surf_catalog, 2, 8);
  const mw34::materials::SurfaceKey cloud_key{128, 64, 1, 0x3456};
  mw34::materials::SurfaceNormals cloud_catalog;
  cloud_catalog.bindings.emplace(cloud_key, 0);
  cloud_catalog.pack.images.push_back({"cloud", 1, 1, 0x789a, {}});
  mw34::detail::register_catalog(detail_bindings, cloud_catalog, 3, 9);
  mw34::detail::Settings detail_settings;
  detail_settings.water = true;
  const auto *water_binding =
      mw34::detail::find_binding(detail_bindings, water_key, detail_settings);
  require(water_binding && water_binding->role == 1 &&
              water_binding->normal_index == 7,
          "exact water surface identity did not bind its detail role/image");
  detail_settings.clouds = true;
  const auto *surf_binding =
      mw34::detail::find_binding(detail_bindings, surf_key, detail_settings);
  const auto *cloud_binding =
      mw34::detail::find_binding(detail_bindings, cloud_key, detail_settings);
  require(surf_binding && surf_binding->role == 2 && cloud_binding &&
              cloud_binding->role == 3,
          "surf/cloud catalog identities did not bind their detail roles");
  detail_settings.water = false;
  require(!mw34::detail::find_binding(detail_bindings, water_key,
                                      detail_settings),
          "disabled water detail retained its role or image");
  require(!mw34::detail::find_binding(
              detail_bindings,
              mw34::materials::SurfaceKey{64, 64, 1, 0x9999}, detail_settings),
          "unmatched texture identity was not inferred as water");
  detail_settings.water = true;
  mw34::sun::Uniform detail_uniform{};
  mw34::detail::uniform(detail_uniform, water_binding->role, detail_settings,
                        2.0);
  require(detail_uniform.detail[0] == 1.0f && detail_uniform.detail[1] > 0,
          "enabled detail role did not reach the shader uniform path");
  detail_settings.water = false;
  mw34::sun::Uniform legacy_uniform{};
  mw34::detail::uniform(legacy_uniform, 1, detail_settings, 2.0);
  require(legacy_uniform.detail == std::array<float, 4>{} &&
              legacy_uniform.detail_motion == std::array<float, 4>{},
          "disabled surface detail changed the legacy shader uniform path");
  // A zero-only check cannot distinguish an untouched block from a cleared one.
  legacy_uniform.detail = {1.f, 2.f, 3.f, 4.f};
  legacy_uniform.detail_motion = {5.f, 6.f, 7.f, 8.f};
  const auto preserved_detail = legacy_uniform.detail;
  const auto preserved_motion = legacy_uniform.detail_motion;
  mw34::detail::uniform(legacy_uniform, 1, detail_settings, 2.0);
  require(legacy_uniform.detail == preserved_detail &&
              legacy_uniform.detail_motion == preserved_motion,
          "disabled surface detail overwrote existing uniform fields");

  // 1. Zero function-static env cache test
  require(mw34::detail::presentation_time(1, 10.5) == 10.5,
          "detail_fixed_time 10.5 mismatch");
  require(mw34::detail::presentation_time(1, 25.0) == 25.0,
          "detail_fixed_time 25.0 mismatch");
  require(mw34::detail::presentation_time(1, std::nullopt) >= 0.0,
          "detail_fixed_time dynamic mismatch");

  cc_mw3_re::RendererBridgeConfig c1;
  c1.world_scale_percent = 75;
  require(c1.world_scale_percent == 75, "world_scale_percent 75 mismatch");
  cc_mw3_re::RendererBridgeConfig c2;
  c2.world_scale_percent = 90;
  require(c2.world_scale_percent == 90, "world_scale_percent 90 mismatch");

#ifdef _WIN32
  _putenv_s("MW34_WORLD_SCALE_PERCENT", "75");
#else
  setenv("MW34_WORLD_SCALE_PERCENT", "75", 1);
#endif
  const auto diagnostic_config =
      cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false);
#ifdef _WIN32
  _putenv_s("MW34_WORLD_SCALE_PERCENT", "");
#else
  unsetenv("MW34_WORLD_SCALE_PERCENT");
#endif
  require(diagnostic_config.world_scale_percent == 100,
          "Environment changed the default world scale");

  // 2. Config propagation via configure_bridge without env mutation
  sdlfe::CoreCriticalQuality quality{};
  quality.antialiasing = "fxaa";
  quality.anisotropy = "16";
  quality.draw_distance = 1600;

  sdlfe::CoreCriticalAssets assets{};
  assets.lighting = "normal";
  assets.geometry = "gpu";
  assets.sun_azimuth = "60";
  assets.sun_elevation = "40";
  assets.water_detail_explicit = true;
  assets.water_detail = true;
  assets.cloud_detail_explicit = true;
  assets.cloud_detail = true;

  auto cfg_dxgi = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_dxgi, quality, assets);
  require(cfg_dxgi.dxgi_present == true, "dxgi_present true mismatch");
  require(cfg_dxgi.fxaa == true, "fxaa propagation mismatch");
  require(cfg_dxgi.af_level == 16, "af_level propagation mismatch");
  require(cfg_dxgi.draw_distance == 1600,
          "draw-distance propagation mismatch");
  for (const unsigned draw_distance : {2400u, 3200u}) {
    auto extended_quality = quality;
    extended_quality.draw_distance = draw_distance;
    const auto extended_config = cc_mw3_re::configure_bridge(
        sdlfe::RendererBackend::core_critical_wsi, extended_quality, assets);
    require(extended_config.draw_distance == draw_distance,
            "extended draw-distance propagation mismatch");
  }
  auto invalid_quality = quality;
  invalid_quality.draw_distance = 1000;
  bool invalid_distance_rejected = false;
  try {
    (void)cc_mw3_re::configure_bridge(
        sdlfe::RendererBackend::core_critical_wsi, invalid_quality, assets);
  } catch (const std::runtime_error &) {
    invalid_distance_rejected = true;
  }
  require(invalid_distance_rejected, "unsupported draw distance was accepted");
  require(cfg_dxgi.normal_maps_enabled == true,
          "normal_maps_enabled propagation mismatch");
  require(cfg_dxgi.prepared_cache == true,
          "prepared_cache propagation mismatch");
  require(cfg_dxgi.sun == true, "sun propagation mismatch");
  require(cfg_dxgi.sun_normals == true, "sun_normals propagation mismatch");
  require(std::abs(cfg_dxgi.sun_azimuth - 60.0f) < 0.01f,
          "sun_azimuth propagation mismatch");
  require(std::abs(cfg_dxgi.sun_elevation - 40.0f) < 0.01f,
          "sun_elevation propagation mismatch");
  require(cfg_dxgi.world_scale_percent == 100,
          "world_scale_percent propagation mismatch");
  auto reduced_world_assets = assets;
  reduced_world_assets.world_scale_percent = 75;
  const auto reduced_world_config = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_dxgi, quality, reduced_world_assets);
  require(reduced_world_config.world_scale_percent == 75,
          "--cc-world-scale did not reach the renderer configuration");
  require(cfg_dxgi.temporal_inputs == false,
          "temporal_inputs propagation mismatch");
  require(cfg_dxgi.fixture_lights == false,
          "fixture_lights propagation mismatch");
  require(cfg_dxgi.water_detail && cfg_dxgi.cloud_detail,
          "surface detail launch options did not reach renderer config");
  sdlfe::CoreCriticalAssets local_light_assets{};
  local_light_assets.lighting = "normal";
  local_light_assets.geometry = "gpu";
  local_light_assets.dynamic_lighting_explicit = true;
  local_light_assets.dynamic_lighting = true;
  local_light_assets.effect_lights = true;
  local_light_assets.effect_light_catalog = "effects.bin";
  local_light_assets.fixture_lights = true;
  local_light_assets.mech_headlights = true;
  local_light_assets.stock_headlights = "stock-headlights.bin";
  local_light_assets.headlight_bindings = "headlights.txt";
  auto local_light_config = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, local_light_assets);
  require(local_light_config.lens_flare && local_light_config.sun && local_light_config.effect_lights &&
              local_light_config.fixture_lights &&
              local_light_config.mech_headlights &&
              local_light_config.effect_light_catalog == "effects.bin" &&
              local_light_config.stock_headlights == "stock-headlights.bin" &&
              local_light_config.headlight_bindings == "headlights.txt",
          "explicit local-light launch options did not reach renderer config");
  const auto local_settings =
      mw34::effects::settings(local_light_config, true);
  require(local_settings.enabled && local_settings.fixtures,
          "effect-light settings ignored the renderer launch config");
  struct RestoreLightEnvironment {
    struct Value {
      const char *name;
      std::optional<std::string> previous;
    } values[9];

    explicit RestoreLightEnvironment(const std::array<const char *, 9> &names) {
      for (std::size_t i = 0; i < names.size(); ++i) {
        values[i].name = names[i];
        if (const char *value = std::getenv(names[i]))
          values[i].previous = value;
      }
    }

    ~RestoreLightEnvironment() {
      for (const auto &value : values)
        local_light_test_env(value.name,
                             value.previous ? value.previous->c_str() : nullptr);
    }
  } restore_light_environment({"MW34_EFFECT_LIGHTS", "MW34_FIXTURE_LIGHTS",
                               "MW34_MECH_HEADLIGHTS", "MW34_EFFECT_LIGHT_CATALOG",
                               "MW34_STOCK_HEADLIGHTS", "MW34_HEADLIGHT_BINDINGS",
                               "MW34_SURFACE_NORMALS", "MW34_WORLD_NORMALS",
                               "MW34_SUN_SHADOWS"});
  local_light_test_env("MW34_EFFECT_LIGHTS", "1");
  local_light_test_env("MW34_FIXTURE_LIGHTS", "1");
  local_light_test_env("MW34_MECH_HEADLIGHTS", "1");
  local_light_test_env("MW34_EFFECT_LIGHT_CATALOG", "diagnostic-effects.bin");
  local_light_test_env("MW34_STOCK_HEADLIGHTS", "diagnostic-headlights.bin");
  local_light_test_env("MW34_HEADLIGHT_BINDINGS", "diagnostic-bindings.txt");
  local_light_test_env("MW34_SURFACE_NORMALS", "diagnostic-surface.txt");
  local_light_test_env("MW34_WORLD_NORMALS", "diagnostic-world.txt");
  auto selected_environment_assets = local_light_assets;
  selected_environment_assets.environment_packs_explicit = true;
  const auto selected_environment_config = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, selected_environment_assets);
  require(selected_environment_config.environment_packs_explicit &&
              selected_environment_config.surface_normal_catalog.empty() &&
              selected_environment_config.world_normal_manifest.empty(),
          "explicit environment selection retained diagnostic normal catalogs");
  local_light_test_env("MW34_SUN_SHADOWS", "1");
  sdlfe::CoreCriticalAssets shadow_assets{};
  shadow_assets.lighting = "normal";
  shadow_assets.geometry = "gpu";
  auto diagnostic_shadows = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, shadow_assets);
  require(diagnostic_shadows.lens_flare,
          "Lens flare did not follow diagnostic dynamic lighting");
  require(diagnostic_shadows.sun_shadows,
          "MW34_SUN_SHADOWS diagnostic setting was not read");
  shadow_assets.sun_shadows_explicit = true;
  shadow_assets.sun_shadows = false;
  const auto launcher_shadows_off = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, shadow_assets);
  require(!launcher_shadows_off.sun_shadows,
          "explicit launcher shadows off did not override MW34_SUN_SHADOWS=1");
  local_light_test_env("MW34_SUN_SHADOWS", "0");
  shadow_assets.sun_shadows = true;
  const auto launcher_shadows_on = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, shadow_assets);
  require(launcher_shadows_on.sun_shadows,
          "explicit launcher shadows on did not override MW34_SUN_SHADOWS=0");
  local_light_test_env("MW34_SUN_SHADOWS", "invalid");
  shadow_assets.sun_shadows = false;
  const auto explicit_shadows_invalid_env = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, shadow_assets);
  require(!explicit_shadows_invalid_env.sun_shadows,
          "explicit launcher shadows choice did not override an invalid diagnostic value");
  shadow_assets.sun_shadows_explicit = false;
  bool invalid_diagnostic_rejected = false;
  try {
    (void)cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi,
                                      {}, shadow_assets);
  } catch (const std::runtime_error &) {
    invalid_diagnostic_rejected = true;
  }
  require(invalid_diagnostic_rejected,
          "invalid MW34_SUN_SHADOWS diagnostic value was silently accepted");
  local_light_test_env("MW34_SUN_SHADOWS", "1");
  shadow_assets = {};
  const auto shadows_without_sun = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, shadow_assets);
  require(!shadows_without_sun.lens_flare,
          "Lens flare remained enabled after implicit local lights were disabled");
  require(!shadows_without_sun.sun && !shadows_without_sun.sun_shadows,
          "diagnostic sun shadows remained enabled without sun lighting");
  local_light_assets.dynamic_lighting = false;
  auto disabled_light_config = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, local_light_assets);
  require(!disabled_light_config.lens_flare,
          "Explicit dynamic lighting off retained lens flare despite diagnostic lights");
  require(disabled_light_config.sun && !disabled_light_config.effect_lights &&
              !disabled_light_config.fixture_lights &&
              !disabled_light_config.mech_headlights &&
              disabled_light_config.effect_light_catalog.empty() &&
              disabled_light_config.stock_headlights.empty() &&
              disabled_light_config.headlight_bindings.empty(),
          "explicit disabled dynamic lighting changed sun or retained local lights");
  sdlfe::CoreCriticalAssets no_sun_light_assets{};
  no_sun_light_assets.dynamic_lighting_explicit = true;
  no_sun_light_assets.dynamic_lighting = true;
  no_sun_light_assets.effect_lights = true;
  no_sun_light_assets.effect_light_catalog = "effects.bin";
  no_sun_light_assets.fixture_lights = true;
  no_sun_light_assets.mech_headlights = true;
  no_sun_light_assets.stock_headlights = "stock-headlights.bin";
  no_sun_light_assets.headlight_bindings = "headlights.txt";
  const auto no_sun_light_config = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, no_sun_light_assets);
  require(!no_sun_light_config.sun && !no_sun_light_config.effect_lights &&
              !no_sun_light_config.fixture_lights &&
              !no_sun_light_config.mech_headlights &&
              no_sun_light_config.effect_light_catalog.empty() &&
              no_sun_light_config.stock_headlights.empty() &&
              no_sun_light_config.headlight_bindings.empty(),
          "local lights remained enabled without the sun pipeline");
  const auto no_sun_effect_settings =
      mw34::effects::settings(no_sun_light_config, false);
  require(!no_sun_effect_settings.enabled && !no_sun_effect_settings.fixtures,
          "local-light settings enabled effects without the sun pipeline");
  for (const char *name : {"MW34_EFFECT_LIGHTS", "MW34_FIXTURE_LIGHTS", "MW34_MECH_HEADLIGHTS"})
    local_light_test_env(name, "0");
  const auto default_flare_config = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, {});
  require(!default_flare_config.lens_flare,
          "Default dynamic lighting off must leave lens flare off");
  for (unsigned source = 0; source < 3; ++source) {
    sdlfe::CoreCriticalAssets implicit_light_assets;
    implicit_light_assets.lighting = "normal";
    implicit_light_assets.effect_lights = source == 0;
    implicit_light_assets.fixture_lights = source == 1;
    implicit_light_assets.mech_headlights = source == 2;
    const auto implicit_light_config = cc_mw3_re::configure_bridge(
        sdlfe::RendererBackend::core_critical_wsi, {}, implicit_light_assets);
    require(implicit_light_config.lens_flare,
            "Lens flare did not follow an implicit dynamic light source");
  }
  require(cfg_dxgi.shadow_batch == false, "shadow_batch propagation mismatch");

  auto cfg_wsi = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, {});
  require(cfg_wsi.dxgi_present == false, "dxgi_present false mismatch");
  require(cfg_wsi.normal_maps_enabled == false,
          "normal_maps_enabled false mismatch");
  require(cfg_wsi.sun == false, "sun false mismatch");
  require(cfg_wsi.draw_distance == 800, "draw-distance default mismatch");
  require(cfg_wsi.vsync == true, "vsync default mismatch");

  sdlfe::CoreCriticalAssets vsync_on_assets{};
  vsync_on_assets.vsync = true;
  const auto vsync_on_config = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, vsync_on_assets);
  require(vsync_on_config.vsync == true, "vsync on propagation mismatch");

  sdlfe::CoreCriticalAssets vsync_off_assets{};
  vsync_off_assets.vsync = false;
  const auto vsync_off_config = cc_mw3_re::configure_bridge(
      sdlfe::RendererBackend::core_critical_wsi, {}, vsync_off_assets);
  require(vsync_off_config.vsync == false, "vsync off propagation mismatch");

  // POM is opt-in and must not disappear when it is the only explicit option.
  sdlfe::CoreCriticalAssets pom_assets{};
  require(!pom_assets.pom, "POM must default off");
  require(pom_assets.empty(), "Default Core Critical assets must be empty");
  require(!cfg_dxgi.parallax_materials && !cfg_wsi.parallax_materials,
          "Default bridge configuration must leave POM off");
  pom_assets.pom = true;
  require(!pom_assets.empty(), "Explicit POM must make assets nonempty");
  pom_assets.pom = false;
  require(pom_assets.empty(), "POM off must preserve empty assets");
  pom_assets.environment_packs_explicit = true;
  require(!pom_assets.empty(),
          "Explicit empty environment-pack selection must reach the renderer");
  pom_assets.environment_packs_explicit = false;

  struct PomCase {
    sdlfe::RendererBackend backend;
    const char *lighting;
    bool pom;
    bool accepted;
  };
  const PomCase pom_cases[] = {
      {sdlfe::RendererBackend::core_critical_dxgi, "off", false, true},
      {sdlfe::RendererBackend::core_critical_wsi, "flat", false, true},
      {sdlfe::RendererBackend::sdl, "off", false, true},
      {sdlfe::RendererBackend::core_critical_dxgi, "normal", true, true},
      {sdlfe::RendererBackend::core_critical_wsi, "normal", true, true},
      {sdlfe::RendererBackend::core_critical_dxgi, "off", true, false},
      {sdlfe::RendererBackend::core_critical_wsi, "off", true, false},
      {sdlfe::RendererBackend::core_critical_dxgi, "flat", true, false},
      {sdlfe::RendererBackend::core_critical_wsi, "flat", true, false},
      {sdlfe::RendererBackend::sdl, "normal", true, false},
  };
  for (const auto &test : pom_cases) {
    pom_assets = {};
    pom_assets.lighting = test.lighting;
    pom_assets.pom = test.pom;
    bool rejected = false;
    try {
      const auto config =
          cc_mw3_re::configure_bridge(test.backend, {}, pom_assets);
      require(test.accepted, "Unsupported POM configuration was accepted");
      require(config.parallax_materials == test.pom,
              "Typed POM option did not reach the renderer bridge");
      require(config.parallax_quality == (test.pom ? 2U : 0U),
              "Default POM quality level mismatch");
      require(config.normal_maps_enabled == (pom_assets.lighting == "normal"),
              "POM changed normal-map permission");
    } catch (const std::runtime_error &error) {
      require(std::string_view(error.what()).find("--cc-pom 1 requires ") == 0,
              "POM configuration failed for an unrelated reason");
      rejected = true;
    }
    require(rejected != test.accepted,
            "POM configuration acceptance mismatch");
  }
  for (unsigned quality : {1U, 2U}) {
    pom_assets = {};
    pom_assets.lighting = "normal";
    pom_assets.pom = true;
    pom_assets.pom_quality = quality;
    const auto config = cc_mw3_re::configure_bridge(
        sdlfe::RendererBackend::core_critical_wsi, {}, pom_assets);
    require(config.parallax_materials && config.parallax_quality == quality,
            "Explicit POM quality level did not reach the renderer bridge");
  }

  check_campaign_lighting_and_policy();

  std::fprintf(stderr, "check_renderer_bridge_config: passed\n");
}

// #788: which camera each EndScene batch's sun-shadow map follows. MW3 can
// draw the terrain and the mechs (or the damage schematic) in separate
// batches; an objects-only batch must not build a map from its own view, where
// its mech is the only caster and shades itself.
void check_shadow_anchor() {
  using Anchor = mw34::sun::ShadowAnchor;
  using Role = Anchor::DrawRole;
  using Batch = Anchor::Batch;
  using Action = Anchor::Action;
  // degenerate: draws whose model transform gives no usable camera.
  const auto choose_from = [](std::vector<Role> roles, std::vector<std::size_t> degenerate = {}) {
    return Anchor::choose_view(
        roles.size(), [&](std::size_t at) { return roles[at]; },
        [&](std::size_t at) {
          require(roles[at] == Role::gpu_world || roles[at] == Role::gpu_object,
                  "Shadow view asked for the camera of a draw that is not a GPU model");
          return std::find(degenerate.begin(), degenerate.end(), at) == degenerate.end();
        });
  };

  // The renderer's per-draw classification: unlit and sky/haze draws (any sky
  // role, including a TL view apply_atmosphere borrowed) say nothing.
  require(Anchor::role_for(false, 0, true, false, false) == Role::none,
          "An unlit TL draw counted for the shadow view");
  require(Anchor::role_for(true, 3, true, false, false) == Role::none,
          "A haze draw with a borrowed view counted as a world receiver");
  require(Anchor::role_for(true, 1, true, false, false) == Role::none,
          "A sky draw counted as a world receiver");
  require(Anchor::role_for(true, 0, true, false, false) == Role::tl_receiver,
          "A lit TL draw did not count as a world receiver");
  require(Anchor::role_for(true, 0, false, true, true) == Role::gpu_world,
          "A lit GPU world draw did not count as one");
  require(Anchor::role_for(true, 0, false, true, false) == Role::gpu_object,
          "A lit GPU object draw did not count as one");

  // View choice: a TL receiver anywhere wins; otherwise a GPU world draw
  // before an earlier GPU object draw; sky/haze draws (none) never count.
  auto view = choose_from({Role::gpu_object, Role::gpu_world, Role::tl_receiver});
  require(view.batch == Batch::world && view.draw == 2, "Shadow view did not prefer the TL receiver");
  view = choose_from({Role::gpu_object, Role::none, Role::gpu_world, Role::gpu_world});
  require(view.batch == Batch::world && view.draw == 2,
          "Shadow view did not prefer the first GPU world draw over an object draw");
  view = choose_from({Role::none, Role::gpu_object, Role::gpu_object});
  require(view.batch == Batch::objects_only && view.draw == 1,
          "Shadow view did not take the first GPU object draw");
  view = choose_from({Role::none, Role::none});
  require(view.batch == Batch::no_view && view.draw == Anchor::kNoDraw,
          "A batch of sky/haze and unlit draws gave a shadow view");
  // A model with a degenerate transform is skipped for the next eligible one.
  view = choose_from({Role::gpu_object, Role::gpu_object}, {0});
  require(view.batch == Batch::objects_only && view.draw == 1,
          "A degenerate first object draw hid a valid second one");
  view = choose_from({Role::gpu_world, Role::gpu_object, Role::gpu_world}, {0});
  require(view.batch == Batch::world && view.draw == 2,
          "A degenerate first world draw hid a valid later world draw");
  view = choose_from({Role::gpu_world, Role::gpu_object}, {0});
  require(view.batch == Batch::objects_only && view.draw == 1,
          "A degenerate only world draw did not fall back to the object draw");
  view = choose_from({Role::gpu_object, Role::gpu_world}, {0, 1});
  require(view.batch == Batch::no_view && view.draw == Anchor::kNoDraw,
          "A batch of degenerate models gave a shadow view");

  // Helper: one batch, optionally with casters in the region (map built).
  const auto batch = [](Anchor &anchor, Batch kind, bool has_casters) {
    anchor.begin_scene();
    const Action action = anchor.choose(kind);
    if (action != Action::reuse && has_casters)
      anchor.map_built(action);
    return action;
  };

  {  // A GPU-only view with no world batch builds from its own camera.
    Anchor anchor;
    require(batch(anchor, Batch::objects_only, true) == Action::build_own_view,
            "An objects-only view without a world batch did not build its own map");
    require(batch(anchor, Batch::no_view, false) == Action::reuse,
            "A batch without a view did not reuse the map");
  }
  {  // Terrain with casters, then the main mech and the schematic: both reuse.
    Anchor anchor;
    require(batch(anchor, Batch::world, true) == Action::build_own_view,
            "The world batch did not build its own map");
    require(batch(anchor, Batch::objects_only, true) == Action::reuse,
            "An objects-only batch replaced the world batch's map");
    require(batch(anchor, Batch::objects_only, true) == Action::reuse,
            "A second objects-only batch replaced the world batch's map");
  }
  {  // Terrain without casters: the first objects-only batch with casters
     // builds around the world camera; later ones keep that map.
    Anchor anchor;
    batch(anchor, Batch::world, false);
    require(batch(anchor, Batch::objects_only, false) == Action::build_world_view,
            "An objects-only batch after a caster-free world did not build at the world camera");
    require(batch(anchor, Batch::objects_only, true) == Action::build_world_view,
            "An objects-only batch did not retry after an earlier one had no casters");
    require(batch(anchor, Batch::objects_only, true) == Action::reuse,
            "A later objects-only batch replaced the map built at the world camera");
    // The next frame's terrain batch has no casters and reuses (renderer
    // side); a new world batch starts a new world view.
    require(batch(anchor, Batch::world, false) == Action::build_own_view,
            "The next world batch did not take its own view");
    require(batch(anchor, Batch::objects_only, true) == Action::build_world_view,
            "A new world view kept the previous view's map");
  }
  {  // The world camera expires after kRecentScenes batches.
    Anchor anchor;
    batch(anchor, Batch::world, true);
    for (unsigned scene = 1; scene <= Anchor::kRecentScenes; ++scene)
      require(batch(anchor, Batch::no_view, false) == Action::reuse,
              "A batch without a view did not reuse the map");
    require(batch(anchor, Batch::objects_only, true) == Action::build_own_view,
            "An objects-only batch reused a world view older than the reuse window");
  }
  {  // Within the window on the last allowed batch.
    Anchor anchor;
    batch(anchor, Batch::world, true);
    for (unsigned scene = 1; scene < Anchor::kRecentScenes; ++scene)
      batch(anchor, Batch::no_view, false);
    require(batch(anchor, Batch::objects_only, true) == Action::reuse,
            "An objects-only batch on the last recent scene did not reuse the world map");
  }
}

void check_display_lighting_mode(SDL_Window *window) {
  const auto properties = SDL_GetWindowProperties(window);
  const auto hdr_property = SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN;
  const bool original_hdr = SDL_GetBooleanProperty(properties, hdr_property, false);
  for (const bool window_hdr : {false, true}) {
    require(SDL_SetBooleanProperty(properties, hdr_property, window_hdr),
            "Cannot set the display lighting fixture window property");
    require(sdlfe::lighting_uses_hdr(window, sdlfe::DisplayMode::automatic) == window_hdr &&
                sdlfe::lighting_uses_hdr(window, sdlfe::DisplayMode::hdr) &&
                !sdlfe::lighting_uses_hdr(window, sdlfe::DisplayMode::sdr),
            "Display lighting mode did not honor the automatic or forced choice");
  }
  require(SDL_SetBooleanProperty(properties, hdr_property, original_hdr),
          "Cannot restore the display lighting fixture window property");
}

// #771: the launcher's mech normal map levels map to fixed fractions of the
// approved bake, and only mech draws take the mech strength. Legacy and
// cpu-reference prepared draws have no model, so the prepared_model flag must
// select it; world and plain TL draws keep the ground strength.
void check_mech_normal_levels() {
  const std::pair<const char *, float> levels[] = {
      {"off", 0.f}, {"light", 1.f / 6.f}, {"normal", 1.f / 3.f},
      {"strong", 2.f / 3.f}, {"ultra", 1.f}};
  for (const auto &[level, strength] : levels)
    require(mw34::sun::mech_normal_strength(level) == strength,
            "Mech normal map level has the wrong strength");
  bool rejected = false;
  try {
    mw34::sun::mech_normal_strength("12x");
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  require(rejected, "Unknown mech normal map level was accepted");

  using mw34::vkscene::Draw;
  using mw34::vkscene::ModelInstance;
  using mw34::vkscene::uses_mech_normals;
  Draw prepared_tl{};
  prepared_tl.sun_tl = std::make_shared<mw34::sun::Tl>();
  prepared_tl.prepared_model = true;
  require(uses_mech_normals(prepared_tl), "Prepared TL mech draw used the ground strength");
  Draw plain_tl{};
  plain_tl.sun_tl = std::make_shared<mw34::sun::Tl>();
  require(!uses_mech_normals(plain_tl), "Non-prepared TL draw used the mech strength");
  Draw world_model{};
  auto world_instance = std::make_shared<ModelInstance>();
  world_instance->world = true;
  world_model.model = world_instance;
  require(!uses_mech_normals(world_model), "World model draw used the mech strength");
  Draw mech_model{};
  mech_model.model = std::make_shared<ModelInstance>();
  require(uses_mech_normals(mech_model), "GPU mech model draw used the ground strength");
}

void check_mission_target_transaction() {
  using namespace mw34::vkscene;

  auto make_clear_scene = [](unsigned w, unsigned h, bool frontend, unsigned clear_flags = 3) {
    Scene scene{};
    scene.width = w;
    scene.height = h;
    scene.has_depth = true;
    scene.frontend_canvas = frontend;
    if (clear_flags) {
      Clear clear{};
      clear.flags = clear_flags;
      clear.color[0] = 0.2f;
      clear.color[1] = 0.3f;
      clear.color[2] = 0.4f;
      clear.color[3] = 1.f;
      clear.z = 1.f;
      clear.rects.push_back({{0, 0}, {w, h}});
      scene.clears.push_back(std::move(clear));
      scene.order.push_back({true, 0});
    }
    return scene;
  };
  auto make_texture = [](std::uint64_t key) {
    return TextureRef{key, 1, 2, 2, TexFormat::rgba8888, {},
                      {0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xffffffffu}};
  };
  auto make_config = [] {
    cc_mw3_re::RendererBridgeConfig cfg{};
    cfg.world_scale_percent = 75;
    cfg.lens_flare = true;
    return cfg;
  };

  constexpr std::array<TargetFaultKind, 4> kFaultKinds{
      TargetFaultKind::resize,
      TargetFaultKind::backdrop,
      TargetFaultKind::zoom_main_depth,
      TargetFaultKind::zoom_pass_depth,
  };

  // 1. Twice-failing OOM rolls back cleanly with unchanged resource counts and
  // keeps the active briefing target valid; non-OOM errors are not swallowed.
  {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();
    const auto base_allocs = renderer.live_allocation_count();
    const auto base_bytes = renderer.tracked_device_local_bytes();
    const auto base_rw = renderer.raster_width();
    const auto base_rh = renderer.raster_height();
    const auto mission_cfg = renderer.mission_target_config(true);
    require(renderer.frontend_canvas() && !renderer.has_prepared_mission_targets() &&
                !renderer.mission_heap_budget_active() &&
                renderer.pending_device_local_bytes() == 0,
            "Mission transaction fixture did not start in a clean briefing state");

    for (const auto kind : kFaultKinds) {
      PreloadFaultInjection fault{};
      fault.fail_target_kind = kind;
      fault.fail_next_target_allocations = 2;
      fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      renderer.set_preload_fault(fault);
      const auto prep = renderer.prepare_mission_targets(128, 96, mission_cfg);
      require(prep == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                  !renderer.has_prepared_mission_targets() &&
                  !renderer.mission_heap_budget_active() &&
                  renderer.pending_device_local_bytes() == 0 &&
                  renderer.live_allocation_count() == base_allocs &&
                  renderer.tracked_device_local_bytes() == base_bytes &&
                  renderer.frontend_canvas() && renderer.raster_width() == base_rw &&
                  renderer.raster_height() == base_rh,
              "Twice-failing mission target preparation did not roll back cleanly");
      require(renderer.reserved_target_faults_for_test() == 2,
              "Both failed target allocations must hold a live reservation");
      require(renderer.first_target_failure_recorded_for_test() &&
                  renderer.first_target_failure_kind_for_test() == TargetFaultKind::resize &&
                  renderer.zoom_vram_stats().target_failures >= 2 &&
                  std::strcmp(renderer.last_target_transaction_outcome_for_test(),
                              "out_of_device_memory") == 0 &&
                  renderer.last_target_transaction_attempts_for_test() == 2 &&
                  renderer.target_transaction_log_count_for_test() == 1 &&
                  renderer.last_target_failure_size_known_for_test() &&
                  renderer.last_target_failure_heap_known_for_test() &&
                  renderer.target_alloc_log_count_for_test() > 0,
              "Target transaction failures did not retain first failure, terminal outcome, and totals");
      const auto alloc_logs_before_briefing = renderer.target_alloc_log_count_for_test();
      renderer.set_preload_fault({});
      renderer.render(briefing, false, false);
      renderer.settle();
      require(renderer.target_alloc_log_count_for_test() == alloc_logs_before_briefing,
              "Repeated identical briefing extent grew distinct target allocation logs");
    }

    // Target framebuffer OOM (twice failing) rolls back cleanly, non-OOM
    // propagates without retry, and direct target() resize preserves active raster.
    {
      PreloadFaultInjection fb_oom{};
      fb_oom.fail_target_kind = TargetFaultKind::framebuffer;
      fb_oom.fail_next_target_allocations = 2;
      fb_oom.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      renderer.set_preload_fault(fb_oom);
      const auto prep = renderer.prepare_mission_targets(128, 96, mission_cfg);
      renderer.set_preload_fault({});
      require(prep == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                  !renderer.has_prepared_mission_targets() &&
                  !renderer.mission_heap_budget_active() &&
                  renderer.pending_device_local_bytes() == 0 &&
                  renderer.live_allocation_count() == base_allocs &&
                  renderer.tracked_device_local_bytes() == base_bytes &&
                  renderer.frontend_canvas() && renderer.raster_width() == base_rw &&
                  renderer.raster_height() == base_rh,
              "Twice-failing target framebuffer OOM did not roll back cleanly");
      renderer.render(briefing, false, false);
      renderer.settle();

      PreloadFaultInjection fb_host{};
      fb_host.fail_target_kind = TargetFaultKind::framebuffer;
      fb_host.fail_next_target_allocations = 1;
      fb_host.injected_result = VK_ERROR_OUT_OF_HOST_MEMORY;
      renderer.set_preload_fault(fb_host);
      bool host_threw = false;
      try {
        (void)renderer.prepare_mission_targets(128, 96, mission_cfg);
      } catch (const std::runtime_error &) {
        host_threw = true;
      }
      renderer.set_preload_fault({});
      require(host_threw && !renderer.has_prepared_mission_targets() &&
                  !renderer.mission_heap_budget_active() &&
                  renderer.pending_device_local_bytes() == 0 &&
                  renderer.live_allocation_count() == base_allocs &&
                  renderer.tracked_device_local_bytes() == base_bytes &&
                  renderer.frontend_canvas() && renderer.raster_width() == base_rw &&
                  renderer.raster_height() == base_rh,
              "Non-OOM target framebuffer error was swallowed or retried");

      renderer.set_preload_fault(fb_oom);
      auto resized = make_clear_scene(128, 96, true);
      bool resize_threw = false;
      try {
        renderer.render(resized, false, false);
      } catch (const std::runtime_error &) {
        resize_threw = true;
      }
      renderer.set_preload_fault({});
      require(resize_threw && renderer.frontend_canvas() && renderer.raster_width() == base_rw &&
                  renderer.raster_height() == base_rh &&
                  renderer.pending_device_local_bytes() == 0 &&
                  renderer.live_allocation_count() == base_allocs &&
                  renderer.tracked_device_local_bytes() == base_bytes,
              "Failed target framebuffer resize did not preserve the active raster or leaked allocations");
      renderer.render(briefing, false, false);
      renderer.settle();
    }

    // Non-OOM error must propagate without retry and still roll back cleanly.
    {
      PreloadFaultInjection host_fault{};
      host_fault.fail_target_kind = TargetFaultKind::backdrop;
      host_fault.fail_next_target_allocations = 1;
      host_fault.injected_result = VK_ERROR_OUT_OF_HOST_MEMORY;
      renderer.set_preload_fault(host_fault);
      bool threw = false;
      try {
        (void)renderer.prepare_mission_targets(128, 96, mission_cfg);
      } catch (const std::runtime_error &) {
        threw = true;
      }
      renderer.set_preload_fault({});
      require(threw && !renderer.has_prepared_mission_targets() &&
                  !renderer.mission_heap_budget_active() &&
                  renderer.pending_device_local_bytes() == 0 &&
                  renderer.live_allocation_count() == base_allocs &&
                  renderer.tracked_device_local_bytes() == base_bytes &&
                  std::strcmp(renderer.last_target_transaction_outcome_for_test(), "error") == 0 &&
                  renderer.last_target_transaction_attempts_for_test() == 1,
              "Non-OOM mission target error was swallowed or leaked partial resources");
    }

    // Direct target() resize failure (twice failing) must preserve the active
    // raster and allocation counts without leaking partials.
    {
      PreloadFaultInjection resize_fault{};
      resize_fault.fail_target_kind = TargetFaultKind::resize;
      resize_fault.fail_next_target_allocations = 2;
      resize_fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      renderer.set_preload_fault(resize_fault);
      auto resized = make_clear_scene(128, 96, true);
      bool threw = false;
      try {
        renderer.render(resized, false, false);
      } catch (const std::runtime_error &) {
        threw = true;
      }
      renderer.set_preload_fault({});
      require(threw && renderer.frontend_canvas() && renderer.raster_width() == base_rw &&
                  renderer.raster_height() == base_rh &&
                  renderer.pending_device_local_bytes() == 0 &&
                  renderer.live_allocation_count() == base_allocs &&
                  renderer.tracked_device_local_bytes() == base_bytes &&
                  std::strcmp(renderer.last_target_transaction_outcome_for_test(), "failed") == 0 &&
                  renderer.last_target_transaction_attempts_for_test() == 2,
              "Failed target resize did not preserve the active raster or leaked allocations");
      renderer.render(briefing, false, false);
      renderer.settle();
    }
  }

  // 1b. Candidate framebuffer OOM: twice-failing typed rollback, rate-limited
  // repeat terminal logging, unknown size/heap flags, non-OOM propagation, and
  // single-OOM retry-once success with diagnostic outcome reporting.
  {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();
    const auto base_allocs = renderer.live_allocation_count();
    const auto base_bytes = renderer.tracked_device_local_bytes();
    const auto base_rw = renderer.raster_width();
    const auto base_rh = renderer.raster_height();
    const auto mission_cfg = renderer.mission_target_config(true);

    PreloadFaultInjection fb_oom{};
    fb_oom.fail_target_kind = TargetFaultKind::framebuffer;
    fb_oom.fail_next_target_allocations = 2;
    fb_oom.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    renderer.set_preload_fault(fb_oom);
    const auto prep1 = renderer.prepare_mission_targets(128, 96, mission_cfg);
    renderer.set_preload_fault({});
    require(prep1 == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                !renderer.has_prepared_mission_targets() &&
                !renderer.mission_heap_budget_active() &&
                renderer.pending_device_local_bytes() == 0 &&
                renderer.live_allocation_count() == base_allocs &&
                renderer.tracked_device_local_bytes() == base_bytes &&
                renderer.frontend_canvas() && renderer.raster_width() == base_rw &&
                renderer.raster_height() == base_rh &&
                renderer.first_target_failure_recorded_for_test() &&
                renderer.first_target_failure_kind_for_test() == TargetFaultKind::framebuffer &&
                renderer.last_target_failure_kind_for_test() == TargetFaultKind::framebuffer &&
                !renderer.last_target_failure_size_known_for_test() &&
                !renderer.last_target_failure_heap_known_for_test() &&
                std::strcmp(renderer.last_target_transaction_outcome_for_test(),
                            "out_of_device_memory") == 0 &&
                renderer.last_target_transaction_attempts_for_test() == 2 &&
                renderer.target_transaction_log_count_for_test() == 1 &&
                renderer.zoom_vram_stats().target_failures == 2,
            "Twice-failing candidate framebuffer OOM did not roll back or report terminal diagnostics");

    // Repeated failure within the rate-limit window increments totals without spamming logs.
    fb_oom.fail_next_target_allocations = 2;
    renderer.set_preload_fault(fb_oom);
    const auto prep2 = renderer.prepare_mission_targets(128, 96, mission_cfg);
    renderer.set_preload_fault({});
    require(prep2 == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                renderer.live_allocation_count() == base_allocs &&
                renderer.tracked_device_local_bytes() == base_bytes &&
                renderer.target_transaction_log_count_for_test() == 1 &&
                renderer.zoom_vram_stats().target_failures == 4,
            "Repeated candidate framebuffer OOM was not rate-limited after terminal result");

    // Non-OOM candidate framebuffer error propagates without retry and preserves active targets.
    PreloadFaultInjection fb_host{};
    fb_host.fail_target_kind = TargetFaultKind::framebuffer;
    fb_host.fail_next_target_allocations = 1;
    fb_host.injected_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    renderer.set_preload_fault(fb_host);
    bool threw = false;
    try {
      (void)renderer.prepare_mission_targets(128, 96, mission_cfg);
    } catch (const std::runtime_error &) {
      threw = true;
    }
    renderer.set_preload_fault({});
    require(threw && !renderer.has_prepared_mission_targets() &&
                renderer.pending_device_local_bytes() == 0 &&
                renderer.live_allocation_count() == base_allocs &&
                renderer.tracked_device_local_bytes() == base_bytes &&
                renderer.frontend_canvas() && renderer.raster_width() == base_rw &&
                renderer.raster_height() == base_rh &&
                std::strcmp(renderer.last_target_transaction_outcome_for_test(), "error") == 0 &&
                renderer.last_target_transaction_attempts_for_test() == 1,
            "Non-OOM candidate framebuffer error was swallowed or retried");
    renderer.render(briefing, false, false);
    renderer.settle();
  }
  {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    renderer.set_preload_memory_block_cap_for_test(1);
    renderer.begin_preload();
    require(renderer.preload_texture(make_texture(0x10770002ULL)),
            "Could not preload aged texture for candidate framebuffer retry check");
    renderer.finalize_preload();
    renderer.end_preload();
    renderer.advance_render_frames_for_test(301);
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();

    const auto mission_cfg = renderer.mission_target_config(true);
    PreloadFaultInjection fb_retry{};
    fb_retry.fail_target_kind = TargetFaultKind::framebuffer;
    fb_retry.fail_next_target_allocations = 1;
    fb_retry.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    renderer.set_preload_fault(fb_retry);
    const auto prep = renderer.prepare_mission_targets(128, 96, mission_cfg);
    renderer.set_preload_fault({});
    require(prep == Renderer::MissionTargetPrepResult::ready &&
                renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active() &&
                renderer.pending_device_local_bytes() == 0 &&
                !renderer.texture_resident(0x10770002ULL) &&
                renderer.frontend_canvas() && renderer.raster_width() == 64 &&
                renderer.raster_height() == 64 &&
                renderer.first_target_failure_recorded_for_test() &&
                renderer.first_target_failure_kind_for_test() == TargetFaultKind::framebuffer &&
                !renderer.last_target_failure_size_known_for_test() &&
                !renderer.last_target_failure_heap_known_for_test() &&
                std::strcmp(renderer.last_target_transaction_outcome_for_test(),
                            "succeeded_after_retry") == 0 &&
                renderer.last_target_transaction_attempts_for_test() == 2 &&
                renderer.target_transaction_log_count_for_test() == 1 &&
                renderer.zoom_vram_stats().target_failures == 1,
            "Single-OOM candidate framebuffer retry did not reclaim, succeed, and log terminal outcome");
  }

  // 2. Single OOM triggers one reclaim via free_unused_resources() and retries
  // the whole candidate to success for every resource kind, including framebuffers.
  constexpr std::array<TargetFaultKind, 5> kRetryFaultKinds{
      TargetFaultKind::resize,
      TargetFaultKind::backdrop,
      TargetFaultKind::zoom_main_depth,
      TargetFaultKind::zoom_pass_depth,
      TargetFaultKind::framebuffer,
  };
  for (const auto kind : kRetryFaultKinds) {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    renderer.set_preload_memory_block_cap_for_test(1);
    renderer.begin_preload();
    require(renderer.preload_texture(make_texture(0x10770001ULL)),
            "Could not preload aged texture for mission target retry check");
    renderer.finalize_preload();
    renderer.end_preload();
    renderer.advance_render_frames_for_test(301);
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();

    const auto mission_cfg = renderer.mission_target_config(true);
    PreloadFaultInjection fault{};
    fault.fail_target_kind = kind;
    fault.fail_next_target_allocations = 1;
    fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    renderer.set_preload_fault(fault);
    const auto prep = renderer.prepare_mission_targets(128, 96, mission_cfg);
    renderer.set_preload_fault({});
    require(prep == Renderer::MissionTargetPrepResult::ready &&
                renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active() &&
                renderer.pending_device_local_bytes() == 0 &&
                !renderer.texture_resident(0x10770001ULL) &&
                renderer.frontend_canvas() && renderer.raster_width() == 64 &&
                renderer.raster_height() == 64 &&
                std::strcmp(renderer.last_target_transaction_outcome_for_test(),
                            "succeeded_after_retry") == 0 &&
                renderer.last_target_transaction_attempts_for_test() == 2 &&
                renderer.target_transaction_log_count_for_test() == 1,
            "Single-OOM mission target retry did not reclaim and succeed cleanly");
  }

  // 3. Swap to prepared mission set, zero-allocation zoom depth snapshots on
  // both reduced and full extents, menu round-trip retention, repeat & cleanup.
  {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();
    const auto briefing_allocs = renderer.live_allocation_count();

    const auto mission_cfg = renderer.mission_target_config(true);
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active() &&
                renderer.frontend_canvas(),
            "Mission target preparation did not retain set while keeping briefing active");

    // Swap into the prebuilt mission set on matching target(..., false).
    auto mission_scene = make_clear_scene(128, 96, false);
    renderer.begin_gameplay_world();
    renderer.render(mission_scene, false, false);
    renderer.settle();
    require(!renderer.frontend_canvas() && renderer.reduced_world_active_for_test() &&
                !renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active(),
            "Matching mission render did not swap to the prepared mission target set");
    const auto mission_allocs = renderer.live_allocation_count();
    const auto mission_bytes = renderer.tracked_device_local_bytes();

    // Toggling zoom depth snapshots at reduced extent must not allocate.
    const std::array<float, 4> zoom_bounds{0.1f, 0.1f, 0.5f, 0.5f};
    renderer.capture_zoom_flare_depth(true, zoom_bounds);
    renderer.capture_zoom_flare_depth(false, zoom_bounds);
    renderer.settle();
    require(renderer.zoom_flare_ready_for_test() &&
                renderer.zoom_main_depth_target_for_test() == 1 &&
                renderer.zoom_pass_depth_target_for_test() == 1,
            "Reduced-extent zoom depth snapshots did not record reduced target indices");
    renderer.end_gameplay_world();
    renderer.settle();
    require(!renderer.reduced_world_active_for_test() &&
                renderer.live_allocation_count() == mission_allocs &&
                renderer.tracked_device_local_bytes() == mission_bytes,
            "Reduced-extent zoom depth snapshots triggered allocations");

    // Toggling zoom depth snapshots at full output extent must not allocate.
    renderer.begin_gameplay_world();
    auto output_world = make_clear_scene(128, 96, false, 2);
    renderer.render(output_world, false, false);
    renderer.settle();
    require(!renderer.reduced_world_active_for_test(),
            "Depth-only world scene unexpectedly switched to reduced extent");
    renderer.capture_zoom_flare_depth(true, zoom_bounds);
    renderer.capture_zoom_flare_depth(false, zoom_bounds);
    renderer.settle();
    require(renderer.zoom_flare_ready_for_test() &&
                renderer.zoom_main_depth_target_for_test() == 0 &&
                renderer.zoom_pass_depth_target_for_test() == 0,
            "Full-extent zoom depth snapshots did not record full target indices");
    renderer.end_gameplay_world();
    renderer.settle();
    require(renderer.live_allocation_count() == mission_allocs &&
                renderer.tracked_device_local_bytes() == mission_bytes,
            "Full-extent zoom depth snapshots triggered allocations");

    // Mixed-extent zoom snapshots (main at reduced extent, zoom pass after
    // promotion to full extent) keep distinct indices without allocating.
    renderer.begin_gameplay_world();
    renderer.render(mission_scene, false, false);
    renderer.settle();
    require(renderer.reduced_world_active_for_test(),
            "Mixed-extent zoom check did not start on reduced world target");
    renderer.capture_zoom_flare_depth(true, zoom_bounds);
    renderer.finish_world();
    require(!renderer.reduced_world_active_for_test(),
            "Mixed-extent zoom check did not promote to full output extent");
    renderer.capture_zoom_flare_depth(false, zoom_bounds);
    renderer.settle();
    require(renderer.zoom_flare_ready_for_test() &&
                renderer.zoom_main_depth_target_for_test() == 1 &&
                renderer.zoom_pass_depth_target_for_test() == 0 &&
                renderer.live_allocation_count() == mission_allocs &&
                renderer.tracked_device_local_bytes() == mission_bytes,
            "Mixed-extent zoom depth snapshots clobbered main index or allocated");
    renderer.end_gameplay_world();
    renderer.settle();

    // Switching back to menus retains the mission set for immediate reuse.
    renderer.render(briefing, false, false);
    renderer.settle();
    require(renderer.frontend_canvas() && renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active(),
            "Switching back to menus did not retain the prepared mission set");
    const auto menu_with_retained_allocs = renderer.live_allocation_count();
    const auto menu_with_retained_bytes = renderer.tracked_device_local_bytes();

    // Repeat prepare_mission_targets with matching config is a no-op.
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.live_allocation_count() == menu_with_retained_allocs &&
                renderer.tracked_device_local_bytes() == menu_with_retained_bytes,
            "Repeated matching mission target preparation reallocated resources");

    // Switching back to mission reuses the retained set with identical counts.
    renderer.render(mission_scene, false, false);
    renderer.settle();
    require(!renderer.frontend_canvas() && !renderer.has_prepared_mission_targets() &&
                renderer.live_allocation_count() == mission_allocs &&
                renderer.tracked_device_local_bytes() == mission_bytes,
            "Returning from menus to mission did not reuse the retained mission set");

    // Return to menus and release the retained mission set cleanly.
    renderer.render(briefing, false, false);
    renderer.settle();
    renderer.release_prepared_mission_targets();
    const auto after_release_allocs = renderer.live_allocation_count();
    const auto after_release_bytes = renderer.tracked_device_local_bytes();
    require(!renderer.has_prepared_mission_targets() &&
                !renderer.mission_heap_budget_active() &&
                renderer.pending_device_local_bytes() == 0 &&
                after_release_allocs == briefing_allocs &&
                after_release_bytes < menu_with_retained_bytes,
            "Releasing prepared mission targets did not restore briefing allocation counts");

    // Repeat prepare + release returns to the exact same steady-state counts.
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active(),
            "Repeated mission target preparation after release failed");
    renderer.release_prepared_mission_targets();
    require(!renderer.has_prepared_mission_targets() &&
                !renderer.mission_heap_budget_active() &&
                renderer.pending_device_local_bytes() == 0 &&
                renderer.live_allocation_count() == after_release_allocs &&
                renderer.tracked_device_local_bytes() == after_release_bytes,
            "Repeated mission target release leaked allocations or tracked bytes");
  }

  // 4. Non-preallocated mixed-extent zoom snapshots bind each captured view
  // cleanly when drawing lens flares (uncaptured opposite slots remain null).
  {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    auto mission_scene = make_clear_scene(128, 96, false);
    const std::array<float, 4> zoom_bounds{0.1f, 0.1f, 0.5f, 0.5f};
    renderer.begin_gameplay_world();
    renderer.render(mission_scene, false, false);
    renderer.settle();
    require(renderer.reduced_world_active_for_test(),
            "Lazy mixed-extent flare check did not start on reduced world target");
    renderer.capture_zoom_flare_depth(true, zoom_bounds);
    renderer.finish_world();
    require(!renderer.reduced_world_active_for_test(),
            "Lazy mixed-extent flare check did not promote to full output extent");
    renderer.capture_zoom_flare_depth(false, zoom_bounds);
    renderer.settle();
    require(renderer.zoom_flare_ready_for_test() &&
                renderer.zoom_main_depth_target_for_test() == 1 &&
                renderer.zoom_pass_depth_target_for_test() == 0,
            "Lazy mixed-extent zoom snapshots did not preserve distinct target indices");
    mw34::flare::Frame flare{};
    flare.sources.push_back({{0.3f, 0.3f}, {1.f, 1.f, 1.f}, 0.5f, 1.f, 0, true});
    flare.weight = 1.f;
    renderer.draw_lens_flares(flare);
    renderer.settle();
    renderer.end_gameplay_world();
    renderer.settle();
  }

  // 4. Mid-mission replacement failure at every stage preserves active targets
  // and mismatched retained mission targets; repeated resize, supersampling,
  // world-scale, success after rejection, zoom validity reset, and 3 reloads.
  {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();
    const auto briefing_allocs = renderer.live_allocation_count();
    const auto mission_cfg = renderer.mission_target_config(true);

    // Prepare and enter mission at 128x96.
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready,
            "Could not prepare initial mission targets for resize preservation check");
    auto mission_128 = make_clear_scene(128, 96, false);
    renderer.begin_gameplay_world();
    renderer.render(mission_128, false, false);
    renderer.settle();
    const std::array<float, 4> zoom_bounds{0.1f, 0.1f, 0.5f, 0.5f};
    renderer.capture_zoom_flare_depth(true, zoom_bounds);
    renderer.capture_zoom_flare_depth(false, zoom_bounds);
    renderer.settle();
    require(renderer.flare_zoom_ready_for_test(),
            "Zoom flare depth snapshot did not become ready before resize check");
    renderer.end_gameplay_world();
    renderer.settle();

    const auto active_allocs = renderer.live_allocation_count();
    const auto active_bytes = renderer.tracked_device_local_bytes();
    const auto active_rw = renderer.raster_width();
    const auto active_rh = renderer.raster_height();
    const auto gen_before_reject = renderer.target_generation();

    // Reject mid-mission prepare_mission_targets at every replacement stage.
    for (const auto kind : kFaultKinds) {
      PreloadFaultInjection fault{};
      fault.fail_target_kind = kind;
      fault.fail_next_target_allocations = 2;
      fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      renderer.set_preload_fault(fault);
      const auto prep = renderer.prepare_mission_targets(160, 120, mission_cfg);
      renderer.set_preload_fault({});
      require(prep == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                  !renderer.has_prepared_mission_targets() &&
                  renderer.has_usable_targets() &&
                  !renderer.frontend_canvas() &&
                  renderer.raster_width() == active_rw &&
                  renderer.raster_height() == active_rh &&
                  renderer.target_generation() == gen_before_reject &&
                  renderer.pending_device_local_bytes() == 0 &&
                  renderer.live_allocation_count() == active_allocs &&
                  renderer.tracked_device_local_bytes() == active_bytes,
              "Mid-mission target replacement failure corrupted active mission targets");
    }

    // Optional try_resize_target, try_set_scale and try_set_world_scale must
    // preserve old targets and mode on OOM.
    {
      PreloadFaultInjection fault{};
      fault.fail_target_kind = TargetFaultKind::resize;
      fault.fail_next_target_allocations = 2;
      fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      renderer.set_preload_fault(fault);
      require(renderer.try_resize_target(160, 120, false) ==
                      Renderer::MissionTargetPrepResult::out_of_device_memory &&
                  renderer.raster_width() == active_rw &&
                  renderer.raster_height() == active_rh &&
                  renderer.live_allocation_count() == active_allocs &&
                  renderer.tracked_device_local_bytes() == active_bytes,
              "Failed optional extent resize did not preserve old targets");

      fault.fail_next_target_allocations = 2;
      renderer.set_preload_fault(fault);
      require(renderer.try_set_scale(1.5f) ==
                      Renderer::MissionTargetPrepResult::out_of_device_memory &&
                  renderer.current_scale() == 1.0f &&
                  renderer.raster_width() == active_rw &&
                  renderer.raster_height() == active_rh &&
                  renderer.live_allocation_count() == active_allocs &&
                  renderer.tracked_device_local_bytes() == active_bytes,
              "Failed optional supersampling change did not preserve old targets and scale");

      fault.fail_next_target_allocations = 2;
      renderer.set_preload_fault(fault);
      require(renderer.try_set_world_scale(100) ==
                      Renderer::MissionTargetPrepResult::out_of_device_memory &&
                  renderer.world_scale_percent_for_test() == 75 &&
                  renderer.live_allocation_count() == active_allocs &&
                  renderer.tracked_device_local_bytes() == active_bytes,
              "Failed optional world-scale change did not preserve old targets and world scale");
      renderer.set_preload_fault({});
    }

    // Switch to menus (parks 128x96 mission set in retained_mission_targets_),
    // then fail replacement for 160x120: mismatched retained targets must survive.
    renderer.render(briefing, false, false);
    renderer.settle();
    require(renderer.frontend_canvas() && renderer.has_prepared_mission_targets(),
            "Switching to menu did not park active mission targets");
    const auto parked_allocs = renderer.live_allocation_count();
    const auto parked_bytes = renderer.tracked_device_local_bytes();
    for (const auto kind : kFaultKinds) {
      PreloadFaultInjection fault{};
      fault.fail_target_kind = kind;
      fault.fail_next_target_allocations = 2;
      fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      renderer.set_preload_fault(fault);
      const auto prep = renderer.prepare_mission_targets(160, 120, mission_cfg);
      renderer.set_preload_fault({});
      require(prep == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                  renderer.has_prepared_mission_targets() &&
                  renderer.mission_heap_budget_active() &&
                  renderer.pending_device_local_bytes() == 0 &&
                  renderer.live_allocation_count() == parked_allocs &&
                  renderer.tracked_device_local_bytes() == parked_bytes,
              "Rejected replacement destroyed mismatched retained mission targets");
    }

    // Success after rejection: 160x120 replaces parked 128x96 and swaps in
    // cleanly, resetting zoom validity and advancing target generation.
    require(renderer.prepare_mission_targets(160, 120, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_prepared_mission_targets(),
            "Success after rejection failed to stage replacement mission targets");
    auto mission_160 = make_clear_scene(160, 120, false);
    renderer.render(mission_160, false, false);
    renderer.settle();
    require(!renderer.frontend_canvas() && !renderer.has_prepared_mission_targets() &&
                renderer.raster_width() == 160 && renderer.raster_height() == 120 &&
                !renderer.flare_zoom_ready_for_test() &&
                renderer.target_generation() > gen_before_reject,
            "Swapping replacement mission targets did not update extent or reset zoom validity");

    // Repeated resize + world-scale toggle + supersampling change.
    for (const auto extent : {std::array{96U, 72U}, std::array{144U, 108U}, std::array{128U, 96U}}) {
      require(renderer.try_resize_target(extent[0], extent[1], false) ==
                      Renderer::MissionTargetPrepResult::ready &&
                  renderer.raster_width() == extent[0] &&
                  renderer.raster_height() == extent[1] &&
                  !renderer.flare_zoom_ready_for_test(),
              "Repeated target resize did not succeed cleanly");
    }
    require(renderer.try_set_world_scale(100) == Renderer::MissionTargetPrepResult::ready &&
                renderer.world_scale_percent_for_test() == 100 &&
                renderer.try_set_world_scale(75) == Renderer::MissionTargetPrepResult::ready &&
                renderer.world_scale_percent_for_test() == 75,
            "World-scale target transaction did not round-trip cleanly");
    require(renderer.try_set_scale(1.25f) == Renderer::MissionTargetPrepResult::ready &&
                renderer.current_scale() == 1.25f &&
                renderer.mission_target_config().scale == 1.25f &&
                renderer.try_set_scale(1.0f) == Renderer::MissionTargetPrepResult::ready &&
                renderer.current_scale() == 1.0f,
            "Supersampling target transaction did not round-trip cleanly");

    // Three full mission reload cycles return to exact briefing baseline.
    for (int reload = 0; reload < 3; ++reload) {
      renderer.render(briefing, false, false);
      renderer.settle();
      renderer.release_prepared_mission_targets();
      require(!renderer.has_prepared_mission_targets() &&
                  !renderer.mission_heap_budget_active() &&
                  renderer.live_allocation_count() == briefing_allocs,
              "Mission reload cleanup did not return to briefing allocation baseline");
      require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                  Renderer::MissionTargetPrepResult::ready,
              "Mission reload prepare_mission_targets failed");
      renderer.render(mission_128, false, false);
      renderer.settle();
      require(!renderer.frontend_canvas() && renderer.raster_width() == 128 &&
                  renderer.raster_height() == 96,
              "Mission reload did not activate prepared mission targets");
    }
    renderer.render(briefing, false, false);
    renderer.settle();
    renderer.release_prepared_mission_targets();
    require(renderer.live_allocation_count() == briefing_allocs &&
                renderer.pending_device_local_bytes() == 0,
            "Final mission reload release leaked allocations");
  }

  // 5. Generic non-frontend target at the same size must still consume a
  // staged mission target set on render or try_resize_target, stay allocation-
  // free across repeated zoom captures, and keep a newer retained mission set
  // across a frontend transition.
  {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    auto generic_nonfrontend = make_clear_scene(128, 96, false);
    renderer.render(generic_nonfrontend, false, false);
    renderer.settle();
    require(!renderer.frontend_canvas() && !renderer.has_prepared_mission_targets() &&
                !renderer.mission_heap_budget_active() && renderer.raster_width() == 128 &&
                renderer.raster_height() == 96,
            "Same-size mission swap fixture did not start with generic non-frontend targets");
    const auto gen_before_swap = renderer.target_generation();

    const auto mission_cfg = renderer.mission_target_config(true);
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active(),
            "Staging mission targets over same-size generic targets failed");

    // Rendering at the same non-frontend extent must consume the retained set.
    renderer.begin_gameplay_world();
    renderer.render(generic_nonfrontend, false, false);
    renderer.settle();
    require(!renderer.frontend_canvas() && !renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active() &&
                renderer.target_generation() > gen_before_swap &&
                renderer.raster_width() == 96 && renderer.raster_height() == 72,
            "Same-size non-frontend render did not consume retained mission targets");

    const auto mission_allocs = renderer.live_allocation_count();
    const auto mission_bytes = renderer.tracked_device_local_bytes();
    const auto mission_gen = renderer.target_generation();
    const std::array<float, 4> zoom_bounds{0.1f, 0.1f, 0.5f, 0.5f};

    for (int i = 0; i < 3; ++i) {
      renderer.capture_zoom_flare_depth(true, zoom_bounds);
      renderer.capture_zoom_flare_depth(false, zoom_bounds);
      renderer.settle();
      require(renderer.flare_zoom_ready_for_test() &&
                  renderer.live_allocation_count() == mission_allocs &&
                  renderer.tracked_device_local_bytes() == mission_bytes &&
                  renderer.target_generation() == mission_gen,
              "Repeated reduced-extent zoom after same-size swap grew target allocations");
    }
    renderer.end_gameplay_world();
    renderer.settle();
    require(renderer.raster_width() == 128 && renderer.raster_height() == 96,
            "Same-size mission swap did not restore the output extent after the 75% world pass");

    renderer.begin_gameplay_world();
    auto output_world = make_clear_scene(128, 96, false, 2);
    renderer.render(output_world, false, false);
    renderer.settle();
    for (int i = 0; i < 3; ++i) {
      renderer.capture_zoom_flare_depth(true, zoom_bounds);
      renderer.capture_zoom_flare_depth(false, zoom_bounds);
      renderer.settle();
      require(renderer.flare_zoom_ready_for_test() &&
                  renderer.live_allocation_count() == mission_allocs &&
                  renderer.tracked_device_local_bytes() == mission_bytes &&
                  renderer.target_generation() == mission_gen,
              "Repeated full-extent zoom after same-size swap grew target allocations");
    }
    renderer.end_gameplay_world();
    renderer.settle();

    // Stage a newer 160x120 mission while 128x96 is active, transition to a
    // frontend canvas, and verify the newer retained set survives and swaps in
    // without allocating.
    require(renderer.prepare_mission_targets(160, 120, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_prepared_mission_targets(),
            "Staging newer replacement mission targets before frontend transition failed");
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();
    require(renderer.frontend_canvas() && renderer.has_prepared_mission_targets() &&
                renderer.mission_heap_budget_active(),
            "Frontend transition dropped newer retained mission targets");

    PreloadFaultInjection no_alloc_fault{};
    no_alloc_fault.fail_target_kind = TargetFaultKind::resize;
    no_alloc_fault.fail_next_target_allocations = 2;
    no_alloc_fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    renderer.set_preload_fault(no_alloc_fault);
    const auto swap_160 = renderer.try_resize_target(160, 120, false);
    renderer.set_preload_fault({});
    require(swap_160 == Renderer::MissionTargetPrepResult::ready &&
                !renderer.frontend_canvas() && !renderer.has_prepared_mission_targets() &&
                renderer.raster_width() == 160 && renderer.raster_height() == 120,
            "Frontend transition overwrote newer retained mission set with old active targets");

    // Same-size try_resize_target over generic non-frontend targets also
    // consumes a matching retained mission set without allocating.
    Renderer generic_renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                              make_config());
    generic_renderer.render(generic_nonfrontend, false, false);
    generic_renderer.settle();
    const auto generic_gen = generic_renderer.target_generation();
    const auto generic_mission_cfg = generic_renderer.mission_target_config(true);
    require(generic_renderer.prepare_mission_targets(128, 96, generic_mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                generic_renderer.has_prepared_mission_targets(),
            "Staging mission targets before same-size try_resize_target failed");
    generic_renderer.set_preload_fault(no_alloc_fault);
    const auto swap_same = generic_renderer.try_resize_target(128, 96, false);
    generic_renderer.set_preload_fault({});
    require(swap_same == Renderer::MissionTargetPrepResult::ready &&
                !generic_renderer.frontend_canvas() &&
                !generic_renderer.has_prepared_mission_targets() &&
                generic_renderer.target_generation() > generic_gen &&
                generic_renderer.raster_width() == 128 &&
                generic_renderer.raster_height() == 96,
            "Same-size try_resize_target did not consume retained mission targets");
  }

  // 6. Development-only optional upload cap parser, admission, unconstrained
  // vs capped comparison, repeated zoom zero growth, flare depth snapshots,
  // distance-fade backdrops, unaffected pixels and pass ordering (#1077).
  {
    const auto unset_cap = parse_zoom_cap_mib(nullptr);
    require(!unset_cap.present && unset_cap.valid && unset_cap.mib == 0 &&
                unset_cap.bytes == 0,
            "Unset MW3_TEST_ZOOM_CAP_MIB must parse as inactive and valid");
    const auto min_cap = parse_zoom_cap_mib("1");
    require(min_cap.present && min_cap.valid && min_cap.mib == kMinZoomCapMiB &&
                min_cap.bytes == 1048576ULL,
            "Minimum MW3_TEST_ZOOM_CAP_MIB did not parse cleanly");
    const auto mid_cap = parse_zoom_cap_mib("256");
    require(mid_cap.present && mid_cap.valid && mid_cap.mib == 256ULL &&
                mid_cap.bytes == 256ULL * 1024ULL * 1024ULL,
            "Valid MW3_TEST_ZOOM_CAP_MIB did not convert to bytes");
    const auto max_cap = parse_zoom_cap_mib("1048576");
    require(max_cap.present && max_cap.valid && max_cap.mib == kMaxZoomCapMiB &&
                max_cap.bytes == kMaxZoomCapMiB * 1024ULL * 1024ULL,
            "Maximum MW3_TEST_ZOOM_CAP_MIB did not parse cleanly");
    for (const char *bad : {"", "0", "-1", "+64", " 64", "64 ", "64m", "12.5",
                            "1048577", "99999999999999999999999"}) {
      const auto parsed = parse_zoom_cap_mib(bad);
      require(parsed.present && !parsed.valid && parsed.mib == 0 && parsed.bytes == 0,
              "Invalid MW3_TEST_ZOOM_CAP_MIB input was not rejected");
    }
    constexpr std::uint64_t kMaxU64 = std::numeric_limits<std::uint64_t>::max();
    require(optional_upload_fits_cap(0, kMaxU64, kMaxU64, kMaxU64) &&
                optional_upload_fits_cap(200, 100, 50, 50) &&
                !optional_upload_fits_cap(200, 100, 50, 51) &&
                !optional_upload_fits_cap(1000, kMaxU64, 0, 1) &&
                !optional_upload_fits_cap(1000, 100, kMaxU64, 1),
            "Optional upload cap preflight boundary or overflow check failed");

#ifndef MW3_PACKAGE_BUILD
    struct RestoreZoomEnv {
      struct Entry {
        const char *name;
        std::optional<std::string> previous;
      } entries[3];
      RestoreZoomEnv() {
        const std::array<const char *, 3> names{
            "MW3_TEST_ZOOM_CAP_MIB", "MW3_TEST_ZOOM_STATS", "MW3_TEST_VRAM_BUDGET_MB"};
        for (std::size_t i = 0; i < names.size(); ++i) {
          entries[i].name = names[i];
          if (const char *v = std::getenv(names[i]))
            entries[i].previous = v;
        }
      }
      ~RestoreZoomEnv() {
        for (const auto &entry : entries)
          local_light_test_env(entry.name, entry.previous ? entry.previous->c_str() : nullptr);
      }
    } restore_zoom_env;

    local_light_test_env("MW3_TEST_VRAM_BUDGET_MB", "512");
    local_light_test_env("MW3_TEST_ZOOM_CAP_MIB", "64");
    local_light_test_env("MW3_TEST_ZOOM_STATS", "1");
    const auto valid_bridge = cc_mw3_re::configure_bridge(
        sdlfe::RendererBackend::core_critical_wsi, {}, {});
    require(valid_bridge.test_vram_budget_mb == 512,
            "MW3_TEST_VRAM_BUDGET_MB behavior changed under zoom cap env");

    for (const char *bad_cap : {"0", "-5", "abc", "1048577"}) {
      local_light_test_env("MW3_TEST_ZOOM_CAP_MIB", bad_cap);
      bool rejected = false;
      try {
        (void)cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, {});
      } catch (const std::runtime_error &) {
        rejected = true;
      }
      require(rejected, "configure_bridge accepted invalid MW3_TEST_ZOOM_CAP_MIB");
    }
    local_light_test_env("MW3_TEST_ZOOM_CAP_MIB", nullptr);
    for (const char *bad_stats : {"2", "yes"}) {
      local_light_test_env("MW3_TEST_ZOOM_STATS", bad_stats);
      bool rejected = false;
      try {
        (void)cc_mw3_re::configure_bridge(sdlfe::RendererBackend::core_critical_wsi, {}, {});
      } catch (const std::runtime_error &) {
        rejected = true;
      }
      require(rejected, "configure_bridge accepted invalid MW3_TEST_ZOOM_STATS");
    }
    local_light_test_env("MW3_TEST_ZOOM_STATS", nullptr);
#endif

    // Unconstrained vs capped optional uploads and repeated zoom under tight cap.
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, true, {}, false,
                      make_config());
    renderer.set_preload_memory_block_cap_for_test(1);
    renderer.set_zoom_stats_enabled(true);
    const auto mission_cfg = renderer.mission_target_config(true);
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready,
            "Mission target preparation failed before capped zoom stress check");
    auto main_scene = make_clear_scene(128, 96, false, 3);
    renderer.begin_gameplay_world();
    renderer.render(main_scene, false, false);
    renderer.end_gameplay_world();
    renderer.settle();

    // Unconstrained optional preload succeeds cleanly.
    renderer.begin_preload();
    require(renderer.preload_texture(make_texture(0x10772001ULL)),
            "Unconstrained optional preload texture failed");
    renderer.finalize_preload();
    renderer.end_preload();
    require(renderer.texture_resident(0x10772001ULL) &&
                renderer.zoom_vram_stats().denied_optional_uploads == 0,
            "Unconstrained optional preload did not complete without denials");

    // Cap optional uploads at current residency so new optional uploads are
    // denied cleanly without unhandled failures while zoom targets stay intact.
    renderer.set_optional_upload_cap_bytes(renderer.tracked_device_local_bytes());
    renderer.reset_preload();
    renderer.begin_preload();
    require(!renderer.preload_texture(make_texture(0x10772002ULL)) &&
                renderer.preload_stopped() &&
                renderer.preload_stop_info().reason == PreloadStopReason::budget_denied,
            "Capped optional preload texture was not cleanly budget-denied");
    renderer.finalize_preload();
    renderer.end_preload();
    const auto denied_after_preload = renderer.zoom_vram_stats().denied_optional_uploads;
    require(!renderer.texture_resident(0x10772002ULL) && denied_after_preload >= 1,
            "Capped optional preload denial did not record skipped optional count");

    // Play-time optional model upload under tight cap must deny cleanly without throwing.
    auto play_model = std::make_shared<ModelGeometry>();
    play_model->key = 0x10773001ULL;
    play_model->hash = 1;
    play_model->vertices.resize(3);
    auto play_scene = make_clear_scene(128, 96, false, 3);
    play_scene.model_warmup.push_back(play_model);
    renderer.begin_gameplay_world();
    renderer.render(play_scene, false, false);
    renderer.end_gameplay_world();
    renderer.settle();
    require(!renderer.model_uploaded(play_model->key) &&
                renderer.zoom_vram_stats().denied_optional_uploads > denied_after_preload,
            "Capped play-time optional model upload was not cleanly denied");

    // Warm the host-visible readback buffer before measuring zoom-cycle invariance.
    auto warmup_readback = make_clear_scene(128, 96, false, 0);
    warmup_readback.color.resize(128u * 96u);
    warmup_readback.depth.resize(128u * 96u);
    renderer.render(warmup_readback, false, true);
    renderer.settle();

    // Repeated zoom open/close cycles under cap: zero new target allocations,
    // both flare depth inputs and distance-fade backdrops retained, unaffected
    // pixels and pass ordering preserved.
    const auto base_stats = renderer.zoom_vram_stats();
    const auto base_live_allocs = renderer.live_allocation_count();
    const auto base_tracked_bytes = renderer.tracked_device_local_bytes();
    const auto base_gen = renderer.target_generation();
    const std::array<float, 4> zoom_bounds{0.125f, 0.125f, 0.5f, 0.5f};

    Scene zoom_pass{};
    zoom_pass.width = 128;
    zoom_pass.height = 96;
    zoom_pass.has_depth = true;
    Clear zoom_clear{};
    zoom_clear.flags = 3;
    zoom_clear.color[0] = 0.1f;
    zoom_clear.color[1] = 0.9f;
    zoom_clear.color[2] = 0.1f;
    zoom_clear.color[3] = 1.f;
    zoom_clear.z = 0.25f;
    zoom_clear.rects.push_back({{16, 12}, {48, 36}});
    zoom_pass.clears.push_back(zoom_clear);
    zoom_pass.order.push_back({true, 0});

    for (int cycle = 0; cycle < 3; ++cycle) {
      renderer.begin_gameplay_world();
      renderer.render(main_scene, false, false);
      renderer.capture_zoom_flare_depth(true, zoom_bounds);
      renderer.render(zoom_pass, false, false);
      renderer.capture_zoom_flare_depth(false, zoom_bounds);
      renderer.settle();
      require(renderer.flare_zoom_ready_for_test() &&
                  renderer.zoom_vram_stats().both_depth_snapshots_valid &&
                  renderer.distance_fade_backdrops_valid_for_test(),
              "Capped zoom cycle lost flare depth snapshots or distance-fade backdrops");
      renderer.end_gameplay_world();
      renderer.settle();

      auto readback = warmup_readback;
      renderer.render(readback, false, true);
      renderer.settle();
      require(readback.color.size() == 128u * 96u,
              "Capped zoom readback returned unexpected pixel count");
      const std::uint16_t inside_zoom = readback.color[24u * 128u + 32u];
      const std::uint16_t outside_zoom = readback.color[80u * 128u + 100u];
      const unsigned inside_g = (inside_zoom >> 5) & 0x3fu;
      const unsigned outside_g = (outside_zoom >> 5) & 0x3fu;
      const unsigned outside_b = outside_zoom & 0x1fu;
      require(inside_zoom != outside_zoom && inside_g > 45u &&
                  outside_g < 30u && outside_b >= 10u,
              "Capped zoom pass ordering or unaffected pixels were corrupted");

      // Closing transition frame (no zoom capture).
      renderer.begin_gameplay_world();
      renderer.render(main_scene, false, false);
      renderer.end_gameplay_world();
      renderer.settle();
    }

    const auto final_stats = renderer.zoom_vram_stats();
    require(final_stats.zoom_open_transitions == 3 &&
                final_stats.zoom_close_transitions == 3 &&
                final_stats.zoom_target_alloc_growth == 0 &&
                final_stats.zoom_allocs_unchanged &&
                final_stats.target_allocations == base_stats.target_allocations &&
                final_stats.both_depth_snapshots_valid &&
                final_stats.peak_tracked_device_local_bytes >= base_tracked_bytes &&
                renderer.live_allocation_count() == base_live_allocs &&
                renderer.tracked_device_local_bytes() == base_tracked_bytes &&
                renderer.target_generation() == base_gen,
            "Repeated zoom under constrained VRAM grew allocations or broke stats");
  }

  // 7. Resize during briefing / initial launch mismatch and prospective
  // auto-sizing geometry (#1077 review rework).
  {
    // 7a. Briefing (frontend) active + retained 128x96 mission set (flare sky
    // enabled), then gameplay starts at mismatched 160x120. OOM must refuse
    // without admitting generic gameplay; retry must stage full mission set
    // including flare sky and drop the stale mismatched retained set.
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();
    const auto mission_cfg = renderer.mission_target_config(true);
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_prepared_mission_targets() && renderer.frontend_canvas(),
            "Briefing resize fixture failed to stage initial 128x96 mission set");
    const auto briefing_allocs = renderer.live_allocation_count();
    const auto briefing_bytes = renderer.tracked_device_local_bytes();

    PreloadFaultInjection oom{};
    oom.fail_target_kind = TargetFaultKind::zoom_main_depth;
    oom.fail_next_target_allocations = 2;
    oom.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    renderer.set_preload_fault(oom);
    const auto refused = renderer.try_resize_target(160, 120, false);
    renderer.set_preload_fault({});
    require(refused == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                renderer.frontend_canvas() && !renderer.has_usable_mission_targets() &&
                !renderer.active_mission_targets_for_test() &&
                renderer.has_prepared_mission_targets() &&
                renderer.live_allocation_count() == briefing_allocs &&
                renderer.tracked_device_local_bytes() == briefing_bytes,
            "Mismatched briefing->gameplay OOM admitted generic gameplay or leaked targets");

    require(renderer.try_resize_target(160, 120, false) ==
                Renderer::MissionTargetPrepResult::ready &&
                !renderer.frontend_canvas() && renderer.has_usable_mission_targets() &&
                renderer.active_mission_targets_for_test() &&
                renderer.active_mission_flare_sky_for_test() &&
                !renderer.has_prepared_mission_targets() &&
                renderer.raster_width() == 160 && renderer.raster_height() == 120,
            "Mismatched briefing->gameplay did not stage full mission set with flare sky");
    const auto mission_160_allocs = renderer.live_allocation_count();
    const auto mission_160_bytes = renderer.tracked_device_local_bytes();
    const std::array<float, 4> zoom_bounds{0.1f, 0.1f, 0.5f, 0.5f};
    auto mission_160 = make_clear_scene(160, 120, false);
    renderer.begin_gameplay_world();
    renderer.render(mission_160, false, false);
    renderer.capture_zoom_flare_depth(true, zoom_bounds);
    renderer.capture_zoom_flare_depth(false, zoom_bounds);
    renderer.end_gameplay_world();
    renderer.settle();
    require(renderer.flare_zoom_ready_for_test() &&
                renderer.live_allocation_count() == mission_160_allocs &&
                renderer.tracked_device_local_bytes() == mission_160_bytes,
            "Staged 160x120 mission set after briefing resize allocated during zoom");

    // Menu transition from active 160x120 mission target remains preserved.
    require(renderer.try_resize_target(64, 64, true) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.frontend_canvas() && renderer.has_prepared_mission_targets() &&
                !renderer.has_usable_mission_targets(),
            "Menu transition did not park active 160x120 mission targets");

    // 7b. Generic non-frontend target already at 160x120 + retained 128x96
    // mission set (dimension mismatch): try_resize_target(160, 120, false)
    // must never short-circuit and admit generic gameplay.
    Renderer generic(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                     make_config());
    generic.render(mission_160, false, false);
    generic.settle();
    require(!generic.frontend_canvas() && !generic.active_mission_targets_for_test() &&
                !generic.has_usable_mission_targets(),
            "Generic mismatch fixture did not start on a generic non-frontend target");
    const auto generic_cfg = generic.mission_target_config(true);
    require(generic.prepare_mission_targets(128, 96, generic_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                generic.has_prepared_mission_targets(),
            "Generic mismatch fixture failed to stage 128x96 retained set");
    const auto generic_allocs = generic.live_allocation_count();
    const auto generic_bytes = generic.tracked_device_local_bytes();

    oom.fail_next_target_allocations = 2;
    generic.set_preload_fault(oom);
    const auto generic_refused = generic.try_resize_target(160, 120, false);
    generic.set_preload_fault({});
    require(generic_refused == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                !generic.has_usable_mission_targets() &&
                !generic.active_mission_targets_for_test() &&
                generic.has_prepared_mission_targets() &&
                generic.live_allocation_count() == generic_allocs &&
                generic.tracked_device_local_bytes() == generic_bytes,
            "Same-extent generic target with mismatched retained set was admitted on OOM");

    require(generic.try_resize_target(160, 120, false) ==
                Renderer::MissionTargetPrepResult::ready &&
                generic.has_usable_mission_targets() &&
                generic.active_mission_targets_for_test() &&
                generic.active_mission_flare_sky_for_test() &&
                !generic.has_prepared_mission_targets(),
            "Same-extent generic target with mismatched retained set did not upgrade to full mission set");

    // 7c. Prospective SDL auto-size geometry (usable bounds, hidden, DPI,
    // fixed --window, fullscreen).
    sdlfe::FrameShape mode6{};
    mode6.frame_w = 800;
    mode6.frame_h = 600;
    mode6.fit = true;
    int pw = 0, ph = 0;
    require(sdlfe::prospective_auto_window_size(mode6, true, false, false, 2560, 1440, &pw, &ph) &&
                pw == 1600 && ph == 1200,
            "Large desktop auto-size did not double 800x600 to 1600x1200");
    require(sdlfe::prospective_auto_window_size(mode6, true, false, false, 1920, 1080, &pw, &ph) &&
                pw == 1296 && ph == 972,
            "Visible usable bounds clamp did not shrink 1600x1200 to 90% height");
    require(sdlfe::prospective_auto_window_size(mode6, true, false, true, 1920, 1080, &pw, &ph) &&
                pw == 1600 && ph == 1200,
            "Hidden window auto-size unexpectedly clamped to usable bounds");
    int px_w = 0, px_h = 0;
    sdlfe::scale_window_points_to_pixels(1600, 1200, 1.5f, &px_w, &px_h);
    require(px_w == 2400 && px_h == 1800,
            "DPI scaling did not convert prospective points to drawable pixels");
    require(!sdlfe::prospective_auto_window_size(mode6, false, false, false, 2560, 1440, &pw, &ph) &&
                !sdlfe::prospective_auto_window_size(mode6, true, true, false, 2560, 1440, &pw, &ph),
            "Fixed --window or fullscreen must not report auto-size");
  }

  // 8. Different-size pause frontend parking preserves the last working mission
  // target set (including zoom views) across speculative prospective choices
  // and failed actual validation under a sustained allocation fault, returns to
  // the old mission set without reallocating, allows subsequent resize to
  // succeed, and leaves no leaks (#1077 pass 3).
  {
    Renderer renderer(Renderer::ColorTarget::rgba8, {}, {1, 1, 1, true}, false, {}, false,
                      make_config());
    auto briefing = make_clear_scene(64, 64, true);
    renderer.render(briefing, false, false);
    renderer.settle();
    const auto briefing_allocs = renderer.live_allocation_count();
    const auto briefing_bytes = renderer.tracked_device_local_bytes();

    const auto mission_cfg = renderer.mission_target_config(true);
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_retained_mission_targets() &&
                !renderer.has_speculative_mission_targets(),
            "Speculative parking fixture failed to prepare initial 128x96 mission set");

    auto mission_128 = make_clear_scene(128, 96, false);
    const std::array<float, 4> zoom_bounds{0.1f, 0.1f, 0.5f, 0.5f};
    renderer.begin_gameplay_world();
    renderer.render(mission_128, false, false);
    renderer.capture_zoom_flare_depth(true, zoom_bounds);
    renderer.capture_zoom_flare_depth(false, zoom_bounds);
    renderer.end_gameplay_world();
    renderer.settle();
    require(!renderer.frontend_canvas() && renderer.has_usable_mission_targets() &&
                !renderer.has_prepared_mission_targets() &&
                renderer.flare_zoom_ready_for_test() &&
                renderer.raster_width() == 128 && renderer.raster_height() == 96,
            "Speculative parking fixture did not enter 128x96 mission with zoom views");
    const auto mission_128_allocs = renderer.live_allocation_count();
    const auto mission_128_bytes = renderer.tracked_device_local_bytes();

    // Different-size pause frontend parks active 128x96 mission targets.
    require(renderer.try_resize_target(64, 64, true) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.frontend_canvas() && renderer.has_retained_mission_targets() &&
                !renderer.has_speculative_mission_targets() &&
                renderer.raster_width() == 64 && renderer.raster_height() == 64,
            "Different-size pause frontend did not park active 128x96 mission targets");
    const auto parked_allocs = renderer.live_allocation_count();
    const auto parked_bytes = renderer.tracked_device_local_bytes();

    // Multiple prospective choices stage into speculative storage without
    // destroying the parked 128x96 working set or leaking superseded choices.
    require(renderer.prepare_mission_targets(144, 108, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_retained_mission_targets() &&
                renderer.has_speculative_mission_targets(),
            "First prospective choice did not stage into speculative storage");
    require(renderer.prepare_mission_targets(160, 120, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_retained_mission_targets() &&
                renderer.has_speculative_mission_targets(),
            "Second prospective choice did not replace speculative storage cleanly");

    // Actual SDL drawable diverges (192x144) and fails under a sustained
    // allocation fault: speculative 160x120 is discarded, parked 128x96
    // remains intact with exact parked allocation counts.
    PreloadFaultInjection sustained_oom{};
    sustained_oom.fail_target_kind = TargetFaultKind::resize;
    sustained_oom.fail_next_target_allocations = 100;
    sustained_oom.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    renderer.set_preload_fault(sustained_oom);
    const auto actual_refused = renderer.prepare_mission_targets(192, 144, mission_cfg);
    require(actual_refused == Renderer::MissionTargetPrepResult::out_of_device_memory &&
                renderer.frontend_canvas() && renderer.has_retained_mission_targets() &&
                !renderer.has_speculative_mission_targets() &&
                renderer.pending_device_local_bytes() == 0 &&
                renderer.live_allocation_count() == parked_allocs &&
                renderer.tracked_device_local_bytes() == parked_bytes,
            "Failed actual validation destroyed parked set or leaked speculative targets");

    // While the sustained allocation fault is still armed, restoring the old
    // 128x96 mission set and running zoom succeeds with zero new allocations.
    const auto target_allocs_before_restore = renderer.zoom_vram_stats().target_allocations;
    require(renderer.prepare_mission_targets(128, 96, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.try_resize_target(128, 96, false) ==
                    Renderer::MissionTargetPrepResult::ready &&
                !renderer.frontend_canvas() && renderer.has_usable_mission_targets() &&
                !renderer.has_prepared_mission_targets() &&
                renderer.raster_width() == 128 && renderer.raster_height() == 96 &&
                renderer.zoom_vram_stats().target_allocations == target_allocs_before_restore &&
                renderer.live_allocation_count() == mission_128_allocs &&
                renderer.tracked_device_local_bytes() == mission_128_bytes,
            "Restoring parked 128x96 mission set under sustained fault reallocated or failed");
    renderer.begin_gameplay_world();
    renderer.render(mission_128, false, false);
    renderer.capture_zoom_flare_depth(true, zoom_bounds);
    renderer.capture_zoom_flare_depth(false, zoom_bounds);
    renderer.end_gameplay_world();
    renderer.settle();
    require(renderer.flare_zoom_ready_for_test() &&
                renderer.zoom_vram_stats().target_allocations == target_allocs_before_restore &&
                renderer.live_allocation_count() == mission_128_allocs &&
                renderer.tracked_device_local_bytes() == mission_128_bytes,
            "Restored 128x96 mission set allocated targets during zoom under sustained fault");

    // Clear the fault: a subsequent resize to 160x120 succeeds cleanly.
    renderer.set_preload_fault({});
    require(renderer.prepare_mission_targets(160, 120, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_speculative_mission_targets() &&
                !renderer.has_retained_mission_targets() &&
                renderer.try_resize_target(160, 120, false) ==
                    Renderer::MissionTargetPrepResult::ready &&
                !renderer.frontend_canvas() && renderer.has_usable_mission_targets() &&
                !renderer.has_prepared_mission_targets() &&
                renderer.raster_width() == 160 && renderer.raster_height() == 120,
            "Subsequent resize to 160x120 failed after parked rollback");
    const auto mission_160_allocs = renderer.live_allocation_count();
    const auto mission_160_bytes = renderer.tracked_device_local_bytes();

    // Shift+V rollback while live at 160x120: prospective 192x144 stages into
    // speculative storage, actual 208x156 fails under sustained fault, live
    // 160x120 remains active with zero leaked speculative allocations.
    require(renderer.prepare_mission_targets(192, 144, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_speculative_mission_targets(),
            "Live prospective staging before Shift+V rollback failed");
    renderer.set_preload_fault(sustained_oom);
    require(renderer.prepare_mission_targets(208, 156, mission_cfg) ==
                Renderer::MissionTargetPrepResult::out_of_device_memory &&
                !renderer.frontend_canvas() && renderer.has_usable_mission_targets() &&
                !renderer.has_prepared_mission_targets() &&
                renderer.raster_width() == 160 && renderer.raster_height() == 120 &&
                renderer.live_allocation_count() == mission_160_allocs &&
                renderer.tracked_device_local_bytes() == mission_160_bytes,
            "Live Shift+V rollback corrupted active 160x120 targets or leaked speculative set");
    renderer.set_preload_fault({});

    // Unload releases all parked and speculative storage back to exact briefing baseline.
    renderer.render(briefing, false, false);
    renderer.settle();
    require(renderer.prepare_mission_targets(192, 144, mission_cfg) ==
                Renderer::MissionTargetPrepResult::ready &&
                renderer.has_retained_mission_targets() &&
                renderer.has_speculative_mission_targets(),
            "Could not stage both retained and speculative sets before unload cleanup check");
    renderer.release_prepared_mission_targets();
    require(!renderer.has_prepared_mission_targets() &&
                !renderer.mission_heap_budget_active() &&
                renderer.pending_device_local_bytes() == 0 &&
                renderer.live_allocation_count() == briefing_allocs &&
                renderer.tracked_device_local_bytes() == briefing_bytes,
            "Unload cleanup leaked retained or speculative mission targets");
  }

  std::fprintf(stderr, "check_mission_target_transaction: passed\n");
}

void check_frame_renderer_menu_handoff(sdlfe::RendererBackend backend) {
  {
    class FakeRender3D final : public platform::Render3D {
     public:
      int32_t create_texture(int width, int height, const uint8_t* rgba, uint8_t type) override { return 0; }
      void release_texture(int32_t handle) override {}
      void update_texture(int32_t handle, int width, int height, const uint8_t* rgba) override {}
      void set_viewport(int x, int y, int width, int height) override {}
      void clear(bool color, uint8_t r, uint8_t g, uint8_t b) override {}
      void begin_scene() override {}
      void end_scene() override {}
      void draw(platform::Primitive type, const platform::TLVertex* vertices, int count, const platform::DrawState& state) override {}
      void set_fog_color(uint8_t r, uint8_t g, uint8_t b) override {}
      void present() override {}

      bool set_frontend_canvas(bool active) override {
        bool prev = previous_;
        previous_ = active;
        if (!active) {
          throw std::runtime_error("flush rejected");
        }
        return prev;
      }

      void abandon_producer_work() noexcept override {
        abandonment_count++;
        pending = false;
      }

      bool previous_ = false;
      int abandonment_count = 0;
      bool pending = true;
    };

    FakeRender3D render;
    const bool prev = render.previous_;

    {
      platform::FrontendCanvasScope scope(&render, true);
      try {
        scope.restore();
        require(false, "restore did not rethrow");
      } catch (const std::runtime_error& e) {
        require(std::string(e.what()) == "flush rejected", "restore did not throw correct exception");
        require(render.previous_ == prev, "previous bool not restored");
        require(render.abandonment_count == 1, "abandonment count incorrect");
      }
    }

    require(!render.pending && render.abandonment_count == 1, "Failed canvas replayed on destruction");
    render.pending = true;
    try {
      platform::FrontendCanvasScope scope(&render, true);
      throw std::runtime_error("outer");
    } catch (const std::runtime_error& e) {
      require(std::string(e.what()) == "outer", "outer exception not preserved");
      require(render.previous_ == prev, "previous bool not restored");
      require(!render.pending && render.abandonment_count == 2, "abandonment count incorrect");
    }
  }
  auto *window = SDL_CreateWindow(
      "Core Critical menu handoff check", 160, 120,
      SDL_WINDOW_HIDDEN |
          (backend == sdlfe::RendererBackend::core_critical_wsi ? SDL_WINDOW_VULKAN : 0));
  require(window != nullptr, SDL_GetError());
  struct WindowGuard {
    SDL_Window *handle;
    ~WindowGuard() {
      if (handle)
        SDL_DestroyWindow(handle);
    }
  } guard{window};

  int win_w = 0, win_h = 0;
  require(SDL_GetWindowSizeInPixels(window, &win_w, &win_h) && win_w > win_h && win_h >= 32,
          "Menu handoff check requires a 4:3 hidden window");

  sdlfe::FrameShape menu_shape{};
  menu_shape.frame_w = 1;
  menu_shape.frame_h = 1;
  menu_shape.fit = true;
  const auto menu_fit = sdlfe::fit_rect(float(win_w), float(win_h), menu_shape);
  const unsigned menu_w = unsigned(std::max(1.0f, menu_fit.w));
  const unsigned menu_h = unsigned(std::max(1.0f, menu_fit.h));

  sdlfe::FrameShape gameplay_shape{};
  gameplay_shape.frame_w = 4;
  gameplay_shape.frame_h = 3;
  gameplay_shape.fit = true;
  const auto gameplay_fit = sdlfe::fit_rect(float(win_w), float(win_h), gameplay_shape);
  const unsigned gameplay_w = unsigned(std::max(1.0f, gameplay_fit.w));
  const unsigned gameplay_h = unsigned(std::max(1.0f, gameplay_fit.h));
  require(menu_w != gameplay_w || menu_h != gameplay_h,
          "Menu handoff check requires distinct menu and gameplay target sizes");

  const auto check_handoff = [&](bool render_thread, unsigned samples_x) {
    sdlfe::CoreCriticalAssets assets{};
    assets.render_thread = render_thread;
    assets.world_scale_percent = samples_x == 1 ? 75 : 100;
    assets.lens_flare_explicit = true;
    assets.lens_flare = true;
    sdlfe::CoreCriticalQuality quality{};
    quality.antialiasing = samples_x == 1 ? "off" : "ssaa2";
    auto renderer = cc_mw3_re::make_renderer(window, backend, quality, assets);
    require(renderer && renderer->ok(), "Menu handoff check failed to create FrameRenderer");

    sdlfe::FrameShape shape = menu_shape;
    renderer->set_shape(&shape);

    sdlfe::HudOptions hud_opts{};
    hud_opts.mode = "original";
    hud_opts.menu_background_renderer = "cpu";
    sdlfe::SdlScreen2D screen(renderer.get(), hud_opts, window, &shape);

    std::vector<std::uint16_t> menu_pixels(64u * 64u, 0x1234u);
    std::vector<std::uint16_t> hud_pixels(64u * 64u, 0x07e0u);

    // 1. Initial SDL menu frame establishes a frontend target at menu size.
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    const auto initial = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(initial.frontend_canvas && initial.has_usable_targets &&
                !initial.has_usable_mission_targets && !initial.has_prepared_mission_targets &&
                initial.raster_width == samples_x * menu_w && initial.raster_height == menu_h,
            "Initial SDL menu frame did not establish a frontend canvas at menu size");

    // 2. Admit a mission at different-sized gameplay dimensions while still in menu shape.
    platform::MissionIdentity mission{};
    mission.world_index = 0;
    mission.number = 1;
    require(renderer->prepare_mission_scene_for_drawable(
                mission, true, 4, 3, static_cast<uint32_t>(win_w),
                static_cast<uint32_t>(win_h)) == platform::MissionAdmission::kReady,
            "Mission admission failed before briefing menu frames");
    const auto after_prep = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(after_prep.frontend_canvas && after_prep.has_prepared_mission_targets &&
                !after_prep.has_usable_mission_targets &&
                after_prep.raster_width == samples_x * menu_w && after_prep.raster_height == menu_h,
            "Mission admission disturbed the active briefing frontend target");

    // 3. Arm target allocation OOM fault, then present multiple SDL menu frames
    // during briefing (exercising flush and recycled Scene reset) followed by
    // the first gameplay draw + HUD overlay. Zero target reallocations may occur.
    mw34::vkscene::PreloadFaultInjection no_alloc_fault{};
    no_alloc_fault.fail_target_kind = mw34::vkscene::TargetFaultKind::resize;
    no_alloc_fault.fail_next_target_allocations = 4;
    no_alloc_fault.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    cc_mw3_re::testing::set_preload_fault_injection(*renderer, no_alloc_fault);

    menu_pixels[0] ^= 0x001fu;
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    menu_pixels[1] ^= 0x07e0u;
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    const auto after_briefing = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() && after_briefing.frontend_canvas &&
                after_briefing.has_prepared_mission_targets &&
                !after_briefing.has_usable_mission_targets &&
                after_briefing.target_allocations == after_prep.target_allocations &&
                after_briefing.raster_width == samples_x * menu_w && after_briefing.raster_height == menu_h,
            "Briefing SDL menu frames allocated targets or lost the retained gameplay set");

    shape = gameplay_shape;
    renderer->set_viewport(0, 0, int(gameplay_w), int(gameplay_h));
    renderer->begin_gameplay_world();
    renderer->clear(true, 16, 32, 48);
    renderer->begin_scene();
    const platform::TLVertex quad[4] = {
        {0.0f, 0.0f, 0.5f, 1.0f, 0xff4080c0u, 0xff000000u, 0.0f, 0.0f},
        {float(gameplay_w), 0.0f, 0.5f, 1.0f, 0xff4080c0u, 0xff000000u, 1.0f, 0.0f},
        {float(gameplay_w), float(gameplay_h), 0.5f, 1.0f, 0xff4080c0u, 0xff000000u, 1.0f, 1.0f},
        {0.0f, float(gameplay_h), 0.5f, 1.0f, 0xff4080c0u, 0xff000000u, 0.0f, 1.0f}};
    platform::DrawState world_state{};
    world_state.depth_write = true;
    renderer->draw(platform::Primitive::kFan, quad, 4, world_state);
    renderer->end_scene();
    renderer->end_gameplay_world();
    screen.overlay_16(hud_pixels.data(), 64, 64, 64 * 2, true, 0, nullptr, nullptr);
    const auto after_handoff = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() && !after_handoff.frontend_canvas &&
                after_handoff.has_usable_mission_targets &&
                !after_handoff.has_prepared_mission_targets &&
                after_handoff.target_allocations == after_prep.target_allocations &&
                after_handoff.target_generation > after_briefing.target_generation &&
                after_handoff.raster_width == samples_x * gameplay_w &&
                after_handoff.raster_height == gameplay_h,
            "First gameplay handoff reallocated targets or failed to swap the retained mission set");

    // 4. Equal-size pause menu under low memory reuses the current usable view
    // without staging a second full menu target set.
    menu_pixels[2] ^= 0xf800u;
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    const auto after_equal_pause = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() &&
                after_equal_pause.has_usable_mission_targets &&
                after_equal_pause.target_allocations == after_prep.target_allocations &&
                after_equal_pause.raster_width == samples_x * gameplay_w &&
                after_equal_pause.raster_height == gameplay_h,
            "Equal-size menu frame allocated a second full target set under low memory");

    // 4b. Unequal-size pause transition (e.g., auto-sized gameplay -> Pause -> Options
    // menu mode): Engine::set_screen_mode runs hardware depth + color clears BEFORE
    // present_16 inside platform::FrontendCanvasScope. Those clears must park the
    // original gameplay targets rather than rebuilding non-frontend mission targets at
    // menu size, so after a prospective candidate and sustained injected actual refusal
    // + discard, original gameplay returns with zero allocations despite the fault.
    cc_mw3_re::testing::set_preload_fault_injection(*renderer, {});
    shape = menu_shape;
    {
      platform::FrontendCanvasScope transition_scope(renderer.get(), true);
      renderer->set_viewport(0, 0, int(menu_w), int(menu_h));
      renderer->begin_scene();
      renderer->clear_depth_rect(0, 0, int(menu_w), int(menu_h));
      renderer->end_scene();
      renderer->clear(true, 0, 0, 0);
      transition_scope.restore();
    }
    const auto after_pause_clear = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() && after_pause_clear.frontend_canvas &&
                after_pause_clear.has_usable_targets &&
                !after_pause_clear.has_usable_mission_targets &&
                after_pause_clear.has_prepared_mission_targets &&
                after_pause_clear.raster_width == samples_x * menu_w &&
                after_pause_clear.raster_height == menu_h,
            "Unequal pause hardware clears did not park original gameplay targets");
    menu_pixels[2] ^= 0x07e0u;
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    const auto after_unequal_menu = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() && after_unequal_menu.frontend_canvas &&
                after_unequal_menu.has_prepared_mission_targets &&
                after_unequal_menu.target_allocations == after_pause_clear.target_allocations &&
                after_unequal_menu.raster_width == samples_x * menu_w &&
                after_unequal_menu.raster_height == menu_h,
            "Unequal pause menu draw disturbed the parked gameplay target set");
    require(renderer->prepare_mission_scene_for_drawable(
                mission, true, 4, 3, static_cast<uint32_t>(win_w + 16),
                static_cast<uint32_t>(win_h + 12)) == platform::MissionAdmission::kReady,
            "Prospective pause candidate mission target prep failed");
    mw34::vkscene::PreloadFaultInjection sustained_oom{};
    sustained_oom.fail_target_kind = mw34::vkscene::TargetFaultKind::resize;
    sustained_oom.fail_next_target_allocations = 100;
    sustained_oom.injected_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    cc_mw3_re::testing::set_preload_fault_injection(*renderer, sustained_oom);
    require(renderer->prepare_mission_scene_for_drawable(
                mission, true, 4, 3, static_cast<uint32_t>(win_w + 32),
                static_cast<uint32_t>(win_h + 24)) ==
                platform::MissionAdmission::kOutOfVideoMemory,
            "Sustained fault did not refuse actual pause candidate drawable");
    renderer->discard_pending_mission_targets();
    const auto before_gameplay_return = cc_mw3_re::testing::mission_target_test_state(*renderer);
    shape = gameplay_shape;
    renderer->set_viewport(0, 0, int(gameplay_w), int(gameplay_h));
    renderer->begin_gameplay_world();
    renderer->clear(true, 16, 32, 48);
    renderer->begin_scene();
    renderer->draw(platform::Primitive::kFan, quad, 4, world_state);
    renderer->end_scene();
    renderer->end_gameplay_world();
    screen.overlay_16(hud_pixels.data(), 64, 64, 64 * 2, true, 0, nullptr, nullptr);
    const auto after_gameplay_return = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() && !after_gameplay_return.frontend_canvas &&
                after_gameplay_return.has_usable_mission_targets &&
                !after_gameplay_return.has_prepared_mission_targets &&
                after_gameplay_return.target_allocations ==
                    before_gameplay_return.target_allocations &&
                after_gameplay_return.raster_width == samples_x * gameplay_w &&
                after_gameplay_return.raster_height == gameplay_h,
            "Original gameplay return after pause refusal reallocated or lost parked targets");

    // 4c. Failed unequal-size pause resize under sustained OOM fault retains the
    // usable gameplay view across both hardware clears and repeated menu draws
    // without repeated allocations or stale scene dimensions.
    const auto before_failed_pause = cc_mw3_re::testing::mission_target_test_state(*renderer);
    shape = menu_shape;
    {
      platform::FrontendCanvasScope transition_scope(renderer.get(), true);
      renderer->set_viewport(0, 0, int(menu_w), int(menu_h));
      renderer->begin_scene();
      renderer->clear_depth_rect(0, 0, int(menu_w), int(menu_h));
      renderer->end_scene();
      renderer->clear(true, 0, 0, 0);
      transition_scope.restore();
    }
    menu_pixels[2] ^= 0x001fu;
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    menu_pixels[2] ^= 0x07e0u;
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    const auto after_failed_pause = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() && !after_failed_pause.frontend_canvas &&
                after_failed_pause.has_usable_targets &&
                after_failed_pause.has_usable_mission_targets &&
                after_failed_pause.target_allocations ==
                    before_failed_pause.target_allocations &&
                after_failed_pause.raster_width == samples_x * gameplay_w &&
                after_failed_pause.raster_height == gameplay_h,
            "Failed unequal pause menu resize did not retain usable gameplay view");
    shape = gameplay_shape;
    renderer->set_viewport(0, 0, int(gameplay_w), int(gameplay_h));
    renderer->begin_gameplay_world();
    renderer->clear(true, 16, 32, 48);
    renderer->begin_scene();
    renderer->draw(platform::Primitive::kFan, quad, 4, world_state);
    renderer->end_scene();
    renderer->end_gameplay_world();
    screen.overlay_16(hud_pixels.data(), 64, 64, 64 * 2, true, 0, nullptr, nullptr);
    const auto after_failed_pause_return =
        cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() &&
                !after_failed_pause_return.frontend_canvas &&
                after_failed_pause_return.has_usable_mission_targets &&
                after_failed_pause_return.target_allocations ==
                    before_failed_pause.target_allocations &&
                after_failed_pause_return.raster_width == samples_x * gameplay_w &&
                after_failed_pause_return.raster_height == gameplay_h,
            "Gameplay return after failed unequal pause menu resize reallocated targets");

    // 5. Different-size menu resize OOM refusal retains the valid prior menu target.
    cc_mw3_re::testing::set_preload_fault_injection(*renderer, {});
    require(renderer->prepare_mission_scene_for_drawable({}, false, 0, 0, 0, 0) ==
                platform::MissionAdmission::kReady,
            "Mission unload failed during menu handoff check");
    shape = menu_shape;
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    const auto before_refused_resize = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(before_refused_resize.frontend_canvas &&
                before_refused_resize.raster_width == samples_x * menu_w &&
                before_refused_resize.raster_height == menu_h,
            "Menu target did not return to menu size after mission unload");

    cc_mw3_re::testing::set_preload_fault_injection(*renderer, no_alloc_fault);
    shape = gameplay_shape;
    menu_pixels[3] ^= 0xffffu;
    screen.present_16(menu_pixels.data(), 64, 64, 64 * 2, true);
    const auto after_refused_resize = cc_mw3_re::testing::mission_target_test_state(*renderer);
    require(!renderer->mission_targets_unusable() && after_refused_resize.frontend_canvas &&
                after_refused_resize.has_usable_targets &&
                after_refused_resize.raster_width == samples_x * menu_w &&
                after_refused_resize.raster_height == menu_h,
            "Menu resize OOM refusal did not retain the valid prior menu target");
    cc_mw3_re::testing::set_preload_fault_injection(*renderer, {});
  };
  for (const bool render_thread : {false, true}) {
    check_handoff(render_thread, 1);  // reduced world
    check_handoff(render_thread, 2);  // SSAA doubles raster width, not scene width
  }

  std::fprintf(stderr, "check_frame_renderer_menu_handoff: passed\n");
}

void check_draw_state_dedup() {
  mw34::sun::Settings lighting{};
  lighting.enabled = true;
  lighting.normals = true;
  lighting.shadows = false;
  lighting.strength = 0.8f;
  lighting.ambient = 0.25f;
  lighting.elevation = 70.f;
  lighting.azimuth = 0.5f;
  lighting.normal_strength = 1.0f;
  lighting.ground_normal_strength = 1.0f;

  cc_mw3_re::RendererBridgeConfig config{};
  // Disable adjacent TL coalescing so repeated draws exercise per-draw state
  // and sun-uniform deduplication directly.
  config.tl_combine = false;

  mw34::vkscene::Renderer renderer(
      mw34::vkscene::Renderer::ColorTarget::rgba8, {}, {1, 1, 1, false}, true,
      lighting, false, config);

  mw34::vkscene::Scene scene{};
  scene.width = 32;
  scene.height = 32;
  scene.has_depth = true;
  scene.color.assign(32u * 32u, 0);
  scene.depth.assign(32u * 32u, 0);

  auto add_solid_texture = [&](std::uint64_t key, std::uint32_t rgba) -> int {
    mw34::vkscene::TextureRef ref{};
    ref.key = key;
    ref.hash = key;
    ref.width = 1;
    ref.height = 1;
    ref.format = mw34::vkscene::TexFormat::rgba8888;
    ref.pixels32 = {rgba};
    const int slot = int(scene.textures.size());
    scene.textures.push_back(std::move(ref));
    return slot;
  };
  const int red_tex = add_solid_texture(1001, 0xff0000ffu);
  const int green_tex = add_solid_texture(1002, 0xff00ff00u);
  const int flat_norm = add_solid_texture(1003, 0xffff8080u);
  const int tilted_norm = add_solid_texture(1004, 0xffb480dcu);

  auto sun_tl_bright = std::make_shared<mw34::sun::Tl>();
  sun_tl_bright->camera_world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  sun_tl_bright->projection = {1.0f, 16.0f, 16.0f, 16.0f, 16.0f, 100.0f};

  // 180-degree X rotation flips camera +Y to world -Y (facing away from sun).
  auto sun_tl_dark = std::make_shared<mw34::sun::Tl>();
  sun_tl_dark->camera_world = {1, 0, 0, 0, 0, -1, 0, 0, 0, 0, -1, 0};
  sun_tl_dark->projection = {1.0f, 16.0f, 16.0f, 16.0f, 16.0f, 100.0f};

  auto add_clear = [&](unsigned flags, float r, float g, float b) {
    mw34::vkscene::Clear clear{};
    clear.flags = flags;
    clear.color[0] = r;
    clear.color[1] = g;
    clear.color[2] = b;
    clear.color[3] = 1.0f;
    clear.z = 0.0f;
    clear.rects.push_back({{0, 0}, {32, 32}});
    scene.order.push_back({true, unsigned(scene.clears.size())});
    scene.clears.push_back(std::move(clear));
  };

  auto add_quad = [&](float x0, float y0, float x1, float y1, int texture,
                      int normal_texture,
                      std::shared_ptr<const mw34::sun::Tl> sun_tl,
                      VkRect2D scissor, bool blended, std::uint32_t diffuse) {
    const unsigned first = unsigned(scene.vertices.size() / 32);
    const platform::TLVertex corners[4] = {
        {x0, y0, 0.5f, 1.0f, diffuse, 0xff000000u, 0.0f, 0.0f},
        {x1, y0, 0.5f, 1.0f, diffuse, 0xff000000u, 1.0f, 0.0f},
        {x1, y1, 0.5f, 1.0f, diffuse, 0xff000000u, 1.0f, 1.0f},
        {x0, y1, 0.5f, 1.0f, diffuse, 0xff000000u, 0.0f, 1.0f}};
    const int tri_indices[6] = {0, 1, 2, 0, 2, 3};
    for (int idx : tri_indices) {
      const auto *bytes =
          reinterpret_cast<const unsigned char *>(&corners[idx]);
      scene.vertices.insert(scene.vertices.end(), bytes, bytes + 32);
    }

    mw34::vkscene::Draw draw{};
    draw.first = first;
    draw.count = 6;
    draw.texture = texture;
    draw.normal_texture = normal_texture;
    draw.sampler = (3u << 4) | (3u << 8) | 3u;
    draw.key = {std::uint8_t(blended ? 1 : 0), 5, 6, 1, 7,
                std::uint8_t(blended ? 0 : 1), 1, 0};
    draw.scissor = scissor;
    draw.sun_tl = std::move(sun_tl);
    if (draw.sun_tl) {
      draw.lit_normals =
          std::make_shared<std::vector<std::array<float, 3>>>(
              6, std::array<float, 3>{0.0f, 1.0f, 0.0f});
    }
    draw.push.target[0] = 32.0f;
    draw.push.target[1] = 32.0f;
    draw.push.mode[0] = 2u | (texture >= 0 ? 4u : 0u);
    constexpr unsigned kArgTexture = 2u << 8;
    draw.push.mode[1] = texture >= 0 ? (4u | kArgTexture) : 2u;
    draw.push.mode[2] = texture >= 0 ? (2u | kArgTexture) : 2u;

    scene.order.push_back({false, unsigned(scene.draws.size())});
    scene.draws.push_back(std::move(draw));
  };

  const VkRect2D full_scissor{{0, 0}, {32, 32}};
  const VkRect2D half_scissor{{8, 8}, {4, 8}};

  // Clear to blue background.
  add_clear(3u, 0.0f, 0.0f, 1.0f);
  // Draws 0..2: three identical sun-lit red draws (reuse uniform, pipeline,
  // scissor, sets 0/1/2, VBs).
  add_quad(0, 0, 8, 8, red_tex, flat_norm, sun_tl_bright, full_scissor, false,
           0xffffffffu);
  add_quad(8, 0, 16, 8, red_tex, flat_norm, sun_tl_bright, full_scissor, false,
           0xffffffffu);
  add_quad(16, 0, 24, 8, red_tex, flat_norm, sun_tl_bright, full_scissor, false,
           0xffffffffu);
  // Draw 3: changed albedo + normal with identical sun uniform (rebinds sets 0
  // and 2, keeps sun uniform offset, pipeline, scissor, set 1, VBs).
  add_quad(24, 0, 32, 8, green_tex, tilted_norm, sun_tl_bright, full_scissor,
           false, 0xffffffffu);
  // Draw 4: changed sun uniform (must upload new uniform and rebind set 1 with
  // the new dynamic offset).
  add_quad(0, 8, 8, 16, red_tex, flat_norm, sun_tl_dark, full_scissor, false,
           0xffffffffu);
  // Draw 5: changed scissor (must emit new scissor; only left half is green).
  add_quad(8, 8, 16, 16, green_tex, flat_norm, sun_tl_bright, half_scissor,
           false, 0xffffffffu);
  // Draws 6..7: layout switch to unlit blended pipelineLayout, then repeated
  // identical unlit blended draw.
  add_quad(16, 8, 24, 16, -1, -1, nullptr, full_scissor, true, 0x80ffffffu);
  add_quad(24, 8, 32, 16, -1, -1, nullptr, full_scissor, true, 0x80ffffffu);
  // Mid-scene depth clear invalidates tracked state; Draw 8 repeats Draw 7's
  // state and must rebind cleanly.
  add_clear(2u, 0.0f, 0.0f, 0.0f);
  add_quad(0, 16, 8, 24, -1, -1, nullptr, full_scissor, true, 0x80ffffffu);
  // Draw 9: layout switch back to lit modelLayout with sun_tl_bright + red.
  add_quad(8, 16, 16, 24, red_tex, flat_norm, sun_tl_bright, full_scissor,
           false, 0xffffffffu);

  renderer.render(scene, true, true);

  auto pixel = [&](unsigned x, unsigned y) -> std::uint16_t {
    return scene.color.at(y * 32u + x);
  };
  auto red5 = [](std::uint16_t p) -> unsigned { return (p >> 11) & 31u; };
  auto green6 = [](std::uint16_t p) -> unsigned { return (p >> 5) & 63u; };
  auto blue5 = [](std::uint16_t p) -> unsigned { return p & 31u; };

  const std::uint16_t bg = pixel(30, 30);
  require(red5(bg) == 0 && green6(bg) == 0 && blue5(bg) == 31u,
          "Draw state dedup: background clear lost blue color");

  const std::uint16_t lit_red0 = pixel(4, 4);
  const std::uint16_t lit_red1 = pixel(12, 4);
  const std::uint16_t lit_red2 = pixel(20, 4);
  const std::uint16_t lit_red_return = pixel(12, 20);
  require(red5(lit_red0) > 10 && green6(lit_red0) == 0 && blue5(lit_red0) == 0,
          "Draw state dedup: repeated lit red draw lost expected color");
  require(lit_red1 == lit_red0 && lit_red2 == lit_red0 &&
              lit_red_return == lit_red0,
          "Draw state dedup: repeated or returned lit red draws diverged");

  const std::uint16_t lit_green = pixel(28, 4);
  require(red5(lit_green) == 0 && green6(lit_green) > 10 &&
              blue5(lit_green) == 0,
          "Draw state dedup: changed albedo/normal draw did not bind new "
          "material");

  const std::uint16_t dark_red = pixel(4, 12);
  require(red5(dark_red) > 0 && red5(dark_red) < red5(lit_red0) &&
              green6(dark_red) == 0 && blue5(dark_red) == 0,
          "Draw state dedup: changed sun uniform dynamic offset did not update "
          "shading");

  const std::uint16_t scissored_in = pixel(9, 12);
  const std::uint16_t scissored_out = pixel(14, 12);
  require(green6(scissored_in) > 10 && red5(scissored_in) == 0 &&
              scissored_out == bg,
          "Draw state dedup: changed scissor rectangle was not applied");

  const std::uint16_t blend0 = pixel(20, 12);
  const std::uint16_t blend1 = pixel(28, 12);
  const std::uint16_t blend_after_clear = pixel(4, 20);
  require(red5(blend0) > 5 && green6(blend0) > 10 && blue5(blend0) > 10 &&
              blend1 == blend0 && blend_after_clear == blend0,
          "Draw state dedup: blended unlit draws or post-clear draw diverged");

  const auto &c = renderer.draw_state_counters;
  require(renderer.submitted_draws == 10,
          "Draw state dedup: expected 10 submitted draws");
  require(c.pipeline_binds + c.pipeline_binds_saved == renderer.submitted_draws,
          "Draw state dedup: pipeline bind accounting mismatch");
  require(c.scissor_sets + c.scissor_sets_saved == renderer.submitted_draws,
          "Draw state dedup: scissor set accounting mismatch");
  require(c.sun_uniform_uploads == 3 && c.sun_uniform_uploads_saved == 4,
          "Draw state dedup: unexpected sun uniform upload/saved counts");
  require(c.pipeline_binds == 4 && c.pipeline_binds_saved == 6,
          "Draw state dedup: unexpected pipeline bind/saved counts");
  require(c.scissor_sets == 4 && c.scissor_sets_saved == 6,
          "Draw state dedup: unexpected scissor set/saved counts");
  require(c.descriptor_binds == 17 && c.descriptor_binds_saved == 10,
          "Draw state dedup: unexpected descriptor bind/saved counts");
  require(c.vertex_buffer_binds == 5 && c.vertex_buffer_binds_saved == 15,
          "Draw state dedup: unexpected vertex buffer bind/saved counts");
  std::fprintf(stderr, "check_draw_state_dedup: passed\n");
}

void check_indirect_visibility_gpu() {
  mw34::sun::Settings lighting{};
  lighting.enabled = true;
  lighting.normals = true;
  lighting.shadows = false;
  lighting.strength = 0.8f;
  lighting.ambient = 0.3f;
  lighting.elevation = 70.f;
  lighting.azimuth = 0.5f;
  lighting.normal_strength = 1.0f;
  lighting.ground_normal_strength = 1.0f;

  cc_mw3_re::RendererBridgeConfig config{};
  config.tl_combine = false;

  // Two-quad indexed geometry with two separate sub-ranges (indices 0..5 and
  // 6..11) to exercise contiguous indirect range grouping with identical state.
  auto make_quad_geometry = [](std::uint64_t key, float x0, float y0, float x1, float y1,
                               bool two_ranges, bool subnormal_corner) {
    auto geometry = std::make_shared<mw34::vkscene::ModelGeometry>();
    geometry->key = key;
    geometry->hash = key;
    auto push_quad = [&](float qx0, float qy0, float qx1, float qy1) {
      const std::uint32_t base = std::uint32_t(geometry->vertices.size());
      const float z_corner = subnormal_corner ? std::numeric_limits<float>::denorm_min() : 0.0f;
      geometry->vertices.push_back({qx0, qy0, z_corner, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f});
      geometry->vertices.push_back({qx1, qy0, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f});
      geometry->vertices.push_back({qx1, qy1, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f});
      geometry->vertices.push_back({qx0, qy1, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f});
      geometry->indices.insert(geometry->indices.end(),
                               {base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u});
    };
    push_quad(x0, y0, x1, y1);
    if (two_ranges)
      push_quad(x0 + 2.5f, y0, x1 + 2.5f, y1);
    return geometry;
  };

  const auto grouped_geom = make_quad_geometry(5001, -2.0f, -2.0f, 0.0f, 2.0f, true, false);
  const auto unit_geom = make_quad_geometry(5002, -2.0f, -2.0f, 2.0f, 2.0f, false, false);
  const auto uncertain_geom = make_quad_geometry(5003, -2.0f, -2.0f, 2.0f, 2.0f, false, true);

  auto build_scene = [&](unsigned width, unsigned height, bool tiny_only) {
    mw34::vkscene::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    scene.color.assign(std::size_t(width) * height, 0);
    scene.depth.assign(std::size_t(width) * height, 0);

    auto add_texture = [&](std::uint64_t key, std::uint32_t rgba) -> int {
      mw34::vkscene::TextureRef ref{};
      ref.key = key;
      ref.hash = key;
      ref.width = 1;
      ref.height = 1;
      ref.format = mw34::vkscene::TexFormat::rgba8888;
      ref.pixels32 = {rgba};
      const int slot = int(scene.textures.size());
      scene.textures.push_back(std::move(ref));
      return slot;
    };
    const int white_tex = add_texture(6001, 0xffffffffu);
    const int flat_norm = add_texture(6002, 0xffff8080u);

    mw34::vkscene::Clear clear{};
    clear.flags = 3u;
    clear.color[0] = 0.0f;
    clear.color[1] = 0.0f;
    clear.color[2] = 0.5f;
    clear.color[3] = 1.0f;
    clear.z = 0.0f;
    clear.rects.push_back({{0, 0}, {width, height}});
    scene.order.push_back({true, unsigned(scene.clears.size())});
    scene.clears.push_back(std::move(clear));

    const float fx = float(width) * 0.5f;
    const float fy = float(height) * 0.5f;
    const float cx = float(width) * 0.5f - 0.5f;
    const float cy = float(height) * 0.5f - 0.5f;

    auto add_native_draw = [&](std::shared_ptr<const mw34::vkscene::ModelGeometry> geom,
                               unsigned first, unsigned count, float tx, float ty, float tz,
                               std::uint32_t color, bool blended) {
      auto instance = std::make_shared<mw34::vkscene::ModelInstance>();
      instance->geometry = std::move(geom);
      instance->camera = {1, 0, 0, tx, 0, 1, 0, ty, 0, 0, 1, tz};
      instance->sun_normal = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
      instance->sun_world = {1, 0, 0, tx, 0, 1, 0, ty, 0, 0, 1, tz};
      instance->projection = {1.0f, fx, fy, cx, cy, 100.0f};
      instance->color = color;
      instance->gpu_vertices = true;
      instance->sun_eligible = true;
      instance->geometry_near = 1.0f;

      mw34::vkscene::Draw draw{};
      draw.first = first;
      draw.count = count;
      draw.texture = white_tex;
      draw.normal_texture = flat_norm;
      draw.sampler = (3u << 4) | (3u << 8) | 3u;
      draw.key = {std::uint8_t(blended ? 1 : 0), 5, 6, 1, 7, std::uint8_t(blended ? 0 : 1), 1, 0};
      draw.scissor = {{0, 0}, {width, height}};
      draw.model = std::move(instance);
      draw.push.target[0] = float(width);
      draw.push.target[1] = float(height);
      draw.push.mode[0] = 2u;
      draw.push.mode[1] = 2u; // diffuse only (ModelPush::base.factor.rgb)
      draw.push.mode[2] = 2u;

      scene.order.push_back({false, unsigned(scene.draws.size())});
      scene.draws.push_back(std::move(draw));
    };

    if (tiny_only) {
      add_native_draw(unit_geom, 0, 6, -3.0f, 0.0f, 10.0f, 0x00ff0000u, false);
      add_native_draw(unit_geom, 0, 6, 3.0f, 0.0f, 10.0f, 0x0000ff00u, false);
      return scene;
    }

    // 0, 1: two contiguous compatible sub-ranges of the same geometry (grouped).
    add_native_draw(grouped_geom, 0, 6, -1.0f, 0.0f, 10.0f, 0x00ff0000u, false);
    add_native_draw(grouped_geom, 6, 6, -1.0f, 0.0f, 10.0f, 0x00ff0000u, false);
    // 2: culled strictly to the left of the frustum.
    add_native_draw(unit_geom, 0, 6, -40.0f, 0.0f, 10.0f, 0x00ffff00u, false);
    // 3: culled strictly to the right of the frustum.
    add_native_draw(unit_geom, 0, 6, 40.0f, 0.0f, 10.0f, 0x0000ffffu, false);
    // Interleaved blended draw (not eligible for opaque indirect path; must stay in order).
    add_native_draw(unit_geom, 0, 6, 0.0f, 0.0f, 9.0f, 0x00ffffffu, true);
    // 4: culled behind the near plane.
    add_native_draw(unit_geom, 0, 6, 0.0f, 0.0f, -5.0f, 0x00ff00ffu, false);
    // 5: culled beyond the far plane.
    add_native_draw(unit_geom, 0, 6, 0.0f, 0.0f, 140.0f, 0x00ff8000u, false);
    // 6: visible overlapping draw at equal depth after the red draw (verifies order).
    add_native_draw(unit_geom, 0, 6, 1.5f, 0.0f, 10.0f, 0x0000ff00u, false);
    // 7: uncertain-bounds geometry outside the frustum must remain conservatively visible.
    add_native_draw(uncertain_geom, 0, 6, -40.0f, 0.0f, 10.0f, 0x000080ffu, false);
    return scene;
  };

  mw34::vkscene::Renderer indirect_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                            {1, 1, 1, false}, true, lighting, true, config);
  mw34::vkscene::Renderer direct_renderer(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                          {1, 1, 1, false}, true, lighting, true, config);
  direct_renderer.set_indirect_visibility_enabled_for_test(false);

  // 1. Visible, culled, uncertain, grouped and interleaved draws at 32x32.
  auto scene_indirect = build_scene(32, 32, false);
  auto scene_direct = build_scene(32, 32, false);
  indirect_renderer.render(scene_indirect, true, true);
  direct_renderer.render(scene_direct, true, true);

  require(scene_indirect.color == scene_direct.color &&
              scene_indirect.depth == scene_direct.depth,
          "Indirect visibility output differed from the direct path at 32x32");
  require(std::any_of(scene_indirect.color.begin(), scene_indirect.color.end(),
                      [&](std::uint16_t pixel) { return pixel != scene_indirect.color[0]; }),
          "Indirect visibility scene produced no rasterized geometry pixels");
  const auto &ic = indirect_renderer.indirect_visibility_counters;
  require(ic.dispatches == 1 && ic.admitted_draws == 8 && ic.indirect_calls > 0,
          "Indirect visibility counters did not record the expected dispatch and admissions");
  if (indirect_renderer.multi_draw_indirect_supported_for_test()) {
    require(ic.grouped_draws == 1 && ic.indirect_calls == 7,
            "Contiguous compatible indirect ranges were not grouped under multiDrawIndirect");
  } else {
    require(ic.grouped_draws == 0 && ic.indirect_calls == 8,
            "Single-draw indirect path did not emit one indirect call per admitted draw");
  }

  const auto commands = indirect_renderer.probe_visibility_commands_for_test();
  require(commands.size() == 8, "Visibility command probe returned unexpected command count");
  require(commands[0].instanceCount == 1 && commands[0].indexCount == 6 &&
              commands[0].firstIndex == 0 && commands[1].instanceCount == 1 &&
              commands[1].indexCount == 6 && commands[1].firstIndex == 6,
          "Visible grouped native draws did not emit instanceCount=1 with exact index ranges");
  require(commands[2].instanceCount == 0 && commands[3].instanceCount == 0 &&
              commands[4].instanceCount == 0 && commands[5].instanceCount == 0,
          "Out-of-frustum or near/far culled native draws did not emit instanceCount=0");
  require(commands[6].instanceCount == 1 && commands[7].instanceCount == 1,
          "Visible overlapping draw or uncertain-bounds draw was falsely culled");

  // 2. Non-multidraw (drawCount == 1) path produces identical pixels.
  indirect_renderer.set_multi_draw_indirect_enabled_for_test(false);
  const auto calls_before_single = ic.indirect_calls;
  const auto grouped_before_single = ic.grouped_draws;
  auto scene_single = build_scene(32, 32, false);
  indirect_renderer.render(scene_single, true, true);
  require(scene_single.color == scene_direct.color && scene_single.depth == scene_direct.depth,
          "Single-draw indirect fallback differed from the direct path");
  require(ic.indirect_calls == calls_before_single + 8 &&
              ic.grouped_draws == grouped_before_single,
          "Single-draw indirect fallback did not emit drawCount=1 per admitted draw");
  indirect_renderer.set_multi_draw_indirect_enabled_for_test(true);

  // 3. Resize to 64x48 keeps conservative visibility and exact pixels.
  auto scene_resize_indirect = build_scene(64, 48, false);
  auto scene_resize_direct = build_scene(64, 48, false);
  indirect_renderer.render(scene_resize_indirect, true, true);
  direct_renderer.render(scene_resize_direct, true, true);
  require(scene_resize_indirect.color == scene_resize_direct.color &&
              scene_resize_indirect.depth == scene_resize_direct.depth,
          "Indirect visibility output differed from the direct path after resize");
  const auto resized_commands = indirect_renderer.probe_visibility_commands_for_test();
  require(resized_commands.size() == 8 && resized_commands[0].instanceCount == 1 &&
              resized_commands[2].instanceCount == 0 && resized_commands[4].instanceCount == 0 &&
              resized_commands[7].instanceCount == 1,
          "Resized visibility compute produced unexpected visible/culled results");

  // 4. Tiny workload skips compute dispatch and stays on the direct path.
  const auto dispatches_before_tiny = ic.dispatches;
  const auto fallbacks_before_tiny = ic.direct_fallbacks;
  auto scene_tiny_indirect = build_scene(64, 48, true);
  auto scene_tiny_direct = build_scene(64, 48, true);
  indirect_renderer.render(scene_tiny_indirect, true, true);
  direct_renderer.render(scene_tiny_direct, true, true);
  require(scene_tiny_indirect.color == scene_tiny_direct.color &&
              scene_tiny_indirect.depth == scene_tiny_direct.depth,
          "Tiny workload direct fallback differed from the direct path");
  require(ic.dispatches == dispatches_before_tiny &&
              ic.direct_fallbacks == fallbacks_before_tiny + 2,
          "Tiny workload did not skip visibility compute dispatch");

  std::fprintf(stderr, "check_indirect_visibility_gpu: passed\n");
}

void check_scene_batching_gpu() {
  mw34::sun::Settings lighting{};
  lighting.enabled = true;
  lighting.normals = false;
  lighting.shadows = false;
  lighting.azimuth = 35.0f;
  lighting.elevation = 50.0f;
  lighting.strength = 0.8f;
  lighting.ambient = 0.35f;

  cc_mw3_re::RendererBridgeConfig config{};
  config.lens_flare = true;
  config.tl_combine = true;

  constexpr unsigned width = 32u;
  constexpr unsigned height = 32u;

  auto make_tl_quad = [](std::vector<unsigned char> &verts, float x0, float y0, float x1, float y1,
                         float z, std::uint32_t color) -> std::pair<unsigned, unsigned> {
    const unsigned first = unsigned(verts.size() / 32u);
    struct PackedTl {
      float x, y, z, rhw;
      std::uint32_t diffuse, specular;
      float u, v;
    };
    static_assert(sizeof(PackedTl) == 32u);
    const PackedTl corners[6] = {
        {x0, y0, z, 1.0f, color, 0xff000000u, 0.0f, 0.0f},
        {x1, y0, z, 1.0f, color, 0xff000000u, 1.0f, 0.0f},
        {x1, y1, z, 1.0f, color, 0xff000000u, 1.0f, 1.0f},
        {x0, y0, z, 1.0f, color, 0xff000000u, 0.0f, 0.0f},
        {x1, y1, z, 1.0f, color, 0xff000000u, 1.0f, 1.0f},
        {x0, y1, z, 1.0f, color, 0xff000000u, 0.0f, 1.0f},
    };
    const auto *bytes = reinterpret_cast<const unsigned char *>(corners);
    verts.insert(verts.end(), bytes, bytes + sizeof(corners));
    return {first, 6u};
  };

  auto make_base_scene = [&](bool hud) {
    mw34::vkscene::Scene scene{};
    scene.width = width;
    scene.height = height;
    scene.has_depth = true;
    scene.hud = hud;
    return scene;
  };

  auto add_texture = [](mw34::vkscene::Scene &scene, std::uint64_t key, std::uint64_t hash,
                        std::uint32_t rgba, bool include_pixels) -> int {
    mw34::vkscene::TextureRef ref{};
    ref.key = key;
    ref.hash = hash;
    ref.width = 2u;
    ref.height = 2u;
    ref.format = mw34::vkscene::TexFormat::rgba8888;
    ref.source = mw34::vkscene::TextureSource::canvas;
    if (include_pixels)
      ref.pixels32.assign(4u, rgba);
    const int slot = int(scene.textures.size());
    scene.textures.push_back(std::move(ref));
    return slot;
  };

  auto add_unlit_draw = [&](mw34::vkscene::Scene &scene, float x0, float y0, float x1, float y1,
                            float z, std::uint32_t color, int tex_slot, bool blend,
                            VkRect2D scissor) {
    const auto [first, count] = make_tl_quad(scene.vertices, x0, y0, x1, y1, z, color);
    mw34::vkscene::Draw draw{};
    draw.first = first;
    draw.count = count;
    draw.texture = tex_slot;
    draw.sampler = (3u << 4) | (3u << 8);
    draw.key = {std::uint8_t(blend ? 1u : 0u), 5u, 6u, 1u, 8u, 0u, 1u, 0u};
    draw.scissor = scissor;
    draw.push.target[0] = float(width);
    draw.push.target[1] = float(height);
    draw.push.mode[0] = 2u | (tex_slot >= 0 ? 4u : 0u);
    draw.push.mode[1] = tex_slot >= 0 ? (4u | (2u << 8)) : 2u;
    draw.push.mode[2] = tex_slot >= 0 ? (4u | (2u << 8)) : 2u;
    scene.order.push_back({false, unsigned(scene.draws.size())});
    scene.draws.push_back(std::move(draw));
  };

  auto make_primary_init_scene = [&]() {
    auto scene = make_base_scene(false);
    scene.color.assign(std::size_t(width) * height, 0u);
    scene.depth.assign(std::size_t(width) * height, 0u);
    const int tex = add_texture(scene, 7001u, 1u, 0xff0000ffu, true); // RGBA red
    mw34::vkscene::Clear clear{};
    clear.flags = 3u;
    clear.color[0] = 0.05f;
    clear.color[1] = 0.10f;
    clear.color[2] = 0.30f;
    clear.color[3] = 1.0f;
    clear.z = 0.0f;
    clear.rects.push_back({{0, 0}, {width, height}});
    scene.order.push_back({true, unsigned(scene.clears.size())});
    scene.clears.push_back(std::move(clear));

    const auto [first, count] = make_tl_quad(scene.vertices, 2.f, 2.f, 30.f, 30.f, 0.5f, 0xffc0c0c0u);
    mw34::vkscene::Draw draw{};
    draw.first = first;
    draw.count = count;
    draw.texture = tex;
    draw.sampler = (3u << 4) | (3u << 8) | 3u;
    draw.key = {0u, 5u, 6u, 1u, 7u, 1u, 1u, 0u};
    draw.scissor = {{0, 0}, {width, height}};
    draw.push.target[0] = float(width);
    draw.push.target[1] = float(height);
    draw.push.mode[0] = 2u | 4u;
    draw.push.mode[1] = 4u | (2u << 8);
    draw.push.mode[2] = 2u | (2u << 8);
    auto sun_tl = std::make_shared<mw34::sun::Tl>();
    sun_tl->camera_world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    sun_tl->projection = {1.f, 16.f, 16.f, 16.f, 16.f, 100.f};
    draw.sun_tl = std::move(sun_tl);
    scene.order.push_back({false, unsigned(scene.draws.size())});
    scene.draws.push_back(std::move(draw));
    return scene;
  };

  auto make_hud_batch_sequence = [&]() {
    std::vector<mw34::vkscene::Scene> seq;
    // Scene A: cached texture 7001 v1 (red) on left half.
    {
      auto s = make_base_scene(true);
      const int tex = add_texture(s, 7001u, 1u, 0xff0000ffu, false);
      add_unlit_draw(s, 0.f, 0.f, 14.f, 32.f, 0.1f, 0xffffffffu, tex, false,
                     {{0, 0}, {width, height}});
      seq.push_back(std::move(s));
    }
    // Scene B: alpha-blended untextured overlay in center with scissor.
    {
      auto s = make_base_scene(true);
      add_unlit_draw(s, 8.f, 8.f, 24.f, 24.f, 0.1f, 0x8000ffffu, -1, true,
                     {{10, 10}, {12, 12}});
      seq.push_back(std::move(s));
    }
    // Scene C: in-place texture 7001 update to v2 (green) on right half.
    {
      auto s = make_base_scene(true);
      const int tex = add_texture(s, 7001u, 2u, 0xff00ff00u, true);
      add_unlit_draw(s, 18.f, 0.f, 32.f, 32.f, 0.1f, 0xffffffffu, tex, false,
                     {{0, 0}, {width, height}});
      seq.push_back(std::move(s));
    }
    // Scene D: partial corner clear + unlit overlay quad.
    {
      auto s = make_base_scene(true);
      mw34::vkscene::Clear clear{};
      clear.flags = 3u;
      clear.color[0] = 0.0f;
      clear.color[1] = 0.0f;
      clear.color[2] = 1.0f;
      clear.color[3] = 1.0f;
      clear.z = 0.25f;
      clear.rects.push_back({{0, 0}, {6, 6}});
      s.order.push_back({true, unsigned(s.clears.size())});
      s.clears.push_back(std::move(clear));
      add_unlit_draw(s, 1.f, 1.f, 4.f, 4.f, 0.1f, 0xffffffffu, -1, false,
                     {{0, 0}, {width, height}});
      seq.push_back(std::move(s));
    }
    return seq;
  };

  auto readback_target = [&](mw34::vkscene::Renderer &r) {
    auto out = make_base_scene(false);
    out.color.assign(std::size_t(width) * height, 0u);
    out.depth.assign(std::size_t(width) * height, 0u);
    r.fetch_resident(out);
    return out;
  };

  // 1. Consecutive resident HUD/TL scenes + mid-batch texture update: pixel parity & fewer waits/submits.
  {
    mw34::vkscene::Renderer batched(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                    {2, 1, 1, false}, true, lighting, false, config);
    mw34::vkscene::Renderer serial(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                   {2, 1, 1, false}, true, lighting, false, config);
    serial.set_scene_batching_enabled_for_test(false);

    auto init_b = make_primary_init_scene();
    auto init_s = make_primary_init_scene();
    batched.render(init_b, true, false);
    serial.render(init_s, true, false);

    auto seq_b = make_hud_batch_sequence();
    auto seq_s = make_hud_batch_sequence();
    for (std::size_t i = 0; i < seq_b.size(); ++i) {
      batched.render(seq_b[i], false, false);
      serial.render(seq_s[i], false, false);
    }

    require(batched.scene_batch_recording_for_test(),
            "check_scene_batching_gpu: compatible resident scenes did not stay open in batch");
    require(batched.scene_batch_counters.batched_scenes == 4u &&
                batched.scene_batch_counters.consolidated_scenes == 3u &&
                batched.scene_batch_counters.settled_waits_avoided == 4u &&
                batched.scene_batch_counters.batch_submissions == 0u &&
                batched.scene_batch_counters.settle_waits == 0u,
            "check_scene_batching_gpu: unexpected batch counters before flush");
    require(serial.scene_batch_counters.settle_waits == 4u &&
                serial.scene_batch_counters.primary_submissions == 5u,
            "check_scene_batching_gpu: serial baseline did not execute per-scene waits/submits");

    const auto out_b = readback_target(batched);
    const auto out_s = readback_target(serial);
    require(out_b.color == out_s.color && out_b.depth == out_s.depth,
            "check_scene_batching_gpu: batched pixel/depth output differed from serial path");
    // Verify Scene A kept v1 red on the left while Scene C drew v2 green on the right.
    const std::uint16_t left_pixel = out_b.color[16u * width + 6u];
    const std::uint16_t right_pixel = out_b.color[16u * width + 26u];
    const std::uint16_t corner_white = out_b.color[2u * width + 2u];
    const std::uint16_t corner_blue = out_b.color[5u * width + 5u];
    require(left_pixel != right_pixel && corner_white != corner_blue &&
                left_pixel != corner_blue,
            "check_scene_batching_gpu: mid-batch texture update or clear ordering lost");
    require(batched.scene_batch_counters.batch_submissions == 1u &&
                (batched.scene_batch_counters.primary_submissions +
                 batched.scene_batch_counters.batch_submissions) == 2u &&
                batched.scene_batch_counters.settle_waits == 1u,
            "check_scene_batching_gpu: batched run did not achieve fewer waits and submissions");

    // 2. Fallback on incompatible work (lit scene and brand-new texture), then resume batching.
    const auto fallbacks_before = batched.scene_batch_counters.fallback_scenes;
    const auto batched_before = batched.scene_batch_counters.batched_scenes;
    {
      // One primary resident scene to restore attachment layout after fetch_resident.
      auto reset_b = make_primary_init_scene();
      auto reset_s = make_primary_init_scene();
      reset_b.color.clear();
      reset_b.depth.clear();
      reset_s.color.clear();
      reset_s.depth.clear();
      // Texture 7001 is at v2 now; keep v1 payload so both upload cleanly.
      batched.render(reset_b, false, false);
      serial.render(reset_s, false, false);

      // Compatible HUD scene opens batch.
      auto hud1_b = make_base_scene(true);
      const int t1_b = add_texture(hud1_b, 7001u, 1u, 0xff0000ffu, false);
      add_unlit_draw(hud1_b, 0.f, 0.f, 8.f, 8.f, 0.1f, 0xffffffffu, t1_b, false,
                     {{0, 0}, {width, height}});
      auto hud1_s = hud1_b;
      batched.render(hud1_b, false, false);
      serial.render(hud1_s, false, false);
      require(batched.scene_batch_recording_for_test(),
              "check_scene_batching_gpu: HUD scene did not open batch before fallback");

      // Incompatible: brand-new texture key 7002 (requires VkImage allocation -> fallback).
      auto newtex_b = make_base_scene(true);
      const int t2_b = add_texture(newtex_b, 7002u, 1u, 0xffff00ffu, true);
      add_unlit_draw(newtex_b, 20.f, 20.f, 30.f, 30.f, 0.1f, 0xffffffffu, t2_b, false,
                     {{0, 0}, {width, height}});
      auto newtex_s = newtex_b;
      batched.render(newtex_b, false, false);
      serial.render(newtex_s, false, false);
      require(!batched.scene_batch_recording_for_test() &&
                  batched.scene_batch_counters.fallback_scenes > fallbacks_before,
              "check_scene_batching_gpu: new texture allocation did not fall back");

      // Now texture 7002 is resident: two consecutive HUD scenes using it must batch.
      auto post1_b = make_base_scene(true);
      const int tp1 = add_texture(post1_b, 7002u, 1u, 0xffff00ffu, false);
      add_unlit_draw(post1_b, 10.f, 20.f, 18.f, 28.f, 0.1f, 0xffffffffu, tp1, false,
                     {{0, 0}, {width, height}});
      auto post1_s = post1_b;
      auto post2_b = make_base_scene(true);
      add_unlit_draw(post2_b, 12.f, 22.f, 16.f, 26.f, 0.1f, 0xff00ffffu, -1, false,
                     {{0, 0}, {width, height}});
      auto post2_s = post2_b;
      batched.render(post1_b, false, false);
      batched.render(post2_b, false, false);
      serial.render(post1_s, false, false);
      serial.render(post2_s, false, false);
      require(batched.scene_batch_recording_for_test() &&
                  batched.scene_batch_counters.batched_scenes == batched_before + 3u,
              "check_scene_batching_gpu: batching did not resume cleanly after fallback");

      const auto fb_b = readback_target(batched);
      const auto fb_s = readback_target(serial);
      require(fb_b.color == fb_s.color && fb_b.depth == fb_s.depth,
              "check_scene_batching_gpu: fallback + resumed batch differed from serial");
    }

    // 3. C4M2 tail pattern: resident world -> lens flare -> 2 consecutive HUD scenes -> readback.
    {
      auto world_b = make_primary_init_scene();
      auto world_s = make_primary_init_scene();
      world_b.color.clear();
      world_b.depth.clear();
      world_s.color.clear();
      world_s.depth.clear();
      batched.render(world_b, false, false);
      serial.render(world_s, false, false);

      mw34::flare::Frame flare{};
      flare.weight = 1.0f;
      mw34::flare::Source src{};
      src.uv = {0.5f, 0.5f};
      src.color = {1.0f, 0.8f, 0.4f};
      src.depth = 0.0f;
      src.gain = 0.8f;
      src.slot = 0u;
      src.reset = true;
      src.glow_radius = 0.2f;
      flare.sources.push_back(src);
      batched.draw_lens_flares(flare);
      serial.draw_lens_flares(flare);

      const auto waits_before = batched.scene_batch_counters.settle_waits;
      const auto avoided_before = batched.scene_batch_counters.settled_waits_avoided;
      const auto consolidated_before = batched.scene_batch_counters.consolidated_scenes;
      auto tail1_b = make_base_scene(true);
      add_unlit_draw(tail1_b, 2.f, 24.f, 10.f, 30.f, 0.1f, 0xff00ff80u, -1, false,
                     {{0, 0}, {width, height}});
      auto tail1_s = tail1_b;
      auto tail2_b = make_base_scene(true);
      add_unlit_draw(tail2_b, 22.f, 24.f, 30.f, 30.f, 0.1f, 0xffff8000u, -1, false,
                     {{0, 0}, {width, height}});
      auto tail2_s = tail2_b;

      batched.render(tail1_b, false, false);
      batched.render(tail2_b, false, false);
      serial.render(tail1_s, false, false);
      serial.render(tail2_s, false, false);

      require(batched.scene_batch_recording_for_test() &&
                  batched.scene_batch_counters.settle_waits == waits_before &&
                  batched.scene_batch_counters.settled_waits_avoided == avoided_before + 2u &&
                  batched.scene_batch_counters.consolidated_scenes == consolidated_before + 1u,
              "check_scene_batching_gpu: HUD scenes after lens flare did not batch without waiting");

      const auto tail_out_b = readback_target(batched);
      const auto tail_out_s = readback_target(serial);
      require(tail_out_b.color == tail_out_s.color && tail_out_b.depth == tail_out_s.depth,
              "check_scene_batching_gpu: lens flare + batched HUD tail differed from serial");
    }
  }

  // 4. Frame trace verification: batched run records strictly fewer SceneFenceSettle waits and submits.
  {
    auto run_traced = [&](bool enable_batching) {
      cc_mw3_re::frame_trace::Recorder recorder(4096u, ft_checks::make_live_clock_source());
      {
        cc_mw3_re::frame_trace::ScopedActiveRecorder active(&recorder);
        cc_mw3_re::frame_trace::ScopedContext ctx(1u, 0u, 0u,
                                                  cc_mw3_re::frame_trace::ThreadRole::Main);
        mw34::vkscene::Renderer r(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                                  {2, 1, 1, false}, true, lighting, false, config);
        r.set_scene_batching_enabled_for_test(enable_batching);
        auto init_scene = make_primary_init_scene();
        r.render(init_scene, true, false);
        auto seq = make_hud_batch_sequence();
        for (auto &s : seq)
          r.render(s, false, false);
        (void)readback_target(r);
      }
      recorder.finalize();
      require(recorder.is_finalized() && !recorder.is_invalid() && recorder.dropped_count() == 0u,
              "check_scene_batching_gpu: traced batch run produced invalid recorder");
      std::size_t settle_waits = 0u;
      std::size_t cpu_submits = 0u;
      for (std::size_t i = 0; i < recorder.published_record_count(); ++i) {
        const auto &rec = recorder.records()[i];
        const auto kind = static_cast<cc_mw3_re::frame_trace::EventKind>(rec.kind);
        const auto unit = static_cast<cc_mw3_re::frame_trace::TickUnit>(rec.unit);
        if (kind == cc_mw3_re::frame_trace::EventKind::VulkanWait &&
            static_cast<mw34::vkscene::trace::WaitKind>(rec.aux0) ==
                mw34::vkscene::trace::WaitKind::SceneFenceSettle) {
          ++settle_waits;
        } else if (kind == cc_mw3_re::frame_trace::EventKind::VulkanSubmit &&
                   unit == cc_mw3_re::frame_trace::TickUnit::HostTicks) {
          ++cpu_submits;
        }
      }
      return std::pair{settle_waits, cpu_submits};
    };
    const auto [batched_waits, batched_submits] = run_traced(true);
    const auto [serial_waits, serial_submits] = run_traced(false);
    require(batched_waits < serial_waits && batched_submits < serial_submits,
            "check_scene_batching_gpu: trace did not show fewer SceneFenceSettle waits and submits");
  }

  // 5. Teardown safety while a batch is still open and unsubmitted.
  {
    mw34::vkscene::Renderer r(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                              {2, 1, 1, false}, true, lighting, false, config);
    auto init_scene = make_primary_init_scene();
    r.render(init_scene, true, false);
    auto seq = make_hud_batch_sequence();
    r.render(seq[0], false, false);
    r.render(seq[1], false, false);
    require(r.scene_batch_recording_for_test(),
            "check_scene_batching_gpu: open batch teardown test did not enter recording state");
  }

  // Native FXAA must keep the original submission path.
  {
    mw34::vkscene::Renderer r(mw34::vkscene::Renderer::ColorTarget::rgba8, {},
                              {1, 1, 1, true}, true, lighting, false, config);
    auto init_scene = make_primary_init_scene();
    r.render(init_scene, true, false);
    auto seq = make_hud_batch_sequence();
    for (auto &scene : seq)
      r.render(scene, false, false);
    r.settle();
    require(r.scene_batch_counters.batched_scenes == 0u &&
                r.scene_batch_counters.primary_submissions == 5u,
            "check_scene_batching_gpu: FXAA must stay on the primary path");
  }

  std::fprintf(stderr, "check_scene_batching_gpu: passed\n");
}

int main(int argc, char **argv) {
  bool fsr_probe = false;
  std::filesystem::path fsr_sdk_folder, fsr_pin_file;
  bool geometry_check = false, ultrawide_check = false;
  bool native_wsi = false, quality_check = false, prepared_check = false, material_check = false,
       scene_bindings_check = false, pom_check = false, producer_view_check = false,
       menu_ripple_check = false, lens_flare_check = false, native_sky_check = false;
  sdlfe::CoreCriticalQuality quality;
  for (int i = 1; i < argc; ++i) {
    const std::string_view option(argv[i]);
    if (option == "--render-thread")
      threaded_checks = true;
    else if (option == "--menu-ripple")
        menu_ripple_check = true;
    else if (option == "--lens-flare")
      lens_flare_check = true;
    else if (option == "--native-sky")
      native_sky_check = true;
    else if (option == "--wsi")
      native_wsi = true;
    else if (option == "--prepared")
      prepared_check = true;
    else if (option == "--geometry")
      geometry_check = true;
    else if (option == "--scene-bindings")
      scene_bindings_check = true;
    else if (option == "--producer-view")
      producer_view_check = true;
    else if (option == "--pom")
      pom_check = true;
    else if (option == "--ultrawide")
      ultrawide_check = true;
    else if (option == "--materials")
      prepared_check = material_check = true;
    else if (option == "--fsr-probe" && i + 2 < argc) {
      fsr_probe = true;
      fsr_sdk_folder = argv[++i];
      fsr_pin_file = argv[++i];
    } else if (option == "--quality" && i + 1 < argc) {
      quality.antialiasing = argv[++i];
      quality.anisotropy = "16";
      quality_check = true;
    } else {
        std::fprintf(
            stderr, "usage: mw3ccvulkan_checks [--wsi] "
                    "[--menu-ripple|--lens-flare|--native-sky|"
                    "--prepared|--materials|--scene-bindings|--producer-view|--pom] "
                    "[--quality MODE] [--fsr-probe <sdk folder> <pin file>]\n");
        return 1;
    }
  }
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "%s\n", SDL_GetError());
    return 1;
  }
  if (fsr_probe) {
    int result = 1;
#if defined(_WIN32) && defined(MW3_FIDELITYFX_SDK)
    try {
      result = run_fsr_probe(fsr_sdk_folder, fsr_pin_file);
    } catch (const std::exception &error) {
      std::fprintf(stderr, "FAIL: %s\n", error.what());
      std::puts("FAIL FSR probe: context creation only; no dispatch");
    }
#else
    std::fprintf(stderr, "mw3ccvulkan_checks was built without the FidelityFX SDK; "
                         "configure with -DMW3_FIDELITYFX_SDK_DIR=<Kits/FidelityFX>\n");
#endif
    SDL_Quit();
    return result;
  }
  auto *window = SDL_CreateWindow("Core Critical adapter checks", 32, 32,
                                  SDL_WINDOW_HIDDEN |
                                      (native_wsi ? SDL_WINDOW_VULKAN : 0));
  int result = 0;
  try {
    check_local_light_core();
    check_soft_sprite_edges();
    check_missile_exhaust();
    check_missile_exhaust_policy();
    check_world_rain();
    check_world_rain_policy();
    check_native_fixture_core();
    check_native_fixture_sources_core();
    check_renderer_bridge_config();
    check_mech_normal_levels();
    check_shadow_anchor();
    cc_mw3_re::platform::run_platform_checks();
    require(window != nullptr, SDL_GetError());
    check_display_lighting_mode(window);
    if (native_wsi) {
      auto *invalid =
          SDL_CreateWindow("Non-Vulkan window", 32, 32, SDL_WINDOW_HIDDEN);
      require(invalid != nullptr, SDL_GetError());
      bool rejected = false;
      try {
        auto renderer = make_check_renderer(
            invalid, sdlfe::RendererBackend::core_critical_wsi);
      } catch (const std::exception &error) {
        rejected =
            std::string_view(error.what()).find("SDL Vulkan surface:") == 0;
      }
      SDL_DestroyWindow(invalid);
      require(rejected,
              "Native WSI accepted a window without Vulkan surface support");

      auto tracker =
          std::make_shared<cc_mw3_re::platform::SdlWindowStateTracker>(window);
      require(tracker->is_owner_thread(),
              "Adapter check must execute on the SDL owner thread");
      bool foreign_sample_rejected = false;
      std::thread foreign([&] {
        try {
          tracker->sample_owner();
        } catch (const std::runtime_error &) {
          foreign_sample_rejected = true;
        }
      });
      foreign.join();
      require(foreign_sample_rejected,
              "Foreign thread must not query SDL window state");

      // Verify worker resident/resize handle resolution and coherent scope
      const auto native = cc_mw3_re::platform::get_window_native_handle(window);
      const auto hwnd = cc_mw3_re::platform::get_window_hwnd(window);
      bool worker_setup_ok = false;
      std::thread worker([&] {
        try {
          cc_mw3_re::platform::ExclusiveFullscreenHandler handler;
          handler.setup_swapchain_chain(native);
          const auto resolved =
              cc_mw3_re::platform::resolve_window_hwnd(native);
          if (resolved == hwnd) {
            worker_setup_ok = true;
          }
        } catch (...) {
          worker_setup_ok = false;
        }
      });
      worker.join();
      require(worker_setup_ok, "Worker thread must resolve cached native "
                               "window handle during swapchain setup");

      // Verify coherent snapshot and scope across queued job and owner update
      std::atomic<bool> worker_scope_ok{false};
      std::thread worker_job([&] {
        cc_mw3_re::platform::SdlWindowStateScope scope(tracker.get(),
                                                       {true, 1920, 1080});
        if (tracker->worker_drawable_width() == 1920 &&
            tracker->worker_drawable_height() == 1080 &&
            tracker->worker_visible()) {
          worker_scope_ok.store(true);
        }
      });
      tracker->sample_owner();
      worker_job.join();
      require(worker_scope_ok.load(), "Worker job must retain immutable "
                                      "captured state during owner sampling");
    }
    const auto backend = native_wsi
                             ? sdlfe::RendererBackend::core_critical_wsi
                             : sdlfe::RendererBackend::core_critical_dxgi;
    if (lens_flare_check) {
      check_lens_flare_policy();
      check_lens_flare_depth();
      check_lens_flare_host(window, backend);
    } else if (native_sky_check)
      check_native_sky_unlit(window, backend);
    else if (menu_ripple_check)
        check_menu_ripple_gpu(window, backend);
    else if (producer_view_check)
        check_producer_views(window, backend);
    else if (scene_bindings_check) {
      check_hemisphere_mid_scene_flush(window, backend);
      check_scene_bindings(window, backend);
    } else if (pom_check) {
      check_owned_rigid_capture(window, backend);
      check_parallax(window, backend);
    }
    else if (ultrawide_check)
      check_ultrawide(window, backend);
    else if (geometry_check) {
      check_terrain_tile_indices();
      check_radial_world_visibility();
      check_radial_model_views(window, backend);
      check_campaign_fog_color();
      check_model_sky_eye();
      check_distance_fog(window, backend);
      check_owned_rigid_capture(window, backend);
      check_strict_geometry(window, backend);
      const auto gpu = check_native_geometry(window, backend);
      const auto reference = check_native_geometry(window, backend, true);
      require(gpu.size() == reference.size(),
              "Geometry comparison lost a scenario");
      for (std::size_t frame = 0; frame < gpu.size(); ++frame) {
        require(gpu[frame].size() == reference[frame].size(),
                "Geometry comparison lost pixels");
        for (std::size_t pixel = 0; pixel < gpu[frame].size(); ++pixel)
          for (unsigned shift : {0U, 8U, 16U})
            require(std::abs(int((gpu[frame][pixel] >> shift) & 255) -
                             int((reference[frame][pixel] >> shift) & 255)) <=
                        2,
                    "GPU/reference transform, fog, clipping or normal debug "
                    "mismatch");
      }
      check_gpu_prepared(window, backend);
      check_gpu_prepared_batch_extensions(window, backend);
      check_gpu_prepared_cockpit(window, backend);
      check_gpu_prepared_skin_eviction(window, backend);
    } else if (prepared_check) {
      if (material_check && threaded_checks) {
        check_sealed_environment(window, backend);
        check_lab_preview_lighting(window, backend);
      }
      check_16bit_texture_staging();
      check_upload_format_matches_decode();
      check_upload_key_formats(window, backend);
      check_16bit_texture_storage();
      check_texture_memory_line(window, backend);
      check_mission_target_transaction();
      check_frame_renderer_menu_handoff(backend);
      check_prepared(window, backend, quality, material_check);
    } else if (quality_check)
      check_quality(window, backend, quality);
    else {
      check_hemisphere_mid_scene_flush(window, backend);
      check_local_light_gpu(window, backend);
      check_native_fixture_gpu(window, backend);
      check_stock_annihilator_headlight_lens_gpu(window, backend);
      check_scene(window, backend);
      check_draw_state_dedup();
      check_indirect_visibility_gpu();
      check_scene_batching_gpu();
      check_menu_background_gpu(window, backend);
      check_menu_ripple_gpu(window, backend);
      check_canopy_drops_gpu(window, backend);
      check_frame_trace(window, backend);
    }
    if (native_wsi || material_check)
      check_fullscreen_resize(window, backend);
    // The staging checks write a temp effect-light catalog and set effect-light environment
    // variables (restored by their guards), so they run only in the --materials variants.
    if (material_check)
      check_local_light_staging(window, backend);
  } catch (const std::exception &error) {
    std::fprintf(stderr, "%s\n", error.what());
    result = 1;
  }
  if (window) {
    SDL_DestroyWindow(window);
  }
  SDL_Quit();
  return result;
}
