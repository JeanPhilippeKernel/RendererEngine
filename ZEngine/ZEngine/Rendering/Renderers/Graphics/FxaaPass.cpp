#include <ZEngine/Rendering/Renderers/Graphics/FxaaPass.h>
#include <ZEngine/Rendering/Renderers/Graphics/TemporalResolvePass.h>
#include <ZEngine/Rendering/Renderers/RendererContracts.h>

using namespace ZEngine::Rendering::Specifications;

namespace ZEngine::Rendering::Renderers
{
    void FxaaPass::CancelPendingCapture()
    {
        if (m_capture.Context && m_capture.Cancelled)
        {
            m_capture.Cancelled(m_capture.Context);
        }
        m_capture = {};
    }

    bool FxaaPass::Register(Hardwares::VulkanDevicePtr const device, cstring /*name*/, const RenderGraphFrameContext& frame_context, RenderGraphResourceBuilderPtr const res_builder, RenderGraphResourceInspectorPtr /*res_inspector*/)
    {
        if (!m_enabled || !device || !res_builder)
        {
            return false;
        }

        const uint32_t width  = frame_context.RenderWidth != 0 ? frame_context.RenderWidth : device->SwapchainPtr->SwapchainImageWidth;
        const uint32_t height = frame_context.RenderHeight != 0 ? frame_context.RenderHeight : device->SwapchainPtr->SwapchainImageHeight;
        if (width == 0 || height == 0)
        {
            return false;
        }

        res_builder->ReadTexture(RendererResourceName::FrameToneMappedRenderTargetName, "InputColor");
        const auto target = DescribeSceneTarget(SceneRenderTarget::Color, width, height);
        const auto output = res_builder->WriteColorAttachment(target.Name, target.Spec);
        if (m_capture.Context)
        {
            const RGImageReadbackRegion region = {
                .Subresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = 0, .baseArrayLayer = 0, .layerCount = 1},
                  .Offset = {0, 0, 0},
                  .Extent = {width, height, 1}
            };
            const auto capture = res_builder->DeclareImageReadback("SceneColorCapture", output, region, m_capture.Complete, m_capture.Context, VkDeviceSize(width) * height * 4, m_capture.Cancelled, true);
            if (!capture.Valid() && m_capture.Cancelled)
            {
                m_capture.Cancelled(m_capture.Context);
            }
            m_capture = {};
        }
        return true;
    }

    bool FxaaPass::TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator* /*arena*/, Specifications::GraphicsPipelineDesc* out) const
    {
        if (!out)
        {
            return false;
        }
        GraphicsPipelineDesc description          = {};
        description.DebugName                     = "FXAA-Pipeline";
        description.EnableDepthTest               = false;
        description.EnableBlending                = false;
        description.ShaderSpecificationValue.Name = "fxaa";
        *out                                      = std::move(description);
        return true;
    }

    void FxaaPass::Prepare(Hardwares::VulkanDevicePtr const device, Rendering::Scenes::SceneDataPtr const /*scene*/, RenderGraphResourceInspectorPtr res_inspector, RenderPasses::RenderPass* const pass)
    {
        if (!device || !res_inspector || !pass)
        {
            return;
        }

        const Textures::TextureHandle scene_color = res_inspector->GetRenderTarget(RendererResourceName::FrameToneMappedRenderTargetName);
        if (!scene_color.Valid())
        {
            return;
        }

        auto* const graphic_pass = static_cast<RenderPasses::GraphicPass*>(pass);
        graphic_pass->SetTexture("InputColor", scene_color);
        graphic_pass->SetSampler("LinearClampToEdgeSampler", device->GlobalLinearClampToEdgeSamplerImageInfo);
    }

    void FxaaPass::Execute(Hardwares::VulkanDevicePtr const device, RenderGraphResourceInspectorPtr res_inspector, Rendering::Scenes::SceneDataPtr const scene, RenderPasses::RenderPass* const pass, Buffers::FramebufferVNext* const framebuffer, Hardwares::CommandBufferPtr const command_buffer)
    {
        if (!pass || !command_buffer || !framebuffer || framebuffer->Handle == VK_NULL_HANDLE)
        {
            return;
        }

        auto* const graphic_pass = static_cast<RenderPasses::GraphicPass*>(pass);
        if (!command_buffer->BeginRenderPass(graphic_pass, framebuffer->Handle, false))
        {
            return;
        }
        RecordDraw(device, res_inspector, scene, pass, framebuffer, command_buffer);
        command_buffer->EndRenderPass();
    }

    float FxaaPass::SharpnessForFrame() const noexcept
    {
        // This pass records on the primary after the temporal resolve's
        // dependency, including when the resolve itself used the primary.
        return m_settings.AntiAliasingMode == AntiAliasing::Taa && m_temporal_resolve && m_temporal_resolve->Recorded() ? m_settings.Taa.Sharpness : 0.f;
    }

    bool FxaaPass::RecordDraw(Hardwares::VulkanDevicePtr const device, RenderGraphResourceInspectorPtr /*res_inspector*/, Rendering::Scenes::SceneDataPtr const /*scene*/, RenderPasses::RenderPass* const pass, Buffers::FramebufferVNext* const /*framebuffer*/, Hardwares::CommandBufferPtr const command_buffer)
    {
        auto* const graphic_pass = static_cast<RenderPasses::GraphicPass*>(pass);
        command_buffer->SetViewport(graphic_pass->GetRenderAreaWidth(), graphic_pass->GetRenderAreaHeight());
        command_buffer->SetScissor(graphic_pass->GetRenderAreaWidth(), graphic_pass->GetRenderAreaHeight());
        command_buffer->BindPipeline(graphic_pass->Pipeline);
        command_buffer->BindDescriptorSets(device->SwapchainPtr->CurrentFrame->Index);
        struct PushConstants
        {
            uint32_t Enabled;
            float    EdgeThreshold;
            float    MinimumEdgeThreshold;
            uint32_t Quality;
            float    Sharpness;
        };
        const PushConstants constants = {m_settings.AntiAliasingMode == AntiAliasing::Fxaa ? 1u : 0u, m_settings.Fxaa.EdgeThreshold, m_settings.Fxaa.MinimumEdgeThreshold, static_cast<uint32_t>(m_settings.Fxaa.Quality), SharpnessForFrame()};
        command_buffer->PushConstants(VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
        constexpr uint32_t FullscreenTriangleVertices = 3;
        command_buffer->Draw(FullscreenTriangleVertices, 1, 0, 0);
        return true;
    }
} // namespace ZEngine::Rendering::Renderers
