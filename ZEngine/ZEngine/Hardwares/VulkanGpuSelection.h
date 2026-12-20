#pragma once

#include <vulkan/vulkan.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ZEngine::Hardwares
{
    struct VulkanGpuCandidate
    {
        VkPhysicalDevice     Device    = VK_NULL_HANDLE;
        VkPhysicalDeviceType Type      = VK_PHYSICAL_DEVICE_TYPE_OTHER;
        std::string          Id        = {};
        std::string          Name      = {};
        const char*          Rejection = nullptr;
    };

    bool                      EnumerateVulkanGpus(VkInstance instance, VkSurfaceKHR surface, std::vector<VulkanGpuCandidate>& candidates);
    const VulkanGpuCandidate* SelectVulkanGpu(std::span<const VulkanGpuCandidate> candidates, std::string_view preferred = {});
    bool                      HasUniqueVulkanGpuId(std::span<const VulkanGpuCandidate> candidates, std::string_view id);

    // Runs before engine initialization and creates no logical device or visible window.
    int                       WriteVulkanGpuReport(std::string_view output_path);
} // namespace ZEngine::Hardwares
