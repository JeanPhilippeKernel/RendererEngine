#pragma once
#include <ZEngine/Rendering/Renderers/Base/RenderPass.h>
#include <ZEngine/Rendering/Renderers/RenderGraph.h>
#include <ZEngine/Rendering/SceneViewMode.h>

namespace ZEngine::Rendering::Renderers
{
    /// @brief Converts the graph's linear HDR scene colour into the editor's display texture.
    struct ToneMappingPass final : public IRenderGraphCallbackPass
    {
        struct CaptureRequest
        {
            RGReadbackFn       Complete  = nullptr;
            RGReadbackCancelFn Cancelled = nullptr;
            void*              Context   = nullptr;
        };
        void RequestCapture(const CaptureRequest& request)
        {
            m_capture = request;
        }
        void CancelPendingCapture();
        /// @brief Uses atmosphere-composited HDR color when that per-view path is active.
        void SetUseCompositedSceneColor(bool enabled);
        void SetViewMode(SceneViewMode mode)
        {
            m_view_mode = mode;
        }
        bool Register(Hardwares::VulkanDevicePtr const device, cstring name, const RenderGraphFrameContext& frame_context, RenderGraphResourceBuilderPtr const res_builder, RenderGraphResourceInspectorPtr res_inspector) override;
        bool TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator* arena, Specifications::GraphicsPipelineDesc* out) const override;
        void Prepare(Hardwares::VulkanDevicePtr const device, Rendering::Scenes::SceneDataPtr const scene, RenderGraphResourceInspectorPtr res_inspector, RenderPasses::RenderPass* const pass) override;
        void Execute(Hardwares::VulkanDevicePtr const device, RenderGraphResourceInspectorPtr res_inspector, Rendering::Scenes::SceneDataPtr const scene, RenderPasses::RenderPass* const pass, Buffers::FramebufferVNext* const framebuffer, Hardwares::CommandBufferPtr const command_buffer) override;
        bool RecordDraw(Hardwares::VulkanDevicePtr const device, RenderGraphResourceInspectorPtr res_inspector, Rendering::Scenes::SceneDataPtr const scene, RenderPasses::RenderPass* const pass, Buffers::FramebufferVNext* const framebuffer, Hardwares::CommandBufferPtr const command_buffer) override;
        bool SupportsSecondaryRecording() const override
        {
            return true;
        }

    private:
        bool           m_use_composited_scene_color = false;
        SceneViewMode  m_view_mode                  = SceneViewMode::Lit;
        CaptureRequest m_capture                    = {};
    };
} // namespace ZEngine::Rendering::Renderers
