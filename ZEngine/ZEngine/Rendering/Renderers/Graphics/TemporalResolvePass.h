#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/Renderers/Base/RenderPass.h>
#include <ZEngine/Rendering/Renderers/RenderGraph.h>
#include <ZEngine/Rendering/TemporalJitter.h>
#include <atomic>

namespace ZEngine::Rendering::Renderers
{
    // Accumulates HDR color using reprojected history and writes the current
    // full-precision depth for the next accepted frame.
    struct TemporalResolvePass final : IRenderGraphCallbackPass
    {
        // depth_tolerance is relative to view-space depth; the shader also
        // applies a minimum absolute tolerance of 0.001 view-space units.
        void SetInputs(Textures::TextureHandle history_color, Textures::TextureHandle history_depth, bool history_initialized, bool history_valid, bool composited, float history_weight, float depth_tolerance, TemporalJitter jitter_delta, TemporalJitter current_jitter, Core::Maths::Vec4f depth_projection) noexcept;
        void SetComposited(bool composited) noexcept
        {
            m_composited = composited;
        }
        void SetEnabled(bool enabled) noexcept
        {
            m_enabled = enabled;
            if (!enabled)
            {
                m_recorded.store(false, std::memory_order_relaxed);
            }
        }
        [[nodiscard]] bool Registered() const noexcept
        {
            return m_registered;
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
        friend struct TemporalResolvePassTestAccess;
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
        TemporalJitter                                             m_jitter_delta        = {};
        TemporalJitter                                             m_current_jitter      = {};
        Core::Containers::FixedArray<float, 4>                     m_depth_projection    = {};
        bool                                                       m_history_valid       = false;
        bool                                                       m_history_initialized = false;
        bool                                                       m_composited          = false;
        bool                                                       m_enabled             = false;
        bool                                                       m_registered          = false;
        std::atomic<bool>                                          m_recorded            = false;
    };
} // namespace ZEngine::Rendering::Renderers
