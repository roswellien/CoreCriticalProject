#include "renderer/fsr_upscaler.hpp"

#include <stdexcept>

#if defined(_WIN32) && defined(MW3_FIDELITYFX_SDK)

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <set>
#include <string_view>
#include <vector>

#include "frontend/sdl/log.h"
#include "platform/float_state.hpp"
#include "platform/sha256.hpp"
#include "renderer/fsr_sdk_files.hpp"

#include <ffx_api.h>
#include <ffx_upscale.h>
#include <vk/ffx_api_vk.h>

namespace mw34::fsr {
namespace {

constexpr std::string_view kFsr4 = "4.";
constexpr std::string_view kFsr3 = "3.1.";

// SDK 2.4.0. A new SDK version needs new values here and in
// tools/fidelityfx-probe/dependencies.json.
constexpr std::string_view kLoaderSha256 =
    "38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9";
constexpr std::string_view kUpscalerSha256 =
    "4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7";

// Players get AMD's two DLLs in the runtime's resources folder; a development build reads them
// from the local SDK it was configured with.
std::filesystem::path dll_folder() {
#ifdef MW3_PACKAGE_BUILD
    return executable_folder().parent_path() / "resources" / "fidelityfx";
#else
    return std::filesystem::path(MW3_FIDELITYFX_SDK_DIR_CONFIGURED).make_preferred() /
           "signedbin";
#endif
}

// A hash, and not the signature, because checking a certificate for revocation needs the
// network, and FSR has to work without one.
void verify_dll(const std::filesystem::path &path, std::string_view expected_sha256) {
    if (platform::integrity::sha256_file(path) != expected_sha256)
        throw std::runtime_error("FSR: " + path_text(path.filename()) +
                                 " is not the version this game was built for");
}

struct LibraryHandle {
    HMODULE handle{};
    ~LibraryHandle() {
        if (handle)
            FreeLibrary(handle);
    }
};

void check(ffxReturnCode_t result, const char *operation) {
    if (result != FFX_API_RETURN_OK)
        throw std::runtime_error(std::string("FSR: ") + operation + " failed (" +
                                 std::to_string(result) + ")");
}

void log_sdk_message(uint32_t type, const wchar_t *message) {
    const std::string text = message ? path_text(message) : "(no text)";
    // The SDK repeats its advice every frame. Once per message is enough to act on.
    static std::mutex mutex;
    static std::set<std::string> reported;
    {
        const std::lock_guard lock(mutex);
        if (!reported.insert(text).second)
            return;
    }
    if (type == FFX_API_MESSAGE_TYPE_ERROR)
        MW3_LOG(E, "[FSR] %s\n", text.c_str());
    else
        MW3_LOG(W, "[FSR] %s\n", text.c_str());
}

FfxApiResource describe_image(VkImage image, VkFormat format, VkExtent2D size,
                              VkImageUsageFlags usage, uint32_t state) {
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {size.width, size.height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.usage = usage;
    return ffxApiGetResourceVK(reinterpret_cast<void *>(image),
                               ffxApiGetImageResourceDescriptionVK(image, info, 0), state);
}

} // namespace

struct Upscaler::Implementation {
    std::filesystem::path loader_path;
    std::filesystem::path upscaler_path;
    // Members are destroyed in reverse order: the loader releases its references before the
    // upscaler DLL goes, and the files stay locked until both are unloaded.
    std::unique_ptr<SdkFileGuard> loader_guard;
    std::unique_ptr<SdkFileGuard> upscaler_guard;
    LibraryHandle upscaler_library;
    LibraryHandle loader_library;
    PfnFfxCreateContext create{};
    PfnFfxDestroyContext destroy{};
    PfnFfxQuery query{};
    PfnFfxDispatch dispatch{};
    VkDeviceContext device{};
    std::uint64_t provider_id{};
    std::string provider_name;
    ffxContext context{};
    VkExtent2D render_size{};
    VkExtent2D output_size{};

    ~Implementation() { destroy_context(); }

    void destroy_context() noexcept {
        if (!context)
            return;
        const auto result = destroy(&context, nullptr);
        if (result != FFX_API_RETURN_OK)
            MW3_LOG(E, "[FSR] destroying the context failed (%u)\n", unsigned(result));
        context = {};
    }

    static HMODULE load(const std::filesystem::path &path) {
        const HMODULE module =
            LoadLibraryExW(path.c_str(), nullptr,
                           LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module) {
            const DWORD error = GetLastError();
            throw std::runtime_error("FSR: cannot load " + path_text(path.filename()) +
                                     " error=" + std::to_string(error));
        }
        return module;
    }

    template <typename Function> Function find_export(const char *name) const {
        const auto function =
            reinterpret_cast<Function>(GetProcAddress(loader_library.handle, name));
        if (!function)
            throw std::runtime_error(std::string("FSR: missing SDK export ") + name);
        return function;
    }

    void select_provider(Generation generation) {
        ffxQueryDescGetVersions versions{};
        versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        versions.device = &device;
        std::uint64_t count{};
        versions.outputCount = &count;
        check(query(nullptr, &versions.header), "counting providers");
        std::vector<std::uint64_t> ids(count);
        std::vector<const char *> names(count);
        versions.versionIds = ids.data();
        versions.versionNames = names.data();
        if (count)
            check(query(nullptr, &versions.header), "listing providers");
        const auto choose = [&](std::string_view version_prefix) {
            for (std::size_t index = 0; index < ids.size() && index < count; ++index) {
                if (names[index] && std::string_view(names[index]).starts_with(version_prefix)) {
                    provider_id = ids[index];
                    provider_name = names[index];
                    return true;
                }
            }
            return false;
        };
        // The SDK lists FSR 4 only on GPUs that can run it.
        if (generation != Generation::fsr3 && choose(kFsr4))
            return;
        if (generation == Generation::fsr4)
            throw std::runtime_error("FSR: the SDK offers no FSR 4 upscaler on this GPU");
        if (!choose(kFsr3))
            throw std::runtime_error("FSR: the SDK offers no FSR 3.1 upscaler on this GPU");
    }

    bool is_fsr4() const noexcept { return provider_name.starts_with(kFsr4); }
};

bool available() noexcept { return true; }

Upscaler::Upscaler(const Device &device, Generation generation)
    : implementation_(std::make_unique<Implementation>()) {
    auto &self = *implementation_;
    const std::filesystem::path folder = dll_folder();
    self.loader_path = folder / "amd_fidelityfx_loader_vk.dll";
    self.upscaler_path = folder / "amd_fidelityfx_upscaler_vk.dll";
    reject_stray_sdk_dlls();
    // Denying write sharing keeps the bytes that were checked the bytes that get loaded.
    self.loader_guard = std::make_unique<SdkFileGuard>(self.loader_path);
    self.upscaler_guard = std::make_unique<SdkFileGuard>(self.upscaler_path);
    verify_dll(self.loader_path, kLoaderSha256);
    verify_dll(self.upscaler_path, kUpscalerSha256);
    self.upscaler_library.handle = Implementation::load(self.upscaler_path);
    verify_loaded_sdk_module(self.upscaler_library.handle, self.upscaler_path);
    self.loader_library.handle = Implementation::load(self.loader_path);
    verify_loaded_sdk_module(self.loader_library.handle, self.loader_path);

    self.create = self.find_export<PfnFfxCreateContext>("ffxCreateContext");
    self.destroy = self.find_export<PfnFfxDestroyContext>("ffxDestroyContext");
    self.query = self.find_export<PfnFfxQuery>("ffxQuery");
    self.dispatch = self.find_export<PfnFfxDispatch>("ffxDispatch");
    self.device = {device.device, device.physical_device, device.get_device_proc_addr};
    self.select_provider(generation);
}

Upscaler::~Upscaler() {
    // AMD's code and the unloading of its DLLs may change the floating-point state the game needs.
    const platform::FloatStateScope keep_float_state;
    implementation_.reset();
}

const std::string &Upscaler::version() const noexcept { return implementation_->provider_name; }

bool Upscaler::is_fsr4() const noexcept { return implementation_->is_fsr4(); }

bool Upscaler::prepare(VkExtent2D render_size, VkExtent2D output_size) {
    auto &self = *implementation_;
    const bool same_sizes = self.render_size.width == render_size.width &&
                            self.render_size.height == render_size.height &&
                            self.output_size.width == output_size.width &&
                            self.output_size.height == output_size.height;
    if (self.context && same_sizes)
        return false;
    self.destroy_context();

    ffxCreateBackendVKDesc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.deviceContext = self.device;
    ffxOverrideVersion provider{};
    provider.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    provider.header.pNext = &backend.header;
    provider.versionId = self.provider_id;
    ffxCreateContextDescUpscaleVersion api_version{};
    api_version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    api_version.header.pNext = &provider.header;
    api_version.version = FFX_UPSCALER_VERSION;
    ffxCreateContextDescUpscale upscale{};
    upscale.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    upscale.header.pNext = &api_version.header;
    // Depth is near / view depth, so 1 is the near plane and 0 is infinitely far. The world is
    // drawn straight into display (sRGB-coded) values with no exposure, hence no HDR flags.
    upscale.flags = FFX_UPSCALE_ENABLE_DEPTH_INVERTED | FFX_UPSCALE_ENABLE_DEPTH_INFINITE |
                    FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
#ifndef MW3_PACKAGE_BUILD
    upscale.flags |= FFX_UPSCALE_ENABLE_DEBUG_CHECKING; // advice for us, not for players' logs
#endif
    // FSR 4 refuses to run without an exposure. The game has none to give, so the SDK measures it.
    if (self.is_fsr4())
        upscale.flags |= FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
    upscale.maxRenderSize = {render_size.width, render_size.height};
    upscale.maxUpscaleSize = {output_size.width, output_size.height};
    upscale.fpMessage = &log_sdk_message;
    check(self.create(&self.context, &upscale.header, nullptr), "creating the context");
    if (!self.context)
        throw std::runtime_error("FSR: the SDK returned no context");
    // The loader finds the upscaler by name; make sure it used the copy that was checked.
    if (GetModuleHandleW(L"amd_fidelityfx_upscaler_vk.dll") != self.upscaler_library.handle)
        throw std::runtime_error("FSR: the SDK loaded an unchecked upscaler DLL");
    ffxQueryGetProviderVersion actual{};
    actual.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    check(self.query(&self.context, &actual.header), "reading the created provider");
    if (actual.versionId != self.provider_id)
        throw std::runtime_error("FSR: the SDK created a different provider than requested");
    self.render_size = render_size;
    self.output_size = output_size;
    return true;
}

void Upscaler::record(const Frame &frame) {
    auto &self = *implementation_;
    if (!self.context)
        throw std::runtime_error("FSR: no context for this frame");
    constexpr VkImageUsageFlags kSampled = VK_IMAGE_USAGE_SAMPLED_BIT;
    constexpr uint32_t kRead = FFX_API_RESOURCE_STATE_COMPUTE_READ;

    ffxDispatchDescUpscale upscale{};
    upscale.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    upscale.commandList = frame.commands;
    upscale.color = describe_image(frame.color, VK_FORMAT_R8G8B8A8_UNORM, frame.render_size,
                                   kSampled, kRead);
    upscale.depth =
        describe_image(frame.depth, VK_FORMAT_R32_SFLOAT, frame.render_size, kSampled, kRead);
    upscale.motionVectors =
        describe_image(frame.motion, VK_FORMAT_R32G32_SFLOAT, frame.render_size, kSampled, kRead);
    // FSR 4 ignores this mask and judges blended effects from the picture itself.
    upscale.reactive =
        describe_image(frame.reactive, VK_FORMAT_R8_UNORM, frame.render_size, kSampled, kRead);
    upscale.output = describe_image(frame.output, VK_FORMAT_R8G8B8A8_UNORM, frame.output_size,
                                    VK_IMAGE_USAGE_STORAGE_BIT | kSampled,
                                    FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    upscale.jitterOffset = {frame.jitter[0], frame.jitter[1]};
    upscale.motionVectorScale = {1.f, 1.f}; // the motion is already in render pixels
    upscale.renderSize = {frame.render_size.width, frame.render_size.height};
    upscale.upscaleSize = {frame.output_size.width, frame.output_size.height};
    upscale.frameTimeDelta = frame.milliseconds_since_last_frame;
    upscale.preExposure = 1.f;
    upscale.reset = frame.reset;
    upscale.enableSharpening = frame.sharpness > 0.f;
    upscale.sharpness = frame.sharpness;
    upscale.cameraNear = frame.near_plane;
    upscale.cameraFar = frame.far_plane;
    upscale.cameraFovAngleVertical = frame.vertical_field_of_view;
    upscale.viewSpaceToMetersFactor = 1.f; // the game's world units are metres
    upscale.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
    check(self.dispatch(&self.context, &upscale.header), "recording the upscale");
}

} // namespace mw34::fsr

#else

namespace mw34::fsr {

struct Upscaler::Implementation {
    std::string version;
};

bool available() noexcept { return false; }

Upscaler::Upscaler(const Device &, Generation) {
    throw std::runtime_error("This build has no FSR: configure it with MW3_FIDELITYFX_SDK_DIR");
}
Upscaler::~Upscaler() = default;
bool Upscaler::prepare(VkExtent2D, VkExtent2D) { return false; }
void Upscaler::record(const Frame &) {}
const std::string &Upscaler::version() const noexcept { return implementation_->version; }
bool Upscaler::is_fsr4() const noexcept { return false; }

} // namespace mw34::fsr

#endif
