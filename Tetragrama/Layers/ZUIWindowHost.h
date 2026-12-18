#pragma once
#include <Tetragrama/Components/ZUI/ZUIComponent.h>
#include <Tetragrama/Layers/ZUILayer.h>
#include <ZEngine/Applications/ZUIOverlayMailbox.h>
#include <ZEngine/Rendering/Renderers/AuxiliaryZUIRenderSession.h>
#include <ZEngine/UI/ZUIDockWorkspace.h>
#include <ZEngine/Windows/GameWindow.h>
#include <ZEngine/Windows/Platform/MacOSBitmap.h>
#include <ZEngine/Windows/Platform/WaylandBitmap.h>
#include <vulkan/vulkan.h>

namespace Tetragrama::Layers
{
    /// Main-thread owner of one hidden or visible auxiliary editor window.
    /// The context, application, arena and notification target outlive this host.
    struct ZUIWindowHost
    {
        enum class RenderState : uint8_t
        {
            Idle = 0,
            Starting,
            Ready,
            Closing,
            Closed,
            Failed,
        };
        ZUIWindowHost() = default;
        ~ZUIWindowHost();
        ZUIWindowHost(const ZUIWindowHost&)                                                                    = delete;
        ZUIWindowHost&                                                         operator=(const ZUIWindowHost&) = delete;

        /// The arena belongs to this host's owner and must be reclaimed only
        /// after shutdown. Failed initialization leaves no native window.
        [[nodiscard]] bool                                                     Initialize(ZEngine::Core::Memory::ArenaAllocator* arena, ZEngine::Applications::GameApplicationPtr app, ZEngine::UI::ZUIContext* context, const ZEngine::Windows::WindowConfiguration& config);
        /// A surface is owned by this host. The render owner must retire its
        /// swapchain and all presentation before calling RetireSurface().
        [[nodiscard]] VkResult                                                 CreateSurface(VkInstance instance, VkSurfaceKHR* output);
        void                                                                   RetireSurface();
        /// Show only after the render owner has prepared this window's surface.
        [[nodiscard]] bool                                                     Show();
        /// Views must be moved out before the workspace can be detached.
        [[nodiscard]] bool                                                     AttachWorkspace(ZEngine::UI::ZUIDockWorkspace* workspace, ZEngine::UI::ZUIWorkspaceHostId* host);
        [[nodiscard]] bool                                                     DetachWorkspace();
        [[nodiscard]] ZEngine::UI::ZUIPanelManager*                            DockManager();
        /// Reserve three payload arenas from a host-owned parent. Render and UI
        /// owners must be stopped before shutdown.
        [[nodiscard]] bool                                                     ConfigureOverlayStorage(ZEngine::Core::Memory::ArenaAllocator* arena, size_t bytes_per_slot);
        /// Main-thread frame build; returns false when minimized or backpressured.
        [[nodiscard]] bool                                                     ProduceOverlay(float delta_time);
        [[nodiscard]] bool                                                     IsLiveResizeFrame() const;
        /// Render owner holds the read until the payload is copied and texture
        /// versions have independent GPU lifetime leases.
        [[nodiscard]] bool                                                     BeginOverlayRead(const ZEngine::Applications::OverlayPayload** payload, uint32_t* slot);
        [[nodiscard]] bool                                                     EndOverlayRead(uint32_t slot);
        /// The host must outlive the render owner's source and all active reads.
        [[nodiscard]] ZEngine::Rendering::Renderers::AuxiliaryZUIOverlaySource OverlaySource();
        /// The UI owner publishes size and close requests; the render owner
        /// alone creates, uses and retires the swapchain and frame resources.
        [[nodiscard]] bool                                                     StartRendering();
        void                                                                   UpdateRenderExtent();
        void                                                                   RequestRenderClose();
        void                                                                   RenderTick(ZEngine::Hardwares::VulkanDevice* device, ZEngine::Rendering::Renderers::ZUIPass* pass);
        [[nodiscard]] RenderState                                              GetRenderState() const;
        /// Refuses while a surface or layer components remain attached.
        [[nodiscard]] bool                                                     TryShutdown();

        /// Notification runs inside the platform callback. Defer host or surface
        /// destruction until after event polling returns.
        void                                                                   SetEventCallback(ZEngine::Windows::WindowEventCallback callback, void* context);
        void                                                                   SetInputBlocked(bool blocked);
        [[nodiscard]] bool                                                     CloseRequested() const;
        void                                                                   ClearCloseRequest();
        [[nodiscard]] ZEngine::Windows::GameWindow*                            Window();
        [[nodiscard]] ZUILayer*                                                Layer();

    private:
        struct DockComponent : Tetragrama::Components::ZUIComponent
        {
            ZEngine::UI::ZUIPanelManager* Manager = nullptr;
            void                          BuildUI(ZEngine::UI::ZUIContext* context) override;
        };
        static void                                               RefreshLiveResize(void* context);
        static void                                               Dispatch(ZEngine::Core::CoreEvent& event, void* context);
        static bool                                               BeginRenderOverlay(void* context, ZEngine::Rendering::Renderers::AuxiliaryZUIOverlayRead* read);
        static bool                                               EndRenderOverlay(void* context, uint32_t slot);
        PaddedAtomic<uint64_t>                                    m_render_extent                                                       = {};
        ZEngine::Windows::GameWindow                              m_window                                                              = {};
        ZUILayer                                                  m_layer                                                               = {};
        ZEngine::UI::ZUIPanelManager                              m_dock_manager                                                        = {};
        ZEngine::UI::ZUIContext*                                  m_context                                                             = nullptr;
        ZEngine::Applications::ZUIOverlayMailbox                  m_overlay                                                             = {};
        ZEngine::Rendering::Renderers::AuxiliaryZUIWindowRenderer m_renderer                                                            = {};
        ZEngine::Core::Memory::ArenaAllocator                     m_overlay_arena                                                       = {};
        ZEngine::Core::Memory::ArenaAllocator                     m_payload_arenas[ZEngine::Applications::ZUIOverlayMailbox::SlotCount] = {};
        DockComponent                                             m_dock_component                                                      = {};
        ZEngine::UI::ZUIDockWorkspace*                            m_workspace                                                           = nullptr;
        ZEngine::UI::ZUIWorkspaceHostId                           m_host                                                                = {};
        ZEngine::Windows::WindowEventCallback                     m_callback                                                            = nullptr;
        void*                                                     m_callback_context                                                    = nullptr;
        VkInstance                                                m_instance                                                            = VK_NULL_HANDLE;
        ZEngine::Windows::WaylandBitmap                           m_wayland_bitmap                                                      = {};
        ZEngine::Windows::MacOSBitmap                             m_macos_bitmap                                                        = {};
        ZEngine::Windows::NativeBitmapTarget                      m_bitmap                                                              = {};
        VkSurfaceKHR                                              m_surface                                                             = VK_NULL_HANDLE;
        uint64_t                                                  m_current_render_extent                                               = 0;
        bool                                                      m_initialized                                                         = false;
        bool                                                      m_close_requested                                                     = false;
        bool                                                      m_input_blocked                                                       = false;
        bool                                                      m_dock_initialized                                                    = false;
        bool                                                      m_live_resize_frame                                                   = false;
        bool                                                      m_overlay_configured                                                  = false;
        std::atomic<RenderState>                                  m_render_state                                                        = RenderState::Idle;
        std::atomic<bool>                                         m_render_close                                                        = false;
        bool                                                      m_render_initialized                                                  = false;
        bool                                                      m_render_recreate                                                     = false;
        bool                                                      m_render_failed                                                       = false;
    };
} // namespace Tetragrama::Layers
