#include <ZEngine/Rendering/Renderers/Graphics/TemporalHistoryImages.h>
#include <ZEngine/Rendering/Renderers/RendererContracts.h>
#include <limits>

namespace ZEngine::Rendering::Renderers
{
    TemporalHistoryImages::TemporalHistoryImages() : m_ready(*this) {}

    void TemporalHistoryImages::AddToGraph(RenderGraph& graph)
    {
        graph.AddCallbackPass("Copy Temporal History", this);
        graph.AddCallbackPass("Prepare Temporal History", &m_ready);
    }

    bool TemporalHistoryImages::BeginFrame(Hardwares::VulkanDevice& device, uint32_t width, uint32_t height)
    {
        if (!width || !height || m_pending_submission || (m_device && m_device != &device))
        {
            Disable();
            return false;
        }
        if (!m_images[0][ColorIndex].Valid() || m_extent.width != width || m_extent.height != height)
        {
            constexpr uint32_t                                 HistoryBytesPerPixel = 8;
            Core::Containers::FixedArray<ImagePair, SlotCount> replacement          = {};
            for (auto& slot : replacement)
            {
                slot[ColorIndex] = device.TryCreateTexture({.Width = width, .Height = height, .BytePerPixel = HistoryBytesPerPixel, .Format = Specifications::ImageFormat::R16G16B16A16_SFLOAT}, "Temporal history color", 0, nullptr);
                slot[DepthIndex] = device.TryCreateTexture({.Width = width, .Height = height, .BytePerPixel = HistoryBytesPerPixel, .Format = Specifications::ImageFormat::R32G32_SFLOAT}, "Temporal history depth", 0, nullptr);
                if (!slot[ColorIndex].Valid() || !slot[DepthIndex].Valid())
                {
                    for (const auto& allocated : replacement)
                    {
                        for (const auto handle : allocated)
                        {
                            if (handle.Valid())
                            {
                                device.DestroyTexture(handle);
                            }
                        }
                    }
                    Disable();
                    return false;
                }
            }
            Release(device);
            m_images = replacement;
            m_extent = {width, height};
        }
        m_device  = &device;
        m_enabled = true;
        return true;
    }

    void TemporalHistoryImages::Disable() noexcept
    {
        m_enabled     = false;
        m_has_history = false;
        if (m_pending_submission)
        {
            m_invalidate_after_submission = true;
        }
    }

    void TemporalHistoryImages::Discard() noexcept
    {
        Disable();
        if (m_pending_submission)
        {
            m_discard_after_submission = true;
        }
        else if (m_device && m_images[0][ColorIndex].Valid())
        {
            Release(*m_device);
        }
    }

    void TemporalHistoryImages::AbandonAfterDeviceIdle() noexcept
    {
        m_pending_submission = false;
        m_submission_ticket  = 0;
        Disable();
        if (m_device)
        {
            Release(*m_device);
        }
    }

    Textures::TextureHandle TemporalHistoryImages::ReadColor() const noexcept
    {
        return m_images[m_read_slot][ColorIndex];
    }

    Textures::TextureHandle TemporalHistoryImages::ReadDepth() const noexcept
    {
        return m_images[m_read_slot][DepthIndex];
    }

    bool TemporalHistoryImages::ReadInitialized() const noexcept
    {
        return m_initialized[m_read_slot];
    }

    bool TemporalHistoryImages::Register(Hardwares::VulkanDevicePtr device, cstring, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr)
    {
        m_sources             = {};
        m_destinations        = {};
        m_copied              = false;
        m_transition_recorded = false;
        if (!m_enabled || !device || device != m_device || !builder || m_pending_submission || frame.RenderWidth != m_extent.width || frame.RenderHeight != m_extent.height)
        {
            return false;
        }
        const uint32_t write_slot  = 1u - m_read_slot;
        const auto     layout      = m_initialized[write_slot] ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        m_sources[ColorIndex]      = builder->ReadTextureForTransfer(RendererResourceName::FrameTemporalColorName);
        m_sources[DepthIndex]      = builder->ReadTextureForTransfer(RendererResourceName::FrameTemporalDepthName);
        m_destinations[ColorIndex] = builder->WriteImportedTextureForTransfer("Temporal History Color Destination", m_images[write_slot][ColorIndex], layout);
        m_destinations[DepthIndex] = builder->WriteImportedTextureForTransfer("Temporal History Depth Destination", m_images[write_slot][DepthIndex], layout);
        for (size_t index = 0; index < ImageCount; ++index)
        {
            if (!m_sources[index].Valid() || !m_destinations[index].Valid())
            {
                m_destinations = {};
                return false;
            }
        }
        return true;
    }

    void TemporalHistoryImages::Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr, RenderPasses::RenderPass*, Buffers::FramebufferVNext*, Hardwares::CommandBufferPtr commands)
    {
        if (!device || !inspector || !commands)
        {
            return;
        }
        const uint32_t                                    write_slot   = 1u - m_read_slot;
        Core::Containers::FixedArray<VkImage, ImageCount> sources      = {};
        Core::Containers::FixedArray<VkImage, ImageCount> destinations = {};
        for (size_t index = 0; index < ImageCount; ++index)
        {
            const auto* source      = device->GlobalTextures.Access(inspector->GetTextureHandle(m_sources[index]));
            const auto* destination = device->GlobalTextures.Access(m_images[write_slot][index]);
            if (!source || !destination || source->Width != m_extent.width || source->Height != m_extent.height || destination->Width != m_extent.width || destination->Height != m_extent.height || source->Specification.Format != destination->Specification.Format)
            {
                return;
            }
            const auto* source_image      = device->ImageBufferManager.Access(source->BufferHandle);
            const auto* destination_image = device->ImageBufferManager.Access(destination->BufferHandle);
            if (!source_image || !destination_image || source_image->GetHandle() == VK_NULL_HANDLE || destination_image->GetHandle() == VK_NULL_HANDLE)
            {
                return;
            }
            sources[index]      = source_image->GetHandle();
            destinations[index] = destination_image->GetHandle();
        }
        const VkImageCopy copy = {
            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .extent         = {m_extent.width, m_extent.height, 1},
        };
        for (size_t index = 0; index < ImageCount; ++index)
        {
            commands->CopyImage(sources[index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destinations[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);
        }
        m_copied = true;
    }

    bool TemporalHistoryImages::ReadyPass::Register(Hardwares::VulkanDevicePtr, cstring, const RenderGraphFrameContext&, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr)
    {
        return builder && Owner.m_destinations[ColorIndex].Valid() && Owner.m_destinations[DepthIndex].Valid() && builder->ReadTexture(Owner.m_destinations[ColorIndex]).Valid() && builder->ReadTexture(Owner.m_destinations[DepthIndex]).Valid();
    }

    void TemporalHistoryImages::ReadyPass::Execute(Hardwares::VulkanDevicePtr, RenderGraphResourceInspectorPtr, Scenes::SceneDataPtr, RenderPasses::RenderPass*, Buffers::FramebufferVNext*, Hardwares::CommandBufferPtr)
    {
        Owner.m_transition_recorded = true;
    }

    bool TemporalHistoryImages::FinishRecording(Hardwares::VulkanDevice& device, bool graph_recorded, bool history_read_recorded)
    {
        if (!m_enabled || m_pending_submission || m_device != &device)
        {
            return false;
        }
        const bool complete = graph_recorded && history_read_recorded && m_copied && m_transition_recorded;
        if (device.SwapchainPtr && m_next_submission_ticket != std::numeric_limits<uint64_t>::max())
        {
            m_pending_submission       = true;
            m_discard_after_submission = !complete;
            m_submission_ticket        = m_next_submission_ticket++;
            device.SwapchainPtr->EnqueueRenderWorkSubmittedTicketCallback(&OnSubmitted, this, m_submission_ticket, &OnCancelled);
            return complete;
        }
        // Without a submission callback, keep the images until an explicit
        // idle recovery or shutdown; recorded graph work may still reference them.
        m_enabled                  = false;
        m_has_history              = false;
        m_pending_submission       = true; // Forces idle recovery even without a callback.
        m_discard_after_submission = true;
        return false;
    }

    void TemporalHistoryImages::OnSubmitted(void* context, uint64_t ticket, Primitives::Semaphore*, uint64_t)
    {
        auto& owner = *static_cast<TemporalHistoryImages*>(context);
        if (!owner.m_pending_submission || !ticket || ticket != owner.m_submission_ticket)
        {
            return;
        }
        owner.m_initialized[owner.m_read_slot] = true;
        owner.m_read_slot                      = 1u - owner.m_read_slot;
        owner.m_initialized[owner.m_read_slot] = true;
        owner.m_has_history                    = !owner.m_discard_after_submission && !owner.m_invalidate_after_submission;
        owner.m_pending_submission             = false;
        owner.m_submission_ticket              = 0;
        if (owner.m_discard_after_submission && owner.m_device)
        {
            owner.Release(*owner.m_device);
        }
        owner.m_discard_after_submission    = false;
        owner.m_invalidate_after_submission = false;
    }

    void TemporalHistoryImages::OnCancelled(void* context, uint64_t ticket)
    {
        auto& owner = *static_cast<TemporalHistoryImages*>(context);
        if (!owner.m_pending_submission || !ticket || ticket != owner.m_submission_ticket)
        {
            return;
        }
        owner.m_pending_submission = false;
        owner.m_submission_ticket  = 0;
        if (owner.m_device)
        {
            owner.Release(*owner.m_device);
        }
    }

    void TemporalHistoryImages::Release(Hardwares::VulkanDevice& device)
    {
        for (auto& slot : m_images)
        {
            for (auto& handle : slot)
            {
                if (handle.Valid())
                {
                    device.DestroyTexture(handle);
                    handle = {};
                }
            }
        }
        m_initialized                 = {};
        m_extent                      = {};
        m_read_slot                   = 0;
        m_has_history                 = false;
        m_enabled                     = false;
        m_copied                      = false;
        m_transition_recorded         = false;
        m_discard_after_submission    = false;
        m_invalidate_after_submission = false;
    }

    void TemporalHistoryImages::Deinitialize(Hardwares::VulkanDevicePtr device)
    {
        if (device)
        {
            Release(*device);
        }
        m_device = nullptr;
    }
} // namespace ZEngine::Rendering::Renderers
