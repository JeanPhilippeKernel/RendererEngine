#pragma once
#include <ZEngine/Rendering/EnvironmentLighting.h>
#include <ZEngine/Rendering/Renderers/Base/RenderPass.h>
#include <ZEngine/Rendering/Renderers/RenderGraph.h>
#include <ZEngine/Rendering/SceneViewMode.h>
#include <ZEngine/Rendering/Scenes/RenderScene.h>
#include <ZEngine/Rendering/Shadows/CascadeShadowData.h>

namespace ZEngine::Rendering::Renderers
{
    struct LightingPass : public IRenderGraphCallbackPass
    {
        void SetShadowData(const Shadows::CascadeShadowData* data) noexcept
        {
            m_shadow_data = data;
        }
        void SetViewMode(SceneViewMode mode)
        {
            m_view_mode = mode;
        }
        /// @brief Selects the immutable environment resources and presentation state for this frame.
        void         SetEnvironmentLighting(const EnvironmentLightingResources& lighting, const Rendering::Scenes::SkyConfig& config);
        bool         Register(Hardwares::VulkanDevicePtr const device, cstring name, const RenderGraphFrameContext& frame_context, RenderGraphResourceBuilderPtr const res_builder, RenderGraphResourceInspectorPtr res_inspector) override;
        /// @brief Builds the static PSO recipe for deferred lighting.
        bool         TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator* arena, Specifications::GraphicsPipelineDesc* out) const override;
        void         Prepare(Hardwares::VulkanDevicePtr const device, Rendering::Scenes::SceneDataPtr const scene, RenderGraphResourceInspectorPtr res_inspector, RenderPasses::RenderPass* const pass) override;
        virtual void Execute(Hardwares::VulkanDevicePtr const device, RenderGraphResourceInspectorPtr res_inspector, Rendering::Scenes::SceneDataPtr const scene, RenderPasses::RenderPass* const pass, Buffers::FramebufferVNext* const framebuffer, Hardwares::CommandBufferPtr const command_buffer) override;
        bool         RecordDraw(Hardwares::VulkanDevicePtr const device, RenderGraphResourceInspectorPtr res_inspector, Rendering::Scenes::SceneDataPtr const scene, RenderPasses::RenderPass* const pass, Buffers::FramebufferVNext* const framebuffer, Hardwares::CommandBufferPtr const command_buffer) override;
        bool         SupportsSecondaryRecording() const override
        {
            return true;
        }

    protected:
        [[nodiscard]] cstring             ShadowInput(uint32_t index) const noexcept;
        const Shadows::CascadeShadowData* m_shadow_data          = nullptr;
        EnvironmentLightingResources      m_environment_lighting = {};
        Rendering::Scenes::SkyConfig      m_sky_config           = {};
        SceneViewMode                     m_view_mode            = SceneViewMode::Lit;
    };
} // namespace ZEngine::Rendering::Renderers
