#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Hardwares/SurfaceCompatibility.h>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Hardwares
{
    SurfaceCompatibilityResult SelectSurfaceConfiguration(const VkSurfaceCapabilitiesKHR& capabilities, std::span<const VkSurfaceFormatKHR> formats, std::span<const VkPresentModeKHR> present_modes, VkSurfaceFormatKHR required_format, VkPresentModeKHR preferred_present_mode, SurfaceConfiguration* out)
    {
        if (!out || required_format.format == VK_FORMAT_UNDEFINED)
        {
            return SurfaceCompatibilityResult::InvalidArgument;
        }
        if ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0)
        {
            return SurfaceCompatibilityResult::UnsupportedUsage;
        }

        bool format_supported = false;
        for (const VkSurfaceFormatKHR format : formats)
        {
            if ((format.format == required_format.format || (formats.size() == 1 && format.format == VK_FORMAT_UNDEFINED)) && format.colorSpace == required_format.colorSpace)
            {
                format_supported = true;
                break;
            }
        }
        if (!format_supported)
        {
            return SurfaceCompatibilityResult::UnsupportedFormat;
        }

        bool preferred_supported = false;
        bool fifo_supported      = false;
        for (const VkPresentModeKHR mode : present_modes)
        {
            preferred_supported |= mode == preferred_present_mode;
            fifo_supported      |= mode == VK_PRESENT_MODE_FIFO_KHR;
        }
        if (!preferred_supported && !fifo_supported)
        {
            return SurfaceCompatibilityResult::UnsupportedPresentMode;
        }

        constexpr VkCompositeAlphaFlagBitsKHR alpha_modes[] = {
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
        };
        VkCompositeAlphaFlagBitsKHR alpha = static_cast<VkCompositeAlphaFlagBitsKHR>(0);
        for (const auto mode : alpha_modes)
        {
            if ((capabilities.supportedCompositeAlpha & mode) != 0)
            {
                alpha = mode;
                break;
            }
        }
        if (alpha == 0)
        {
            return SurfaceCompatibilityResult::UnsupportedCompositeAlpha;
        }

        *out = {
            .Capabilities   = capabilities,
            .Format         = required_format,
            .PresentMode    = preferred_supported ? preferred_present_mode : VK_PRESENT_MODE_FIFO_KHR,
            .CompositeAlpha = alpha,
        };
        return SurfaceCompatibilityResult::Compatible;
    }

    SurfaceCompatibilityResult QuerySurfaceCompatibility(VkPhysicalDevice physical_device, uint32_t graphics_family, VkSurfaceKHR surface, VkSurfaceFormatKHR required_format, VkPresentModeKHR preferred_present_mode, SurfaceConfiguration* out)
    {
        if (!physical_device || !surface || !out || required_format.format == VK_FORMAT_UNDEFINED)
        {
            return SurfaceCompatibilityResult::InvalidArgument;
        }
        VkBool32 supported = VK_FALSE;
        if (vkGetPhysicalDeviceSurfaceSupportKHR(physical_device, graphics_family, surface, &supported) != VK_SUCCESS)
        {
            return SurfaceCompatibilityResult::QueryFailed;
        }
        if (!supported)
        {
            return SurfaceCompatibilityResult::QueueCannotPresent;
        }
        VkSurfaceCapabilitiesKHR capabilities = {};
        if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_device, surface, &capabilities) != VK_SUCCESS)
        {
            return SurfaceCompatibilityResult::QueryFailed;
        }
        constexpr size_t                                  MaxSurfaceChoices  = 256;
        FixedArray<VkSurfaceFormatKHR, MaxSurfaceChoices> formats            = {};
        FixedArray<VkPresentModeKHR, MaxSurfaceChoices>   present_modes      = {};
        uint32_t                                          format_count       = 0;
        uint32_t                                          present_mode_count = 0;
        if (vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &format_count, nullptr) != VK_SUCCESS || vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device, surface, &present_mode_count, nullptr) != VK_SUCCESS)
        {
            return SurfaceCompatibilityResult::QueryFailed;
        }
        if (format_count > formats.size() || present_mode_count > present_modes.size())
        {
            return SurfaceCompatibilityResult::TooManyFormatsOrPresentModes;
        }
        if ((format_count && vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &format_count, formats.data()) != VK_SUCCESS) || (present_mode_count && vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device, surface, &present_mode_count, present_modes.data()) != VK_SUCCESS))
        {
            return SurfaceCompatibilityResult::QueryFailed;
        }
        return SelectSurfaceConfiguration(capabilities, std::span(formats.data(), format_count), std::span(present_modes.data(), present_mode_count), required_format, preferred_present_mode, out);
    }
} // namespace ZEngine::Hardwares
