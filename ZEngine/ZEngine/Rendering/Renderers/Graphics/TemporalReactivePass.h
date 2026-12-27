#pragma once
#include <ZEngine/Rendering/Renderers/Graphics/GbufferPass.h>

namespace ZEngine::Rendering::Renderers
{
    // Marks visible blended fragments so temporal resolve rejects their history.
    struct TemporalReactivePass final : GbufferPass
    {
        void SetEnabled(bool enabled) noexcept
        {
            m_enabled = enabled;
        }
        bool Register(Hardwares::VulkanDevicePtr device, cstring name, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr inspector) override;
        bool TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator* arena, Specifications::GraphicsPipelineDesc* output) const override;
        bool RecordDraw(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands) override;

    private:
        bool m_enabled = false;
    };
} // namespace ZEngine::Rendering::Renderers
