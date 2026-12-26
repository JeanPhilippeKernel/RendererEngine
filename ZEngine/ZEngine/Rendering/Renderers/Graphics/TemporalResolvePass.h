#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/Renderers/Base/RenderPass.h>
#include <ZEngine/Rendering/Renderers/RenderGraph.h>
#include <atomic>

namespace ZEngine::Rendering::Renderers
{
    // Accumulates HDR color using reprojected history and writes the current
    // full-precision depth for the next accepted frame.
    struct TemporalResolvePass final : IRenderGraphCallbackPass
    {
        void SetInputs(Textures::TextureHandle history_color, Textures::TextureHandle history_depth, bool history_initialized, bool history_valid, bool composited, float history_weight, float depth_tolerance) noexcept;
        void SetEnabled(bool enabled) noexcept
        {
            m_enabled = enabled;
        }
        [[nodiscard]] bool Recorded() const noexcept
        {
            return m_recorded.load(std::memory_order_acquire);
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
        Textures::TextureHandle m_history_color = {};
        Textures::TextureHandle m_history_depth = {};
        enum InputIndex : size_t
        {
            CurrentColorIndex,
            CurrentDepthIndex,
            MotionIndex,
            ReactiveIndex,
            HistoryColorIndex,
            HistoryDepthIndex,
            InputCount,
        };
        Core::Containers::FixedArray<RGResourceHandle, InputCount> m_inputs              = {};
        float                                                      m_history_weight      = 0.f;
        float                                                      m_depth_tolerance     = 0.f;
        bool                                                       m_history_valid       = false;
        bool                                                       m_history_initialized = false;
        bool                                                       m_composited          = false;
        bool                                                       m_enabled             = false;
        std::atomic<bool>                                          m_recorded            = false;
    };
} // namespace ZEngine::Rendering::Renderers
