#include <ZEngine/Engine.h>
#include <ZEngine/Helpers/UTF8.h>
#include <ZEngine/Windows/Platform/DesktopFileDialog.h>
#include <stb/stb_image.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#if defined(__APPLE__)
// Implemented in Windows/Platform/MacOSFileDialog.mm. Async — shows the panel
// and returns immediately; on_complete fires later on the main run loop.
// Implemented in Windows/Platform/MacOSAppIcon.mm
extern "C" void ZEngineSetDockIcon(const char* path);
extern "C" int  ZEngineConfigureMetalLayerDelegate(void* window);
#if ZENGINE_PROFILING
extern "C" int ZEngineWindowOcclusionVisible(void* window);
#endif
#endif
#include <ZEngine/Event/EngineClosedEvent.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <ZEngine/Profiling/Profiling.h>
#include <ZEngine/Windows/GameWindow.h>
#include <ZEngine/Windows/Inputs/IDevice.h>
#include <ZEngine/Windows/Inputs/KeyCode.h>
#include <limits>

#if defined(__linux__)
#include <ZEngine/Windows/Platform/WaylandPortalFileDialog.h>
#endif

#include <GLFW/glfw3native.h>

using namespace ZEngine;
using namespace ZEngine::Windows::Events;
using namespace ZEngine::Windows;
using namespace ZEngine::Rendering;
using namespace ZEngine::Helpers;
using namespace ZEngine::Hardwares;
using namespace ZEngine::Rendering::Renderers;

namespace ZEngine::Windows
{
    static ZEngine::Input::InputManager* FrameInputFor(GLFWwindow* window)
    {
        auto* context      = Engine::GetContext();
        auto* input_window = context ? (context->App ? context->App->FrameInputWindow() : context->Window) : nullptr;
        if (!input_window || input_window->GetNativeWindow() != window)
        {
            return nullptr;
        }
        return context->InputManager;
    }

    uint32_t GameWindow::GetWidth() const
    {
        return m_property.Width;
    }

    Core::Containers::StringView GameWindow::GetTitle() const
    {
        return m_property.Title;
    }

    bool GameWindow::IsMinimized() const
    {
        return m_property.IsMinimized;
    }

    void GameWindow::RequestRestore()
    {
        if (!m_native_window)
        {
            return;
        }
        if (m_property.IsMinimized)
        {
            glfwRestoreWindow(m_native_window);
        }
        if (glfwGetWindowAttrib(m_native_window, GLFW_FOCUSED) != GLFW_TRUE)
        {
            glfwFocusWindow(m_native_window);
        }
    }

    void GameWindow::SetTitle(Core::Containers::StringView title)
    {
        if (!m_native_window)
        {
            return;
        }
        if (m_is_auxiliary)
        {
            if ((!title.data() && title.size()) || title.size() >= sizeof(m_auxiliary_title))
            {
                return;
            }
            if (title.size() && ZEngine::Helpers::secure_memmove(m_auxiliary_title, sizeof(m_auxiliary_title), title.data(), title.size()) != ZEngine::Helpers::MEMORY_OP_SUCCESS)
            {
                return;
            }
            m_auxiliary_title[title.size()] = '\0';
            m_property.Title                = m_auxiliary_title;
        }
        else
        {
            m_property.Title = title.data();
        }
        glfwSetWindowTitle(m_native_window, m_property.Title);
    }

    bool GameWindow::IsVSyncEnable() const
    {
        return m_property.VSync;
    }

    void GameWindow::SetVSync(bool value)
    {
        m_property.VSync = value;
        if (value)
        {
            glfwSwapInterval(1);
        }
        else
        {
            glfwSwapInterval(0);
        }
    }

    void GameWindow::SetCallbackFunction(EventCallbackFn callback, void* context)
    {
        m_property.CallbackFn      = callback;
        m_property.CallbackContext = context;
    }

    GLFWwindow* GameWindow::GetNativeWindow() const
    {
        return m_native_window;
    }

    const WindowProperty& GameWindow::GetWindowProperty() const
    {
        return m_property;
    }

    void GameWindow::Initialize(Core::Memory::ArenaAllocator* arena, const WindowConfiguration& cfg)
    {
        m_configuration   = cfg;

        m_property.Height = cfg.Height;
        m_property.Width  = cfg.Width;
        m_property.Title  = cfg.Title.c_str();
        m_property.VSync  = cfg.EnableVsync;

        if (!m_glfw.Acquire())
        {
            ZENGINE_CORE_CRITICAL("Unable to initialize glfw..")
            ZENGINE_EXIT_FAILURE();
        }

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, cfg.Resizable ? GLFW_TRUE : GLFW_FALSE);

        glfwSetErrorCallback([](int error, const char* description) { ZENGINE_CORE_ERROR("GLFW error {}: {}", error, description) });

        m_native_window = glfwCreateWindow(m_property.Width, m_property.Height, m_property.Title, NULL, NULL);

        if (!m_native_window)
        {
            ZENGINE_CORE_CRITICAL("Failed to create GLFW Window")
            ZENGINE_EXIT_FAILURE();
        }

        {
            const auto* engine_context = Engine::GetContext();
            const auto  icon_path      = engine_context && engine_context->EngineAssetsNativeRoot ? (std::filesystem::path(engine_context->EngineAssetsNativeRoot) / "Settings/Icons/AppIconBadge.png").string() : std::string{};
#if !defined(__APPLE__)
#if defined(__linux__)
            // Wayland has no window-icon API; the compositor selects the icon.
            if (glfwGetPlatform() != GLFW_PLATFORM_WAYLAND)
#endif
            {
                int            w = 0, h = 0, channels = 0;
                unsigned char* pixels = stbi_load(icon_path.c_str(), &w, &h, &channels, STBI_rgb_alpha);
                if (pixels)
                {
                    GLFWimage icon{w, h, pixels};
                    glfwSetWindowIcon(m_native_window, 1, &icon);
                    stbi_image_free(pixels);
                }
            }
#else
            ZEngineSetDockIcon(icon_path.c_str());
#endif
        }

        // GetWidth/GetHeight describe physical framebuffer pixels, including before
        // the first resize callback (Retina and Wayland can already be scaled).
        int framebuffer_width = 0, framebuffer_height = 0;
        glfwGetFramebufferSize(m_native_window, &framebuffer_width, &framebuffer_height);
        m_property.SetWidth(static_cast<uint32_t>(framebuffer_width));
        m_property.SetHeight(static_cast<uint32_t>(framebuffer_height));

        uint32_t     count                  = 0;
        const char** extensions_layer_names = glfwGetRequiredInstanceExtensions(&count);
        RequiredExtensionLayers.init(arena, count, count);
        for (unsigned i = 0; i < count; ++i)
        {
            RequiredExtensionLayers[i] = extensions_layer_names[i];
        }

#ifdef _WIN32
        auto native_hwnd = glfwGetWin32Window(m_native_window);
        m_property.Dpi   = GetDpiForWindow(native_hwnd);
#endif // _WIN32

        float x_scale, y_scale;
        glfwGetWindowContentScale(m_native_window, &x_scale, &y_scale);
        m_property.DpiScale = x_scale;

        ZENGINE_CORE_INFO("Window created, Width = {0}, Height = {1}", m_property.Width, m_property.Height)

        // Initialize Input Devices (Keyboard, Mouse)
        Inputs::IDevice::Initialize(arena);

        ZENGINE_CORE_INFO("Input devices initialized")

        InstallEventCallbacks();

        if (cfg.Maximize)
        {
            glfwMaximizeWindow(m_native_window);
        }
#if defined(__APPLE__) && ZENGINE_PROFILING
        if (cfg.WaitForVisibleTestWindow)
        {
            // Test-only gate: pump platform events before the timed scene
            // admission, rather than crediting hidden-window frames as visible.
            const double deadline = glfwGetTime() + 15.0;
            while (ZEngineWindowOcclusionVisible(glfwGetCocoaWindow(m_native_window)) != 1 && glfwGetTime() < deadline && !glfwWindowShouldClose(m_native_window))
            {
                glfwWaitEventsTimeout(0.05);
            }
            if (ZEngineWindowOcclusionVisible(glfwGetCocoaWindow(m_native_window)) != 1)
            {
                ZENGINE_CORE_ERROR("Timed out waiting for the test window to become visible")
                ZENGINE_EXIT_FAILURE();
            }
        }
        m_previous_occlusion = ZEngineWindowOcclusionVisible(glfwGetCocoaWindow(m_native_window));
        m_log_test_occlusion = cfg.WaitForVisibleTestWindow;
        if (m_log_test_occlusion)
        {
            const auto now          = std::chrono::steady_clock::now().time_since_epoch();
            const auto timestamp_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
            ZENGINE_CORE_INFO("[CookedWindowVisibility] timestamp_ns={} visible={}", timestamp_ns, m_previous_occlusion < 0 ? 2 : m_previous_occlusion)
        }
        ZENGINE_PROFILE_VALUE("SceneLoad.Main.WindowOcclusionVisible", static_cast<double>(m_previous_occlusion < 0 ? 2 : m_previous_occlusion));
#endif
    }

    bool GameWindow::TryInitializeAuxiliary(const WindowConfiguration& cfg)
    {
        cstring title = cfg.Title.c_str();
        if (m_native_window || !cfg.Width || !cfg.Height || cfg.Width > static_cast<uint32_t>(std::numeric_limits<int>::max()) || cfg.Height > static_cast<uint32_t>(std::numeric_limits<int>::max()) || !title || ZEngine::Helpers::secure_strlen(title) >= sizeof(m_auxiliary_title))
        {
            return false;
        }
        if (!m_glfw.Acquire())
        {
            return false;
        }
        glfwDefaultWindowHints();
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, cfg.Resizable ? GLFW_TRUE : GLFW_FALSE);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        m_native_window = glfwCreateWindow(static_cast<int>(cfg.Width), static_cast<int>(cfg.Height), title, nullptr, nullptr);
        glfwDefaultWindowHints();
        if (!m_native_window)
        {
            m_glfw.Release();
            return false;
        }
        const auto title_length = ZEngine::Helpers::secure_strlen(title);
        ZEngine::Helpers::secure_memcpy(m_auxiliary_title, sizeof(m_auxiliary_title), title, title_length + 1);
        m_property.Title       = m_auxiliary_title;
        m_property.VSync       = cfg.EnableVsync;
        m_property.IsMinimized = false;
        m_property.LastCursorX = 0.0;
        m_property.LastCursorY = 0.0;
        m_last_frame_time      = 0.f;
        m_is_auxiliary         = true;
        int width              = 0;
        int height             = 0;
        glfwGetFramebufferSize(m_native_window, &width, &height);
        m_property.SetWidth(static_cast<uint32_t>(width));
        m_property.SetHeight(static_cast<uint32_t>(height));
        float x_scale = 1.f;
        float y_scale = 1.f;
        glfwGetWindowContentScale(m_native_window, &x_scale, &y_scale);
        m_property.DpiScale = x_scale;
#ifdef _WIN32
        m_property.Dpi = GetDpiForWindow(glfwGetWin32Window(m_native_window));
#endif
        InstallEventCallbacks();
        return true;
    }

    bool GameWindow::ShowAuxiliary()
    {
        if (!m_is_auxiliary || !m_native_window)
        {
            return false;
        }
        glfwShowWindow(m_native_window);
        return true;
    }

    void GameWindow::InstallEventCallbacks()
    {
        glfwSetWindowUserPointer(m_native_window, &m_property);

        glfwSetFramebufferSizeCallback(m_native_window, GameWindow::__OnGlfwFrameBufferSizeChanged);

        glfwSetWindowCloseCallback(m_native_window, GameWindow::__OnGlfwWindowClose);
        glfwSetWindowSizeCallback(m_native_window, GameWindow::__OnGlfwWindowResized);
        glfwSetWindowMaximizeCallback(m_native_window, GameWindow::__OnGlfwWindowMaximized);
        glfwSetWindowIconifyCallback(m_native_window, GameWindow::__OnGlfwWindowMinimized);
        glfwSetWindowFocusCallback(m_native_window, GameWindow::__OnGlfwWindowFocus);

        glfwSetMouseButtonCallback(m_native_window, GameWindow::__OnGlfwMouseButtonRaised);
        glfwSetScrollCallback(m_native_window, GameWindow::__OnGlfwMouseScrollRaised);
        glfwSetKeyCallback(m_native_window, GameWindow::__OnGlfwKeyboardRaised);

        glfwSetCursorPosCallback(m_native_window, GameWindow::__OnGlfwCursorMoved);
        glfwSetCharCallback(m_native_window, GameWindow::__OnGlfwTextInputRaised);
        glfwSetDropCallback(m_native_window, GameWindow::__OnGlfwFilesDropped);
    }

    void GameWindow::PollEvent()
    {
        if (!m_native_window)
        {
            return;
        }
        GLFWRuntime::PollEvents();
#if defined(__APPLE__) && ZENGINE_PROFILING
        const int visible = ZEngineWindowOcclusionVisible(glfwGetCocoaWindow(m_native_window));
        if (visible != m_previous_occlusion)
        {
            m_previous_occlusion = visible;
            if (m_log_test_occlusion)
            {
                const auto now          = std::chrono::steady_clock::now().time_since_epoch();
                const auto timestamp_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
                ZENGINE_CORE_INFO("[CookedWindowVisibility] timestamp_ns={} visible={}", timestamp_ns, visible < 0 ? 2 : visible)
            }
            ZENGINE_PROFILE_VALUE("SceneLoad.Main.WindowOcclusionVisible", static_cast<double>(visible < 0 ? 2 : visible));
        }
#endif
    }

    float GameWindow::GetTime()
    {
        return (float) glfwGetTime();
    }

    float GameWindow::GetDeltaTime()
    {
        float time        = GetTime();
        m_delta_time      = time - m_last_frame_time;
        m_last_frame_time = time;
        return m_delta_time;
    }

    void GameWindow::__OnGlfwFrameBufferSizeChanged(GLFWwindow* window, int width, int height)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property)
        {
            property->SetWidth(width);
            property->SetHeight(height);
        }
    }

    void GameWindow::__OnGlfwWindowClose(GLFWwindow* window)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property && property->CallbackFn)
        {
            WindowClosedEvent e;
            property->DispatchEvent(e);
        }
    }

    void GameWindow::__OnGlfwFilesDropped(GLFWwindow* window, int count, const char** paths)
    {
        auto* property = static_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property && property->CallbackFn && count > 0 && paths)
        {
            double x = 0.0, y = 0.0;
            glfwGetCursorPos(window, &x, &y);
            Events::WindowFilesDroppedEvent event({paths, static_cast<size_t>(count)}, x, y);
            property->DispatchEvent(event);
        }
    }

    void GameWindow::__OnGlfwWindowResized(GLFWwindow* window, int width, int height)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property && property->CallbackFn)
        {
            WindowResizedEvent e{static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
            property->DispatchEvent(e);
        }
    }

    void GameWindow::__OnGlfwWindowMaximized(GLFWwindow* window, int maximized)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property && property->CallbackFn)
        {
            if (maximized == GLFW_TRUE)
            {
                WindowMaximizedEvent e;
                property->DispatchEvent(e);
                return;
            }

            WindowRestoredEvent e;
            property->DispatchEvent(e);
        }
    }

    void GameWindow::__OnGlfwWindowMinimized(GLFWwindow* window, int minimized)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property && property->CallbackFn)
        {
            if (minimized == GLFW_TRUE)
            {
                if (auto* input = FrameInputFor(window))
                {
                    input->SetWindowFocused(false);
                }
                WindowMinimizedEvent e;
                property->DispatchEvent(e);
                return;
            }
            WindowRestoredEvent e;
            property->DispatchEvent(e);
        }
    }

    void GameWindow::__OnGlfwWindowFocus(GLFWwindow* window, int focused)
    {
        if (auto* input = FrameInputFor(window))
        {
            input->SetWindowFocused(focused == GLFW_TRUE);
        }
        // Preserve the edge as well as the current level. A loss and regain can
        // both arrive inside one glfwPollEvents call, before the next app update.
        auto* property = static_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (!property || !property->CallbackFn)
        {
            return;
        }
        if (focused == GLFW_TRUE)
        {
            WindowFocusGainedEvent event = {};
            property->DispatchEvent(event);
        }
        else
        {
            WindowFocusLostEvent event = {};
            property->DispatchEvent(event);
        }
    }

    void GameWindow::__OnGlfwMouseButtonRaised(GLFWwindow* window, int button, int action, int mods)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property && property->CallbackFn)
        {
            if (action == GLFW_PRESS)
            {
                MouseButtonPressedEvent e{static_cast<Inputs::GlfwKeyCode>(button)};
                property->DispatchEvent(e);
                return;
            }

            MouseButtonReleasedEvent e{static_cast<Inputs::GlfwKeyCode>(button)};
            property->DispatchEvent(e);
        }
    }

    void GameWindow::__OnGlfwMouseScrollRaised(GLFWwindow* window, double xoffset, double yoffset)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property)
        {
            if (auto* input = FrameInputFor(window))
            {
                input->AccumulateScroll(yoffset);
            }
            MouseButtonWheelEvent e{xoffset, yoffset};
            if (property->CallbackFn)
            {
                property->DispatchEvent(e);
            }
        }
    }

    void GameWindow::__OnGlfwCursorMoved(GLFWwindow* window, double xpos, double ypos)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property)
        {
            if (auto* input = FrameInputFor(window))
            {
                input->AccumulateCursorPosition(xpos, ypos);
            }

            double xoffset        = xpos - property->LastCursorX;
            double yoffset        = ypos - property->LastCursorY;
            property->LastCursorX = xpos;
            property->LastCursorY = ypos;
            MouseButtonMovedEvent e{xpos, ypos, xoffset, yoffset};
            if (property->CallbackFn)
            {
                property->DispatchEvent(e);
            }
        }
    }

    void GameWindow::__OnGlfwTextInputRaised(GLFWwindow* window, unsigned int character)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (property && property->CallbackFn)
        {
            char       bytes[4] = {};
            const auto length   = Helpers::EncodeUTF8(character, bytes);
            if (length)
            {
                TextInputEvent e{std::string_view(bytes, length)};
                property->DispatchEvent(e);
            }
        }
    }

    void GameWindow::__OnGlfwKeyboardRaised(GLFWwindow* window, int key, int scancode, int action, int mods)
    {
        WindowProperty* property = reinterpret_cast<WindowProperty*>(glfwGetWindowUserPointer(window));
        if (!property || !property->CallbackFn)
        {
            return;
        }

        if (action == GLFW_PRESS)
        {
            KeyPressedEvent e{static_cast<Inputs::GlfwKeyCode>(key), 0};
            property->DispatchEvent(e);
        }

        if (action == GLFW_RELEASE)
        {
            KeyReleasedEvent e{static_cast<Inputs::GlfwKeyCode>(key)};
            property->DispatchEvent(e);
        }

        if (action == GLFW_REPEAT)
        {
            KeyPressedEvent e{static_cast<Inputs::GlfwKeyCode>(key), 1};
            property->DispatchEvent(e);
        }
    }

    FileDialogRequest GameWindow::OpenFileDialogAsync(std::span<std::string_view> type_filters, std::string_view default_dir, std::string_view message)
    {
        return FileDialogAsync(false, type_filters, default_dir, {}, message);
    }

    FileDialogRequest GameWindow::SaveFileDialogAsync(std::span<std::string_view> type_filters, std::string_view default_dir, std::string_view filename, std::string_view message)
    {
        return FileDialogAsync(true, type_filters, default_dir, filename, message);
    }

    FileDialogRequest GameWindow::FileDialogAsync(bool save, std::span<std::string_view> type_filters, std::string_view default_dir, std::string_view filename, std::string_view message)
    {
        return Platform::ShowDesktopFileDialog(m_native_window, save, type_filters, default_dir, filename, message);
    }

    bool GameWindow::CreateSurface(VkInstance instance, VkSurfaceKHR* out_window_surface)
    {
        if (!m_native_window || !instance || !out_window_surface)
        {
            return false;
        }
        const VkResult result = glfwCreateWindowSurface(instance, m_native_window, nullptr, out_window_surface);
#if defined(__APPLE__)
        if (result == VK_SUCCESS)
        {
            // GLFW creates a layer explicitly. MoltenVK recommends that its
            // hosting view be the delegate for correct display timing.
            const int delegate_state = ZEngineConfigureMetalLayerDelegate(glfwGetCocoaWindow(m_native_window));
            ZENGINE_CORE_INFO("[MacOSSurface] metal_layer_delegate_state={}", delegate_state)
        }
#endif
        return (result == VK_SUCCESS);
    }

    GameWindow::~GameWindow()
    {
        Deinitialize();
    }

    void GameWindow::SetLiveResizeCallback(LiveResizeCallback callback, void* context)
    {
        if (!m_native_window)
        {
            return;
        }
#if defined(__APPLE__)
        SetNativeLiveResizeCallback(glfwGetCocoaWindow(m_native_window), callback, context);
#elif defined(_WIN32)
        SetNativeLiveResizeCallback(glfwGetWin32Window(m_native_window), callback, context);
#else
        (void) callback;
        (void) context;
#endif
    }

    void GameWindow::Deinitialize()
    {
        if (m_native_window)
        {
            SetLiveResizeCallback(nullptr, nullptr);
            GLFWRuntime::ResetZUITextInput(m_native_window);
            glfwDestroyWindow(m_native_window);
            m_native_window = nullptr;
        }
        m_is_auxiliary = false;
        m_glfw.Release();
    }

    uint32_t GameWindow::GetHeight() const
    {
        return m_property.Height;
    }

    bool GameWindow::OnWindowClosed(WindowClosedEvent& event)
    {
        // GLFW sets this flag before the callback. The application may defer or
        // reject closing; keep the live window until Engine approves shutdown.
        glfwSetWindowShouldClose(m_native_window, GLFW_FALSE);
        if (m_is_auxiliary)
        {
            return false;
        }
        ZENGINE_CORE_INFO("Window close requested")

        Event::EngineClosedEvent e(event.GetName());
        Core::EventDispatcher    event_dispatcher(e);
        event_dispatcher.Dispatch<Event::EngineClosedEvent>(std::bind(&Engine::OnEngineClosed, std::placeholders::_1));
        return true;
    }

    bool GameWindow::OnWindowResized(WindowResizedEvent&)
    {
        return false;
    }

    bool GameWindow::OnWindowMinimized(WindowMinimizedEvent& event)
    {
        ZENGINE_CORE_INFO("Window has been minimized")

        m_property.IsMinimized = true;
        return false;
    }

    bool GameWindow::OnWindowMaximized(WindowMaximizedEvent& event)
    {
        ZENGINE_CORE_INFO("Window has been maximized")

        m_property.IsMinimized = false;
        return false;
    }

    bool GameWindow::OnWindowRestored(WindowRestoredEvent& event)
    {
        ZENGINE_CORE_INFO("Window has been restored")

        m_property.IsMinimized = false;
        return false;
    }

    bool GameWindow::OnEvent(Core::CoreEvent& event)
    {
        Core::EventDispatcher event_dispatcher(event);
        event_dispatcher.Dispatch<WindowClosedEvent>(std::bind(&GameWindow::OnWindowClosed, this, std::placeholders::_1));
        event_dispatcher.Dispatch<WindowResizedEvent>(std::bind(&GameWindow::OnWindowResized, this, std::placeholders::_1));

        event_dispatcher.Dispatch<WindowMinimizedEvent>(std::bind(&GameWindow::OnWindowMinimized, this, std::placeholders::_1));
        event_dispatcher.Dispatch<WindowMaximizedEvent>(std::bind(&GameWindow::OnWindowMaximized, this, std::placeholders::_1));
        event_dispatcher.Dispatch<WindowRestoredEvent>(std::bind(&GameWindow::OnWindowRestored, this, std::placeholders::_1));

        return true;
    }
} // namespace ZEngine::Windows
