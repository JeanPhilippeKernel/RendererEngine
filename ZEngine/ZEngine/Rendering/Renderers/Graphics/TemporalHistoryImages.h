#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/Renderers/RenderGraph.h>

namespace ZEngine::Rendering::Renderers
{
    // Double-buffered images owned by the render thread. A successful GPU
    // submission advances the slot; a failed recording discards both images
    // because a partial graph may have changed their layouts.
    struct TemporalHistoryImages final : IRenderGraphCallbackPass
    {
        TemporalHistoryImages();
        void                                  AddToGraph(RenderGraph& graph);
        [[nodiscard]] bool                    BeginFrame(Hardwares::VulkanDevice& device, uint32_t width, uint32_t height);
        // Read recording is required even on the first frame: it transitions
        // the read slot from undefined to shader-read layout.
        [[nodiscard]] bool                    FinishRecording(Hardwares::VulkanDevice& device, bool graph_recorded, bool history_read_recorded);
        void                                  Disable() noexcept;
        // Retire images when TAA is switched off, after any pending submission.
        void                                  Discard() noexcept;
        // Only after graph submissions are idle and queued callbacks cancelled.
        void                                  AbandonAfterDeviceIdle() noexcept;
        [[nodiscard]] Textures::TextureHandle ReadColor() const noexcept;
        [[nodiscard]] Textures::TextureHandle ReadDepth() const noexcept;
        [[nodiscard]] bool                    ReadInitialized() const noexcept;
        [[nodiscard]] bool                    SubmissionPending() const noexcept
        {
            return m_pending_submission;
        }
        [[nodiscard]] bool HasHistory() const noexcept
        {
            return m_has_history;
        }
        bool Register(Hardwares::VulkanDevicePtr device, cstring name, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr inspector) override;
        void Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands) override;
        bool RequiresRenderPass() const override
        {
            return false;
        }
        void Deinitialize(Hardwares::VulkanDevicePtr device) override;

    private:
        friend struct TemporalHistoryImagesTestAccess;
        struct ReadyPass final : IRenderGraphCallbackPass
        {
            explicit ReadyPass(TemporalHistoryImages& owner) : Owner(owner) {}
            bool Register(Hardwares::VulkanDevicePtr device, cstring name, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr inspector) override;
            void Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands) override;
            bool RequiresRenderPass() const override
            {
                return false;
            }
            RGPassFlags GetPassFlags() const override
            {
                return RGPassFlags::NeverCull;
            }
            TemporalHistoryImages& Owner;
        };
        static constexpr size_t SlotCount  = 2;
        static constexpr size_t ImageCount = 2;
        static constexpr size_t ColorIndex = 0;
        static constexpr size_t DepthIndex = 1;
        using ImagePair                    = Core::Containers::FixedArray<Textures::TextureHandle, ImageCount>;
        static void                                                OnSubmitted(void* context, uint64_t ticket, Primitives::Semaphore* timeline, uint64_t value);
        static void                                                OnCancelled(void* context, uint64_t ticket);
        void                                                       Release(Hardwares::VulkanDevice& device);

        ReadyPass                                                  m_ready;
        Hardwares::VulkanDevice*                                   m_device                      = nullptr;
        Core::Containers::FixedArray<ImagePair, SlotCount>         m_images                      = {};
        Core::Containers::FixedArray<RGResourceHandle, ImageCount> m_sources                     = {};
        Core::Containers::FixedArray<RGResourceHandle, ImageCount> m_destinations                = {};
        Core::Containers::FixedArray<bool, SlotCount>              m_initialized                 = {};
        VkExtent2D                                                 m_extent                      = {};
        uint32_t                                                   m_read_slot                   = 0;
        uint64_t                                                   m_next_submission_ticket      = 1;
        uint64_t                                                   m_submission_ticket           = 0;
        bool                                                       m_enabled                     = false;
        bool                                                       m_has_history                 = false;
        bool                                                       m_copied                      = false;
        bool                                                       m_transition_recorded         = false;
        bool                                                       m_pending_submission          = false;
        bool                                                       m_discard_after_submission    = false;
        bool                                                       m_invalidate_after_submission = false;
    };
} // namespace ZEngine::Rendering::Renderers
