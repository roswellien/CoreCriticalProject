// Development probe: proves FSR context creation on the renderer's own Vulkan device, no dispatch.
// Dispatch may need more; the later FSR dispatch phase must recheck the device contracts.
#if defined(_WIN32) && defined(MW3_FIDELITYFX_SDK)

#include <windows.h>

#include <softpub.h>
#include <wintrust.h>

#include <ffx_api.h>
#include <ffx_upscale.h>
#include <vk/ffx_api_vk.h>

// mw3ccvulkan_checks compiles C++20 with char8_t switched off (see its CMake options), and the
// JSON library's C++20 paths use char8_t. Telling it the language level is C++17 keeps it off them.
#define JSON_HAS_CPP_11
#define JSON_HAS_CPP_14
#define JSON_HAS_CPP_17
#include "../../../third_party/nlohmann-json/json.hpp"
#include "platform/vk_loader.hpp"

namespace {

class SdkFileGuard {
  public:
    explicit SdkFileGuard(const std::filesystem::path &path) {
        handle_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            const DWORD error = GetLastError();
            throw std::runtime_error("Cannot lock FSR SDK file: " + path.string() +
                                     " error=" + std::to_string(error));
        }
    }

    SdkFileGuard(const SdkFileGuard &) = delete;
    SdkFileGuard &operator=(const SdkFileGuard &) = delete;

    ~SdkFileGuard() {
        if (handle_ != INVALID_HANDLE_VALUE)
            CloseHandle(handle_);
    }

  private:
    HANDLE handle_{INVALID_HANDLE_VALUE};
};

void verify_sdk_pins(const std::filesystem::path &sdk_folder,
                     const std::filesystem::path &pin_file) {
    std::ifstream input(pin_file);
    if (!input)
        throw std::runtime_error("Cannot open FSR pin file: " + pin_file.string());
    const auto pins = nlohmann::json::parse(input);
    if (!pins.is_object() || !pins.contains("sdk_version") || !pins.at("sdk_version").is_string() ||
        !pins.contains("sdk_files") || !pins.at("sdk_files").is_object() ||
        pins.at("sdk_files").empty())
        throw std::runtime_error("FSR pin file needs sdk_version and a non-empty sdk_files object");

    const auto &files = pins.at("sdk_files");
    for (const auto &[name, value] : files.items()) {
        const std::filesystem::path relative(name);
        // Root names also reject drive-relative paths such as C:foo on Windows.
        if (name.empty() || name.find('\0') != std::string::npos || relative.has_root_path() ||
            std::any_of(relative.begin(), relative.end(),
                        [](const auto &part) { return part == ".."; }))
            throw std::runtime_error("Invalid SDK pin path: " + name);
        if (!value.is_string())
            throw std::runtime_error("Invalid SDK SHA-256 pin: " + name);
        const auto expected = value.get<std::string>();
        const bool lowercase_sha256 =
            expected.size() == 64 && std::all_of(expected.begin(), expected.end(), [](char digit) {
                return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
            });
        if (!lowercase_sha256)
            throw std::runtime_error("Invalid SDK SHA-256 pin: " + name);
        // sha256_file returns lowercase hex and names missing/unreadable files in its exceptions.
        if (platform::integrity::sha256_file(sdk_folder / relative) != expected)
            throw std::runtime_error("SDK SHA-256 mismatch: " + name);
    }
    // A non-empty manifest alone must not allow either executable SDK component to go unpinned.
    for (const auto *name :
         {"signedbin/amd_fidelityfx_loader_vk.dll", "signedbin/amd_fidelityfx_upscaler_vk.dll"}) {
        if (!files.contains(name))
            throw std::runtime_error(std::string("Missing SDK pin: ") + name);
    }
    std::printf("fsr.sdk_version=%s\n", pins.at("sdk_version").get<std::string>().c_str());
}

std::string fsr_hex_status(LONG status) {
    char text[16]{};
    std::snprintf(text, sizeof(text), "0x%08lx", static_cast<unsigned long>(status));
    return text;
}

void verify_sdk_signature(const std::filesystem::path &dll_path) {
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = dll_path.c_str();
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    // Revocation is checked for the whole certificate chain. Provider flags stay zero, so
    // Windows decides by its own policy whether that check may use the network.
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    // INVALID_HANDLE_VALUE tells the trust provider that this caller has no interactive user.
    const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &trust);
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    const LONG close_status =
        WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &trust);
    if (status != ERROR_SUCCESS)
        throw std::runtime_error("SDK signature verification failed: " + dll_path.string() +
                                 " status=" + fsr_hex_status(status));
    if (close_status != ERROR_SUCCESS)
        throw std::runtime_error("SDK signature state close failed: " + dll_path.string() +
                                 " status=" + fsr_hex_status(close_status));
}

std::filesystem::path verify_loaded_sdk_module(HMODULE module,
                                               const std::filesystem::path &expected_path) {
    if (!module)
        throw std::runtime_error("FSR SDK module mismatch: loaded=<not loaded> expected=" +
                                 expected_path.string());
    std::vector<wchar_t> filename(32768);
    const DWORD length =
        GetModuleFileNameW(module, filename.data(), static_cast<DWORD>(filename.size()));
    if (!length || length >= filename.size()) {
        const DWORD error = GetLastError();
        throw std::runtime_error(
            "Cannot locate FSR SDK module: loaded=<path unavailable> expected=" +
            expected_path.string() + " error=" + std::to_string(error));
    }
    const std::filesystem::path loaded_path(std::wstring(filename.data(), length));
    std::error_code error;
    const bool same_file = std::filesystem::equivalent(loaded_path, expected_path, error);
    if (error || !same_file)
        throw std::runtime_error("FSR SDK module mismatch: loaded=" + loaded_path.string() +
                                 " expected=" + expected_path.string());
    return loaded_path;
}

void reject_stray_sdk_dlls() {
    std::vector<wchar_t> executable(32768);
    const DWORD length =
        GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) {
        const DWORD error = GetLastError();
        throw std::runtime_error("Cannot locate FSR probe executable: error=" +
                                 std::to_string(error));
    }
    const auto folder =
        std::filesystem::path(std::wstring(executable.data(), length)).parent_path();
    for (const auto &entry : std::filesystem::directory_iterator(folder)) {
        auto name = entry.path().filename().wstring();
        std::transform(name.begin(), name.end(), name.begin(), [](wchar_t letter) {
            return letter >= L'A' && letter <= L'Z' ? wchar_t(letter + (L'a' - L'A')) : letter;
        });
        // Fail before any unchecked code is loaded: the SDK loader can search beside the
        // executable before consulting the selected SDK folder.
        if (name.starts_with(L"amd_fidelityfx_") && name.ends_with(L".dll"))
            throw std::runtime_error("Unchecked SDK DLL beside executable: " +
                                     entry.path().string());
    }
}

void check_fsr_result(ffxReturnCode_t result, const std::string &prefix, const char *operation) {
    std::printf("%s.%s=%u\n", prefix.c_str(), operation, unsigned(result));
    if (result != FFX_API_RETURN_OK)
        throw std::runtime_error(prefix + "." + operation + " failed: " + std::to_string(result));
}

struct FsrProviderResult {
    std::uint64_t id{};
    std::string name;
    bool created{};
    ffxReturnCode_t return_code{};
    std::uint64_t required_resources{}, optional_resources{}, memory_bytes{};
};

class FsrProbeSdk {
  public:
    FsrProbeSdk(const std::filesystem::path &loader_path,
                const std::filesystem::path &upscaler_path)
        : upscaler_path_(upscaler_path) {
        for (const auto *name :
             {L"amd_fidelityfx_loader_vk.dll", L"amd_fidelityfx_upscaler_vk.dll"}) {
            if (GetModuleHandleW(name))
                throw std::runtime_error("FSR SDK DLL already loaded: " +
                                         std::filesystem::path(name).string());
        }
        upscaler_library_.handle =
            LoadLibraryExW(upscaler_path.c_str(), nullptr,
                           LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!upscaler_library_.handle) {
            const DWORD error = GetLastError();
            throw std::runtime_error("Cannot load FSR upscaler: " + upscaler_path.string() +
                                     " error=" + std::to_string(error));
        }
        verify_loaded_sdk_module(upscaler_library_.handle, upscaler_path);
        library_.handle =
            LoadLibraryExW(loader_path.c_str(), nullptr,
                           LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!library_.handle) {
            const DWORD error = GetLastError();
            throw std::runtime_error("Cannot load FSR SDK: " + loader_path.string() +
                                     " error=" + std::to_string(error));
        }
        verify_loaded_sdk_module(library_.handle, loader_path);
        create_ = load_export<PfnFfxCreateContext>("ffxCreateContext");
        destroy_ = load_export<PfnFfxDestroyContext>("ffxDestroyContext");
        query_ = load_export<PfnFfxQuery>("ffxQuery");
    }

    FsrProbeSdk(const FsrProbeSdk &) = delete;
    FsrProbeSdk &operator=(const FsrProbeSdk &) = delete;

    std::vector<FsrProviderResult> probe_providers(VkDeviceContext device_context,
                                                   const char *label) {
        ffxQueryDescGetVersions versions{};
        versions.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        versions.device = &device_context;
        std::uint64_t count{};
        versions.outputCount = &count;
        check_fsr_result(query_(nullptr, &versions.header), label, "provider_count_result");
        std::printf("%s.provider_count=%llu\n", label, static_cast<unsigned long long>(count));
        if (count == 0)
            return {};
        if (count >= 100)
            throw std::runtime_error(std::string(label) + ": invalid FSR provider count");
        const auto capacity = count;
        std::vector<std::uint64_t> ids(count);
        std::vector<const char *> names(count);
        versions.versionIds = ids.data();
        versions.versionNames = names.data();
        check_fsr_result(query_(nullptr, &versions.header), label, "enumerate_providers");
        if (count == 0 || count > capacity)
            throw std::runtime_error(std::string(label) +
                                     ": FSR provider count changed unexpectedly");

        std::vector<FsrProviderResult> results;
        for (std::size_t index = 0; index < count; ++index) {
            if (!ids[index] || !names[index] || !*names[index])
                throw std::runtime_error(std::string(label) + ": missing FSR provider id or name");
            FsrProviderResult result;
            result.id = ids[index];
            result.name = names[index];
            results.push_back(std::move(result));
        }
        for (std::size_t index = 0; index < results.size(); ++index) {
            auto &result = results[index];
            const auto prefix = std::string(label) + ".provider[" + std::to_string(index) + "]";
            std::printf("%s.id=%llu\n", prefix.c_str(), static_cast<unsigned long long>(result.id));
            std::printf("%s.name=%s\n", prefix.c_str(), result.name.c_str());

            ffxCreateBackendVKDesc backend{};
            backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
            backend.deviceContext = device_context;
            ffxOverrideVersion override_version{};
            override_version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
            override_version.versionId = result.id;
            override_version.header.pNext = &backend.header;
            ffxQueryDescUpscaleGetResourceRequirements resources{};
            resources.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GET_RESOURCE_REQUIREMENTS;
            resources.header.pNext = &override_version.header;
            check_fsr_result(query_(nullptr, &resources.header), prefix, "resource_requirements");
            result.required_resources = resources.required_resources;
            result.optional_resources = resources.optional_resources;
            std::printf("%s.required_resources=%llu\n", prefix.c_str(),
                        static_cast<unsigned long long>(result.required_resources));
            std::printf("%s.optional_resources=%llu\n", prefix.c_str(),
                        static_cast<unsigned long long>(result.optional_resources));

            ffxCreateContextDescUpscaleVersion api_version{};
            api_version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
            api_version.version = FFX_UPSCALER_VERSION;
            api_version.header.pNext = &override_version.header;
            ffxCreateContextDescUpscale upscale{};
            upscale.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
            upscale.header.pNext = &api_version.header;
            upscale.flags = FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
            upscale.maxRenderSize = {1280, 720};
            upscale.maxUpscaleSize = {1920, 1080};
            ffxContext context{};
            result.return_code = create_(&context, &upscale.header, nullptr);
            std::printf("%s.create_result=%u\n", prefix.c_str(), unsigned(result.return_code));
            result.created = result.return_code == FFX_API_RETURN_OK;
            std::printf("%s.created=%s\n", prefix.c_str(), result.created ? "yes" : "no");
            if (!result.created)
                continue;

            try {
                // The loader resolves the upscaler by name; require our verified module even
                // after context creation so a different copy cannot silently replace it.
                if (!upscaler_module_checked_) {
                    const auto module = GetModuleHandleW(L"amd_fidelityfx_upscaler_vk.dll");
                    if (!module) {
                        const DWORD error = GetLastError();
                        throw std::runtime_error("FSR upscaler module unavailable: error=" +
                                                 std::to_string(error));
                    }
                    if (module != upscaler_library_.handle)
                        throw std::runtime_error("FSR loader did not use the preloaded upscaler");
                    const auto loaded_path = verify_loaded_sdk_module(module, upscaler_path_);
                    std::printf("fsr.upscaler_module=%s\n", loaded_path.string().c_str());
                    upscaler_module_checked_ = true;
                }
                if (!context)
                    throw std::runtime_error(prefix + ": successful create returned no context");
                ffxQueryGetProviderVersion actual{};
                actual.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
                check_fsr_result(query_(&context, &actual.header), prefix,
                                 "created_provider_result");
                if (!actual.versionName || !*actual.versionName || actual.versionId != result.id)
                    throw std::runtime_error(prefix + ": created provider does not match override");
                std::printf("%s.created_provider=%s\n", prefix.c_str(), actual.versionName);
                FfxApiEffectMemoryUsage memory{};
                ffxQueryDescUpscaleGetGPUMemoryUsage memory_query{};
                memory_query.header.type = FFX_API_QUERY_DESC_TYPE_UPSCALE_GPU_MEMORY_USAGE;
                memory_query.gpuMemoryUsageUpscaler = &memory;
                check_fsr_result(query_(&context, &memory_query.header), prefix, "memory_result");
                result.memory_bytes = memory.totalUsageInBytes;
                std::printf("%s.context_memory_bytes=%llu\n", prefix.c_str(),
                            static_cast<unsigned long long>(result.memory_bytes));
            } catch (...) {
                // Cleanup must preserve the verification or query failure that caused unwinding.
                if (context) {
                    const auto destroy_result = destroy_(&context, nullptr);
                    std::printf("%s.destroy_after_failure=%u\n", prefix.c_str(),
                                unsigned(destroy_result));
                    if (destroy_result != FFX_API_RETURN_OK)
                        std::fprintf(stderr, "%s.destroy_after_failure failed: %u\n",
                                     prefix.c_str(), unsigned(destroy_result));
                }
                throw;
            }
            check_fsr_result(destroy_(&context, nullptr), prefix, "destroy_result");
        }
        return results;
    }

  private:
    struct LibraryOwner {
        HMODULE handle{};
        ~LibraryOwner() {
            if (handle)
                FreeLibrary(handle);
        }
    };
    // Members unwind in reverse order: the loader must release its references first.
    LibraryOwner upscaler_library_;
    LibraryOwner library_;
    std::filesystem::path upscaler_path_;
    bool upscaler_module_checked_{};
    PfnFfxCreateContext create_{};
    PfnFfxDestroyContext destroy_{};
    PfnFfxQuery query_{};

    template <typename Function> Function load_export(const char *name) const {
        const auto function = reinterpret_cast<Function>(GetProcAddress(library_.handle, name));
        if (!function) {
            const DWORD error = GetLastError();
            throw std::runtime_error(std::string("Missing FSR export: ") + name +
                                     " error=" + std::to_string(error));
        }
        return function;
    }
};

void describe_device(const mw34::vkscene::Renderer::VulkanDeviceForTest &device,
                     const char *label) {
    if (!device.instance || !device.physical_device || !device.device || !device.queue ||
        !device.get_device_proc_addr)
        throw std::runtime_error(std::string(label) +
                                 ": renderer Vulkan device is not initialized");
    cc_mw3_re::platform::VulkanLoader loader;
    if (!loader.load() || !loader.get_instance_proc_addr())
        throw std::runtime_error(std::string(label) + ": Vulkan instance loader unavailable");
    const auto get = loader.get_instance_proc_addr();
    const auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        get(device.instance, "vkGetPhysicalDeviceProperties"));
    const auto get_families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        get(device.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    if (!get_properties || !get_families)
        throw std::runtime_error(std::string(label) +
                                 ": Vulkan device description functions missing");
    VkPhysicalDeviceProperties properties{};
    get_properties(device.physical_device, &properties);
    std::printf("%s.device_name=%s\n", label, properties.deviceName);
    std::printf("%s.vendor_id=0x%04x\n", label, properties.vendorID);
    std::printf("%s.device_id=0x%04x\n", label, properties.deviceID);
    std::printf("%s.driver_version=%u\n", label, properties.driverVersion);
    std::printf("%s.device_api_version=%u.%u.%u\n", label, VK_VERSION_MAJOR(properties.apiVersion),
                VK_VERSION_MINOR(properties.apiVersion), VK_VERSION_PATCH(properties.apiVersion));
    std::printf("%s.instance_requested_api_version=%u.%u\n", label,
                VK_VERSION_MAJOR(device.instance_api_version),
                VK_VERSION_MINOR(device.instance_api_version));
    std::uint32_t family_count{};
    get_families(device.physical_device, &family_count, nullptr);
    if (!family_count || device.queue_family_index >= family_count)
        throw std::runtime_error(std::string(label) + ": invalid renderer queue family");
    std::vector<VkQueueFamilyProperties> families(family_count);
    get_families(device.physical_device, &family_count, families.data());
    if (family_count > families.size() || device.queue_family_index >= family_count ||
        !families[device.queue_family_index].queueCount)
        throw std::runtime_error(std::string(label) + ": renderer queue family is unavailable");
    std::printf("%s.queue_family_index=%u\n", label, device.queue_family_index);
    std::printf("%s.queue_flags=0x%x\n", label, families[device.queue_family_index].queueFlags);

    struct FeatureName {
        const char *name;
        VkBool32 VkPhysicalDeviceFeatures::*member;
    };
    static constexpr FeatureName features[] = {
        {"robustBufferAccess", &VkPhysicalDeviceFeatures::robustBufferAccess},
        {"fullDrawIndexUint32", &VkPhysicalDeviceFeatures::fullDrawIndexUint32},
        {"imageCubeArray", &VkPhysicalDeviceFeatures::imageCubeArray},
        {"independentBlend", &VkPhysicalDeviceFeatures::independentBlend},
        {"geometryShader", &VkPhysicalDeviceFeatures::geometryShader},
        {"tessellationShader", &VkPhysicalDeviceFeatures::tessellationShader},
        {"sampleRateShading", &VkPhysicalDeviceFeatures::sampleRateShading},
        {"dualSrcBlend", &VkPhysicalDeviceFeatures::dualSrcBlend},
        {"logicOp", &VkPhysicalDeviceFeatures::logicOp},
        {"multiDrawIndirect", &VkPhysicalDeviceFeatures::multiDrawIndirect},
        {"drawIndirectFirstInstance", &VkPhysicalDeviceFeatures::drawIndirectFirstInstance},
        {"depthClamp", &VkPhysicalDeviceFeatures::depthClamp},
        {"depthBiasClamp", &VkPhysicalDeviceFeatures::depthBiasClamp},
        {"fillModeNonSolid", &VkPhysicalDeviceFeatures::fillModeNonSolid},
        {"depthBounds", &VkPhysicalDeviceFeatures::depthBounds},
        {"wideLines", &VkPhysicalDeviceFeatures::wideLines},
        {"largePoints", &VkPhysicalDeviceFeatures::largePoints},
        {"alphaToOne", &VkPhysicalDeviceFeatures::alphaToOne},
        {"multiViewport", &VkPhysicalDeviceFeatures::multiViewport},
        {"samplerAnisotropy", &VkPhysicalDeviceFeatures::samplerAnisotropy},
        {"textureCompressionETC2", &VkPhysicalDeviceFeatures::textureCompressionETC2},
        {"textureCompressionASTC_LDR", &VkPhysicalDeviceFeatures::textureCompressionASTC_LDR},
        {"textureCompressionBC", &VkPhysicalDeviceFeatures::textureCompressionBC},
        {"occlusionQueryPrecise", &VkPhysicalDeviceFeatures::occlusionQueryPrecise},
        {"pipelineStatisticsQuery", &VkPhysicalDeviceFeatures::pipelineStatisticsQuery},
        {"vertexPipelineStoresAndAtomics",
         &VkPhysicalDeviceFeatures::vertexPipelineStoresAndAtomics},
        {"fragmentStoresAndAtomics", &VkPhysicalDeviceFeatures::fragmentStoresAndAtomics},
        {"shaderTessellationAndGeometryPointSize",
         &VkPhysicalDeviceFeatures::shaderTessellationAndGeometryPointSize},
        {"shaderImageGatherExtended", &VkPhysicalDeviceFeatures::shaderImageGatherExtended},
        {"shaderStorageImageExtendedFormats",
         &VkPhysicalDeviceFeatures::shaderStorageImageExtendedFormats},
        {"shaderStorageImageMultisample", &VkPhysicalDeviceFeatures::shaderStorageImageMultisample},
        {"shaderStorageImageReadWithoutFormat",
         &VkPhysicalDeviceFeatures::shaderStorageImageReadWithoutFormat},
        {"shaderStorageImageWriteWithoutFormat",
         &VkPhysicalDeviceFeatures::shaderStorageImageWriteWithoutFormat},
        {"shaderUniformBufferArrayDynamicIndexing",
         &VkPhysicalDeviceFeatures::shaderUniformBufferArrayDynamicIndexing},
        {"shaderSampledImageArrayDynamicIndexing",
         &VkPhysicalDeviceFeatures::shaderSampledImageArrayDynamicIndexing},
        {"shaderStorageBufferArrayDynamicIndexing",
         &VkPhysicalDeviceFeatures::shaderStorageBufferArrayDynamicIndexing},
        {"shaderStorageImageArrayDynamicIndexing",
         &VkPhysicalDeviceFeatures::shaderStorageImageArrayDynamicIndexing},
        {"shaderClipDistance", &VkPhysicalDeviceFeatures::shaderClipDistance},
        {"shaderCullDistance", &VkPhysicalDeviceFeatures::shaderCullDistance},
        {"shaderFloat64", &VkPhysicalDeviceFeatures::shaderFloat64},
        {"shaderInt64", &VkPhysicalDeviceFeatures::shaderInt64},
        {"shaderInt16", &VkPhysicalDeviceFeatures::shaderInt16},
        {"shaderResourceResidency", &VkPhysicalDeviceFeatures::shaderResourceResidency},
        {"shaderResourceMinLod", &VkPhysicalDeviceFeatures::shaderResourceMinLod},
        {"sparseBinding", &VkPhysicalDeviceFeatures::sparseBinding},
        {"sparseResidencyBuffer", &VkPhysicalDeviceFeatures::sparseResidencyBuffer},
        {"sparseResidencyImage2D", &VkPhysicalDeviceFeatures::sparseResidencyImage2D},
        {"sparseResidencyImage3D", &VkPhysicalDeviceFeatures::sparseResidencyImage3D},
        {"sparseResidency2Samples", &VkPhysicalDeviceFeatures::sparseResidency2Samples},
        {"sparseResidency4Samples", &VkPhysicalDeviceFeatures::sparseResidency4Samples},
        {"sparseResidency8Samples", &VkPhysicalDeviceFeatures::sparseResidency8Samples},
        {"sparseResidency16Samples", &VkPhysicalDeviceFeatures::sparseResidency16Samples},
        {"sparseResidencyAliased", &VkPhysicalDeviceFeatures::sparseResidencyAliased},
        {"variableMultisampleRate", &VkPhysicalDeviceFeatures::variableMultisampleRate},
        {"inheritedQueries", &VkPhysicalDeviceFeatures::inheritedQueries},
    };
    std::string enabled_features;
    for (const auto &feature : features) {
        if (device.enabled_features.*(feature.member)) {
            if (!enabled_features.empty())
                enabled_features += ',';
            enabled_features += feature.name;
        }
    }
    std::printf("%s.enabled_features=%s\n", label,
                enabled_features.empty() ? "none" : enabled_features.c_str());
    std::printf("%s.enabled_extension_count=%zu\n", label, device.enabled_extensions.size());
    for (std::size_t index = 0; index < device.enabled_extensions.size(); ++index)
        std::printf("%s.enabled_extension[%zu]=%s\n", label, index,
                    device.enabled_extensions[index].c_str());
}

int run_fsr_probe(const std::filesystem::path &sdk_folder, const std::filesystem::path &pin_file) {
    namespace vk = mw34::vkscene;
    // Preserve the last SDK operation if a provider fails inside its own code.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (sdk_folder.empty())
        throw std::runtime_error("FSR SDK folder must not be empty");
    auto sdk_path = std::filesystem::absolute(sdk_folder).lexically_normal();
    sdk_path.make_preferred();
    if (!sdk_path.is_absolute())
        throw std::runtime_error("FSR SDK folder must be absolute: " + sdk_path.string());
    const std::filesystem::path configured_sdk_path(MW3_FIDELITYFX_SDK_DIR_CONFIGURED);
    std::error_code sdk_path_error;
    const bool same_sdk =
        std::filesystem::equivalent(sdk_path, configured_sdk_path, sdk_path_error);
    // The API structs have no size field to detect a header/DLL mismatch at runtime.
    if (sdk_path_error || !same_sdk)
        throw std::runtime_error("FSR probe was compiled against SDK folder " +
                                 configured_sdk_path.string() +
                                 " but asked to verify another SDK folder: " + sdk_path.string());
    const auto loader_path = sdk_path / "signedbin" / "amd_fidelityfx_loader_vk.dll";
    const auto upscaler_path = sdk_path / "signedbin" / "amd_fidelityfx_upscaler_vk.dll";
    // Denying write/delete sharing keeps the bytes hashed, signature-checked and loaded identical.
    // These guards outlive every SDK instance, including its DLL unloads.
    const SdkFileGuard loader_guard(loader_path);
    const SdkFileGuard upscaler_guard(upscaler_path);
    verify_sdk_pins(sdk_path, pin_file);
    verify_sdk_signature(loader_path);
    verify_sdk_signature(upscaler_path);
    reject_stray_sdk_dlls();

    struct ConfigurationResult {
        const char *label;
        std::vector<FsrProviderResult> providers;
    };
    std::array<ConfigurationResult, 2> configurations{{{"minimal", {}}, {"game-full", {}}}};
    const auto probe = [&loader_path, &upscaler_path](vk::Renderer &renderer, const char *label) {
        // Device creation is lazy. An empty canvas preparation initializes it without a scene.
        renderer.prepare_canvas_textures({});
        // Unload the SDK while this renderer's Vulkan device is still alive.
        FsrProbeSdk sdk(loader_path, upscaler_path);
        const auto device = renderer.vulkan_device_for_test();
        describe_device(device, label);
        const VkDeviceContext context{device.device, device.physical_device,
                                      device.get_device_proc_addr};
        return sdk.probe_providers(context, label);
    };
    {
        vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8);
        configurations[0].providers = probe(renderer, configurations[0].label);
    }
    {
        cc_mw3_re::RendererBridgeConfig config;
        config.lens_flare = true;
        const vk::Renderer::WindowSurface surface{};
        const vk::Renderer::Quality quality{
            .samples_x = 1, .samples_y = 1, .anisotropy = 16, .fxaa = false};
        const bool models = false;
        const mw34::sun::Settings lighting{};
        const bool native_geometry = true;
        vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, surface, quality, models, lighting,
                              native_geometry, config);
        configurations[1].providers = probe(renderer, configurations[1].label);
    }

    std::vector<std::pair<std::uint64_t, std::string>> providers;
    for (const auto &configuration : configurations) {
        for (const auto &provider : configuration.providers) {
            const auto found =
                std::find_if(providers.begin(), providers.end(),
                             [&](const auto &item) { return item.first == provider.id; });
            if (found == providers.end())
                providers.emplace_back(provider.id, provider.name);
        }
    }
    bool passed = !providers.empty();
    for (const auto &configuration : configurations) {
        if (configuration.providers.empty()) {
            std::printf("%s.summary=no providers enumerated\n", configuration.label);
            passed = false;
        }
        // Check the union so a provider disappearing on one configuration cannot look like success.
        for (const auto &[id, name] : providers) {
            const auto found =
                std::find_if(configuration.providers.begin(), configuration.providers.end(),
                             [&](const auto &item) { return item.id == id; });
            if (found == configuration.providers.end()) {
                std::printf("%s.summary.provider[%llu]=name=%s created=no not-enumerated\n",
                            configuration.label, static_cast<unsigned long long>(id), name.c_str());
                passed = false;
                continue;
            }
            const auto &provider = *found;
            std::printf("%s.summary.provider[%llu]=name=%s created=%s return_code=%u "
                        "required_resources=%llu optional_resources=%llu memory_bytes=%llu\n",
                        configuration.label, static_cast<unsigned long long>(provider.id),
                        provider.name.c_str(), provider.created ? "yes" : "no",
                        unsigned(provider.return_code),
                        static_cast<unsigned long long>(provider.required_resources),
                        static_cast<unsigned long long>(provider.optional_resources),
                        static_cast<unsigned long long>(provider.memory_bytes));
            passed = passed && provider.created;
        }
    }
    std::printf("%s FSR probe: context creation only; no dispatch\n", passed ? "PASS" : "FAIL");
    return passed ? 0 : 1;
}

} // namespace

#endif
