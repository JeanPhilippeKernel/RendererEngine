#pragma once
#include <ZEngine/Core/Containers/Strings.h>
#include <ZEngine/Core/CoreEvent.h>

namespace ZEngine::Windows
{
    using WindowEventCallback = void (*)(Core::CoreEvent& event, void* context);

    struct WindowProperty
    {
        cstring             Title{};
        WindowEventCallback CallbackFn{nullptr};
        void*               CallbackContext{nullptr};
        double              LastCursorX{0.0};
        double              LastCursorY{0.0};
        unsigned int        Width{0}, Height{0};
        int                 Dpi{0};
        float               AspectRatio{0.0f};
        float               DpiScale{0};
        bool                VSync{true};
        bool                IsMinimized{false};

        WindowProperty(unsigned int width = 1080, unsigned int height = 800, cstring title = "Engine Window");
        ~WindowProperty();

        void SetWidth(unsigned int w);
        void SetHeight(unsigned int h);
        void DispatchEvent(Core::CoreEvent& event) const;

    private:
        void UpdateAspectRatio();
    };
} // namespace ZEngine::Windows
