#pragma once
#include <ZEngine/Rendering/Renderers/Graphics/GbufferPass.h>

namespace ZEngine::Rendering::Renderers
{
    // Produces per-pixel current-to-previous motion for opaque and masked draws.
    struct TemporalMotionPass final : GbufferPass
    {
        void SetPreviousViewProjection(const Core::Maths::Mat4f& matrix) noexcept
        {
            m_previous_view_projection = matrix;
        }
        void SetEnabled(bool enabled) noexcept
        {
            m_enabled = enabled;
        }

        bool Register(Hardwares::VulkanDevicePtr device, cstring name, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr inspector) override;
        bool TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator* arena, Specifications::GraphicsPipelineDesc* output) const override;
        bool RecordDraw(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands) override;

    private:
        Core::Maths::Mat4f m_previous_view_projection = {};
        bool               m_enabled                  = false;
    };
} // namespace ZEngine::Rendering::Renderers
