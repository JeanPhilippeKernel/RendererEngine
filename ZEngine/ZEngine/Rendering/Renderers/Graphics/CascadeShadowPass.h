#pragma once
#include <ZEngine/Rendering/Renderers/Base/RenderPass.h>
#include <ZEngine/Rendering/Renderers/RenderGraph.h>
#include <ZEngine/Rendering/Shadows/CascadeShadowData.h>

namespace ZEngine::Rendering::Renderers
{
    struct CascadeShadowPass final : IRenderGraphCallbackPass
    {
        explicit CascadeShadowPass(uint32_t index) : m_index(index) {}
        void SetData(const Shadows::CascadeShadowData* data)
        {
            m_data = data;
        }
        bool Register(Hardwares::VulkanDevicePtr device, cstring name, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr inspector) override;
        bool TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator* arena, Specifications::GraphicsPipelineDesc* output) const override;
        void Prepare(Hardwares::VulkanDevicePtr device, Scenes::SceneDataPtr scene, RenderGraphResourceInspectorPtr inspector, RenderPasses::RenderPass* pass) override;
        void Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands) override;
        bool RecordDraw(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands) override;
        bool SupportsSecondaryRecording() const override
        {
            return true;
        }

    private:
        const Shadows::CascadeShadowData* m_data  = nullptr;
        uint32_t                          m_index = 0;
    };
} // namespace ZEngine::Rendering::Renderers
