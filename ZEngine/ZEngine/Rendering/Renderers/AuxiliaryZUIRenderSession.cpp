#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/Renderers/AuxiliaryZUIRenderSession.h>
#include <ZEngine/Windows/Platform/MacOSBitmap.h>
#include <ZEngine/Windows/Platform/WaylandBitmap.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <new>
#include <semaphore>
#include <thread>
#include <utility>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Rendering::Renderers
{
    AuxiliaryZUIWindowRenderer::~AuxiliaryZUIWindowRenderer()
    {
        assert(!m_device && "Auxiliary window renderer must retire before destruction");
    }

    VkResult AuxiliaryZUIWindowRenderer::Initialize(Hardwares::VulkanDevice* device, RenderResourceManager* resources, ZUIPass* pass, VkSurfaceKHR surface, VkExtent2D extent, Windows::NativeBitmapTarget native_bitmap)
    {
        if (m_device || !device || !resources || !pass || !device->LogicalDevice || !device->PhysicalDevice || !surface || !device->MaxGlobalTexture || device->MaxGlobalTexture > RenderResourceManager::TextureVersionCapacity)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        if (!extent.width || !extent.height)
        {
            return VK_NOT_READY;
        }
        const auto* texture_layout = device->ShaderReservedDescriptorSetLayoutMap.find(1);
        if (!texture_layout || !*texture_layout)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        m_device        = device->LogicalDevice;
        const auto fail = [this](VkResult result) {
            const VkResult cleanup = TryShutdown();
            assert(cleanup == VK_SUCCESS);
            (void) cleanup;
            return result;
        };
        if (device->PhysicalDeviceSupportDynamicRendering)
        {
            m_presentation_queue = device->AcquireAuxiliaryPresentationQueue(surface);
            if (m_presentation_queue.Handle)
            {
                VkSurfaceCapabilitiesKHR caps = {};
                if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(device->PhysicalDevice, surface, &caps) == VK_SUCCESS && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
                {
                    m_queue_owner = device;
                }
                else
                {
                    device->ReleaseAuxiliaryPresentationQueue(m_presentation_queue.Handle);
                    m_presentation_queue = {};
                }
            }
        }
        const auto create_swapchain = [&](Hardwares::QueueView queue) {
            const uint32_t          surface_family = queue.Handle ? queue.FamilyIndex : device->GraphicFamilyIndex;
            const VkImageUsageFlags copy_usage     = queue.Handle ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0;
            // Avoid adding an auxiliary FIFO pacing point to the primary queue
            // when this surface supports replacing queued images.
            const auto              preferred_mode = queue.Handle ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
            const auto              created        = m_swapchain.Create(device->PhysicalDevice, m_device, surface_family, surface, device->SurfaceFormat, preferred_mode, extent, nullptr, copy_usage);
            switch (created)
            {
                case Hardwares::AuxiliarySwapchainResult::Success:
                    return VK_SUCCESS;
                case Hardwares::AuxiliarySwapchainResult::ZeroExtent:
                    return VK_NOT_READY;
                case Hardwares::AuxiliarySwapchainResult::DeviceLost:
                    return VK_ERROR_DEVICE_LOST;
                case Hardwares::AuxiliarySwapchainResult::SurfaceLost:
                    return VK_ERROR_SURFACE_LOST_KHR;
                default:
                    return VK_ERROR_INITIALIZATION_FAILED;
            }
        };
        const bool bitmap_supported = native_bitmap && device->PhysicalDeviceSupportDynamicRendering && (device->SurfaceFormat.format == VK_FORMAT_B8G8R8A8_UNORM || device->SurfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB);
        bool       bitmap           = !m_presentation_queue.Handle && bitmap_supported;
        VkResult   result           = bitmap ? VK_SUCCESS : create_swapchain(m_presentation_queue);
        if (result == VK_ERROR_INITIALIZATION_FAILED && m_queue_owner)
        {
            m_queue_owner->ReleaseAuxiliaryPresentationQueue(m_presentation_queue.Handle);
            m_queue_owner        = nullptr;
            m_presentation_queue = {};
            bitmap               = bitmap_supported;
            result               = bitmap ? VK_SUCCESS : create_swapchain({});
        }
        if (result != VK_SUCCESS)
        {
            return fail(result);
        }
        if (!device->PhysicalDeviceSupportDynamicRendering)
        {
            VkAttachmentDescription attachment  = {};
            attachment.format                   = device->SurfaceFormat.format;
            attachment.samples                  = VK_SAMPLE_COUNT_1_BIT;
            attachment.loadOp                   = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachment.storeOp                  = VK_ATTACHMENT_STORE_OP_STORE;
            attachment.stencilLoadOp            = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachment.stencilStoreOp           = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachment.initialLayout            = VK_IMAGE_LAYOUT_UNDEFINED;
            attachment.finalLayout              = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            const VkAttachmentReference color   = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription        subpass = {};
            subpass.pipelineBindPoint           = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount        = 1;
            subpass.pColorAttachments           = &color;
            VkRenderPassCreateInfo create       = {};
            create.sType                        = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
            create.attachmentCount              = 1;
            create.pAttachments                 = &attachment;
            create.subpassCount                 = 1;
            create.pSubpasses                   = &subpass;
            result                              = vkCreateRenderPass(m_device, &create, nullptr, &m_render_pass);
            if (result != VK_SUCCESS)
            {
                return fail(result);
            }
        }
        const uint32_t                                                                                           capacity = device->MaxGlobalTexture;
        FixedArray<std::span<AuxiliaryZUIEditorFrameBindings::Pin>, AuxiliaryZUIEditorFrameBindings::FrameCount> pins     = {};
        for (uint32_t i = 0; i < pins.size(); ++i)
        {
            m_pins[i].reset(new (std::nothrow) AuxiliaryZUIEditorFrameBindings::Pin[capacity]);
            if (!m_pins[i])
            {
                return fail(VK_ERROR_OUT_OF_HOST_MEMORY);
            }
            pins[i] = {m_pins[i].get(), capacity};
        }
        m_scratch_slots.reset(new (std::nothrow) uint32_t[capacity]);
        m_scratch_descriptors.reset(new (std::nothrow) AuxiliaryZUITextureDescriptor[capacity]);
        if (!m_scratch_slots || !m_scratch_descriptors)
        {
            return fail(VK_ERROR_OUT_OF_HOST_MEMORY);
        }
        if (!m_bindings.Initialize(device, resources, pass, device->SurfaceFormat.format, pins, {m_scratch_slots.get(), capacity}, {m_scratch_descriptors.get(), capacity}))
        {
            return fail(VK_ERROR_INITIALIZATION_FAILED);
        }
        AuxiliaryZUIRenderSessionConfig config = {
            .Allocator          = &device->GpuMem,
            .Swapchain          = &m_swapchain,
            .Device             = m_device,
            .Queue              = device->GetQueue(QueueType::GRAPHIC_QUEUE).Handle,
            .RenderPass         = m_render_pass,
            .TextureLayout      = *texture_layout,
            .QueueFamily        = device->GraphicFamilyIndex,
            .TextureCapacity    = capacity,
            .SamplerDescriptors = 2,
            .MaintenanceEnabled = device->PhysicalDeviceSupportSwapchainMaintenance1,
            .DynamicRendering   = device->PhysicalDeviceSupportDynamicRendering,
            .UpdateAfterBind    = device->PhysicalDeviceSupportSampledImageBindless,
            .PartiallyBound     = device->PhysicalDeviceSupportSampledImageBindless,
            .PresentationQueue  = m_presentation_queue,
            .BitmapExtent       = extent,
            .BitmapFormat       = device->SurfaceFormat.format,
            .Bitmap             = bitmap ? native_bitmap : Windows::NativeBitmapTarget{}};
        result = m_session.Initialize(config);
        if ((result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY) && m_queue_owner)
        {
            m_swapchain.ResetAfterPresentationComplete();
            m_queue_owner->ReleaseAuxiliaryPresentationQueue(m_presentation_queue.Handle);
            m_queue_owner            = nullptr;
            m_presentation_queue     = {};
            config.PresentationQueue = {};
            config.Bitmap            = bitmap_supported ? native_bitmap : Windows::NativeBitmapTarget{};
            result                   = config.Bitmap ? VK_SUCCESS : create_swapchain({});
            if (result == VK_SUCCESS)
            {
                result = m_session.Initialize(config);
            }
        }
        if (result == VK_SUCCESS && m_queue_owner)
        {
            ZENGINE_CORE_INFO("[ZUI] Auxiliary presentation uses queue family {} (graphics family {})", m_presentation_queue.FamilyIndex, device->GraphicFamilyIndex)
        }
        else if (result == VK_SUCCESS && config.Bitmap)
        {
            cstring platform = "X11";
            if (config.Bitmap.Wayland)
            {
                platform = "Wayland";
            }
            else if (config.Bitmap.MacOS)
            {
                platform = "macOS";
            }
            else if (config.Bitmap.Win32)
            {
                platform = "Win32";
            }
            ZENGINE_CORE_INFO("[ZUI] Auxiliary presentation uses {} bitmap readback", platform)
        }
        return result == VK_SUCCESS ? VK_SUCCESS : fail(result);
    }

    VkResult AuxiliaryZUIWindowRenderer::Render(const AuxiliaryZUIOverlaySource& source, bool* submitted)
    {
        if (!m_device)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        return m_session.RenderNext(source, &AuxiliaryZUIEditorFrameBindings::Prepare, &m_bindings, submitted);
    }

    VkResult AuxiliaryZUIWindowRenderer::Poll()
    {
        return m_session.Poll();
    }

    VkResult AuxiliaryZUIWindowRenderer::TryShutdown(bool device_lost_and_drained)
    {
        const VkResult result = m_session.TryShutdown(device_lost_and_drained);
        if (result != VK_SUCCESS)
        {
            return result;
        }
        if (!m_bindings.TryShutdown())
        {
            return VK_NOT_READY;
        }
        m_swapchain.ResetAfterPresentationComplete();
        if (m_queue_owner)
        {
            m_queue_owner->ReleaseAuxiliaryPresentationQueue(m_presentation_queue.Handle);
            m_queue_owner        = nullptr;
            m_presentation_queue = {};
        }
        if (m_render_pass)
        {
            vkDestroyRenderPass(m_device, m_render_pass, nullptr);
            m_render_pass = VK_NULL_HANDLE;
        }
        for (auto& pins : m_pins)
        {
            pins.reset();
        }
        m_scratch_slots.reset();
        m_scratch_descriptors.reset();
        m_device = VK_NULL_HANDLE;
        return VK_SUCCESS;
    }

    VkExtent2D AuxiliaryZUIWindowRenderer::Extent() const
    {
        return m_session.Extent();
    }

    AuxiliaryZUIEditorFrameBindings::~AuxiliaryZUIEditorFrameBindings()
    {
        assert(!m_device && "Auxiliary frame bindings must retire before destruction");
    }

    bool AuxiliaryZUIEditorFrameBindings::Initialize(Hardwares::VulkanDevice* device, RenderResourceManager* resources, ZUIPass* pass, VkFormat format, const FixedArray<std::span<Pin>, FrameCount>& pins, std::span<uint32_t> scratch_slots, std::span<AuxiliaryZUITextureDescriptor> scratch_descriptors)
    {
        if (m_device || !device || !resources || !pass || !device->PipelineStateCache || !device->EmptyDescriptorSet || !device->EmptyDescriptorSetLayout || !device->MaxGlobalTexture || device->MaxGlobalTexture > RenderResourceManager::TextureVersionCapacity || format == VK_FORMAT_UNDEFINED || scratch_slots.size() < device->MaxGlobalTexture || scratch_descriptors.size() < device->MaxGlobalTexture)
        {
            return false;
        }
        for (const auto& storage : pins)
        {
            if (storage.empty())
            {
                return false;
            }
            for (const auto& pin : storage)
            {
                if (pin)
                {
                    return false;
                }
            }
        }
        // Pin storage must not overlap between concurrently submitted frames.
        for (uint32_t i = 0; i < FrameCount; ++i)
        {
            for (uint32_t j = i + 1; j < FrameCount; ++j)
            {
                const auto a = reinterpret_cast<uintptr_t>(pins[i].data());
                const auto b = reinterpret_cast<uintptr_t>(pins[j].data());
                if ((a <= b && b - a < pins[i].size_bytes()) || (b < a && a - b < pins[j].size_bytes()))
                {
                    return false;
                }
            }
        }
        m_device              = device;
        m_resources           = resources;
        m_pass                = pass;
        m_format              = format;
        m_pins                = pins;
        m_scratch_slots       = scratch_slots.first(device->MaxGlobalTexture);
        m_scratch_descriptors = scratch_descriptors.first(device->MaxGlobalTexture);
        for (auto& slot : m_slots)
        {
            slot.Owner = this;
        }
        return true;
    }

    VkResult AuxiliaryZUIEditorFrameBindings::Prepare(void* context, uint32_t index, AuxiliaryZUIFramePreparation* output)
    {
        auto* owner = static_cast<AuxiliaryZUIEditorFrameBindings*>(context);
        if (!owner || !owner->m_device || !output || index >= FrameCount)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        auto& slot = owner->m_slots[index];
        if (slot.Pipeline || slot.Shader)
        {
            return VK_NOT_READY;
        }
        if (owner->m_device->IsDeviceLost.load(std::memory_order_acquire))
        {
            return VK_ERROR_DEVICE_LOST;
        }
        auto* draw     = owner->m_pass->DrawPass;
        auto* pipeline = draw ? draw->Pipeline : nullptr;
        if (!pipeline || !pipeline->Handle || !pipeline->Layout || !pipeline->Shader || !pipeline->DescriptorBindingsValid || pipeline->BakedShaderGeneration != pipeline->Shader->Generation)
        {
            return VK_NOT_READY;
        }
        auto*       shader     = pipeline->Shader;
        auto*       attachment = pipeline->Attachment;
        const auto* reserved   = owner->m_device->ShaderReservedDescriptorSetLayoutMap.find(1);
        if (pipeline->Device != owner->m_device || !attachment || attachment->GetColorAttachmentCount() != 1 || attachment->GetDepthAttachmentCount() != 0 || attachment->GetResolvedFormat(0) != owner->m_format || shader->SetLayouts.size() != 2 || shader->SetLayouts[0] != owner->m_device->EmptyDescriptorSetLayout || !reserved || !*reserved || shader->SetLayouts[1] != *reserved)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        auto shader_lease = shader->RetainGeneration();
        if (!shader_lease)
        {
            return VK_NOT_READY;
        }
        owner->m_device->PipelineStateCache->PinPipeline(pipeline->Handle);
        slot.Pipeline = pipeline->Handle;
        slot.Shader   = std::move(shader_lease);
        *output       = {.Resources = owner->m_resources, .Pins = owner->m_pins[index], .ScratchSlots = owner->m_scratch_slots, .ScratchDescriptors = owner->m_scratch_descriptors, .Pipeline = slot.Pipeline, .Layout = pipeline->Layout, .EmptySet = owner->m_device->EmptyDescriptorSet, .Release = &Release, .ReleaseContext = &slot};
        return VK_SUCCESS;
    }

    void AuxiliaryZUIEditorFrameBindings::Release(void* context)
    {
        auto* slot = static_cast<Slot*>(context);
        assert(slot && slot->Owner && slot->Pipeline);
        slot->Owner->m_device->PipelineStateCache->UnpinPipeline(slot->Pipeline);
        slot->Pipeline = VK_NULL_HANDLE;
        slot->Shader.Reset();
    }

    bool AuxiliaryZUIEditorFrameBindings::TryShutdown()
    {
        for (const auto& slot : m_slots)
        {
            if (slot.Pipeline || slot.Shader)
            {
                return false;
            }
        }
        for (auto& slot : m_slots)
        {
            slot.Owner = nullptr;
        }
        m_device              = nullptr;
        m_resources           = nullptr;
        m_pass                = nullptr;
        m_format              = VK_FORMAT_UNDEFINED;
        m_pins                = {};
        m_scratch_slots       = {};
        m_scratch_descriptors = {};
        return true;
    }

    struct AuxiliaryZUIRenderSession::IsolatedPresentation
    {
        ~IsolatedPresentation();

        AuxiliaryZUIDrawCommands           Draw           = {};
        Core::Memory::BufferImage          Color          = {};
        Hardwares::AuxiliaryFrameReleaseFn Release        = nullptr;
        void*                              ReleaseContext = nullptr;

        VkResult                           Initialize(const AuxiliaryZUIRenderSessionConfig& config)
        {
            m_device                     = config.Device;
            m_allocator                  = config.Allocator;
            m_swapchain                  = config.Swapchain;
            m_queue                      = config.PresentationQueue.Handle;
            m_bitmap                     = config.Bitmap;
            m_extent                     = m_bitmap ? config.BitmapExtent : m_swapchain->Extent();
            const uint32_t    families[] = {config.QueueFamily, config.PresentationQueue.FamilyIndex};
            VkImageCreateInfo image      = {};
            image.sType                  = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            image.imageType              = VK_IMAGE_TYPE_2D;
            image.format                 = m_bitmap ? config.BitmapFormat : m_swapchain->Configuration().Format.format;
            image.extent                 = {m_extent.width, m_extent.height, 1};
            image.mipLevels              = 1;
            image.arrayLayers            = 1;
            image.samples                = VK_SAMPLE_COUNT_1_BIT;
            image.tiling                 = VK_IMAGE_TILING_OPTIMAL;
            image.usage                  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            if (!m_bitmap && families[0] != families[1])
            {
                image.sharingMode           = VK_SHARING_MODE_CONCURRENT;
                image.queueFamilyIndexCount = 2;
                image.pQueueFamilyIndices   = families;
            }
            VkResult result = VK_SUCCESS;
            Color           = m_allocator->TryAllocateImage(image, Core::Memory::GpuMemoryDomain::RenderTarget, m_device, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, 1, "Auxiliary ZUI composed frame", &result);
            if (!Color)
            {
                return result == VK_SUCCESS ? VK_ERROR_OUT_OF_DEVICE_MEMORY : result;
            }
            result = Draw.Initialize(m_allocator, m_device);
            if (result != VK_SUCCESS)
            {
                return result;
            }
            result = m_draw_fence.Initialize(m_device);
            if (result != VK_SUCCESS)
            {
                return result;
            }
            if (m_bitmap)
            {
                const auto bytes = VkDeviceSize{m_extent.width} * m_extent.height * 4;
                m_readback       = m_allocator->TryAllocateBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, Core::Memory::GpuMemoryDomain::HostReadback, "Auxiliary X11 bitmap", &result);
                if (!m_readback || !m_readback.MappedData)
                {
                    return result == VK_SUCCESS ? VK_ERROR_OUT_OF_HOST_MEMORY : result;
                }
            }
            else
            {
                result = m_draw_ready.Initialize(m_device);
                if (result != VK_SUCCESS)
                {
                    return result;
                }

                result = m_pool.Initialize(m_device, families[1]);
                if (result != VK_SUCCESS)
                {
                    return result;
                }
                result = m_copy.Initialize(m_device, m_pool.Handle);
                if (result != VK_SUCCESS)
                {
                    return result;
                }
                result = m_presenter.Initialize(m_device, m_queue, m_swapchain, config.MaintenanceEnabled);
                if (result != VK_SUCCESS)
                {
                    return result;
                }
            }
            try
            {
                m_worker = std::thread(&IsolatedPresentation::Run, this);
            }
            catch (const std::system_error&)
            {
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            return VK_SUCCESS;
        }

        VkResult Poll()
        {
            if (m_busy.load(std::memory_order_acquire))
            {
                return VK_NOT_READY;
            }
            const VkResult worker_result = m_result.load(std::memory_order_acquire);
            if (worker_result == VK_ERROR_DEVICE_LOST)
            {
                return worker_result;
            }
            if (m_inflight)
            {
                const VkResult retired = m_draw_fence.GetStatus();
                if (retired != VK_SUCCESS)
                {
                    return retired;
                }
                m_inflight = false;
                ReleaseDraw();
            }
            if (worker_result == VK_SUCCESS && ((m_bitmap.Wayland && !m_bitmap.Wayland->CanQueue()) || (m_bitmap.MacOS && !m_bitmap.MacOS->CanQueue())))
            {
                return VK_NOT_READY;
            }
            return worker_result;
        }

        bool UsesReadback() const
        {
            return static_cast<bool>(m_bitmap);
        }

        void RecordReadback(Hardwares::CommandBuffer& commands) const
        {
            // Host retirement keeps the previous bitmap alive until it is read.
            // Order reuse of the staging buffer on the graphics queue as well.
            VkBufferMemoryBarrier reuse = {};
            reuse.sType                 = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            reuse.srcAccessMask         = VK_ACCESS_TRANSFER_WRITE_BIT;
            reuse.dstAccessMask         = VK_ACCESS_TRANSFER_WRITE_BIT;
            reuse.srcQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
            reuse.dstQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
            reuse.buffer                = m_readback.Handle;
            reuse.size                  = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(commands.GetHandle(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &reuse, 0, nullptr);

            VkBufferImageCopy copy = {};
            copy.imageSubresource  = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent       = {m_extent.width, m_extent.height, 1};
            commands.CopyImageToBuffer(Color.Handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_readback.Handle, copy);

            VkBufferMemoryBarrier visibility = {};
            visibility.sType                 = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            visibility.srcAccessMask         = VK_ACCESS_TRANSFER_WRITE_BIT;
            visibility.dstAccessMask         = VK_ACCESS_HOST_READ_BIT;
            visibility.srcQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
            visibility.dstQueueFamilyIndex   = VK_QUEUE_FAMILY_IGNORED;
            visibility.buffer                = m_readback.Handle;
            visibility.size                  = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(commands.GetHandle(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &visibility, 0, nullptr);
        }

        VkResult Submit(VkQueue graphics, VkCommandBuffer commands)
        {
            VkResult result = m_draw_fence.TryReset();
            if (result != VK_SUCCESS)
            {
                return result;
            }
            VkSubmitInfo submit          = {};
            submit.sType                 = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount    = 1;
            submit.pCommandBuffers       = &commands;
            const VkSemaphore draw_ready = m_draw_ready.GetHandle();
            if (draw_ready)
            {
                submit.signalSemaphoreCount = 1;
                submit.pSignalSemaphores    = &draw_ready;
            }
            result = vkQueueSubmit(graphics, 1, &submit, m_draw_fence.GetHandle());
            if (result == VK_SUCCESS)
            {
                m_inflight = true;
                m_busy.store(true, std::memory_order_release);
                m_wake.release();
            }
            return result;
        }

        VkResult TryShutdown(bool device_lost_and_drained)
        {
            if (m_worker.joinable())
            {
                if (device_lost_and_drained)
                {
                    m_device_lost.store(true, std::memory_order_release);
                }
                if (!m_stop.exchange(true, std::memory_order_acq_rel))
                {
                    m_wake.release();
                }
                if (!m_done.load(std::memory_order_acquire))
                {
                    return VK_NOT_READY;
                }
                m_worker.join();
            }
            else
            {
                const VkResult result = m_presenter.TryShutdown(device_lost_and_drained);
                if (result != VK_SUCCESS)
                {
                    return result;
                }
            }
            if (m_inflight && !device_lost_and_drained)
            {
                const VkResult fence = m_draw_fence.GetStatus();
                if (fence != VK_SUCCESS)
                {
                    return fence;
                }
            }
            ReleaseDraw();
            Draw.Shutdown();
            m_allocator->FreeImage(Color, m_device);
            m_allocator->FreeBuffer(m_readback);
            m_draw_ready.Release();
            m_draw_fence.Release();
            m_copy.Free();
            m_pool.Release();
            return VK_SUCCESS;
        }

        void DiscardDraw()
        {
            assert(!m_inflight);
            ReleaseDraw();
        }

    private:
        void ReleaseDraw()
        {
            if (Release)
            {
                Release(ReleaseContext);
                Release        = nullptr;
                ReleaseContext = nullptr;
            }
        }

        static void Pause()
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        static bool AllocationFailed(VkResult result)
        {
            return result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }

        void Run()
        {
            {
                Windows::X11Bitmap bitmap{};
                while (true)
                {
                    m_wake.acquire();
                    if (m_stop.load(std::memory_order_acquire))
                    {
                        break;
                    }
                    VkResult result = m_bitmap ? PresentBitmap(bitmap) : Present();
                    if (m_bitmap && AllocationFailed(result))
                    {
                        // Keep the previous image and let the next frame retry.
                        // Poll still retires this frame against its draw fence.
                        result = VK_SUCCESS;
                    }
                    if (result == VK_ERROR_DEVICE_LOST)
                    {
                        m_device_lost.store(true, std::memory_order_release);
                    }
                    if (result < VK_SUCCESS && result != VK_ERROR_DEVICE_LOST && result != VK_ERROR_OUT_OF_DATE_KHR && result != VK_ERROR_SURFACE_LOST_KHR)
                    {
                        ZENGINE_CORE_WARN("[ZUI] Auxiliary presentation failed with VkResult {}", static_cast<int32_t>(result))
                        m_result.store(VK_ERROR_SURFACE_LOST_KHR, std::memory_order_relaxed);
                    }
                    else
                    {
                        m_result.store(result, std::memory_order_relaxed);
                    }
                    m_busy.store(false, std::memory_order_release);
                }
            }
            while (m_queue)
            {
                if (m_device_lost.load(std::memory_order_acquire))
                {
                    (void) vkQueueWaitIdle(m_queue);
                    const auto retired = m_presenter.TryShutdown(true);
                    assert(retired == VK_SUCCESS);
                    (void) retired;
                    break;
                }
                const VkResult result = m_presenter.TryShutdown();
                if (result == VK_SUCCESS)
                {
                    break;
                }
                if (result == VK_ERROR_DEVICE_LOST)
                {
                    m_device_lost.store(true, std::memory_order_release);
                }
                Pause();
            }
            m_done.store(true, std::memory_order_release);
        }

        VkResult PresentBitmap(Windows::X11Bitmap& bitmap)
        {
            while (!m_stop.load(std::memory_order_acquire))
            {
                const VkResult ready = m_draw_fence.WaitResult(1'000'000);
                if (ready == VK_TIMEOUT)
                {
                    continue;
                }
                if (ready != VK_SUCCESS)
                {
                    return ready;
                }
                const auto bytes = VkDeviceSize{m_extent.width} * m_extent.height * 4;
                if (!m_allocator->InvalidateAllocation(m_readback.Allocation, 0, bytes))
                {
                    return VK_ERROR_MEMORY_MAP_FAILED;
                }
                const auto* pixels = static_cast<const uint8_t*>(m_readback.MappedData);
                if (m_bitmap.Wayland)
                {
                    return m_bitmap.Wayland->Queue(pixels, m_extent.width, m_extent.height) ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
                }
                if (m_bitmap.MacOS)
                {
                    return m_bitmap.MacOS->Queue(pixels, m_extent.width, m_extent.height) ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
                }
                if (m_bitmap.Win32)
                {
                    return Windows::PresentWin32Bitmap(m_bitmap.Win32, pixels, m_extent.width, m_extent.height) ? VK_SUCCESS : VK_ERROR_SURFACE_LOST_KHR;
                }
                return bitmap.Present(m_bitmap.X11, pixels, m_extent.width, m_extent.height) ? VK_SUCCESS : VK_ERROR_SURFACE_LOST_KHR;
            }
            return VK_SUCCESS;
        }

        VkResult Present()
        {
            Hardwares::AuxiliaryFrame frame    = {};
            VkResult                  acquired = VK_NOT_READY;
            while (!m_stop.load(std::memory_order_acquire))
            {
                acquired = m_presenter.TryAcquire(&frame);
                if (acquired != VK_NOT_READY && !AllocationFailed(acquired))
                {
                    break;
                }
                Pause();
            }
            if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
            {
                if (AllocationFailed(acquired) && m_stop.load(std::memory_order_acquire))
                {
                    return VK_NOT_READY;
                }
                return acquired;
            }
            VkResult result    = RecordCopy(frame.ImageIndex);
            bool     submitted = false;
            if (result == VK_SUCCESS)
            {
                // A rejected copy submission leaves the acquired image and
                // producer semaphore available for retry on this worker.
                while (true)
                {
                    result = m_presenter.SubmitAndPresent(frame, m_copy.GetHandle(), &submitted, m_draw_ready.GetHandle());
                    if (submitted || !AllocationFailed(result) || m_stop.load(std::memory_order_acquire))
                    {
                        break;
                    }
                    Pause();
                }
            }
            if (!submitted && result != VK_ERROR_DEVICE_LOST)
            {
                VkResult cancelled = VK_NOT_READY;
                while (cancelled != VK_SUCCESS && cancelled != VK_ERROR_DEVICE_LOST)
                {
                    if (m_device_lost.load(std::memory_order_acquire))
                    {
                        return VK_ERROR_DEVICE_LOST;
                    }
                    cancelled = m_presenter.Cancel(frame);
                    if (cancelled != VK_SUCCESS)
                    {
                        Pause();
                    }
                }
                if (cancelled == VK_ERROR_DEVICE_LOST)
                {
                    return cancelled;
                }
            }
            if (result != VK_ERROR_DEVICE_LOST)
            {
                VkResult retired = VK_NOT_READY;
                while (retired == VK_NOT_READY || AllocationFailed(retired))
                {
                    if (m_device_lost.load(std::memory_order_acquire))
                    {
                        return VK_ERROR_DEVICE_LOST;
                    }
                    retired = m_presenter.PollFrame(frame);
                    if (retired != VK_SUCCESS)
                    {
                        Pause();
                    }
                }
                if (retired != VK_SUCCESS)
                {
                    return retired;
                }
            }
            if (AllocationFailed(result))
            {
                // Retirement consumed the rejected present's signal. The
                // swapchain can keep presenting after this dropped frame.
                return submitted ? acquired : VK_ERROR_OUT_OF_DATE_KHR;
            }
            return result == VK_SUCCESS ? acquired : result;
        }

        VkResult RecordCopy(uint32_t index)
        {
            VkResult result = m_copy.TryReset();
            if (result != VK_SUCCESS)
            {
                return result;
            }
            result = m_copy.TryBegin();
            if (result != VK_SUCCESS)
            {
                return result;
            }
            const auto           image   = m_swapchain->Image(index);
            VkImageMemoryBarrier barrier = {};
            barrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.dstAccessMask        = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.oldLayout            = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.newLayout            = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.srcQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
            barrier.dstQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
            barrier.image                = image;
            barrier.subresourceRange     = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(m_copy.GetHandle(), VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

            const auto  extent  = m_swapchain->Extent();
            VkImageCopy copy    = {};
            copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.dstSubresource = copy.srcSubresource;
            copy.extent         = {extent.width, extent.height, 1};
            m_copy.CopyImage(Color.Handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);

            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = 0;
            barrier.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            barrier.newLayout     = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            vkCmdPipelineBarrier(m_copy.GetHandle(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
            return m_copy.TryEnd();
        }

        Hardwares::AuxiliarySwapchain* m_swapchain = nullptr;
        Core::Memory::BufferView       m_readback  = {};
        VkExtent2D                     m_extent    = {};
        Windows::NativeBitmapTarget    m_bitmap    = {};
        Core::Memory::GpuAllocator*    m_allocator = nullptr;
        VkDevice                       m_device    = VK_NULL_HANDLE;
        VkQueue                        m_queue     = VK_NULL_HANDLE;
        Primitives::Fence              m_draw_fence{};
        Primitives::Semaphore          m_draw_ready{};
        Pools::CommandPool             m_pool{};
        Hardwares::CommandBuffer       m_copy{};
        Hardwares::AuxiliaryPresenter  m_presenter = {};
        std::thread                    m_worker    = {};
        std::counting_semaphore<2>     m_wake{0};
        std::atomic<VkResult>          m_result{VK_SUCCESS};
        std::atomic<bool>              m_busy{false};
        std::atomic<bool>              m_stop{false};
        std::atomic<bool>              m_done{false};
        std::atomic<bool>              m_device_lost{false};
        bool                           m_inflight = false;
    };

    AuxiliaryZUIRenderSession::IsolatedPresentation::~IsolatedPresentation() = default;

    AuxiliaryZUIRenderSession::AuxiliaryZUIRenderSession()                   = default;

    AuxiliaryZUIRenderSession::~AuxiliaryZUIRenderSession()
    {
        assert(!m_device && "Auxiliary render session must retire before destruction");
    }

    VkResult AuxiliaryZUIRenderSession::Initialize(const AuxiliaryZUIRenderSessionConfig& config)
    {
        const bool bitmap       = static_cast<bool>(config.Bitmap);
        const bool target_valid = bitmap ? config.DynamicRendering && config.BitmapExtent.width && config.BitmapExtent.height && config.BitmapFormat != VK_FORMAT_UNDEFINED : config.Swapchain && config.Swapchain->Handle();
        if (m_device || !target_valid || !config.Allocator || !config.Device || !config.Queue || !config.TextureLayout || config.QueueFamily == UINT32_MAX || !config.TextureCapacity || !config.SamplerDescriptors || (!config.DynamicRendering && !config.RenderPass))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        m_device             = config.Device;
        m_graphics_queue     = config.Queue;
        m_swapchain          = config.Swapchain;
        m_extent             = bitmap ? config.BitmapExtent : m_swapchain->Extent();
        m_framebuffer_extent = bitmap ? config.BitmapExtent : m_swapchain->FramebufferExtent();
        m_render_pass        = config.RenderPass;
        m_dynamic            = config.DynamicRendering;
        const auto fail      = [this](VkResult result) {
            const VkResult cleanup = TryShutdown();
            assert(cleanup == VK_SUCCESS);
            (void) cleanup;
            return result;
        };
        if (m_dynamic)
        {
            m_begin_rendering = reinterpret_cast<PFN_vkCmdBeginRendering>(vkGetDeviceProcAddr(m_device, "vkCmdBeginRendering"));
            m_end_rendering   = reinterpret_cast<PFN_vkCmdEndRendering>(vkGetDeviceProcAddr(m_device, "vkCmdEndRendering"));
            if (!m_begin_rendering)
            {
                m_begin_rendering = reinterpret_cast<PFN_vkCmdBeginRendering>(vkGetDeviceProcAddr(m_device, "vkCmdBeginRenderingKHR"));
            }
            if (!m_end_rendering)
            {
                m_end_rendering = reinterpret_cast<PFN_vkCmdEndRendering>(vkGetDeviceProcAddr(m_device, "vkCmdEndRenderingKHR"));
            }
            if (!m_begin_rendering || !m_end_rendering)
            {
                return fail(VK_ERROR_EXTENSION_NOT_PRESENT);
            }
        }
        VkResult result = m_command_pool.Initialize(m_device, config.QueueFamily);
        if (result != VK_SUCCESS)
        {
            return fail(result);
        }
        for (auto& commands : m_commands)
        {
            result = commands.Initialize(m_device, m_command_pool.Handle);
            if (result != VK_SUCCESS)
            {
                return fail(result);
            }
        }
        if (!m_dynamic)
        {
            const auto extent = m_swapchain->Extent();
            for (uint32_t i = 0; i < m_swapchain->ImageCount(); ++i)
            {
                const VkImageView       view        = m_swapchain->ImageView(i);
                VkFramebufferCreateInfo framebuffer = {};
                framebuffer.sType                   = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
                framebuffer.renderPass              = m_render_pass;
                framebuffer.attachmentCount         = 1;
                framebuffer.pAttachments            = &view;
                framebuffer.width                   = extent.width;
                framebuffer.height                  = extent.height;
                framebuffer.layers                  = 1;
                result                              = vkCreateFramebuffer(m_device, &framebuffer, nullptr, &m_framebuffers[i]);
                if (result != VK_SUCCESS)
                {
                    return fail(result);
                }
            }
        }
        for (auto& snapshot : m_snapshots)
        {
            result = snapshot.Initialize(m_device, config.TextureLayout, config.TextureCapacity, config.SamplerDescriptors, config.UpdateAfterBind, config.PartiallyBound);
            if (result != VK_SUCCESS)
            {
                return fail(result);
            }
        }
        if (m_dynamic && (config.PresentationQueue.Handle || config.Bitmap))
        {
            m_isolated.reset(new (std::nothrow) IsolatedPresentation{});
            result = m_isolated ? m_isolated->Initialize(config) : VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        else
        {
            result = m_renderer.Initialize(config.Allocator, m_device, config.Queue, m_swapchain, config.MaintenanceEnabled);
        }
        return result == VK_SUCCESS ? VK_SUCCESS : fail(result);
    }

    VkResult AuxiliaryZUIRenderSession::CancelFrame(Hardwares::AuxiliaryFrame frame)
    {
        if (m_isolated)
        {
            m_isolated->DiscardDraw();
            return VK_SUCCESS;
        }
        const VkResult result = m_renderer.Cancel(frame);
        if (result != VK_SUCCESS && frame.Slot < m_cancel_pending.size())
        {
            m_pending_cancel[frame.Slot] = frame;
            m_cancel_pending[frame.Slot] = true;
        }
        else if (result == VK_SUCCESS && frame.Slot < m_has_inflight.size())
        {
            m_inflight[frame.Slot]     = frame;
            m_has_inflight[frame.Slot] = true;
        }
        return result;
    }

    VkResult AuxiliaryZUIRenderSession::RetryCancellations()
    {
        for (uint32_t i = 0; i < m_cancel_pending.size(); ++i)
        {
            if (!m_cancel_pending[i])
            {
                continue;
            }
            const VkResult result = m_renderer.Cancel(m_pending_cancel[i]);
            if (result != VK_SUCCESS)
            {
                return result;
            }
            m_inflight[i]       = m_pending_cancel[i];
            m_has_inflight[i]   = true;
            m_cancel_pending[i] = false;
            m_pending_cancel[i] = {};
        }
        return VK_SUCCESS;
    }

    VkResult AuxiliaryZUIRenderSession::Poll()
    {
        if (!m_device)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        if (m_isolated)
        {
            return m_isolated->Poll();
        }
        const VkResult retry = RetryCancellations();
        if (retry != VK_SUCCESS)
        {
            return retry;
        }
        for (uint32_t i = 0; i < m_has_inflight.size(); ++i)
        {
            if (!m_has_inflight[i])
            {
                continue;
            }
            const VkResult result = m_renderer.PollFrame(m_inflight[i]);
            if (result == VK_SUCCESS)
            {
                m_has_inflight[i] = false;
                m_inflight[i]     = {};
            }
            else if (result != VK_NOT_READY)
            {
                return result;
            }
        }
        return VK_SUCCESS;
    }

    VkResult AuxiliaryZUIRenderSession::RenderNext(const AuxiliaryZUIOverlaySource& source, AuxiliaryZUIPrepareFrameFn prepare, void* context, bool* submitted)
    {
        if (submitted)
        {
            *submitted = false;
        }
        if (!submitted || !m_device || !source.Begin || !source.End || !prepare)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        VkResult result = Poll();
        if (result != VK_SUCCESS)
        {
            return result;
        }
        AuxiliaryZUIOverlayRead read = {};
        if (!source.Begin(source.Context, &read))
        {
            return VK_NOT_READY;
        }
        // Resize publishes an extent and a new overlay independently. Wait for
        // matching UI data instead of recreating a swapchain that already has
        // the requested size. WSI can resolve that request to a different size.
        if (!read.Payload || read.FramebufferWidth != m_framebuffer_extent.width || read.FramebufferHeight != m_framebuffer_extent.height)
        {
            if (!source.End(source.Context, read.Slot))
            {
                return VK_ERROR_UNKNOWN;
            }
            return read.Payload ? VK_NOT_READY : VK_ERROR_INITIALIZATION_FAILED;
        }
        const auto                extent   = m_extent;
        Hardwares::AuxiliaryFrame frame    = {.Slot = 0};
        const VkResult            acquired = m_isolated ? VK_SUCCESS : m_renderer.TryAcquire(&frame);
        if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR)
        {
            return source.End(source.Context, read.Slot) ? acquired : VK_ERROR_UNKNOWN;
        }
        AuxiliaryZUIFramePreparation preparation = {};
        result                                   = prepare(context, frame.Slot, &preparation);
        if (result != VK_SUCCESS)
        {
            const bool released = source.End(source.Context, read.Slot);
            if (result == VK_ERROR_DEVICE_LOST)
            {
                return result;
            }
            const VkResult cancelled = CancelFrame(frame);
            return !released ? VK_ERROR_UNKNOWN : cancelled != VK_SUCCESS ? cancelled : result;
        }
        auto&                 command_buffer = m_commands[frame.Slot];
        const VkCommandBuffer commands       = command_buffer.GetHandle();
        result                               = command_buffer.TryReset();
        if (result == VK_SUCCESS)
        {
            result = command_buffer.TryBegin();
        }
        bool recorded = false;
        if (result == VK_SUCCESS)
        {
            VkClearValue clear     = {};
            clear.color.float32[3] = 1.f;
            if (m_dynamic)
            {
                VkImageMemoryBarrier barrier = {};
                barrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                const bool readback          = m_isolated && m_isolated->UsesReadback();
                barrier.srcAccessMask        = readback ? VK_ACCESS_TRANSFER_READ_BIT : 0;
                barrier.dstAccessMask        = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                barrier.oldLayout            = VK_IMAGE_LAYOUT_UNDEFINED;
                barrier.newLayout            = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                barrier.srcQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
                barrier.image                = m_isolated ? m_isolated->Color.Handle : m_swapchain->Image(frame.ImageIndex);
                barrier.subresourceRange     = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                const auto previous_stage    = readback ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
                vkCmdPipelineBarrier(commands, previous_stage, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
                VkRenderingAttachmentInfo attachment = {};
                attachment.sType                     = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
                attachment.imageView                 = m_isolated ? m_isolated->Color.ViewHandle : m_swapchain->ImageView(frame.ImageIndex);
                attachment.imageLayout               = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                attachment.loadOp                    = VK_ATTACHMENT_LOAD_OP_CLEAR;
                attachment.storeOp                   = VK_ATTACHMENT_STORE_OP_STORE;
                attachment.clearValue                = clear;
                VkRenderingInfo rendering            = {};
                rendering.sType                      = VK_STRUCTURE_TYPE_RENDERING_INFO;
                rendering.renderArea.extent          = extent;
                rendering.layerCount                 = 1;
                rendering.colorAttachmentCount       = 1;
                rendering.pColorAttachments          = &attachment;
                m_begin_rendering(commands, &rendering);
            }
            else
            {
                VkRenderPassBeginInfo begin = {};
                begin.sType                 = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
                begin.renderPass            = m_render_pass;
                begin.framebuffer           = m_framebuffers[frame.ImageIndex];
                begin.renderArea.extent     = extent;
                begin.clearValueCount       = 1;
                begin.pClearValues          = &clear;
                vkCmdBeginRenderPass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
            }
            auto& snapshot = m_snapshots[frame.Slot];
            if (m_isolated)
            {
                recorded                                = false;
                result                                  = snapshot.PrepareRetained(*preparation.Resources, *read.Payload, preparation.Pins, preparation.ScratchSlots, preparation.ScratchDescriptors, preparation.Resolve, preparation.ResolveContext, preparation.MutableSampler);
                FixedArray<VkDescriptorSet, 2> sets     = {};
                AuxiliaryZUIBindings           bindings = {};
                if (result == VK_SUCCESS && !snapshot.BuildBindings(*read.Payload, preparation.Pipeline, preparation.Layout, preparation.EmptySet, sets, bindings))
                {
                    result = VK_ERROR_INITIALIZATION_FAILED;
                }
                if (result == VK_SUCCESS)
                {
                    result = m_isolated->Draw.Prepare(frame.Slot, *read.Payload, bindings);
                }
                if (result == VK_SUCCESS)
                {
                    m_isolated->Draw.Record(frame.Slot, command_buffer, extent, *read.Payload, bindings);
                    snapshot.Transfer(preparation.Release, preparation.ReleaseContext);
                    m_isolated->Release        = bindings.Release;
                    m_isolated->ReleaseContext = bindings.ReleaseContext;
                    recorded                   = true;
                }
                else
                {
                    (void) snapshot.Discard();
                }
            }
            else
            {
                result = snapshot.RecordRead(read, m_renderer, frame, command_buffer, extent, preparation, &recorded);
            }
            if (m_dynamic)
            {
                m_end_rendering(commands);
                VkImageMemoryBarrier barrier = {};
                barrier.sType                = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                barrier.srcAccessMask        = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
                barrier.oldLayout            = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                barrier.newLayout            = m_isolated ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
                barrier.srcQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
                barrier.image                = m_isolated ? m_isolated->Color.Handle : m_swapchain->Image(frame.ImageIndex);
                barrier.subresourceRange     = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                const bool readback          = m_isolated && m_isolated->UsesReadback();
                barrier.dstAccessMask        = readback ? VK_ACCESS_TRANSFER_READ_BIT : 0;
                const auto stage             = readback ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
                vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
                if (readback && recorded)
                {
                    m_isolated->RecordReadback(command_buffer);
                }
            }
            else
            {
                vkCmdEndRenderPass(commands);
            }
            const VkResult ended = command_buffer.TryEnd();
            if (result == VK_SUCCESS)
            {
                result = ended;
            }
        }
        if (!recorded && preparation.Release)
        {
            preparation.Release(preparation.ReleaseContext);
        }
        const bool released = source.End(source.Context, read.Slot);
        if (result == VK_ERROR_DEVICE_LOST)
        {
            return result;
        }
        if (!released)
        {
            result = VK_ERROR_UNKNOWN;
        }
        if (result != VK_SUCCESS || !recorded)
        {
            const VkResult cancelled = CancelFrame(frame);
            return cancelled != VK_SUCCESS ? cancelled : result != VK_SUCCESS ? result : VK_ERROR_INITIALIZATION_FAILED;
        }
        if (m_isolated)
        {
            result     = m_isolated->Submit(m_graphics_queue, commands);
            *submitted = result == VK_SUCCESS;
            if (!*submitted && result != VK_ERROR_DEVICE_LOST)
            {
                m_isolated->DiscardDraw();
            }
            return result;
        }
        result = m_renderer.SubmitAndPresent(frame, command_buffer, submitted);
        if (*submitted)
        {
            m_inflight[frame.Slot]     = frame;
            m_has_inflight[frame.Slot] = true;
        }
        if (!*submitted && result != VK_ERROR_DEVICE_LOST)
        {
            const VkResult cancelled = CancelFrame(frame);
            if (cancelled != VK_SUCCESS)
            {
                return cancelled;
            }
        }
        return result == VK_SUCCESS && acquired == VK_SUBOPTIMAL_KHR ? acquired : result;
    }

    VkResult AuxiliaryZUIRenderSession::TryShutdown(bool device_lost_and_drained)
    {
        if (!m_device)
        {
            return VK_SUCCESS;
        }
        VkResult result = device_lost_and_drained ? VK_SUCCESS : RetryCancellations();
        if (result != VK_SUCCESS)
        {
            return result;
        }
        result = m_isolated ? m_isolated->TryShutdown(device_lost_and_drained) : m_renderer.TryShutdown(device_lost_and_drained);
        if (result != VK_SUCCESS)
        {
            return result;
        }
        m_isolated.reset();
        for (auto& snapshot : m_snapshots)
        {
            result = snapshot.TryShutdown();
            if (result != VK_SUCCESS)
            {
                return result;
            }
        }
        for (auto& framebuffer : m_framebuffers)
        {
            if (framebuffer)
            {
                vkDestroyFramebuffer(m_device, framebuffer, nullptr);
                framebuffer = VK_NULL_HANDLE;
            }
        }
        for (auto& commands : m_commands)
        {
            commands.Free();
        }
        m_command_pool.Release();
        std::fill(m_inflight.begin(), m_inflight.end(), Hardwares::AuxiliaryFrame{});
        m_has_inflight = {};
        std::fill(m_pending_cancel.begin(), m_pending_cancel.end(), Hardwares::AuxiliaryFrame{});
        m_cancel_pending     = {};
        m_swapchain          = nullptr;
        m_extent             = {};
        m_framebuffer_extent = {};
        m_render_pass        = VK_NULL_HANDLE;
        m_begin_rendering    = nullptr;
        m_end_rendering      = nullptr;
        m_dynamic            = false;
        m_device             = VK_NULL_HANDLE;
        m_graphics_queue     = VK_NULL_HANDLE;
        return VK_SUCCESS;
    }

    VkExtent2D AuxiliaryZUIRenderSession::Extent() const
    {
        return m_extent;
    }
} // namespace ZEngine::Rendering::Renderers
