#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Hardwares/AuxiliarySwapchain.h>
#include <ZEngine/Hardwares/DeviceSwapchain.h>
#include <cassert>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Hardwares
{
    AuxiliarySwapchain::~AuxiliarySwapchain()
    {
        assert(m_swapchain == VK_NULL_HANDLE && "Auxiliary swapchain requires explicit presentation-safe retirement");
    }

    AuxiliarySwapchainResult AuxiliarySwapchain::Create(VkPhysicalDevice physical_device, VkDevice device, uint32_t graphics_family, VkSurfaceKHR surface, VkSurfaceFormatKHR required_format, VkPresentModeKHR preferred_present_mode, VkExtent2D framebuffer_extent, SurfaceCompatibilityResult* compatibility, VkImageUsageFlags additional_usage)
    {
        if (m_swapchain)
        {
            return AuxiliarySwapchainResult::AlreadyInitialized;
        }
        if (!physical_device || !device || !surface || required_format.format == VK_FORMAT_UNDEFINED)
        {
            return AuxiliarySwapchainResult::InvalidArgument;
        }
        SurfaceConfiguration configuration = {};
        const auto           result        = QuerySurfaceCompatibility(physical_device, graphics_family, surface, required_format, preferred_present_mode, &configuration);
        if (compatibility)
        {
            *compatibility = result;
        }
        if (result != SurfaceCompatibilityResult::Compatible)
        {
            return AuxiliarySwapchainResult::SurfaceIncompatible;
        }
        const VkExtent2D extent = DeviceSwapchain::ResolveExtent(configuration.Capabilities, framebuffer_extent);
        if (extent.width == 0 || extent.height == 0)
        {
            return AuxiliarySwapchainResult::ZeroExtent;
        }
        const auto& capabilities = configuration.Capabilities;
        if ((capabilities.supportedUsageFlags & additional_usage) != additional_usage)
        {
            if (compatibility)
            {
                *compatibility = SurfaceCompatibilityResult::UnsupportedUsage;
            }
            return AuxiliarySwapchainResult::SurfaceIncompatible;
        }
        if (capabilities.minImageCount > MaxImages)
        {
            return AuxiliarySwapchainResult::ImageLimitExceeded;
        }
        uint32_t requested_count = capabilities.minImageCount;
        if (requested_count < MaxImages && (capabilities.maxImageCount == 0 || requested_count < capabilities.maxImageCount))
        {
            ++requested_count;
        }
        VkSwapchainCreateInfoKHR info = {};
        info.sType                    = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        info.surface                  = surface;
        info.minImageCount            = requested_count;
        info.imageFormat              = configuration.Format.format;
        info.imageColorSpace          = configuration.Format.colorSpace;
        info.imageExtent              = extent;
        info.imageArrayLayers         = 1;
        info.imageUsage               = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | additional_usage;
        info.imageSharingMode         = VK_SHARING_MODE_EXCLUSIVE;
        info.preTransform             = capabilities.currentTransform;
        info.compositeAlpha           = configuration.CompositeAlpha;
        info.presentMode              = configuration.PresentMode;
        info.clipped                  = VK_TRUE;

        VkSwapchainKHR swapchain      = VK_NULL_HANDLE;
        const VkResult creation       = vkCreateSwapchainKHR(device, &info, nullptr, &swapchain);
        if (creation != VK_SUCCESS)
        {
            if (creation == VK_ERROR_DEVICE_LOST)
            {
                return AuxiliarySwapchainResult::DeviceLost;
            }
            if (creation == VK_ERROR_SURFACE_LOST_KHR)
            {
                return AuxiliarySwapchainResult::SurfaceLost;
            }
            return AuxiliarySwapchainResult::VulkanFailure;
        }
        uint32_t image_count = 0;
        if (vkGetSwapchainImagesKHR(device, swapchain, &image_count, nullptr) != VK_SUCCESS || image_count == 0 || image_count > MaxImages)
        {
            vkDestroySwapchainKHR(device, swapchain, nullptr);
            return image_count > MaxImages ? AuxiliarySwapchainResult::ImageLimitExceeded : AuxiliarySwapchainResult::VulkanFailure;
        }
        FixedArray<VkImage, MaxImages>     images = {};
        FixedArray<VkImageView, MaxImages> views  = {};
        if (vkGetSwapchainImagesKHR(device, swapchain, &image_count, images.data()) != VK_SUCCESS)
        {
            vkDestroySwapchainKHR(device, swapchain, nullptr);
            return AuxiliarySwapchainResult::VulkanFailure;
        }
        for (uint32_t index = 0; index < image_count; ++index)
        {
            VkImageViewCreateInfo view_info       = {};
            view_info.sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            view_info.image                       = images[index];
            view_info.viewType                    = VK_IMAGE_VIEW_TYPE_2D;
            view_info.format                      = configuration.Format.format;
            view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            view_info.subresourceRange.levelCount = 1;
            view_info.subresourceRange.layerCount = 1;
            if (vkCreateImageView(device, &view_info, nullptr, &views[index]) != VK_SUCCESS)
            {
                for (uint32_t created = 0; created < index; ++created)
                {
                    vkDestroyImageView(device, views[created], nullptr);
                }
                vkDestroySwapchainKHR(device, swapchain, nullptr);
                return AuxiliarySwapchainResult::VulkanFailure;
            }
        }
        m_device             = device;
        m_swapchain          = swapchain;
        m_extent             = extent;
        m_framebuffer_extent = framebuffer_extent;
        m_configuration      = configuration;
        m_images             = images;
        m_views              = views;
        m_image_count        = image_count;
        return AuxiliarySwapchainResult::Success;
    }

    VkResult AuxiliarySwapchain::TryAcquire(VkSemaphore signal, uint32_t* image_index) const
    {
        if (!m_device || !m_swapchain || !signal || !image_index)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        uint32_t       index  = 0;
        const VkResult result = vkAcquireNextImageKHR(m_device, m_swapchain, 0, signal, VK_NULL_HANDLE, &index);
        if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
        {
            *image_index = index;
        }
        return result;
    }

    void AuxiliarySwapchain::ResetAfterPresentationComplete()
    {
        if (!m_device)
        {
            return;
        }
        for (uint32_t index = 0; index < m_image_count; ++index)
        {
            vkDestroyImageView(m_device, m_views[index], nullptr);
        }
        vkDestroySwapchainKHR(m_device, m_swapchain, nullptr);
        m_device             = VK_NULL_HANDLE;
        m_swapchain          = VK_NULL_HANDLE;
        m_extent             = {};
        m_framebuffer_extent = {};
        m_configuration      = {};
        m_images             = {};
        m_views              = {};
        m_image_count        = 0;
    }

    VkSwapchainKHR AuxiliarySwapchain::Handle() const
    {
        return m_swapchain;
    }

    VkExtent2D AuxiliarySwapchain::Extent() const
    {
        return m_extent;
    }

    VkExtent2D AuxiliarySwapchain::FramebufferExtent() const
    {
        return m_framebuffer_extent;
    }

    uint32_t AuxiliarySwapchain::ImageCount() const
    {
        return m_image_count;
    }

    VkImage AuxiliarySwapchain::Image(uint32_t index) const
    {
        return index < m_image_count ? m_images[index] : VK_NULL_HANDLE;
    }

    VkImageView AuxiliarySwapchain::ImageView(uint32_t index) const
    {
        return index < m_image_count ? m_views[index] : VK_NULL_HANDLE;
    }

    const SurfaceConfiguration& AuxiliarySwapchain::Configuration() const
    {
        return m_configuration;
    }
} // namespace ZEngine::Hardwares
