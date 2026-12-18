#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#if defined(__APPLE__)
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>
#include <ZEngine/Windows/Platform/MacOSTextInput.h>
#elif defined(_WIN32)
#include <GLFW/glfw3native.h>
#include <ZEngine/Windows/Platform/Win32TextInput.h>
#elif defined(__linux__)
#include <ZEngine/Windows/Platform/WaylandTextInput.h>
#include <ZEngine/Windows/Platform/X11TextInput.h>
#endif
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/Windows/GLFWRuntime.h>

namespace ZEngine::Windows
{
    // GLFW creation, event polling and termination run on the main thread.
    static uint32_t s_runtime_leases              = 0;
    static uint64_t s_monitor_connection_revision = 0;
    static bool     s_polling_events              = false;

    struct StandardCursor
    {
        int         Shape     = 0;
        GLFWcursor* Handle    = nullptr;
        bool        Attempted = false;
    };
    static StandardCursor s_cursors[] = {
        {},
        {GLFW_CROSSHAIR_CURSOR},
        {GLFW_RESIZE_EW_CURSOR},
        {GLFW_RESIZE_NS_CURSOR},
    };

    GLFWRuntime::~GLFWRuntime()
    {
        Release();
    }

    bool GLFWRuntime::Acquire()
    {
        if (m_acquired)
        {
            return true;
        }
        if (s_runtime_leases == 0)
        {
            // Share the engine's loader rather than letting GLFW load another one.
            glfwInitVulkanLoader(vkGetInstanceProcAddr);
            if (glfwInit() != GLFW_TRUE)
            {
                return false;
            }
#if defined(__linux__)
            if (glfwGetPlatform() == GLFW_PLATFORM_X11)
            {
                InstallX11TextInput();
            }
#endif
            glfwSetMonitorCallback([](GLFWmonitor*, int) { ++s_monitor_connection_revision; });
        }
        ++s_runtime_leases;
        m_acquired = true;
        return true;
    }

    void GLFWRuntime::Release()
    {
        if (!m_acquired)
        {
            return;
        }
        m_acquired = false;
        if (--s_runtime_leases == 0)
        {
            glfwSetMonitorCallback(nullptr);
            glfwSetErrorCallback(nullptr);
#if defined(__linux__)
            ShutdownWaylandTextInput();
#endif
            glfwTerminate();
            for (auto& cursor : s_cursors)
            {
                cursor.Handle    = nullptr;
                cursor.Attempted = false;
            }
        }
    }

    uint64_t GLFWRuntime::MonitorConnectionRevision()
    {
        return s_monitor_connection_revision;
    }
    void GLFWRuntime::PollEvents()
    {
        s_polling_events = true;
        glfwPollEvents();
        s_polling_events = false;
    }

    bool GLFWRuntime::IsPollingEvents()
    {
        return s_polling_events;
    }

    static void UpdateZUITextInput(GLFWwindow* window, UI::ZUIContext* context)
    {
#if defined(__APPLE__)
        UpdateMacOSTextInput(glfwGetCocoaWindow(window), context);
#elif defined(_WIN32)
        UpdateWin32TextInput(glfwGetWin32Window(window), context);
#elif defined(__linux__)
        if (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND)
        {
            UpdateWaylandTextInput(window, context);
        }
        else if (glfwGetPlatform() == GLFW_PLATFORM_X11)
        {
            UpdateX11TextInput(window, context);
        }
#endif
    }

    void GLFWRuntime::ResetZUITextInput(GLFWwindow* window)
    {
        if (window)
        {
            UpdateZUITextInput(window, nullptr);
        }
    }

    void GLFWRuntime::ApplyZUIOutput(GLFWwindow* window, UI::ZUIContext* context)
    {
        if (!window || !context)
        {
            return;
        }
        if (context->ClipboardWrite[0] != '\0')
        {
            glfwSetClipboardString(window, context->ClipboardWrite);
            context->ClipboardWrite[0] = '\0';
        }

        auto& cursor = s_cursors[static_cast<uint8_t>(context->Cursor)];
        if (cursor.Shape && !cursor.Attempted)
        {
            cursor.Handle    = glfwCreateStandardCursor(cursor.Shape);
            cursor.Attempted = true;
        }
        glfwSetCursor(window, cursor.Handle);
        UpdateZUITextInput(window, context);
    }
} // namespace ZEngine::Windows
