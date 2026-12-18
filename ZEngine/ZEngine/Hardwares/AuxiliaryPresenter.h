#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Hardwares/AuxiliarySwapchain.h>
#include <ZEngine/Rendering/Primitives/Fence.h>
#include <ZEngine/Rendering/Primitives/Semaphore.h>
#include <limits>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Hardwares
{
    using AuxiliaryFrameReleaseFn = void (*)(void* context);

    struct AuxiliaryFrame
    {
        uint64_t Generation = 0;
        uint32_t Slot       = std::numeric_limits<uint32_t>::max();
        uint32_t ImageIndex = std::numeric_limits<uint32_t>::max();
    };

    /// Render-thread-owned submissions for one auxiliary swapchain. Queue access
    /// is externally synchronized by the render owner. Core WSI uses per-image
    /// present semaphores; maintenance1 uses present fences and per-slot semaphores.
    struct AuxiliaryPresenter
    {
        static constexpr uint32_t FrameCount = 3;
        AuxiliaryPresenter()                 = default;
        ~AuxiliaryPresenter();
        AuxiliaryPresenter(const AuxiliaryPresenter&)               = delete;
        AuxiliaryPresenter&    operator=(const AuxiliaryPresenter&) = delete;

        /// Leaves this object empty on failure; neither queue nor swapchain is owned.
        [[nodiscard]] VkResult Initialize(VkDevice device, VkQueue queue, AuxiliarySwapchain* swapchain, bool maintenance_enabled);
        /// Returns VK_NOT_READY when no frame or surface image is available.
        /// Output is changed only after successful or suboptimal acquisition.
        [[nodiscard]] VkResult TryAcquire(AuxiliaryFrame* out);
        /// The render owner transfers one resource lease while this frame is
        /// acquired. The release callback runs exactly once after retirement.
        /// The callback must not re-enter this presenter.
        [[nodiscard]] bool     AttachFrameLease(AuxiliaryFrame frame, AuxiliaryFrameReleaseFn release, void* context);
        [[nodiscard]] bool     IsAcquired(AuxiliaryFrame frame) const;
        /// Commands must transition the frame image to PRESENT_SRC_KHR. When
        /// submitted is true the GPU owns them even if presentation later fails.
        /// If submitted is false the acquired frame can be cancelled or retried.
        [[nodiscard]] VkResult SubmitAndPresent(AuxiliaryFrame frame, VkCommandBuffer commands, bool* submitted, VkSemaphore source_ready = VK_NULL_HANDLE);
        /// Consume the acquired semaphore asynchronously. Core WSI retains the
        /// image for reuse. The caller must not submit this frame after cancelling.
        [[nodiscard]] VkResult Cancel(AuxiliaryFrame frame);
        /// VK_SUCCESS means the frame's command buffer and lease may be reused.
        /// Core WSI retains the separate per-image presentation resources.
        [[nodiscard]] VkResult PollFrame(AuxiliaryFrame frame);
        /// VK_NOT_READY means work or an acquisition is outstanding. With core
        /// WSI, the final retirement can wait for the presentation queue to idle.
        [[nodiscard]] VkResult TryShutdown(bool device_lost_and_drained = false);

    private:
        enum class State : uint8_t
        {
            Idle = 0,
            Acquired,
            Reusable,
            Presented,
            PresentRejected,
            PresentWaitPending,
            CancelPending
        };
        struct Slot
        {
            Rendering::Primitives::Semaphore Acquired{};
            Rendering::Primitives::Semaphore Rendered{};
            Rendering::Primitives::Fence     RenderFence{};
            Rendering::Primitives::Fence     PresentFence{};
            uint64_t                         Generation       = 0;
            AuxiliaryFrameReleaseFn          Release          = nullptr;
            void*                            ReleaseContext   = nullptr;
            uint32_t                         ImageIndex       = 0;
            State                            Current          = State::Idle;
            bool                             NeedsAcquireWait = false;
        };
        [[nodiscard]] Slot*                                                         FindAcquired(AuxiliaryFrame frame);
        [[nodiscard]] VkResult                                                      Poll(Slot& slot);
        [[nodiscard]] VkSemaphore                                                   PresentSemaphore(const Slot& slot) const;
        [[nodiscard]] VkResult                                                      SubmitSemaphoreWait(VkSemaphore semaphore, const Rendering::Primitives::Fence& fence) const;
        static void                                                                 ReleaseSlot(Slot& slot, State next = State::Idle);
        void                                                                        DestroyUnsubmitted();

        VkDevice                                                                    m_device              = VK_NULL_HANDLE;
        VkQueue                                                                     m_queue               = VK_NULL_HANDLE;
        AuxiliarySwapchain*                                                         m_swapchain           = nullptr;
        PFN_vkReleaseSwapchainImagesEXT                                             m_release             = nullptr;
        FixedArray<Slot, FrameCount>                                                m_slots               = {};
        FixedArray<Rendering::Primitives::Semaphore, AuxiliarySwapchain::MaxImages> m_image_rendered      = {};
        uint64_t                                                                    m_generation          = 0;
        bool                                                                        m_core_present_queued = false;
    };
} // namespace ZEngine::Hardwares
