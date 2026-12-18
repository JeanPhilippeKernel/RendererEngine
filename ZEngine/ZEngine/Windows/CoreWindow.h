#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/Strings.h>
#include <ZEngine/Core/CoreEvent.h>
#include <ZEngine/Core/EventDispatcher.h>
#include <ZEngine/Core/IEventable.h>
#include <ZEngine/Core/IInitializable.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/TimeStep.h>
#include <ZEngine/Windows/FileDialogRequest.h>
#include <ZEngine/Windows/Inputs/IInputEventCallback.h>
#include <ZEngine/Windows/WindowConfiguration.h>
#include <ZEngine/Windows/WindowProperty.h>
#include <vulkan/vulkan_core.h>
#include <span>

struct GLFWwindow;

namespace ZEngine::Windows
{
    class CoreWindow : public Inputs::IWindowEventCallback, public Core::IEventable
    {

    public:
        using EventCallbackFn = WindowEventCallback;

    public:
        CoreWindow() {}
        CoreWindow(const WindowConfiguration& cfg);
        virtual ~CoreWindow();

        Core::Containers::Array<const char*>        RequiredExtensionLayers                      = {};

        virtual uint32_t                            GetHeight() const                            = 0;
        virtual uint32_t                            GetWidth() const                             = 0;
        virtual Core::Containers::StringView        GetTitle() const                             = 0;
        virtual void                                SetTitle(Core::Containers::StringView title) = 0;
        virtual bool                                IsMinimized() const                          = 0;
        /// Restore a minimized window and request focus for a user-initiated decision.
        /// The window manager can defer or refuse the request.
        virtual void                                RequestRestore() {}

        virtual bool                                IsVSyncEnable() const                                                                                                                                                = 0;
        virtual void                                SetVSync(bool value)                                                                                                                                                 = 0;
        virtual void                                SetCallbackFunction(EventCallbackFn callback, void* context = nullptr)                                                                                               = 0;
        virtual const WindowProperty&               GetWindowProperty() const                                                                                                                                            = 0;

        virtual bool                                CreateSurface(VkInstance instance, VkSurfaceKHR* out_window_surface)                                                                                                 = 0;
        virtual GLFWwindow*                         GetNativeWindow() const                                                                                                                                              = 0;

        virtual ZEngine::Windows::FileDialogRequest OpenFileDialogAsync(std::span<std::string_view> type_filters = {}, std::string_view default_dir = {}, std::string_view message = {})                                 = 0;
        /// Native save picker, including overwrite confirmation and explicit cancellation/failure.
        virtual ZEngine::Windows::FileDialogRequest SaveFileDialogAsync(std::span<std::string_view> type_filters = {}, std::string_view default_dir = {}, std::string_view filename = {}, std::string_view message = {}) = 0;

        virtual void                                PollEvent()                                                                                                                                                          = 0;
        virtual float                               GetTime()                                                                                                                                                            = 0;
        virtual float                               GetDeltaTime()                                                                                                                                                       = 0;

        virtual void                                Deinitialize() {}

    protected:
        Core::TimeStep      m_delta_time    = {};
        WindowProperty      m_property      = {};
        WindowConfiguration m_configuration = {};
    };
    ZDEFINE_PTR(CoreWindow);
} // namespace ZEngine::Windows
