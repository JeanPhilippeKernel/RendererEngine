#pragma once
#include <vulkan/vulkan.h>
#include <cstdint>
#include <span>

namespace ZEngine::Hardwares
{
    enum class SurfaceCompatibilityResult : uint8_t
    {
        Compatible = 0,
        InvalidArgument,
        QueryFailed,
        TooManyFormatsOrPresentModes,
        QueueCannotPresent,
        UnsupportedFormat,
        UnsupportedPresentMode,
        UnsupportedUsage,
        UnsupportedCompositeAlpha,
    };

    /// Surface-specific values needed to create a swapchain using the shared UI pipeline.
    struct SurfaceConfiguration
    {
        VkSurfaceCapabilitiesKHR    Capabilities   = {};
        VkSurfaceFormatKHR          Format         = {};
        VkPresentModeKHR            PresentMode    = VK_PRESENT_MODE_FIFO_KHR;
        VkCompositeAlphaFlagBitsKHR CompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    };

    /// Select only configurations supported by the surface. Output is unchanged on failure.
    [[nodiscard]] SurfaceCompatibilityResult SelectSurfaceConfiguration(const VkSurfaceCapabilitiesKHR& capabilities, std::span<const VkSurfaceFormatKHR> formats, std::span<const VkPresentModeKHR> present_modes, VkSurfaceFormatKHR required_format, VkPresentModeKHR preferred_present_mode, SurfaceConfiguration* out);

    /// Query the actual surface and check whether the existing graphics queue can present to it.
    /// Called on the render owner while the physical device and surface are alive.
    [[nodiscard]] SurfaceCompatibilityResult QuerySurfaceCompatibility(VkPhysicalDevice physical_device, uint32_t graphics_family, VkSurfaceKHR surface, VkSurfaceFormatKHR required_format, VkPresentModeKHR preferred_present_mode, SurfaceConfiguration* out);
} // namespace ZEngine::Hardwares
