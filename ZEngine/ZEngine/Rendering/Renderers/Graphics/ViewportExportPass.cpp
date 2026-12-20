#include <ZEngine/Rendering/RenderResourceManager.h>
#include <ZEngine/Rendering/Renderers/Graphics/ViewportExportPass.h>
#include <ZEngine/Rendering/Renderers/RendererContracts.h>

namespace ZEngine::Rendering::Renderers
{
    ViewportExportPass::ViewportExportPass() : m_shader_read(*this) {}

    void ViewportExportPass::AddToGraph(RenderGraph& graph)
    {
        // The copy needs transfer-destination layout. A separate graph read
        // generates the subsequent transition for the auxiliary UI sampler.
        graph.AddCallbackPass("Copy Detached Viewport", this);
        graph.AddCallbackPass("Publish Detached Viewport", &m_shader_read);
    }

    bool ViewportExportPass::RequiresRenderPass() const
    {
        return false;
    }

    void ViewportExportPass::SetEnabled(bool enabled)
    {
        m_enabled.store(enabled, std::memory_order_release);
    }

    Textures::TextureHandle ViewportExportPass::GetPublishedTexture() const
    {
        // Match the bounded sequence read used for scene submission progress.
        // All fields must stay ordered with both sequence checks.
        for (uint32_t attempt = 0; attempt < 8; ++attempt)
        {
            const auto sequence = m_sequence.value.load();
            if (sequence & 1u)
            {
                continue;
            }
            const Textures::TextureHandle texture = {
                .Index      = m_index.value.load(),
                .Generation = m_generation.value.load(),
            };
            if (sequence == m_sequence.value.load())
            {
                return texture;
            }
        }
        return {};
    }

    void ViewportExportPass::Publish(Textures::TextureHandle texture)
    {
        m_sequence.value.fetch_add(1);
        m_index.value.store(texture.Index);
        m_generation.value.store(texture.Generation);
        m_sequence.value.fetch_add(1);
    }

    bool ViewportExportPass::Register(Hardwares::VulkanDevicePtr device, cstring, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr)
    {
        m_source              = {};
        m_destination         = {};
        m_copied              = false;
        m_transition_recorded = false;
        if (!m_enabled.load(std::memory_order_acquire))
        {
            if (m_texture.Valid())
            {
                Release(*device);
            }
            return false;
        }
        if (!frame.RenderWidth || !frame.RenderHeight)
        {
            return false;
        }
        if (!m_texture.Valid() || m_extent.width != frame.RenderWidth || m_extent.height != frame.RenderHeight)
        {
            const auto replacement = device->TryCreateTexture({.Width = frame.RenderWidth, .Height = frame.RenderHeight, .Format = Specifications::ImageFormat::R8G8B8A8_UNORM}, "Detached viewport color", 0, nullptr);
            if (!replacement.Valid())
            {
                return false;
            }
            Release(*device);
            m_device  = device;
            m_texture = replacement;
            m_extent  = {frame.RenderWidth, frame.RenderHeight};
        }

        m_source = builder->ReadTextureForTransfer(RendererResourceName::FrameColorRenderTargetName);
        if (!m_source.Valid())
        {
            return false;
        }
        // All auxiliary submissions use this same graphics queue. The imported
        // sampled layout orders previous fragment reads before this frame's copy.
        m_destination = builder->WriteImportedTextureForTransfer("Detached Viewport Color", m_texture, m_shader_readable ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED);
        return m_destination.Valid();
    }

    void ViewportExportPass::Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr, RenderPasses::RenderPass*, Buffers::FramebufferVNext*, Hardwares::CommandBufferPtr commands)
    {
        const auto* source      = device->GlobalTextures.Access(inspector->GetTextureHandle(m_source));
        const auto* destination = device->GlobalTextures.Access(m_texture);
        if (!source || !destination || source->Width != m_extent.width || source->Height != m_extent.height)
        {
            return;
        }
        auto* source_image      = device->ImageBufferManager.Access(source->BufferHandle);
        auto* destination_image = device->ImageBufferManager.Access(destination->BufferHandle);
        if (!source_image || !destination_image)
        {
            return;
        }
        const VkImageCopy copy = {
            .srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
            .extent         = {m_extent.width, m_extent.height, 1},
        };
        commands->CopyImage(source_image->GetHandle(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination_image->GetHandle(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);
        m_copied = true;
    }

    ViewportExportPass::ShaderReadPass::ShaderReadPass(ViewportExportPass& owner) : m_owner(owner) {}

    bool ViewportExportPass::ShaderReadPass::RequiresRenderPass() const
    {
        return false;
    }

    RGPassFlags ViewportExportPass::ShaderReadPass::GetPassFlags() const
    {
        return RGPassFlags::NeverCull;
    }

    bool ViewportExportPass::ShaderReadPass::Register(Hardwares::VulkanDevicePtr, cstring, const RenderGraphFrameContext&, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr)
    {
        return m_owner.m_destination.Valid() && builder->ReadTexture(m_owner.m_destination).Valid();
    }

    void ViewportExportPass::ShaderReadPass::Execute(Hardwares::VulkanDevicePtr, RenderGraphResourceInspectorPtr, Scenes::SceneDataPtr, RenderPasses::RenderPass*, Buffers::FramebufferVNext*, Hardwares::CommandBufferPtr)
    {
        m_owner.m_transition_recorded = true;
    }

    void ViewportExportPass::FinishRecording(Hardwares::VulkanDevice& device, bool graph_recorded)
    {
        if (graph_recorded && m_transition_recorded && m_copied)
        {
            device.SwapchainPtr->EnqueueRenderWorkSubmittedCallback(&OnSubmitted, this, &OnCancelled);
        }
        else if (m_destination.Valid())
        {
            // A rejected graph may have submitted an earlier batch. Do not
            // reuse this generation with an assumed final layout.
            Release(device);
        }
    }

    void ViewportExportPass::OnSubmitted(void* context, Primitives::Semaphore*, uint64_t)
    {
        auto& output = *static_cast<ViewportExportPass*>(context);
        if (!output.m_shader_readable)
        {
            auto* resources = static_cast<RenderResourceManager*>(output.m_device->RRM);
            if (resources && resources->PublishGraphTextureForGraphicsSampling(output.m_texture))
            {
                output.m_shader_readable = true;
                output.Publish(output.m_texture);
            }
            else
            {
                output.Release(*output.m_device);
            }
        }
    }

    void ViewportExportPass::OnCancelled(void* context)
    {
        auto& output = *static_cast<ViewportExportPass*>(context);
        output.Release(*output.m_device);
    }

    void ViewportExportPass::Release(Hardwares::VulkanDevice& device)
    {
        if (m_texture.Valid())
        {
            Publish({});
            device.DestroyTexture(m_texture);
        }
        m_texture         = {};
        m_extent          = {};
        m_shader_readable = false;
    }

    void ViewportExportPass::Deinitialize(Hardwares::VulkanDevicePtr device)
    {
        Release(*device);
        m_device = nullptr;
    }
} // namespace ZEngine::Rendering::Renderers
