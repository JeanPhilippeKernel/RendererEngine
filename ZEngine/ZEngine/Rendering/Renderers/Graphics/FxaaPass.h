#pragma once
#include <ZEngine/Rendering/RendererSettings.h>
#include <ZEngine/Rendering/Renderers/Base/RenderPass.h>
#include <ZEngine/Rendering/Renderers/RenderGraph.h>

namespace ZEngine::Rendering::Renderers
{
    /// @brief Smooths tone-mapped scene edges before editor overlays.
    struct FxaaPass final : public IRenderGraphCallbackPass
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
        void SetSettings(const RendererSettings& settings)
        {
            m_settings = ValidRendererSettings(settings) ? settings : RendererSettings{};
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
        CaptureRequest   m_capture  = {};
        RendererSettings m_settings = {};
    };
} // namespace ZEngine::Rendering::Renderers
