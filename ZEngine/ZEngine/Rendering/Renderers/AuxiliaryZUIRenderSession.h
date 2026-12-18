#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <ZEngine/Rendering/Renderers/AuxiliaryZUIRenderer.h>
#include <ZEngine/Windows/Platform/NativeBitmapTarget.h>
#include <memory>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Rendering::Renderers
{
    struct AuxiliaryZUIRenderSessionConfig
    {
        Core::Memory::GpuAllocator*    Allocator          = nullptr;
        Hardwares::AuxiliarySwapchain* Swapchain          = nullptr;
        VkDevice                       Device             = VK_NULL_HANDLE;
        VkQueue                        Queue              = VK_NULL_HANDLE;
        VkRenderPass                   RenderPass         = VK_NULL_HANDLE;
        VkDescriptorSetLayout          TextureLayout      = VK_NULL_HANDLE;
        uint32_t                       QueueFamily        = UINT32_MAX;
        uint32_t                       TextureCapacity    = 0;
        uint32_t                       SamplerDescriptors = 0;
        bool                           MaintenanceEnabled = false;
        bool                           DynamicRendering   = false;
        bool                           UpdateAfterBind    = false;
        bool                           PartiallyBound     = false;
        Hardwares::QueueView           PresentationQueue  = {};
        VkExtent2D                     BitmapExtent       = {};
        VkFormat                       BitmapFormat       = VK_FORMAT_UNDEFINED;
        Windows::NativeBitmapTarget    Bitmap             = {};
    };

    /// On success the returned preparation owns one pipeline/resource callback.
    /// The callback must retain all storage, pipeline and layouts through release.
    using AuxiliaryZUIPrepareFrameFn = VkResult (*)(void* context, uint32_t slot, AuxiliaryZUIFramePreparation* preparation);

    /// Per-window render-owner preparation using the editor's current ZUI
    /// pipeline. A submitted frame retains its exact pipeline and shader
    /// generation until the session releases it. Storage is caller-owned and
    /// must outlive this object and all accepted frames.
    struct AuxiliaryZUIEditorFrameBindings
    {
        using Pin                            = RenderResourceManager::TextureVersionPin;
        static constexpr uint32_t FrameCount = Hardwares::AuxiliaryPresenter::FrameCount;

        AuxiliaryZUIEditorFrameBindings()    = default;
        ~AuxiliaryZUIEditorFrameBindings();
        AuxiliaryZUIEditorFrameBindings(const AuxiliaryZUIEditorFrameBindings&)            = delete;
        AuxiliaryZUIEditorFrameBindings& operator=(const AuxiliaryZUIEditorFrameBindings&) = delete;

        /// All pin spans are independent, initially empty storage. Scratch
        /// spans are exclusive to this owner and need capacity for the device's
        /// complete bindless texture array. No native resource is created here.
        [[nodiscard]] bool               Initialize(Hardwares::VulkanDevice* device, RenderResourceManager* resources, ZUIPass* pass, VkFormat format, const FixedArray<std::span<Pin>, FrameCount>& pins, std::span<uint32_t> scratch_slots, std::span<AuxiliaryZUITextureDescriptor> scratch_descriptors);
        /// Callback for AuxiliaryZUIRenderSession::RenderNext. Nonblocking;
        /// a missing or stale main pipeline returns VK_NOT_READY.
        [[nodiscard]] static VkResult    Prepare(void* context, uint32_t slot, AuxiliaryZUIFramePreparation* output);
        /// Refuses to detach while an accepted frame still owns its lease.
        [[nodiscard]] bool               TryShutdown();

    private:
        struct Slot
        {
            AuxiliaryZUIEditorFrameBindings* Owner    = nullptr;
            Shaders::ShaderGenerationLease   Shader   = {};
            VkPipeline                       Pipeline = VK_NULL_HANDLE;
        };
        static void                              Release(void* context);
        Hardwares::VulkanDevice*                 m_device              = nullptr;
        RenderResourceManager*                   m_resources           = nullptr;
        ZUIPass*                                 m_pass                = nullptr;
        VkFormat                                 m_format              = VK_FORMAT_UNDEFINED;
        FixedArray<std::span<Pin>, FrameCount>   m_pins                = {};
        std::span<uint32_t>                      m_scratch_slots       = {};
        std::span<AuxiliaryZUITextureDescriptor> m_scratch_descriptors = {};
        FixedArray<Slot, FrameCount>             m_slots               = {};
    };

    /// Render-owner state for one auxiliary swapchain. Queue access is externally
    /// synchronized. The source and all borrowed Vulkan objects outlive retirement.
    struct AuxiliaryZUIRenderSession
    {
        AuxiliaryZUIRenderSession();
        ~AuxiliaryZUIRenderSession();
        AuxiliaryZUIRenderSession(const AuxiliaryZUIRenderSession&)            = delete;
        AuxiliaryZUIRenderSession& operator=(const AuxiliaryZUIRenderSession&) = delete;

        /// A legacy render pass must clear from UNDEFINED and end in PRESENT.
        /// With dynamic rendering the pipeline must match the swapchain format.
        [[nodiscard]] VkResult     Initialize(const AuxiliaryZUIRenderSessionConfig& config);
        /// Nonblocking acquisition and no implicit queue/device idle. A true
        /// submitted remains true even when presentation returns an error.
        [[nodiscard]] VkResult     RenderNext(const AuxiliaryZUIOverlaySource& source, AuxiliaryZUIPrepareFrameFn prepare, void* context, bool* submitted);
        /// Poll without waiting. Success may still leave frames in flight.
        [[nodiscard]] VkResult     Poll();
        [[nodiscard]] VkExtent2D   Extent() const;
        /// Polls frame and presentation retirement; VK_NOT_READY requires retry.
        [[nodiscard]] VkResult     TryShutdown(bool device_lost_and_drained = false);

    private:
        [[nodiscard]] VkResult CancelFrame(Hardwares::AuxiliaryFrame frame);
        [[nodiscard]] VkResult RetryCancellations();
        struct IsolatedPresentation;
        std::shared_ptr<IsolatedPresentation>                                                 m_isolated  = {};
        AuxiliaryZUIRenderer                                                                  m_renderer  = {};
        FixedArray<AuxiliaryZUIDescriptorSnapshot, Hardwares::AuxiliaryPresenter::FrameCount> m_snapshots = {};
        Hardwares::CommandBuffer                                                              m_commands[Hardwares::AuxiliaryPresenter::FrameCount]{};
        FixedArray<Hardwares::AuxiliaryFrame, Hardwares::AuxiliaryPresenter::FrameCount>      m_pending_cancel     = {};
        FixedArray<bool, Hardwares::AuxiliaryPresenter::FrameCount>                           m_cancel_pending     = {};
        FixedArray<Hardwares::AuxiliaryFrame, Hardwares::AuxiliaryPresenter::FrameCount>      m_inflight           = {};
        FixedArray<bool, Hardwares::AuxiliaryPresenter::FrameCount>                           m_has_inflight       = {};
        FixedArray<VkFramebuffer, Hardwares::AuxiliarySwapchain::MaxImages>                   m_framebuffers       = {};
        Hardwares::AuxiliarySwapchain*                                                        m_swapchain          = nullptr;
        VkExtent2D                                                                            m_extent             = {};
        VkExtent2D                                                                            m_framebuffer_extent = {};
        VkDevice                                                                              m_device             = VK_NULL_HANDLE;
        VkQueue                                                                               m_graphics_queue     = VK_NULL_HANDLE;
        VkRenderPass                                                                          m_render_pass        = VK_NULL_HANDLE;
        Pools::CommandPool                                                                    m_command_pool{};
        PFN_vkCmdBeginRendering                                                               m_begin_rendering = nullptr;
        PFN_vkCmdEndRendering                                                                 m_end_rendering   = nullptr;
        bool                                                                                  m_dynamic         = false;
    };

    /// Complete render-thread owner for one editor window. The surface remains
    /// owned by the UI thread until TryShutdown succeeds.
    struct AuxiliaryZUIWindowRenderer
    {
        AuxiliaryZUIWindowRenderer() = default;
        ~AuxiliaryZUIWindowRenderer();
        AuxiliaryZUIWindowRenderer(const AuxiliaryZUIWindowRenderer&)            = delete;
        AuxiliaryZUIWindowRenderer& operator=(const AuxiliaryZUIWindowRenderer&) = delete;

        [[nodiscard]] VkResult      Initialize(Hardwares::VulkanDevice* device, RenderResourceManager* resources, ZUIPass* pass, VkSurfaceKHR surface, VkExtent2D extent, Windows::NativeBitmapTarget native_bitmap = {});
        [[nodiscard]] VkResult      Render(const AuxiliaryZUIOverlaySource& source, bool* submitted);
        [[nodiscard]] VkResult      Poll();
        [[nodiscard]] VkResult      TryShutdown(bool device_lost_and_drained = false);
        [[nodiscard]] VkExtent2D    Extent() const;

    private:
        Hardwares::VulkanDevice*                                                                                                 m_queue_owner         = nullptr;
        Hardwares::QueueView                                                                                                     m_presentation_queue  = {};
        Hardwares::AuxiliarySwapchain                                                                                            m_swapchain           = {};
        AuxiliaryZUIRenderSession                                                                                                m_session             = {};
        AuxiliaryZUIEditorFrameBindings                                                                                          m_bindings            = {};
        FixedArray<ZEngine::Helpers::Scope<AuxiliaryZUIEditorFrameBindings::Pin[]>, AuxiliaryZUIEditorFrameBindings::FrameCount> m_pins                = {};
        ZEngine::Helpers::Scope<uint32_t[]>                                                                                      m_scratch_slots       = {};
        ZEngine::Helpers::Scope<AuxiliaryZUITextureDescriptor[]>                                                                 m_scratch_descriptors = {};
        VkDevice                                                                                                                 m_device              = VK_NULL_HANDLE;
        VkRenderPass                                                                                                             m_render_pass         = VK_NULL_HANDLE;
    };
} // namespace ZEngine::Rendering::Renderers
