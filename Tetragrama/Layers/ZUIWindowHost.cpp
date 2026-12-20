#define GLFW_INCLUDE_VULKAN
#include <Tetragrama/Layers/ZUIWindowHost.h>
#include <ZEngine/UI/ZUIWidgets.h>
#include <ZEngine/Windows/Events/WindowEvent.h>
#include <ZEngine/Windows/GLFWRuntime.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <memory>

namespace Tetragrama::Layers
{
    ZUIWindowHost::~ZUIWindowHost()
    {
        assert(!m_initialized && !m_surface && "Auxiliary window must retire before destruction");
    }

    bool ZUIWindowHost::Initialize(ZEngine::Core::Memory::ArenaAllocator* arena, ZEngine::Applications::GameApplicationPtr app, ZEngine::UI::ZUIContext* context, const ZEngine::Windows::WindowConfiguration& config)
    {
        if (m_initialized || !arena || !context || !m_window.TryInitializeAuxiliary(config))
        {
            return false;
        }
        if (!m_layer.InitializeForContext(arena, app, context, &m_window))
        {
            m_window.Deinitialize();
            return false;
        }
        m_window.SetCallbackFunction(&Dispatch, this);
        m_context         = context;
        m_close_requested = false;
        m_initialized     = true;
        return true;
    }

    VkResult ZUIWindowHost::CreateSurface(VkInstance instance, VkSurfaceKHR* output)
    {
        if (!m_initialized || !instance || !output || m_surface)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        VkSurfaceKHR   surface = VK_NULL_HANDLE;
        const VkResult result  = glfwCreateWindowSurface(instance, m_window.GetNativeWindow(), nullptr, &surface);
        if (result == VK_SUCCESS)
        {
            m_instance     = instance;
            m_surface      = surface;
            *output        = surface;
            auto* native   = m_window.GetNativeWindow();
            m_bitmap.X11   = ZEngine::Windows::GetX11BitmapTarget(native);
            m_bitmap.Win32 = ZEngine::Windows::GetWin32BitmapWindow(native);
            if (m_wayland_bitmap.Initialize(native))
            {
                m_bitmap.Wayland = &m_wayland_bitmap;
            }
            if (m_macos_bitmap.Initialize(native))
            {
                m_bitmap.MacOS = &m_macos_bitmap;
            }
        }
        return result;
    }

    void ZUIWindowHost::RetireSurface()
    {
        const auto state = m_render_state.load(std::memory_order_acquire);
        assert((state == RenderState::Idle || state == RenderState::Closed || state == RenderState::Failed) && "Render owner must retire before its surface");
        if (state != RenderState::Idle && state != RenderState::Closed && state != RenderState::Failed)
        {
            return;
        }
        if (m_surface)
        {
            vkDestroySurfaceKHR(m_instance, m_surface, nullptr);
            m_surface  = VK_NULL_HANDLE;
            m_instance = VK_NULL_HANDLE;
        }
        m_wayland_bitmap.Reset();
        m_macos_bitmap.Reset();
        m_bitmap = {};
    }

    bool ZUIWindowHost::Show()
    {
        if (!m_initialized || !m_window.ShowAuxiliary())
        {
            return false;
        }
        m_window.SetLiveResizeCallback(&RefreshLiveResize, this);
        return true;
    }

    void ZUIWindowHost::RefreshLiveResize(void* context)
    {
        auto& host = *static_cast<ZUIWindowHost*>(context);
        if (!ZEngine::Windows::GLFWRuntime::IsPollingEvents() || host.m_live_resize_frame || host.m_close_requested || host.m_render_close.load(std::memory_order_acquire) || host.GetRenderState() != RenderState::Ready)
        {
            return;
        }

        // AppKit and Win32 run a nested event loop during live resize. Publish
        // UI for this host while the normal editor update is waiting in GLFW.
        host.m_live_resize_frame = true;
        (void) host.ProduceOverlay(0.f);
        host.m_live_resize_frame = false;
    }

    bool ZUIWindowHost::IsLiveResizeFrame() const
    {
        return m_live_resize_frame;
    }

    void ZUIWindowHost::DockComponent::BuildUI(ZEngine::UI::ZUIContext* context)
    {
        if (Visible && Manager && context)
        {
            Manager->BuildUI(context, 0.f, 0.f);
        }
    }

    bool ZUIWindowHost::AttachWorkspace(ZEngine::UI::ZUIDockWorkspace* workspace, ZEngine::UI::ZUIWorkspaceHostId* host)
    {
        if (!m_initialized || m_workspace || !workspace || !host)
        {
            return false;
        }
        if (!m_dock_initialized)
        {
            m_dock_manager.Init(&m_layer.LocalArena);
            if (!m_dock_manager.DockTree)
            {
                return false;
            }
            m_dock_manager.DrawMenuBar          = false;
            m_dock_manager.DrawBuiltinStatusBar = false;
            m_dock_initialized                  = true;
        }
        m_dock_component.Manager = &m_dock_manager;
        if (!m_layer.TryAddComponent(&m_dock_component))
        {
            m_dock_component.Manager = nullptr;
            return false;
        }
        ZEngine::UI::ZUIWorkspaceHostId id = {};
        if (!workspace->AddHost(&m_dock_manager, &id))
        {
            const bool removed = m_layer.RemoveComponent(&m_dock_component);
            assert(removed);
            (void) removed;
            m_dock_component.Manager = nullptr;
            return false;
        }
        m_workspace = workspace;
        m_host      = id;
        *host       = id;
        return true;
    }

    bool ZUIWindowHost::DetachWorkspace()
    {
        if (!m_workspace)
        {
            return true;
        }
        if (!m_workspace->RemoveHost(m_host))
        {
            return false;
        }
        const bool removed = m_layer.RemoveComponent(&m_dock_component);
        assert(removed);
        (void) removed;
        m_dock_component.Manager = nullptr;
        m_workspace              = nullptr;
        m_host                   = {};
        return true;
    }

    ZEngine::UI::ZUIPanelManager* ZUIWindowHost::DockManager()
    {
        return m_workspace ? &m_dock_manager : nullptr;
    }

    bool ZUIWindowHost::ConfigureOverlayStorage(ZEngine::Core::Memory::ArenaAllocator* arena, size_t bytes_per_slot)
    {
        if (!m_initialized || m_overlay_configured || !arena || bytes_per_slot < ZMega(9))
        {
            return false;
        }
        const size_t page = arena->m_mem_page_size;
        if (!page || (page & (page - 1)) || bytes_per_slot > std::numeric_limits<size_t>::max() - (page - 1))
        {
            return false;
        }
        const size_t     rounded = (bytes_per_slot + page - 1) & ~(page - 1);
        constexpr size_t count   = ZEngine::Applications::ZUIOverlayMailbox::SlotCount;
        if (rounded > std::numeric_limits<size_t>::max() / count || !arena->TryCreateSubArena(rounded * count, &m_overlay_arena, "AuxiliaryZUI/Payloads"))
        {
            return false;
        }
        for (auto& payload_arena : m_payload_arenas)
        {
            if (!m_overlay_arena.TryCreateSubArena(bytes_per_slot, &payload_arena, "AuxiliaryZUI/Payload"))
            {
                for (auto& allocated : m_payload_arenas)
                {
                    allocated.Shutdown();
                }
                m_overlay_arena.Shutdown();
                return false;
            }
        }
        if (!m_overlay.Reset())
        {
            for (auto& allocated : m_payload_arenas)
            {
                allocated.Shutdown();
            }
            m_overlay_arena.Shutdown();
            return false;
        }
        m_overlay_configured = true;
        return true;
    }

    bool ZUIWindowHost::ProduceOverlay(float delta_time)
    {
        if (!m_initialized || !m_overlay_configured || !m_context || !m_layer.HasComponents() || m_window.IsMinimized() || !std::isfinite(delta_time) || delta_time < 0.f)
        {
            return false;
        }
        auto* native = m_window.GetNativeWindow();
        if (!native)
        {
            return false;
        }
        int window_width = 0, window_height = 0, framebuffer_width = 0, framebuffer_height = 0;
        glfwGetWindowSize(native, &window_width, &window_height);
        glfwGetFramebufferSize(native, &framebuffer_width, &framebuffer_height);
        if (window_width <= 0 || window_height <= 0 || framebuffer_width <= 0 || framebuffer_height <= 0)
        {
            return false;
        }
        m_wayland_bitmap.PresentPending(static_cast<uint32_t>(framebuffer_width), static_cast<uint32_t>(framebuffer_height));
        m_macos_bitmap.PresentPending(static_cast<uint32_t>(framebuffer_width), static_cast<uint32_t>(framebuffer_height));
        ZEngine::Applications::OverlayPayloadPtr payload = nullptr;
        uint32_t                                 slot    = 0;
        if (!m_overlay.BeginWrite(payload, slot))
        {
            return false;
        }
        float scale_x = 1.f, scale_y = 1.f;
        glfwGetWindowContentScale(native, &scale_x, &scale_y);
        ZEngine::UI::ZUIUpdateWindowMetrics(m_context, window_width, window_height, framebuffer_width, framebuffer_height, std::max(scale_x, scale_y));
        ZEngine::UI::ZUIBeginFrame(m_context, delta_time);
        if (m_input_blocked)
        {
            ZEngine::UI::ZUIBeginDisabled(m_context);
        }
        m_layer.Render(nullptr, nullptr);
        ZEngine::UI::ZUIEndFrame(m_context);
        if (m_input_blocked)
        {
            ZEngine::UI::ZUIEndDisabled(m_context);
        }
        if (!m_live_resize_frame)
        {
            ZEngine::Windows::GLFWRuntime::ApplyZUIOutput(native, m_context);
        }
        m_payload_arenas[slot].Clear();
        payload->ZUIOverlay        = {};
        payload->FramebufferWidth  = static_cast<uint32_t>(framebuffer_width);
        payload->FramebufferHeight = static_cast<uint32_t>(framebuffer_height);
        ZEngine::Rendering::Renderers::ZUIPass::PreparePayload(m_context, &payload->ZUIOverlay, &m_payload_arenas[slot]);
        if (m_live_resize_frame)
        {
            // Request the matching surface before the render owner can see
            // this payload. The normal update path also publishes size first.
            const uint64_t extent = (uint64_t{payload->FramebufferWidth} << 32) | payload->FramebufferHeight;
            m_render_extent.value.store(extent, std::memory_order_release);
        }
        if (!m_overlay.Publish(slot))
        {
            (void) m_overlay.CancelWrite(slot);
            return false;
        }
        return true;
    }

    bool ZUIWindowHost::BeginOverlayRead(const ZEngine::Applications::OverlayPayload** payload, uint32_t* slot)
    {
        if (!m_overlay_configured || !payload || !slot)
        {
            return false;
        }
        ZEngine::Applications::OverlayPayloadPtr readable = nullptr;
        uint32_t                                 selected = 0;
        if (!m_overlay.BeginRead(readable, selected))
        {
            return false;
        }
        *payload = readable;
        *slot    = selected;
        return true;
    }

    bool ZUIWindowHost::EndOverlayRead(uint32_t slot)
    {
        if (!m_overlay_configured || !m_overlay.EndRead(slot))
        {
            return false;
        }
        m_overlay.NotifyFrameComplete();
        return true;
    }

    ZEngine::Rendering::Renderers::AuxiliaryZUIOverlaySource ZUIWindowHost::OverlaySource()
    {
        return {.Context = this, .Begin = &BeginRenderOverlay, .End = &EndRenderOverlay};
    }

    bool ZUIWindowHost::StartRendering()
    {
        if (!m_initialized || !m_surface || !m_overlay_configured || m_render_state.load(std::memory_order_acquire) != RenderState::Idle)
        {
            return false;
        }
        UpdateRenderExtent();
        m_render_close.store(false, std::memory_order_relaxed);
        m_render_state.store(RenderState::Starting, std::memory_order_release);
        return true;
    }

    void ZUIWindowHost::UpdateRenderExtent()
    {
        int   width = 0, height = 0;
        auto* native = m_window.GetNativeWindow();
        if (native && !m_window.IsMinimized())
        {
            glfwGetFramebufferSize(native, &width, &height);
        }
        const auto w = static_cast<uint32_t>(std::max(width, 0));
        const auto h = static_cast<uint32_t>(std::max(height, 0));
        m_render_extent.value.store((uint64_t{w} << 32) | h, std::memory_order_release);
    }

    void ZUIWindowHost::RequestRenderClose()
    {
        m_render_close.store(true, std::memory_order_release);
    }

    ZUIWindowHost::RenderState ZUIWindowHost::GetRenderState() const
    {
        return m_render_state.load(std::memory_order_acquire);
    }

    void ZUIWindowHost::RenderTick(ZEngine::Hardwares::VulkanDevice* device, ZEngine::Rendering::Renderers::ZUIPass* pass)
    {
        const auto state = m_render_state.load(std::memory_order_acquire);
        if (state == RenderState::Idle || state == RenderState::Closed || state == RenderState::Failed)
        {
            return;
        }
        const bool device_lost  = device && device->IsDeviceLost.load(std::memory_order_acquire);
        m_render_failed        |= device_lost;
        const bool closing      = m_render_close.load(std::memory_order_acquire) || m_render_failed;
        const auto extent       = m_render_extent.value.load(std::memory_order_acquire);
        if (closing || (extent && (m_render_recreate || (m_render_initialized && extent != m_current_render_extent))))
        {
            if (closing)
            {
                m_render_state.store(RenderState::Closing, std::memory_order_release);
            }
            if (device_lost && m_render_initialized)
            {
                // All work for the auxiliary swapchain is submitted by this render
                // owner on the graphics queue. Drain it before releasing frame leases.
                const VkResult drained = vkQueueWaitIdle(device->GetQueue(ZEngine::Rendering::QueueType::GRAPHIC_QUEUE).Handle);
                if (drained != VK_SUCCESS && drained != VK_ERROR_DEVICE_LOST)
                {
                    return;
                }
            }
            const VkResult shutdown = m_renderer.TryShutdown(device_lost);
            if (shutdown != VK_SUCCESS)
            {
                if (device)
                {
                    m_render_failed |= device->CheckDeviceLost(shutdown, "Auxiliary window retirement") || shutdown == VK_ERROR_SURFACE_LOST_KHR;
                }
                return;
            }
            m_render_initialized = false;
            m_render_recreate    = false;
            if (closing)
            {
                m_render_state.store(m_render_failed ? RenderState::Failed : RenderState::Closed, std::memory_order_release);
                return;
            }
        }
        if (!device || !pass || (!extent && !m_render_initialized))
        {
            return;
        }
        if (!m_render_initialized)
        {
            const VkExtent2D size      = {static_cast<uint32_t>(extent >> 32), static_cast<uint32_t>(extent)};
            auto*            resources = static_cast<ZEngine::Rendering::RenderResourceManager*>(device->RRM);
            const VkResult   result    = m_renderer.Initialize(device, resources, pass, m_surface, size, m_bitmap);
            if (result == VK_NOT_READY)
            {
                return;
            }
            if (result != VK_SUCCESS)
            {
                device->CheckDeviceLost(result, "Auxiliary window initialization");
                m_render_failed = true;
                return;
            }
            m_current_render_extent = extent;
            m_render_initialized    = true;
            m_render_state.store(RenderState::Ready, std::memory_order_release);
        }
        bool           submitted = false;
        const VkResult result    = extent ? m_renderer.Render(OverlaySource(), &submitted) : m_renderer.Poll();
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR)
        {
            m_render_recreate = true;
        }
        else if (device->CheckDeviceLost(result, "Auxiliary window frame") || result == VK_ERROR_SURFACE_LOST_KHR)
        {
            m_render_failed = true;
        }
    }

    bool ZUIWindowHost::BeginRenderOverlay(void* context, ZEngine::Rendering::Renderers::AuxiliaryZUIOverlayRead* read)
    {
        if (!context || !read)
        {
            return false;
        }
        const ZEngine::Applications::OverlayPayload* payload = nullptr;
        uint32_t                                     slot    = 0;
        if (!static_cast<ZUIWindowHost*>(context)->BeginOverlayRead(&payload, &slot))
        {
            return false;
        }
        *read = {.Payload = &payload->ZUIOverlay, .FramebufferWidth = payload->FramebufferWidth, .FramebufferHeight = payload->FramebufferHeight, .Slot = slot};
        return true;
    }

    bool ZUIWindowHost::EndRenderOverlay(void* context, uint32_t slot)
    {
        return context && static_cast<ZUIWindowHost*>(context)->EndOverlayRead(slot);
    }

    bool ZUIWindowHost::TryShutdown()
    {
        if (!m_initialized)
        {
            return true;
        }
        if (m_surface || m_workspace || m_layer.HasComponents() || (m_overlay_configured && !m_overlay.Reset()))
        {
            return false;
        }
        m_window.SetLiveResizeCallback(nullptr, nullptr);
        if (m_dock_initialized)
        {
            m_dock_manager.Shutdown();
        }
        const bool layer_closed = m_layer.TryDeinitialize();
        assert(layer_closed);
        if (!layer_closed)
        {
            return false;
        }
        std::destroy_at(&m_dock_manager);
        std::construct_at(&m_dock_manager);
        for (auto& payload_arena : m_payload_arenas)
        {
            payload_arena.Shutdown();
        }
        m_overlay_arena.Shutdown();
        m_overlay_configured = false;
        m_context            = nullptr;
        m_dock_initialized   = false;
        m_window.SetCallbackFunction(nullptr);
        m_window.Deinitialize();
        m_callback         = nullptr;
        m_callback_context = nullptr;
        m_close_requested  = false;
        m_input_blocked    = false;
        m_initialized      = false;
        m_render_extent.value.store(0, std::memory_order_relaxed);
        m_render_close.store(false, std::memory_order_relaxed);
        m_current_render_extent = 0;
        m_render_initialized    = false;
        m_render_recreate       = false;
        m_render_failed         = false;
        m_render_state.store(RenderState::Idle, std::memory_order_release);
        return true;
    }

    void ZUIWindowHost::SetEventCallback(ZEngine::Windows::WindowEventCallback callback, void* context)
    {
        m_callback         = callback;
        m_callback_context = context;
    }

    void ZUIWindowHost::SetInputBlocked(bool blocked)
    {
        if (!m_context || m_input_blocked == blocked)
        {
            return;
        }
        m_input_blocked = blocked;
        m_layer.ResetInput();
        if (blocked)
        {
            m_dock_manager.Drag        = {};
            m_context->PopupStackSize  = 0;
            m_context->PendingPopupKey = 0;
        }
    }

    bool ZUIWindowHost::CloseRequested() const
    {
        return m_close_requested;
    }

    void ZUIWindowHost::ClearCloseRequest()
    {
        m_close_requested = false;
    }

    ZEngine::Windows::GameWindow* ZUIWindowHost::Window()
    {
        return m_initialized ? &m_window : nullptr;
    }

    ZUILayer* ZUIWindowHost::Layer()
    {
        return m_initialized ? &m_layer : nullptr;
    }

    void ZUIWindowHost::Dispatch(ZEngine::Core::CoreEvent& event, void* context)
    {
        auto& host = *static_cast<ZUIWindowHost*>(context);
        host.m_window.OnEvent(event);
        const auto type = event.GetType();
        if (!host.m_input_blocked || type == ZEngine::Core::EventType::MouseMoved)
        {
            host.m_layer.OnEvent(event);
        }
        if (type == ZEngine::Core::EventType::WindowClosed)
        {
            host.m_close_requested = true;
            host.m_render_extent.value.store(0, std::memory_order_release);
        }
        else if (type == ZEngine::Core::EventType::WindowMinimized || type == ZEngine::Core::EventType::WindowRestored)
        {
            // The main editor can skip Update while it is also minimized.
            host.UpdateRenderExtent();
        }
        if (host.m_callback)
        {
            host.m_callback(event, host.m_callback_context);
        }
    }
} // namespace Tetragrama::Layers
