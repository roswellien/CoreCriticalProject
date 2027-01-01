#pragma once
// What the FSR 4 shaders need from the Vulkan device (development only, #869).
// The SDK offers FSR 4 by looking at the GPU, not at what the application switched on, so without
// this the shaders would run on features the device was never asked for.
#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include <vulkan/vulkan_core.h>

namespace mw34::fsr {

// Owns the structures it links into VkDeviceCreateInfo: keep it alive until the device exists.
class Fsr4DeviceFeatures {
  public:
    // The shaders are SPIR-V 1.5 and fix their subgroup size, which is core Vulkan from 1.3 on.
    static constexpr std::uint32_t kVulkanVersion = VK_API_VERSION_1_3;
    static constexpr std::array kExtensions{VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME,
                                            VK_EXT_SHADER_FLOAT8_EXTENSION_NAME};

    // Both the instance and the GPU must already be known to support kVulkanVersion.
    static bool supported(VkPhysicalDevice gpu, PFN_vkGetPhysicalDeviceFeatures2 get_features,
                          const std::vector<VkExtensionProperties> &extensions) {
        const auto is_listed = [&](const char *name) {
            return std::any_of(extensions.begin(), extensions.end(), [&](const auto &entry) {
                return !std::strcmp(entry.extensionName, name);
            });
        };
        if (!get_features || !std::all_of(kExtensions.begin(), kExtensions.end(), is_listed))
            return false;
        Fsr4DeviceFeatures offered;
        VkPhysicalDeviceFeatures2 query{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        query.pNext = offered.link(nullptr);
        get_features(gpu, &query);
        const auto flags = offered.needed();
        return std::all_of(flags.begin(), flags.end(),
                           [](const VkBool32 *flag) { return *flag == VK_TRUE; });
    }

    // Returns the new head of the pNext chain, with exactly the needed features switched on.
    void *enable(const void *next) {
        void *const head = link(next);
        for (VkBool32 *flag : needed())
            *flag = VK_TRUE;
        return head;
    }

  private:
    std::array<VkBool32 *, 12> needed() {
        return {&vulkan11_.storageBuffer16BitAccess,
                &vulkan11_.variablePointersStorageBuffer,
                &vulkan11_.variablePointers,
                &vulkan12_.shaderFloat16,
                &vulkan12_.shaderInt8,
                &vulkan12_.descriptorBindingPartiallyBound,
                &vulkan12_.vulkanMemoryModel,
                &vulkan12_.vulkanMemoryModelDeviceScope,
                &vulkan13_.subgroupSizeControl,
                &cooperative_matrix_.cooperativeMatrix,
                &float8_.shaderFloat8,
                &float8_.shaderFloat8CooperativeMatrix};
    }

    void *link(const void *next) {
        vulkan11_.pNext = &vulkan12_;
        vulkan12_.pNext = &vulkan13_;
        vulkan13_.pNext = &cooperative_matrix_;
        cooperative_matrix_.pNext = &float8_;
        float8_.pNext = const_cast<void *>(next);
        return &vulkan11_;
    }

    VkPhysicalDeviceVulkan11Features vulkan11_{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceVulkan12Features vulkan12_{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features vulkan13_{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR cooperative_matrix_{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
    VkPhysicalDeviceShaderFloat8FeaturesEXT float8_{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT};
};

} // namespace mw34::fsr
