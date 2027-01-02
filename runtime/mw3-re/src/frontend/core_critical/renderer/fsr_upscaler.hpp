#pragma once
// AMD FSR 4 or 3.1 temporal upscaling for the Vulkan scene renderer (#869).
// This header names no FidelityFX type, so every file that includes the renderer sees the same
// class whether or not the build was given the SDK.
#include <array>
#include <memory>
#include <stdexcept>
#include <string>

#include <vulkan/vulkan_core.h>

namespace mw34::fsr {

struct Device {
    VkPhysicalDevice physical_device{};
    VkDevice device{};
    PFN_vkGetDeviceProcAddr get_device_proc_addr{};
};

// One frame of inputs. Every input image is in SHADER_READ_ONLY_OPTIMAL and the output is in
// GENERAL, both already visible to compute shaders; the images keep those layouts.
struct Frame {
    VkCommandBuffer commands{};
    VkImage color{};    // R8G8B8A8_UNORM, sRGB-coded world colour without the HUD
    VkImage depth{};    // R32_SFLOAT, near / view depth, 0 where nothing was drawn
    VkImage motion{};   // R32G32_SFLOAT, previous minus current position in render pixels, Y down
    VkImage reactive{}; // R8_UNORM, how little of the history a pixel may keep
    VkImage output{};   // R8G8B8A8_UNORM storage image
    VkExtent2D render_size{};
    VkExtent2D output_size{};
    // How far the picture was shifted this frame, in render pixels, Y down.
    std::array<float, 2> jitter{};
    float milliseconds_since_last_frame{};
    float near_plane{};
    float far_plane{};
    float vertical_field_of_view{}; // radians
    float sharpness{};              // FSR's own sharpening: 0 off, 1 strongest
    bool reset{};                   // drop the history: camera cut or missing frame
};

// Sharpening when nobody chose one. Enlarging softens fine texture, and 0.5
// brings it back to about the detail of a full-size picture. At full size nothing was softened.
constexpr float default_sharpness(VkExtent2D render_size, VkExtent2D output_size) noexcept {
    const bool enlarges =
        render_size.width < output_size.width || render_size.height < output_size.height;
    return enlarges ? 0.5f : 0.f;
}

// FSR cannot run on this computer. The renderer then starts again without it.
class Unavailable : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

// Which FSR generation to run.
enum class Generation {
    best, // FSR 4 where the SDK offers it on this GPU, otherwise FSR 3.1
    fsr3,
    fsr4,
};

// Whether this build was given the SDK (CMake MW3_FIDELITYFX_SDK_DIR).
bool available() noexcept;

// Owns the verified DLLs and one FSR context. Everything throws on failure; nothing falls back
// silently. The caller must keep the device alive for as long as this object exists, and must
// wait for its submitted work before calling prepare() or destroying it.
class Upscaler {
  public:
    explicit Upscaler(const Device &device, Generation generation = Generation::best);
    ~Upscaler();
    Upscaler(const Upscaler &) = delete;
    Upscaler &operator=(const Upscaler &) = delete;

    // Creates the context for these sizes. Returns true when it is a new one without history.
    bool prepare(VkExtent2D render_size, VkExtent2D output_size);
    void record(const Frame &frame);
    const std::string &version() const noexcept;
    bool is_fsr4() const noexcept;

  private:
    struct Implementation;
    std::unique_ptr<Implementation> implementation_;
};

} // namespace mw34::fsr
