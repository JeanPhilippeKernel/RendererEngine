#pragma once
#include <ZEngine/Rendering/Renderers/RenderGraph.h>
#include <atomic>

namespace ZEngine::Rendering::Renderers
{
    // Copies an exact scene-color version while it is still live in the graph.
    // The independently allocated destination stays available to auxiliary
    // windows between scene frames, including while the main surface is paused.
    struct ViewportExportPass final : IRenderGraphCallbackPass
    {
        ViewportExportPass();

        void                                  AddToGraph(RenderGraph& graph);
        void                                  SetEnabled(bool enabled);
        [[nodiscard]] Textures::TextureHandle GetPublishedTexture() const;
        void                                  FinishRecording(Hardwares::VulkanDevice& device, bool graph_recorded);

        bool                                  Register(Hardwares::VulkanDevicePtr device, cstring name, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr inspector) override;
        void                                  Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands) override;
        bool                                  RequiresRenderPass() const override;
        void                                  Deinitialize(Hardwares::VulkanDevicePtr device) override;

    private:
        struct ShaderReadPass final : IRenderGraphCallbackPass
        {
            explicit ShaderReadPass(ViewportExportPass& owner);

            bool        Register(Hardwares::VulkanDevicePtr device, cstring name, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr inspector) override;
            void        Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands) override;
            bool        RequiresRenderPass() const override;
            RGPassFlags GetPassFlags() const override;

        private:
            ViewportExportPass& m_owner;
        };

        ShaderReadPass           m_shader_read;

        static void              OnSubmitted(void* context, Primitives::Semaphore* timeline, uint64_t value);
        static void              OnCancelled(void* context);
        void                     Publish(Textures::TextureHandle texture);
        void                     Release(Hardwares::VulkanDevice& device);

        std::atomic<bool>        m_enabled             = false;
        PaddedAtomic<uint64_t>   m_sequence            = {};
        PaddedAtomic<uint64_t>   m_index               = {.value = UINT64_MAX};
        PaddedAtomic<uint64_t>   m_generation          = {};
        Hardwares::VulkanDevice* m_device              = nullptr;
        Textures::TextureHandle  m_texture             = {};
        RGResourceHandle         m_source              = {};
        RGResourceHandle         m_destination         = {};
        VkExtent2D               m_extent              = {};
        bool                     m_copied              = false;
        bool                     m_transition_recorded = false;
        bool                     m_shader_readable     = false;
    };
} // namespace ZEngine::Rendering::Renderers
