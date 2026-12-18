#pragma once
#include <GLFW/glfw3.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Windows/CoreWindow.h>
#include <ZEngine/Windows/GLFWRuntime.h>
#include <ZEngine/Windows/Platform/NativeLiveResize.h>
#include <ZEngine/Windows/WindowConfiguration.h>
#include <ZEngine/ZEngineDef.h>

namespace ZEngine::Windows
{
    class GameWindow : public CoreWindow
    {
    public:
        GameWindow() {}
        virtual ~GameWindow();

        uint32_t                                    GetHeight() const override;
        uint32_t                                    GetWidth() const override;
        Core::Containers::StringView                GetTitle() const override;
        bool                                        IsMinimized() const override;
        void                                        RequestRestore() override;
        void                                        SetTitle(Core::Containers::StringView title) override;
        bool                                        IsVSyncEnable() const override;
        void                                        SetVSync(bool value) override;
        void                                        SetCallbackFunction(EventCallbackFn callback, void* context = nullptr) override;
        GLFWwindow*                                 GetNativeWindow() const override;
        virtual const WindowProperty&               GetWindowProperty() const override;

        virtual void                                Initialize(Core::Memory::ArenaAllocator* arena, const WindowConfiguration& cfg);
        /// Create a hidden auxiliary window. The caller owns its Vulkan surface
        /// and must retire that surface before Deinitialize().
        [[nodiscard]] bool                          TryInitializeAuxiliary(const WindowConfiguration& cfg);
        /// Request that a prepared auxiliary window be shown. The platform may
        /// still decide whether and where it becomes visible.
        [[nodiscard]] bool                          ShowAuxiliary();
        /// A paint callback during native modal resize tracking, on the UI thread.
        void                                        SetLiveResizeCallback(LiveResizeCallback callback, void* context);
        void                                        Deinitialize() override;

        virtual void                                PollEvent() override;
        virtual float                               GetTime() override;
        virtual float                               GetDeltaTime() override;

        virtual ZEngine::Windows::FileDialogRequest OpenFileDialogAsync(std::span<std::string_view> type_filters = {}, std::string_view default_dir = {}, std::string_view message = {}) override;
        virtual ZEngine::Windows::FileDialogRequest SaveFileDialogAsync(std::span<std::string_view> type_filters = {}, std::string_view default_dir = {}, std::string_view filename = {}, std::string_view message = {}) override;

        virtual bool                                CreateSurface(VkInstance instance, VkSurfaceKHR* out_window_surface) override;

    public:
        bool OnEvent(Core::CoreEvent& event) override;

    protected:
        virtual bool OnWindowClosed(Events::WindowClosedEvent&) override;
        virtual bool OnWindowResized(Events::WindowResizedEvent&) override;
        virtual bool OnWindowMinimized(Events::WindowMinimizedEvent&) override;
        virtual bool OnWindowMaximized(Events::WindowMaximizedEvent&) override;
        virtual bool OnWindowRestored(Events::WindowRestoredEvent&) override;

        static void  __OnGlfwWindowClose(GLFWwindow*);
        static void  __OnGlfwWindowResized(GLFWwindow*, int width, int height);
        static void  __OnGlfwWindowMaximized(GLFWwindow*, int maximized);
        static void  __OnGlfwWindowMinimized(GLFWwindow*, int minimized);
        static void  __OnGlfwWindowFocus(GLFWwindow*, int focused);
        static void  __OnGlfwFilesDropped(GLFWwindow*, int count, const char** paths);

        static void  __OnGlfwMouseButtonRaised(GLFWwindow*, int button, int action, int mods);
        static void  __OnGlfwMouseScrollRaised(GLFWwindow*, double xoffset, double yoffset);
        static void  __OnGlfwCursorMoved(GLFWwindow*, double xpos, double ypos);
        static void  __OnGlfwTextInputRaised(GLFWwindow*, unsigned int character);

        static void  __OnGlfwKeyboardRaised(GLFWwindow*, int key, int scancode, int action, int mods);

        static void  __OnGlfwFrameBufferSizeChanged(GLFWwindow*, int width, int height);

    private:
        ZEngine::Windows::FileDialogRequest FileDialogAsync(bool save, std::span<std::string_view> type_filters, std::string_view default_dir, std::string_view filename, std::string_view message);
        void                                InstallEventCallbacks();
        GLFWwindow*                         m_native_window        = nullptr;
        GLFWRuntime                         m_glfw                 = {};
        float                               m_last_frame_time      = 0.f;
        bool                                m_is_auxiliary         = false;
        char                                m_auxiliary_title[256] = {};
#if defined(__APPLE__) && ZENGINE_PROFILING
        int  m_previous_occlusion = -2;
        bool m_log_test_occlusion = false;
#endif
    };

} // namespace ZEngine::Windows
