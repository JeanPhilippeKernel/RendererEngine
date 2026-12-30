#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Rendering/Primitives/Fence.h>
#include <ZEngine/Rendering/Primitives/Semaphore.h>
#include <ZEngine/Rendering/Renderers/Base/Attachment.h>
#include <ZEngine/ZEngineDef.h>
#include <vulkan/vulkan.h>
#include <atomic>
#include <limits>

namespace ZEngine::Hardwares
{
    struct VulkanDevice;

    // None: normal. Pending: recreate at start of next AcquireNextImage (set by
    // framebuffer resize, SUBOPTIMAL at acquire/present, OOD at present or zero-size
    // surface). FrameAborted: failed acquire — no image, no GPU work submitted.
    enum class RecreationState : uint8_t
    {
        None         = 0,
        Pending      = 1,
        FrameAborted = 2,
    };

    // Called synchronously after recreation so render targets resize in the same frame.
    using SwapchainResizedFn          = void (*)(uint32_t width, uint32_t height, void* ctx);
    /// @brief Called after this frame's graphics command buffers have been submitted.
    /// @param timeline Timeline semaphore signalled by the accepted graphics submission.
    /// @param timeline_value Exact value signalled by that submission.
    using RenderWorkSubmittedFn       = void (*)(void* ctx, Rendering::Primitives::Semaphore* timeline, uint64_t timeline_value);
    /// @brief Called when a queued submission callback's frame was never submitted.
    using RenderWorkCancelledFn       = void (*)(void* ctx);
    using RenderWorkSubmittedTicketFn = void (*)(void* ctx, uint64_t ticket, Rendering::Primitives::Semaphore* timeline, uint64_t timeline_value);
    using RenderWorkCancelledTicketFn = void (*)(void* ctx, uint64_t ticket);

    /// @brief Render-thread callback associated with one pending graphics submission.
    struct RenderWorkSubmissionCallback
    {
        RenderWorkSubmittedFn       Function       = nullptr;
        RenderWorkCancelledFn       Cancel         = nullptr;
        void*                       Context        = nullptr;
        RenderWorkSubmittedTicketFn TicketFunction = nullptr;
        RenderWorkCancelledTicketFn TicketCancel   = nullptr;
        uint64_t                    Ticket         = 0;
    };

    struct FrameContext
    {
        uint32_t                          Index      = std::numeric_limits<uint32_t>::max();
        uint32_t                          ImageIndex = std::numeric_limits<uint32_t>::max();
        Rendering::Primitives::Semaphore* Acquired   = nullptr;
        Rendering::Primitives::Fence*     Fence      = nullptr;
    };
    ZDEFINE_PTR(FrameContext);

    struct FrameAsyncOperation
    {
        VkPipelineStageFlags2             StageFlags  = 0;
        uint64_t                          SignalValue = 0;
        Rendering::Primitives::Semaphore* Timeline    = nullptr;
    };

    struct DeviceSwapchain
    {
        // Leave the render thread able to consume resize/minimize/close requests
        // even when the compositor stops making presentation progress.
        static constexpr uint64_t                                  ImageAcquireTimeoutNs          = 100'000'000;

        Core::Memory::ArenaAllocator                               Arena                          = {};
        VulkanDevice*                                              Device                         = nullptr;
        RecreationState                                            Recreation                     = RecreationState::None;
        SwapchainResizedFn                                         OnSwapchainResized             = nullptr;
        void*                                                      OnSwapchainResizedCtx          = nullptr;
        uint32_t                                                   BufferredFrameCount            = 0;
        uint32_t                                                   SwapchainImageCount            = 3;
        uint32_t                                                   PreviousSwapchainImageCount    = 3;
        uint32_t                                                   SwapchainImageCountChangeCount = 0;

        uint32_t                                                   SwapchainImageWidth            = std::numeric_limits<uint32_t>::max();
        uint32_t                                                   SwapchainImageHeight           = std::numeric_limits<uint32_t>::max();
        // Render-thread-owned copy of the main thread's physical framebuffer size.
        VkExtent2D                                                 FramebufferExtent              = {};
        uint32_t                                                   FrameContextOffset             = 0;
        uint32_t                                                   FrameContextPoolSize           = 0;
        const uint32_t                                             FrameContextPoolSizeFactor     = 4;
        uint64_t                                                   IdleFrameThreshold             = 0;
        PaddedAtomic<uint64_t>                                     IdleFrameCount                 = {.value = 0};
        std::atomic<uint64_t>                                      RenderTimelineNextValue{0};
        VkSwapchainKHR                                             SwapchainHandle              = VK_NULL_HANDLE;
        FrameContextPtr                                            CurrentFrame                 = nullptr;
        Rendering::Primitives::Semaphore*                          RenderTimeline               = nullptr;
        // Latest graphics work submitted directly by RenderGraph rather than through
        // Present(). A later upload must wait on this semaphore directly: relaying it
        // through RenderTimeline preserves execution order but loses the draw access
        // scope needed for a subsequent buffer write.
        Rendering::Primitives::Semaphore*                          DirectGraphicsTimeline       = nullptr;
        uint64_t                                                   DirectGraphicsTimelineValue  = 0;
        Rendering::Renderers::RenderPasses::Attachment*            SwapchainAttachment          = nullptr;
        Core::Containers::Array<FrameContext>                      FrameContexts                = {};
        Core::Containers::Array<VkImage>                           SwapchainImages              = {};
        Core::Containers::Array<VkImageView>                       SwapchainImageViews          = {};
        Core::Containers::Array<VkFramebuffer>                     SwapchainFramebuffers        = {};
        Core::Containers::Array<VkImageLayout>                     SwapchainImageLayouts        = {};
        // Fence from the accepted graphics submission that last rendered each
        // swapchain image. Reset fences are never retained here.
        Core::Containers::Array<Rendering::Primitives::Fence*>     ImageInFlights               = {};
        Core::Containers::Array<Rendering::Primitives::Semaphore*> RenderCompletes              = {};
        // Render-thread-owned snapshot of asynchronous GPU work relevant to the
        // current frame. Both graph batches and Present() consume this list.
        Core::Containers::Array<FrameAsyncOperation>               FrameAsyncOperations         = {};
        // Render-thread-owned callbacks. A callback is delivered only once
        // vkQueueSubmit2 has accepted this frame's graphics command buffers.
        Core::Containers::Array<RenderWorkSubmissionCallback>      RenderWorkSubmittedCallbacks = {};

        // Debug-only, opt-in render-graph diagnostic state. It is reset at the
        // beginning of every frame and set only for a traced graph submission.
        bool                                                       TraceSubmission              = false;

        // A frame can record scene work with or without an acquired image.
        bool                                                       IsFrameValid() const
        {
            return CurrentFrame && (m_render_without_image || (Recreation != RecreationState::FrameAborted && CurrentFrame->ImageIndex != std::numeric_limits<uint32_t>::max()));
        }

        bool               IsRenderingWithoutImage() const;

        void               Initialize(VulkanDevice* const device, uint32_t buffered_frame_size);
        void               UpdateFramebufferExtent(uint32_t width, uint32_t height);
        static VkExtent2D  ResolveExtent(const VkSurfaceCapabilitiesKHR& capabilities, VkExtent2D framebuffer_extent);
        void               Create();
        void               Clear();
        void               Dispose();

        void               AcquireNextImage(uint32_t frame_context_idx);
        // Reuse a graphics frame context without acquiring or presenting a WSI image.
        void               BeginFrameWithoutImage(uint32_t frame_context_idx);
        /// @brief Updates the frame's acquired-image state; only success/suboptimal have an image.
        bool               ApplyAcquireResult(FrameContext& frame, VkResult result, uint32_t image_index);
        void               CollectAsyncGPUOperations();
        /// @brief Delivers `fn` after this frame's graphics work has been accepted by Vulkan.
        /// @details The caller owns `context` until delivery or cancellation. `cancel_fn`
        /// releases any CPU-side frame state when the graphics submission is rejected.
        void               EnqueueRenderWorkSubmittedCallback(RenderWorkSubmittedFn fn, void* context, RenderWorkCancelledFn cancel_fn = nullptr);
        void               EnqueueRenderWorkSubmittedTicketCallback(RenderWorkSubmittedTicketFn fn, void* context, uint64_t ticket, RenderWorkCancelledTicketFn cancel_fn);
        // Only after the frame's graphics submission has been accepted.
        void               DispatchRenderWorkSubmittedCallbacks(Rendering::Primitives::Semaphore* timeline, uint64_t value);
        // Only after unsubmitted commands are discarded and independently
        // submitted graph batches are idle, or the device is lost.
        void               CancelPendingRenderWorkCallbacks();
        [[nodiscard]] bool HasAbandonedFrame() const noexcept
        {
            return m_abandoned_frame || m_acquire_wait_pending || m_recovery_pending;
        }
        // Consume an outstanding WSI acquire signal before waiting for idle.
        [[nodiscard]] VkResult PrepareAbandonedFrameRecovery();
        [[nodiscard]] VkResult WaitForAbandonedWork() const;
        void                   FinishAbandonedFrameRecovery();
        void                   Present();

#if !defined(NDEBUG)
        // Test-only: inject a recreation state without going through the Vulkan
        // SUBOPTIMAL/OOD detection path. Used by SwapchainResizeTest to exercise
        // the recreation state machine in isolation.
        void ForceRecreation(RecreationState state)
        {
            Recreation = state;
        }
#endif

    private:
        friend struct DeviceSwapchainTestAccess;
        [[nodiscard]] VkResult SubmitRenderWork(VkQueue queue, const VkSubmitInfo2& submission, VkFence fence);
        PFN_vkQueueSubmit2     m_submit_render_work          = &vkQueueSubmit2;
        PFN_vkDeviceWaitIdle   m_wait_device_idle            = &vkDeviceWaitIdle;
        PFN_vkWaitSemaphores   m_wait_semaphores             = &vkWaitSemaphores;
        bool                   m_render_without_image        = false;
        bool                   m_acquire_wait_pending        = false;
        bool                   m_abandoned_frame             = false;
        bool                   m_recovery_pending            = false;
        bool                   m_recovery_recreate_swapchain = false;
        uint64_t               m_skipped_render_value        = 0;
        void                   ClearImageInFlightReferences(Rendering::Primitives::Fence* fence, uint32_t frame_index);
    };
    ZDEFINE_PTR(DeviceSwapchain);
} // namespace ZEngine::Hardwares
