#include <ZEngine/Windows/WindowProperty.h>

namespace ZEngine::Windows
{
    WindowProperty::WindowProperty(unsigned int width, unsigned int height, cstring title) : Title(title), Width(width), Height(height)
    {
        UpdateAspectRatio();
    }

    WindowProperty::~WindowProperty() = default;

    void WindowProperty::SetWidth(unsigned int width)
    {
        Width = width;
        UpdateAspectRatio();
    }

    void WindowProperty::SetHeight(unsigned int height)
    {
        Height = height;
        UpdateAspectRatio();
    }

    void WindowProperty::DispatchEvent(Core::CoreEvent& event) const
    {
        if (CallbackFn)
        {
            CallbackFn(event, CallbackContext);
        }
    }

    void WindowProperty::UpdateAspectRatio()
    {
        AspectRatio = Height ? static_cast<float>(Width) / static_cast<float>(Height) : 0.f;
    }
} // namespace ZEngine::Windows
