#pragma once
#include <cstdint>

struct GLFWwindow;

namespace ZEngine::UI
{
    struct ZUIContext;
}

namespace ZEngine::Windows
{
    /// Main-thread lease on GLFW's process-wide lifetime. Each window owner
    /// must destroy its windows and surfaces before releasing its lease.
    struct GLFWRuntime
    {
        GLFWRuntime() = default;
        ~GLFWRuntime();
        GLFWRuntime(const GLFWRuntime&)                             = delete;
        GLFWRuntime&                  operator=(const GLFWRuntime&) = delete;

        [[nodiscard]] bool            Acquire();
        void                          Release();

        // Read on the main thread after GLFW dispatches monitor events.
        [[nodiscard]] static uint64_t MonitorConnectionRevision();
        static void                   PollEvents();
        [[nodiscard]] static bool     IsPollingEvents();
        static void                   ResetZUITextInput(GLFWwindow* window);
        static void                   ApplyZUIOutput(GLFWwindow* window, UI::ZUIContext* context);

    private:
        bool m_acquired = false;
    };
} // namespace ZEngine::Windows
