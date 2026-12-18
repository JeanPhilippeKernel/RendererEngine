#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Hardwares/SurfaceCompatibility.h>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Hardwares
{
    enum class AuxiliarySwapchainResult : uint8_t
    {
        Success = 0,
        InvalidArgument,
        AlreadyInitialized,
        SurfaceIncompatible,
        ZeroExtent,
        ImageLimitExceeded,
        VulkanFailure,
        DeviceLost,
        SurfaceLost,
    };

    /// Render-owner-owned candidate swapchain. The caller retains the surface and
    /// device and must outlive this object. The caller must prove all submissions
    /// and presentations completed before ResetAfterPresentationComplete().
    /// Acquisition is nonblocking; submission, presentation and their lifetime
    /// tracking remain the caller's responsibility. No implicit queue wait occurs.
    struct AuxiliarySwapchain
    {
        static constexpr uint32_t MaxImages = 16;

        AuxiliarySwapchain()                = default;
        ~AuxiliarySwapchain();
        AuxiliarySwapchain(const AuxiliarySwapchain&)                                  = delete;
        AuxiliarySwapchain&                       operator=(const AuxiliarySwapchain&) = delete;

        [[nodiscard]] AuxiliarySwapchainResult    Create(VkPhysicalDevice physical_device, VkDevice device, uint32_t graphics_family, VkSurfaceKHR surface, VkSurfaceFormatKHR required_format, VkPresentModeKHR preferred_present_mode, VkExtent2D framebuffer_extent, SurfaceCompatibilityResult* compatibility = nullptr, VkImageUsageFlags additional_usage = 0);
        /// Try once without blocking. On success/suboptimal, the caller owns the
        /// image and must consume the signalled semaphore before reusing it.
        /// Output is unchanged on failure or when no image is available.
        [[nodiscard]] VkResult                    TryAcquire(VkSemaphore signal, uint32_t* image_index) const;
        /// Valid only after the caller has established completion of GPU work and
        /// WSI presentation, or before the swapchain has ever been used.
        void                                      ResetAfterPresentationComplete();

        [[nodiscard]] VkSwapchainKHR              Handle() const;
        [[nodiscard]] VkExtent2D                  Extent() const;
        [[nodiscard]] VkExtent2D                  FramebufferExtent() const;
        [[nodiscard]] uint32_t                    ImageCount() const;
        [[nodiscard]] VkImage                     Image(uint32_t index) const;
        [[nodiscard]] VkImageView                 ImageView(uint32_t index) const;
        [[nodiscard]] const SurfaceConfiguration& Configuration() const;

    private:
        VkDevice                           m_device             = VK_NULL_HANDLE;
        VkSwapchainKHR                     m_swapchain          = VK_NULL_HANDLE;
        VkExtent2D                         m_extent             = {};
        VkExtent2D                         m_framebuffer_extent = {};
        SurfaceConfiguration               m_configuration      = {};
        FixedArray<VkImage, MaxImages>     m_images             = {};
        FixedArray<VkImageView, MaxImages> m_views              = {};
        uint32_t                           m_image_count        = 0;
    };
} // namespace ZEngine::Hardwares
