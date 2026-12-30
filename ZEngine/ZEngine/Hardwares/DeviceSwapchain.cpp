
#include <ZEngine/Engine.h>
#include <ZEngine/Hardwares/DeviceSwapchain.h>
#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Profiling/Profiling.h>
#include <ZEngine/Profiling/ThreadCpuTime.h>
#include <ZEngine/Rendering/RenderResourceManager.h>
#include <ZEngine/Rendering/Renderers/Base/Attachment.h>
#include <ZEngine/Rendering/Specifications/AttachmentSpecification.h>
#include <ZEngine/Rendering/Specifications/FormatSpecification.h>
#include <ZEngine/Windows/CoreWindow.h>
#include <algorithm>
#include <chrono>

using namespace ZEngine::Core::Containers;
using namespace ZEngine::Rendering;
using namespace ZEngine::Rendering::Renderers;
using namespace ZEngine::Rendering::Specifications;

namespace ZEngine::Hardwares
{
    void DeviceSwapchain::Initialize(VulkanDevice* const device, uint32_t buffered_frame_size)
    {
        device->Arena->CreateSubArena(ZMega(3), &Arena, "VulkanDevice/Swapchain");

        Device                                                           = device;
        FramebufferExtent                                                = {Device->CurrentWindow->GetWidth(), Device->CurrentWindow->GetHeight()};

        BufferredFrameCount                                              = buffered_frame_size;
        FrameContextPoolSize                                             = BufferredFrameCount * FrameContextPoolSizeFactor;

        RenderTimeline                                                   = ZPushStructCtorArgs<Primitives::Semaphore>(&Arena, Device, true);

        Specifications::AttachmentSpecification attachment_specification = {.BindPoint = Specifications::PipelineBindPoint::GRAPHIC};
        attachment_specification.ColorsMap.init(&Arena, 2);
        attachment_specification.ColorsMap[0]                 = {};
        attachment_specification.ColorsMap[0].Format          = ImageFormat::FORMAT_FROM_DEVICE;
        attachment_specification.ColorsMap[0].Load            = LoadOperation::CLEAR;
        attachment_specification.ColorsMap[0].Store           = StoreOperation::STORE;
        attachment_specification.ColorsMap[0].Initial         = ImageLayout::UNDEFINED;
        attachment_specification.ColorsMap[0].Final           = ImageLayout::PRESENT_SRC;
        attachment_specification.ColorsMap[0].ReferenceLayout = ImageLayout::COLOR_ATTACHMENT_OPTIMAL;
        SwapchainAttachment                                   = ZPushStructCtorArgs<RenderPasses::Attachment>(&Arena, Device, std::move(attachment_specification));

        IdleFrameThreshold                                    = (BufferredFrameCount * 3 * 3 * 3);
        FrameContexts.init(&Arena, FrameContextPoolSize, FrameContextPoolSize);
        FrameAsyncOperations.init(&Arena, 32);
        RenderWorkSubmittedCallbacks.init(&Arena, 8);

        for (uint32_t i = 0; i < FrameContextPoolSize; ++i)
        {
            auto& frame    = FrameContexts[i];

            frame.Index    = (i % BufferredFrameCount);
            frame.Acquired = ZPushStructCtorArgs<Primitives::Semaphore>(&Arena, Device);
            frame.Fence    = ZPushStructCtorArgs<Primitives::Fence>(&Arena, Device, true);
        }

        Create();
    }

    void DeviceSwapchain::UpdateFramebufferExtent(uint32_t width, uint32_t height)
    {
        if (FramebufferExtent.width == width && FramebufferExtent.height == height)
        {
            return;
        }

        FramebufferExtent = {width, height};
        // Wayland may keep returning VK_SUCCESS after a resize, so do not rely
        // exclusively on OUT_OF_DATE/SUBOPTIMAL to recreate the swapchain.
        Recreation        = RecreationState::Pending;
    }

    VkExtent2D DeviceSwapchain::ResolveExtent(const VkSurfaceCapabilitiesKHR& capabilities, VkExtent2D framebuffer_extent)
    {
        if (framebuffer_extent.width == 0 || framebuffer_extent.height == 0)
        {
            return {};
        }
        if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max())
        {
            return capabilities.currentExtent;
        }

        return {
            std::clamp(framebuffer_extent.width, capabilities.minImageExtent.width, capabilities.maxImageExtent.width),
            std::clamp(framebuffer_extent.height, capabilities.minImageExtent.height, capabilities.maxImageExtent.height),
        };
    }

    void DeviceSwapchain::Create()
    {
        VkSurfaceCapabilitiesKHR capabilities{};
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(Device->PhysicalDevice, Device->Surface, &capabilities);
        const VkExtent2D extent = ResolveExtent(capabilities, FramebufferExtent);
        SwapchainImageWidth     = extent.width;
        SwapchainImageHeight    = extent.height;

        // {0,0} extent is a spec violation; destroy stale swapchain and retry next frame.
        if (SwapchainImageWidth == 0 || SwapchainImageHeight == 0)
        {
            Recreation = RecreationState::Pending;
            if (SwapchainHandle != VK_NULL_HANDLE)
            {
                vkDestroySwapchainKHR(Device->LogicalDevice, SwapchainHandle, nullptr);
                SwapchainHandle = VK_NULL_HANDLE;
            }
            return;
        }

        VkSwapchainKHR           old_swapchain         = (SwapchainHandle != VK_NULL_HANDLE) ? SwapchainHandle : VK_NULL_HANDLE;
        auto                     min_image_count       = std::clamp(capabilities.minImageCount, capabilities.minImageCount, capabilities.maxImageCount == 0 ? capabilities.minImageCount + 1 : capabilities.maxImageCount);
        VkSwapchainCreateInfoKHR swapchain_create_info = {
            .sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
            .pNext            = nullptr,
            .surface          = Device->Surface,
            .minImageCount    = min_image_count,
            .imageFormat      = Device->SurfaceFormat.format,
            .imageColorSpace  = Device->SurfaceFormat.colorSpace,
            .imageExtent      = VkExtent2D{.width = SwapchainImageWidth, .height = SwapchainImageHeight},
            .imageArrayLayers = 1,
            .imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            .preTransform     = capabilities.currentTransform,
            .compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode      = Device->PresentMode,
            .clipped          = VK_TRUE,
            .oldSwapchain     = old_swapchain,
        };

        auto            scratch             = ZGetScratch(&Arena);

        Array<uint32_t> family_indice       = {};
        uint32_t        family_indice_count = Device->HasSeperateTransfertQueueFamily ? 2 : 1;
        family_indice.init(scratch.Arena, family_indice_count, family_indice_count);
        family_indice[0] = Device->GraphicFamilyIndex;
        if (Device->HasSeperateTransfertQueueFamily)
        {
            family_indice[1] = Device->TransferFamilyIndex;
        }
        swapchain_create_info.imageSharingMode      = Device->HasSeperateTransfertQueueFamily ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
        swapchain_create_info.queueFamilyIndexCount = Device->HasSeperateTransfertQueueFamily ? 2 : 1;
        swapchain_create_info.pQueueFamilyIndices   = family_indice.data();

        const uint32_t previous_image_count         = SwapchainImageCount;
        ZENGINE_VALIDATE_ASSERT(vkCreateSwapchainKHR(Device->LogicalDevice, &swapchain_create_info, nullptr, &SwapchainHandle) == VK_SUCCESS, "Failed to create Swapchain")
        ZENGINE_VALIDATE_ASSERT(vkGetSwapchainImagesKHR(Device->LogicalDevice, SwapchainHandle, &SwapchainImageCount, nullptr) == VK_SUCCESS, "Failed to get Images count from Swapchain")
        ZReleaseScratch(scratch);

        if (SwapchainImages.capacity() == 0)
        {
            SwapchainImages.init(&Arena, SwapchainImageCount);
            SwapchainImageViews.init(&Arena, SwapchainImageCount);
            SwapchainFramebuffers.init(&Arena, SwapchainImageCount);
            SwapchainImageLayouts.init(&Arena, SwapchainImageCount);
        }
        else
        {
            SwapchainImages.clear();
            SwapchainImages.reserve(SwapchainImageCount);
            SwapchainImageViews.clear();
            SwapchainImageViews.reserve(SwapchainImageCount);
            SwapchainFramebuffers.clear();
            SwapchainFramebuffers.reserve(SwapchainImageCount);
            SwapchainImageLayouts.clear();
            SwapchainImageLayouts.reserve(SwapchainImageCount);
        }

        SwapchainImages.clear();
        for (uint32_t i = 0; i < SwapchainImageCount; ++i)
        {
            SwapchainImages.push(VK_NULL_HANDLE);
        }
        ZENGINE_VALIDATE_ASSERT(vkGetSwapchainImagesKHR(Device->LogicalDevice, SwapchainHandle, &SwapchainImageCount, SwapchainImages.data()) == VK_SUCCESS, "Failed to get VkImages from Swapchain")

        if (ImageInFlights.capacity() == 0)
        {
            ImageInFlights.init(&Arena, SwapchainImageCount);
            RenderCompletes.init(&Arena, SwapchainImageCount);
        }
        else if (ImageInFlights.size() != SwapchainImageCount)
        {
            for (uint32_t i = 0; i < RenderCompletes.size(); ++i)
            {
                if (RenderCompletes[i])
                {
                    RenderCompletes[i]->~Semaphore();
                }
            }
            ImageInFlights.clear();
            ImageInFlights.reserve(SwapchainImageCount);
            RenderCompletes.clear();
            RenderCompletes.reserve(SwapchainImageCount);
        }

        if (ImageInFlights.size() != SwapchainImageCount)
        {
            for (uint32_t i = 0; i < SwapchainImageCount; ++i)
            {
                ImageInFlights.push(nullptr);
                RenderCompletes.push(ZPushStructCtorArgs<Primitives::Semaphore>(&Arena, Device));
            }
        }

        for (uint32_t i = 0; i < SwapchainImageCount; ++i)
        {
            VkImageView image_view = Device->CreateImageView(SwapchainImages[i], Device->SurfaceFormat.format, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT);
            SwapchainImageViews.push(image_view);
            SwapchainImageLayouts.push(VK_IMAGE_LAYOUT_UNDEFINED);

            VkFramebuffer framebuffer = VK_NULL_HANDLE;
            if (!Device->PhysicalDeviceSupportDynamicRendering)
            {
                framebuffer = Device->CreateFramebuffer(ArrayView<VkImageView>{&image_view, 1}, SwapchainAttachment->GetHandle(), SwapchainImageWidth, SwapchainImageHeight);
            }
            SwapchainFramebuffers.push(framebuffer);
        }

        PreviousSwapchainImageCount = previous_image_count;
        if (previous_image_count != SwapchainImageCount)
        {
            ++SwapchainImageCountChangeCount;
        }

        ZENGINE_CORE_INFO("Swapchain created: {}x{} (framebuffer={}x{})", SwapchainImageWidth, SwapchainImageHeight, FramebufferExtent.width, FramebufferExtent.height)

        if (old_swapchain != VK_NULL_HANDLE)
        {
            ZENGINE_DESTROY_VULKAN_HANDLE(Device->LogicalDevice, vkDestroySwapchainKHR, old_swapchain, nullptr)
        }
    }

    void DeviceSwapchain::Clear()
    {
        for (uint32_t i = 0; i < SwapchainImageViews.size(); ++i)
        {
            if (SwapchainImageViews[i] != VK_NULL_HANDLE)
            {
                DeferredFreeEntry iv = {};
                iv.EntryKind         = DeferredFreeEntry::Kind::VkHandle;
                iv.Data.Vk           = {SwapchainImageViews[i], DeviceResourceType::IMAGEVIEW, nullptr};
                Device->DeferFree(iv);
            }
            if (SwapchainFramebuffers[i] != VK_NULL_HANDLE)
            {
                DeferredFreeEntry fb = {};
                fb.EntryKind         = DeferredFreeEntry::Kind::VkHandle;
                fb.Data.Vk           = {SwapchainFramebuffers[i], DeviceResourceType::FRAMEBUFFER, nullptr};
                Device->DeferFree(fb);
            }
            SwapchainImageViews[i]   = VK_NULL_HANDLE;
            SwapchainFramebuffers[i] = VK_NULL_HANDLE;
        }

        for (uint32_t i = 0; i < ImageInFlights.size(); ++i)
        {
            ImageInFlights[i] = nullptr;
        }
        // We don't call .clear() because we want to reuse the allocated space
        // SwapchainImageViews.clear();
        // SwapchainFramebuffers.clear();
    }

    void DeviceSwapchain::Dispose()
    {
        DirectGraphicsTimeline      = nullptr;
        DirectGraphicsTimelineValue = 0;

        // Destroy frame-context and swapchain-image Vulkan objects.
        // All destructors use Device->DeferFree — the second PendingFree.Drain()
        // at the end of VulkanDevice::Deinitialize() drains them before vkDestroyDevice.
        for (uint32_t i = 0; i < FrameContexts.size(); ++i)
        {
            if (FrameContexts[i].Acquired)
            {
                FrameContexts[i].Acquired->~Semaphore();
            }
            if (FrameContexts[i].Fence)
            {
                FrameContexts[i].Fence->~Fence();
            }
        }
        for (uint32_t i = 0; i < RenderCompletes.size(); ++i)
        {
            if (RenderCompletes[i])
            {
                RenderCompletes[i]->~Semaphore();
            }
        }
        if (RenderTimeline)
        {
            if (Device->RRM)
            {
                ZENGINE_VALIDATE_ASSERT(static_cast<RenderResourceManager*>(Device->RRM)->ForgetResourceTimeline(RenderTimeline), "Cannot destroy a frame timeline with pending resource consumers")
            }
            RenderTimeline->~Semaphore();
            RenderTimeline = nullptr;
        }

        Clear();
        ZENGINE_DESTROY_VULKAN_HANDLE(Device->LogicalDevice, vkDestroySwapchainKHR, SwapchainHandle, nullptr)
        SwapchainAttachment->Dispose();
    }

    void DeviceSwapchain::AcquireNextImage(uint32_t frame_context_idx)
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Render.AcquireImage");
        m_render_without_image = false;
        // Do not reset fences or command pools while a minimized/zero-size
        // window cannot acquire an image. Restore recreates through the normal path.
        if (FramebufferExtent.width == 0 || FramebufferExtent.height == 0)
        {
            CurrentFrame = nullptr;
            Recreation   = RecreationState::Pending;
            return;
        }
#ifndef NDEBUG
        auto trace_fence_wait = [this](cstring reason, const FrameContext& frame) {
            if (!TraceSubmission)
            {
                return;
            }

            uint64_t render_completed = 0;
            vkGetSemaphoreCounterValue(Device->LogicalDevice, RenderTimeline->GetHandle(), &render_completed);
            uint64_t direct_completed = 0;
            if (DirectGraphicsTimeline)
            {
                vkGetSemaphoreCounterValue(Device->LogicalDevice, DirectGraphicsTimeline->GetHandle(), &direct_completed);
            }
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] acquire wait={} frame={} render_completed={} render_submitted={} direct_timeline={} direct_completed={} direct_submitted={}", reason, frame.Index, render_completed, RenderTimelineNextValue.load(), static_cast<const void*>(DirectGraphicsTimeline ? DirectGraphicsTimeline->GetHandle() : VK_NULL_HANDLE), direct_completed, DirectGraphicsTimelineValue)
        };
#endif
        if (Recreation != RecreationState::None)
        {
#ifndef NDEBUG
            if (TraceSubmission)
            {
                ZENGINE_CORE_INFO("[VulkanSubmitTrace] swapchain recreation begin state={}", static_cast<uint32_t>(Recreation))
            }
#endif
            // Every submitted render command buffer is covered by its frame fence.
            for (uint32_t i = 0; i < ImageInFlights.size(); ++i)
            {
                if (ImageInFlights[i] != nullptr)
                {
#ifndef NDEBUG
                    if (TraceSubmission)
                    {
                        ZENGINE_CORE_INFO("[VulkanSubmitTrace] swapchain recreation image-fence wait begin image={}", i)
                    }
#endif
                    ImageInFlights[i]->Wait(UINT64_MAX);
#ifndef NDEBUG
                    if (TraceSubmission)
                    {
                        ZENGINE_CORE_INFO("[VulkanSubmitTrace] swapchain recreation image-fence wait complete image={}", i)
                    }
#endif
                }
            }

            // Defense-in-depth: ImageInFlights is sized SwapchainImageCount,
            // but the engine allows up to FrameContextPoolSize (BufferredFrameCount * 4) frames'
            // command buffers to be concurrently in-flight — more than those two arrays track.
            // Wait on every frame context's own fence too, so recreation never proceeds while a
            // command buffer beyond the swapchain-image-indexed slots is still executing
            // (issue #736).
            for (uint32_t i = 0; i < FrameContexts.size(); ++i)
            {
                if (FrameContexts[i].Fence->GetState() == Rendering::Primitives::FenceState::Submitted)
                {
#ifndef NDEBUG
                    if (TraceSubmission)
                    {
                        ZENGINE_CORE_INFO("[VulkanSubmitTrace] swapchain recreation frame-fence wait begin frame={}", i)
                    }
#endif
                    FrameContexts[i].Fence->Wait(UINT64_MAX);
#ifndef NDEBUG
                    if (TraceSubmission)
                    {
                        ZENGINE_CORE_INFO("[VulkanSubmitTrace] swapchain recreation frame-fence wait complete frame={}", i)
                    }
#endif
                    FrameContexts[i].Fence->Reset();
                }
            }

            // Frame fences do not cover independently submitted uploads. Drain every
            // queue before clearing their frame waits or resetting texture timeline
            // counters; this is especially important after an OUT_OF_DATE acquire,
            // where Present() deliberately submits no fence-backed work.
            if (!Device->IsDeviceLost.load(std::memory_order_acquire))
            {
#ifndef NDEBUG
                if (TraceSubmission)
                {
                    ZENGINE_CORE_INFO("[VulkanSubmitTrace] swapchain recreation queue-wait-all begin")
                }
#endif
                Device->QueueWaitAll();
#ifndef NDEBUG
                if (TraceSubmission)
                {
                    ZENGINE_CORE_INFO("[VulkanSubmitTrace] swapchain recreation queue-wait-all complete")
                }
#endif
            }

            if (Device->IsDeviceLost.load(std::memory_order_acquire))
            {
                CurrentFrame = nullptr;
                return;
            }

            for (int i = 0; i < FrameContextPoolSizeFactor; ++i)
            {
                FrameContexts[i + FrameContextOffset].Acquired->SetState(Primitives::SemaphoreState::Idle);
            }

            if (Device->RRM)
            {
                auto* rrm = static_cast<Rendering::RenderResourceManager*>(Device->RRM);
                rrm->ClearAsyncUploads();
                rrm->ResetTextureTimelines();
            }

            // RenderTimelineNextValue is a CPU-side counter incremented exactly once per real
            // submission (see the ++RenderTimelineNextValue call sites) — it is already correct
            // and monotonic on its own. Do NOT resync it to vkGetSemaphoreCounterValue here: that
            // "completed" value only reflects the fence slots waited on above (ImageInFlights,
            // sized SwapchainImageCount), which can be smaller than the actual
            // in-flight depth the engine allows (FrameContextPoolSize = BufferedFrameCount * 4).
            // Rewinding this counter backward stamps every DeferFree call made afterward (by this
            // Clear() and by unrelated callers like RenderGraph::Resize for viewport render
            // targets) with an already-satisfied timeline value, so Drain() destroys them
            // immediately — even while a still-executing command buffer from a frame beyond the
            // waited-on slots is referencing them. This was the root cause of the
            // vkDestroyFramebuffer/vkDestroyImage "in use by VkCommandBuffer" crash on fast
            // resize (issue #736).
            FrameContextOffset = (FrameContextOffset + FrameContextPoolSizeFactor) % FrameContextPoolSize;

            Clear();
            Create(); // may leave SwapchainHandle == VK_NULL_HANDLE on zero-size surface

            if (SwapchainHandle == VK_NULL_HANDLE)
            {
                // Zero-size surface — retry next frame.
                Recreation            = RecreationState::Pending;
                FrameContext& aborted = FrameContexts[frame_context_idx + FrameContextOffset];
                aborted.ImageIndex    = std::numeric_limits<uint32_t>::max();
                CurrentFrame          = &aborted;
                return;
            }

            Recreation = RecreationState::None;
            ZENGINE_CORE_WARN("Swapchain recreated: {}x{}", SwapchainImageWidth, SwapchainImageHeight)

#ifndef NDEBUG
            if (TraceSubmission)
            {
                ZENGINE_CORE_INFO("[VulkanSubmitTrace] swapchain recreation complete")
            }
#endif

            if (OnSwapchainResized)
            {
                OnSwapchainResized(SwapchainImageWidth, SwapchainImageHeight, OnSwapchainResizedCtx);
            }
        }

        FrameContext& frame = FrameContexts[frame_context_idx + FrameContextOffset];
        if (frame.Fence->GetState() == Rendering::Primitives::FenceState::Submitted)
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Render.FrameFenceWait");
#ifndef NDEBUG
            trace_fence_wait("frame", frame);
#endif
            frame.Fence->Wait(UINT64_MAX);
#ifndef NDEBUG
            if (TraceSubmission)
            {
                ZENGINE_CORE_INFO("[VulkanSubmitTrace] acquire frame-fence wait complete frame={}", frame.Index)
            }
#endif
        }

        // A reset fence must not remain associated with any swapchain image.
        // Besides the normal completed submission, this clears a stale reference
        // left by an aborted frame before it can become an unsignaled self-wait.
        ClearImageInFlightReferences(frame.Fence, frame.Index);
        frame.Fence->Reset();
        frame.Acquired->SetState(Primitives::SemaphoreState::Idle);

        uint32_t image_idx = 0;
#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] acquire call frame={} semaphore={}", frame.Index, static_cast<const void*>(frame.Acquired->GetHandle()))
        }
#endif
        const auto acquire_image_result = [&]() {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Render.AcquireImageWSI");
            return vkAcquireNextImageKHR(Device->LogicalDevice, SwapchainHandle, ImageAcquireTimeoutNs, frame.Acquired->GetHandle(), VK_NULL_HANDLE, &image_idx);
        }();
#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] acquire returned frame={} result={} image={}", frame.Index, static_cast<int32_t>(acquire_image_result), image_idx)
        }
#endif
        if (!ApplyAcquireResult(frame, acquire_image_result, image_idx))
        {
            // Timeout/not-ready signal no semaphore and need no recreation. The
            // next render-loop iteration can consume a resize/minimize/close request.
            if (acquire_image_result != VK_TIMEOUT && acquire_image_result != VK_NOT_READY && acquire_image_result != VK_ERROR_OUT_OF_DATE_KHR && !Device->CheckDeviceLost(acquire_image_result, "AcquireNextImage"))
            {
                ZENGINE_CORE_ERROR("vkAcquireNextImageKHR did not yield a valid image: result={} image={} image_count={}", static_cast<int32_t>(acquire_image_result), image_idx, SwapchainImageCount)
                Engine::RequestClose();
            }
            return;
        }
        frame.Acquired->SetState(Primitives::SemaphoreState::Submitted);

        auto* const image_fence              = ImageInFlights[image_idx];
        const bool  current_frame_owns_image = image_fence == frame.Fence;
        ZENGINE_VALIDATE_ASSERT(!current_frame_owns_image, "An acquired image cannot wait on the frame fence being reset")
        if (!current_frame_owns_image && image_fence != nullptr && !image_fence->IsSignaled())
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Render.ImageFenceWait");
#ifndef NDEBUG
            trace_fence_wait("image", frame);
#endif
            image_fence->Wait(UINT64_MAX);
#ifndef NDEBUG
            if (TraceSubmission)
            {
                ZENGINE_CORE_INFO("[VulkanSubmitTrace] acquire image-fence wait complete frame={} image={}", frame.Index, image_idx)
            }
#endif
        }

        RenderCompletes[image_idx]->SetState(Rendering::Primitives::SemaphoreState::Idle);
        // Tick only after a valid acquisition and the image fence wait. On a
        // failed acquire (especially DEVICE_LOST), no further Vulkan work is safe.
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Render.MemoryRetirement");
            Device->TickMemory();
        }
    }

    void DeviceSwapchain::BeginFrameWithoutImage(uint32_t frame_context_idx)
    {
        CurrentFrame           = nullptr;
        m_render_without_image = false;
        m_acquire_wait_pending = false;
        auto& frame            = FrameContexts[frame_context_idx + FrameContextOffset];
        if (frame.Fence->GetState() == Rendering::Primitives::FenceState::Submitted)
        {
            const VkResult status = vkGetFenceStatus(Device->LogicalDevice, frame.Fence->GetHandle());
            if (status != VK_SUCCESS)
            {
                Device->CheckDeviceLost(status, "Scene frame without primary surface");
                return;
            }
        }

        ClearImageInFlightReferences(frame.Fence, frame.Index);
        frame.Fence->Reset();
        frame.ImageIndex       = std::numeric_limits<uint32_t>::max();
        CurrentFrame           = &frame;
        m_render_without_image = true;
        Device->TickMemory();
    }

    bool DeviceSwapchain::ApplyAcquireResult(FrameContext& frame, VkResult result, uint32_t image_index)
    {
        CurrentFrame     = &frame;
        frame.ImageIndex = std::numeric_limits<uint32_t>::max();
        if ((result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) && image_index < SwapchainImageCount)
        {
            frame.ImageIndex       = image_index;
            m_acquire_wait_pending = true;
            if (result == VK_SUBOPTIMAL_KHR)
            {
                Recreation = RecreationState::Pending;
            }
            return true;
        }

        if (result != VK_TIMEOUT && result != VK_NOT_READY)
        {
            Recreation = RecreationState::FrameAborted;
        }
        return false;
    }

    void DeviceSwapchain::CollectAsyncGPUOperations()
    {
        AsyncGPUOperationHandle deferred_op = {};
        while (Device->DeferredAsyncGPUOperations.pop(deferred_op))
        {
            ZENGINE_VALIDATE_ASSERT(Device->AsyncGPUOperations.push(deferred_op), "Async GPU operation queue overflow")
        }

        AsyncGPUOperationHandle operation = {};
        while (Device->AsyncGPUOperations.pop(operation))
        {
            FrameAsyncOperations.push({operation.StageFlags, operation.SignalValue, operation.Timeline});
        }
    }

    void DeviceSwapchain::Present()
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Render.SubmitAndPresent");

        auto discard_submission_callbacks = [this]() {
            if (Device->RRM)
            {
                static_cast<RenderResourceManager*>(Device->RRM)->FinishResourceFrame();
            }
            CancelPendingRenderWorkCallbacks();
        };

        if (!IsFrameValid())
        {
            IdleFrameCount.value.fetch_add(1, std::memory_order_acq_rel);
            Device->CommandBufferMgr->ResetEnqueuedBufferIndex();
            if (m_acquire_wait_pending)
            {
                // A previously acquired image still owns a binary signal, and
                // graph batches may already reference this frame's resources.
                m_abandoned_frame = true;
                return;
            }
            // Failed/zero-size acquire: no GPU work was recorded for this frame.
            discard_submission_callbacks();
            return;
        }

        // The device can go lost mid-frame before Present() runs — continuing into more
        // Vulkan calls here would just add cascade errors on top of the real failure.
        if (Device->IsDeviceLost.load(std::memory_order_acquire))
        {
            Device->CommandBufferMgr->ResetEnqueuedBufferIndex();
            discard_submission_callbacks();
            return;
        }

        CollectAsyncGPUOperations();

        {
            uint64_t completed = 0;
            vkGetSemaphoreCounterValue(Device->LogicalDevice, RenderTimeline->GetHandle(), &completed);

            TextureDisposeEntry entry = {};
            while (Device->TextureHandleToDispose.pop(entry))
            {
                if (entry.TimelineValue > completed)
                {
                    // Not yet safe — push back and stop rather than skip past it (mirrors the
                    // TextureHandleToUpdates pattern above; render-thread-only, so no race).
                    Device->TextureHandleToDispose.push(entry);
                    break;
                }
                auto texture = Device->GlobalTextures.Access(entry.Handle);
                if (texture)
                {
                    auto buf = Device->ImageBufferManager.Access(texture->BufferHandle);
                    if (buf)
                    {
                        buf->Dispose();
                    }
                    Device->ImageBufferManager.Remove(texture->BufferHandle);
                    Device->GlobalTextures.Remove(entry.Handle);
                }
            }
        }

        auto                             scratch   = ZGetScratch(&Arena);

        Array<VkCommandBufferSubmitInfo> cmd_infos = {};
        cmd_infos.init(scratch.Arena, Device->CommandBufferMgr->EnqueuedCommandBufferIndex, Device->CommandBufferMgr->EnqueuedCommandBufferIndex);
        for (int i = 0; i < cmd_infos.size(); ++i)
        {
            cmd_infos[i] = {
                .sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                .commandBuffer = Device->CommandBufferMgr->EnqueuedCommandBuffers[i]->GetHandle(),
            };
        }

        auto* render_complete = m_render_without_image ? nullptr : RenderCompletes[CurrentFrame->ImageIndex];
        if (render_complete && render_complete->GetState() == Rendering::Primitives::SemaphoreState::Submitted)
        {
            render_complete->SetState(Rendering::Primitives::SemaphoreState::Idle);
        }
        if (CurrentFrame->Fence->GetState() == Rendering::Primitives::FenceState::Submitted)
        {
#ifndef NDEBUG
            if (TraceSubmission)
            {
                ZENGINE_CORE_INFO("[VulkanSubmitTrace] present frame-fence wait begin frame={}", CurrentFrame->Index)
            }
#endif
            CurrentFrame->Fence->Wait(UINT64_MAX);
#ifndef NDEBUG
            if (TraceSubmission)
            {
                ZENGINE_CORE_INFO("[VulkanSubmitTrace] present frame-fence wait complete frame={}", CurrentFrame->Index)
            }
#endif
            ClearImageInFlightReferences(CurrentFrame->Fence, CurrentFrame->Index);
            CurrentFrame->Fence->Reset();
        }

        QueueView queue = Device->GetQueue(Rendering::QueueType::GRAPHIC_QUEUE);

        // The render submission waits for acquisition and asynchronous producers,
        // then signals both its timeline and the binary present semaphore.
        // The acquired-image semaphore must wait in the submission containing the
        // image transition and writes. A wait in an empty earlier submission does
        // not make the later command buffers' stages wait for WSI image ownership.

        struct TimelineAggregate
        {
            uint64_t              MaxValue  = 0;
            VkPipelineStageFlags2 StageMask = 0;
        };

        Array<VkSemaphoreSubmitInfo>                                wait_sem_infos              = {};
        UnorderedHashMap<Primitives::Semaphore*, TimelineAggregate> max_val_timeline_semaphores = {};

        wait_sem_infos.init(scratch.Arena, 10);
        max_val_timeline_semaphores.init(scratch.Arena);

        if (render_complete)
        {
            wait_sem_infos.push({
                .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .semaphore = CurrentFrame->Acquired->GetHandle(),
                .value     = 0,
                .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            });
        }

        // RenderTimeline is the signal target of this submission, never a wait
        // source. Async producer timelines are appended below.

        {
            for (const auto& op : FrameAsyncOperations)
            {
                if (!max_val_timeline_semaphores.contains(op.Timeline))
                {
                    max_val_timeline_semaphores.insert(op.Timeline, {op.SignalValue, op.StageFlags});
                    continue;
                }
                auto& val      = max_val_timeline_semaphores[op.Timeline];
                val.MaxValue   = std::max(val.MaxValue, op.SignalValue);
                val.StageMask |= op.StageFlags;
            }
        }

        for (auto [sem, val] : max_val_timeline_semaphores)
        {
            wait_sem_infos.push({
                .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .semaphore = sem->GetHandle(),
                .value     = val.MaxValue,
                .stageMask = val.StageMask,
            });
        }

        uint64_t work_complete_value = ++RenderTimelineNextValue;

#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] present frame={} image={} command_buffers={} waits={} signal_render_value={}", CurrentFrame->Index, CurrentFrame->ImageIndex, cmd_infos.size(), wait_sem_infos.size(), work_complete_value)
            for (uint32_t wait_index = 0; wait_index < wait_sem_infos.size(); ++wait_index)
            {
                const VkSemaphoreSubmitInfo& wait      = wait_sem_infos[wait_index];
                uint64_t                     completed = 0;
                const VkResult               result    = wait.value == 0 ? VK_SUCCESS : vkGetSemaphoreCounterValue(Device->LogicalDevice, wait.semaphore, &completed);
                ZENGINE_CORE_INFO("[VulkanSubmitTrace] present wait={} semaphore={} value={} completed={} query_result={} stages={}", wait_index, static_cast<const void*>(wait.semaphore), wait.value, completed, static_cast<int32_t>(result), static_cast<uint64_t>(wait.stageMask))
            }
        }
#endif

        VkSemaphoreSubmitInfo work_complete_signal = {
            .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = RenderTimeline->GetHandle(),
            .value     = work_complete_value,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        };
        // vkQueuePresentKHR must wait on a semaphore signalled by the submission
        // that performs the swapchain transition.  Relaying the binary semaphore
        // through an empty RenderTimeline wait/signal submission loses that
        // transition's access scope for synchronization validation (and on real
        // multi-queue drivers).  Signal it beside RenderTimeline instead.
        VkSemaphoreSubmitInfo render_complete_signal = {
            .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = render_complete ? render_complete->GetHandle() : VK_NULL_HANDLE,
            .value     = 0,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        };
        VkSemaphoreSubmitInfo work_signal_infos[] = {work_complete_signal, render_complete_signal};
        VkSubmitInfo2         submit_info_1       = {
            .sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
            .waitSemaphoreInfoCount   = (uint32_t) wait_sem_infos.size(),
            .pWaitSemaphoreInfos      = wait_sem_infos.data(),
            .commandBufferInfoCount   = (uint32_t) cmd_infos.size(),
            .pCommandBufferInfos      = cmd_infos.data(),
            .signalSemaphoreInfoCount = render_complete ? 2u : 1u,
            .pSignalSemaphoreInfos    = work_signal_infos,
        };

#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] present frame-heap flush begin frame={}", CurrentFrame->Index)
        }
#endif
        Device->FrameHeaps[CurrentFrame->Index].Flush(&Device->GpuMem);
#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] present frame-heap flush complete frame={}", CurrentFrame->Index)
        }
#endif

#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] present submit begin frame={} render_value={} queue={}", CurrentFrame->Index, work_complete_value, static_cast<const void*>(queue.Handle))
        }
#endif
        const auto submit = [&]() {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Render.QueueSubmit");
#if ZENGINE_PROFILING
            const auto wall_begin = std::chrono::steady_clock::now();
            const auto cpu_begin  = Profiling::ReadThreadCpuTime();
#endif
            const auto result = SubmitRenderWork(queue.Handle, submit_info_1, CurrentFrame->Fence->GetHandle());
#if ZENGINE_PROFILING
            const auto cpu_end = Profiling::ReadThreadCpuTime();
            const auto wall_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - wall_begin).count());
            if (wall_ns >= 1'000'000)
            {
                const auto execution = Profiling::ThreadExecutionTimes::Between(cpu_begin, cpu_end, wall_ns);
                ZENGINE_PROFILE_VALUE("SceneLoad.QueueSubmit.LongWallMs", wall_ns / 1'000'000.0);
                if (execution.Valid)
                {
                    ZENGINE_PROFILE_VALUE("SceneLoad.QueueSubmit.LongCpuMs", execution.CpuNanoseconds / 1'000'000.0);
                    ZENGINE_PROFILE_VALUE("SceneLoad.QueueSubmit.LongNonCpuMs", execution.NonCpuNanoseconds / 1'000'000.0);
                }
                else
                {
                    ZENGINE_PROFILE_SCOPE("SceneLoad.QueueSubmit.CpuClockUnavailable");
                }
            }
#endif
            return result;
        }();
#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] present submit returned frame={} result={}", CurrentFrame->Index, static_cast<int32_t>(submit))
        }
#endif
        if (submit != VK_SUCCESS)
        {
            Device->CheckDeviceLost(submit, "Present: render work submit");
            ZReleaseScratch(scratch);
            // Direct graph batches may already be executing. Leave callbacks
            // queued for the next frame's idle-before-cancellation recovery.
            ZENGINE_CORE_ERROR("Present: render work submission failed ({})", static_cast<int32_t>(submit))
            return;
        }

        // Associate an image only with a fence that Vulkan accepted for
        // submission. Aborted frames therefore leave no unsignaled association.
        CurrentFrame->Fence->SetState(Rendering::Primitives::FenceState::Submitted);
        if (render_complete)
        {
            ImageInFlights[CurrentFrame->ImageIndex] = CurrentFrame->Fence;
        }
        if (Device->RRM)
        {
            auto* resources = static_cast<RenderResourceManager*>(Device->RRM);
            resources->NotifyResourceSubmission(RenderResourceManager::ResourceFrameTimelineIndex, RenderTimeline, work_complete_value);
            resources->FinishResourceFrame();
        }

#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] present accepted frame={} render_value={}", CurrentFrame->Index, work_complete_value)
        }
#endif

        // The graphics command buffers are now owned by Vulkan. Deliver callbacks
        // before presentation: a later WSI error cannot undo this submission.
        DispatchRenderWorkSubmittedCallbacks(RenderTimeline, work_complete_value);

        ZReleaseScratch(scratch);

        Device->CommandBufferMgr->ResetEnqueuedBufferIndex();

        if (!render_complete)
        {
            IdleFrameCount.value.fetch_add(1, std::memory_order_acq_rel);
            return;
        }
        render_complete->SetState(Rendering::Primitives::SemaphoreState::Submitted);

        VkSwapchainKHR   swapchains[] = {SwapchainHandle};
        uint32_t         frames[]     = {CurrentFrame->ImageIndex};
        VkSemaphore      semaphores[] = {render_complete->GetHandle()};
        VkPresentInfoKHR present_info = {
            .sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
            .pNext              = nullptr,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores    = semaphores,
            .swapchainCount     = 1,
            .pSwapchains        = swapchains,
            .pImageIndices      = frames,
        };
#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] present WSI begin frame={} image={} queue={}", CurrentFrame->Index, CurrentFrame->ImageIndex, static_cast<const void*>(queue.Handle))
        }
#endif
        const auto present_result = [&]() {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Render.PresentWSI");
            return vkQueuePresentKHR(queue.Handle, &present_info);
        }();
#ifndef NDEBUG
        if (TraceSubmission)
        {
            ZENGINE_CORE_INFO("[VulkanSubmitTrace] present WSI returned frame={} image={} result={}", CurrentFrame->Index, CurrentFrame->ImageIndex, static_cast<int32_t>(present_result))
        }
#endif

        IdleFrameCount.value.fetch_add(1, std::memory_order_acq_rel);

        if (Device->CheckDeviceLost(present_result, "Present: vkQueuePresentKHR"))
        {
            return;
        }

        if (present_result == VK_ERROR_OUT_OF_DATE_KHR)
        {
            // Present consumes its binary wait semaphore even when it reports an
            // out-of-date swapchain. Submitting another wait would have no signal
            // operation to wait on (VUID-vkQueueSubmit-pWaitSemaphores-03238).
            render_complete->SetState(Rendering::Primitives::SemaphoreState::Idle);

            Recreation = RecreationState::Pending;
            return;
        }

        if (present_result == VK_SUBOPTIMAL_KHR)
        {
            Recreation = RecreationState::Pending;
        }
    }

    void DeviceSwapchain::EnqueueRenderWorkSubmittedCallback(RenderWorkSubmittedFn fn, void* context, RenderWorkCancelledFn cancel_fn)
    {
        if (fn)
        {
            RenderWorkSubmittedCallbacks.push({.Function = fn, .Cancel = cancel_fn, .Context = context});
        }
    }

    VkResult DeviceSwapchain::SubmitRenderWork(VkQueue queue, const VkSubmitInfo2& submission, VkFence fence)
    {
        const VkResult result = m_submit_render_work(queue, 1, &submission, fence);
        if (result != VK_SUCCESS)
        {
            // Keep the reservation monotonic: other threads may already have
            // stamped retirements with it. Recovery signals it after graph work.
            m_skipped_render_value = RenderTimelineNextValue.load(std::memory_order_acquire);
            Device->CommandBufferMgr->ResetEnqueuedBufferIndex();
            m_abandoned_frame = true;
            if (!m_render_without_image)
            {
                Recreation = RecreationState::FrameAborted;
            }
        }
        else
        {
            m_acquire_wait_pending = false;
        }
        return result;
    }

    VkResult DeviceSwapchain::PrepareAbandonedFrameRecovery()
    {
        m_recovery_recreate_swapchain |= m_abandoned_frame || m_acquire_wait_pending;
        m_recovery_pending             = true;
        if (Device->IsDeviceLost.load(std::memory_order_acquire))
        {
            return VK_SUCCESS;
        }
        if (!m_acquire_wait_pending && !m_skipped_render_value)
        {
            return VK_SUCCESS;
        }
        if ((m_acquire_wait_pending && (!CurrentFrame || !CurrentFrame->Acquired)) || (m_skipped_render_value && !RenderTimeline))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        // Graph batches submitted independently before Present may still use
        // objects stamped with this value. Wait for them before signalling it.
        constexpr auto RecoveryWaitBudget = std::chrono::milliseconds(100);
        const auto     deadline           = std::chrono::steady_clock::now() + RecoveryWaitBudget;
        for (const auto& operation : FrameAsyncOperations)
        {
            if (!operation.Timeline || !operation.SignalValue)
            {
                continue;
            }
            const VkSemaphore         semaphore = operation.Timeline->GetHandle();
            const VkSemaphoreWaitInfo info      = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &semaphore, .pValues = &operation.SignalValue};
            const auto                now       = std::chrono::steady_clock::now();
            if (now >= deadline)
            {
                return VK_TIMEOUT;
            }
            const uint64_t timeout = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count());
            const VkResult status  = m_wait_semaphores(Device->LogicalDevice, &info, timeout);
            if (status != VK_SUCCESS)
            {
                return status;
            }
        }
        const VkSemaphoreSubmitInfo wait = {
            .sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = m_acquire_wait_pending ? CurrentFrame->Acquired->GetHandle() : VK_NULL_HANDLE,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        };
        const VkSemaphoreSubmitInfo signal     = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, .semaphore = m_skipped_render_value ? RenderTimeline->GetHandle() : VK_NULL_HANDLE, .value = m_skipped_render_value, .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
        const VkSubmitInfo2         submission = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .waitSemaphoreInfoCount = m_acquire_wait_pending ? 1u : 0u, .pWaitSemaphoreInfos = &wait, .signalSemaphoreInfoCount = m_skipped_render_value ? 1u : 0u, .pSignalSemaphoreInfos = &signal};
        const VkResult              result     = m_submit_render_work(Device->GetQueue(Rendering::QueueType::GRAPHIC_QUEUE).Handle, 1, &submission, VK_NULL_HANDLE);
        if (result == VK_SUCCESS)
        {
            // The signal is consumed when the following device-idle wait completes.
            m_acquire_wait_pending = false;
            m_skipped_render_value = 0;
        }
        return result;
    }

    VkResult DeviceSwapchain::WaitForAbandonedWork() const
    {
        return m_wait_device_idle(Device->LogicalDevice);
    }

    void DeviceSwapchain::FinishAbandonedFrameRecovery()
    {
        if (m_recovery_recreate_swapchain && CurrentFrame && !m_render_without_image)
        {
            if (CurrentFrame->Acquired)
            {
                CurrentFrame->Acquired->SetState(Primitives::SemaphoreState::Idle);
            }
            CurrentFrame->ImageIndex = std::numeric_limits<uint32_t>::max();
            Recreation               = RecreationState::Pending;
        }
        if (m_recovery_recreate_swapchain)
        {
            CurrentFrame = nullptr;
        }
        m_acquire_wait_pending        = false;
        m_skipped_render_value        = 0;
        m_abandoned_frame             = false;
        m_recovery_pending            = false;
        m_recovery_recreate_swapchain = false;
    }

    void DeviceSwapchain::EnqueueRenderWorkSubmittedTicketCallback(RenderWorkSubmittedTicketFn fn, void* context, uint64_t ticket, RenderWorkCancelledTicketFn cancel_fn)
    {
        if (fn && ticket)
        {
            RenderWorkSubmittedCallbacks.push({.Context = context, .TicketFunction = fn, .TicketCancel = cancel_fn, .Ticket = ticket});
        }
    }

    void DeviceSwapchain::CancelPendingRenderWorkCallbacks()
    {
        for (const RenderWorkSubmissionCallback& callback : RenderWorkSubmittedCallbacks)
        {
            if (callback.Cancel)
            {
                callback.Cancel(callback.Context);
            }
            else if (callback.TicketCancel)
            {
                callback.TicketCancel(callback.Context, callback.Ticket);
            }
        }
        RenderWorkSubmittedCallbacks.clear();
    }

    void DeviceSwapchain::DispatchRenderWorkSubmittedCallbacks(Primitives::Semaphore* timeline, uint64_t value)
    {
        for (const RenderWorkSubmissionCallback& callback : RenderWorkSubmittedCallbacks)
        {
            if (callback.Function)
            {
                callback.Function(callback.Context, timeline, value);
            }
            else if (callback.TicketFunction)
            {
                callback.TicketFunction(callback.Context, callback.Ticket, timeline, value);
            }
        }
        RenderWorkSubmittedCallbacks.clear();
    }

    void DeviceSwapchain::ClearImageInFlightReferences(Rendering::Primitives::Fence* fence, uint32_t frame_index)
    {
        for (uint32_t image_index = 0; image_index < ImageInFlights.size(); ++image_index)
        {
            if (ImageInFlights[image_index] != fence)
            {
                continue;
            }
#ifndef NDEBUG
            if (TraceSubmission)
            {
                ZENGINE_CORE_INFO("[VulkanSubmitTrace] cleared frame-fence reference frame={} image={}", frame_index, image_index)
            }
#endif
            ImageInFlights[image_index] = nullptr;
        }
    }

    bool DeviceSwapchain::IsRenderingWithoutImage() const
    {
        return m_render_without_image;
    }
} // namespace ZEngine::Hardwares
