#include <ZEngine/Controllers/ICameraController.h>
#include <cmath>

namespace ZEngine::Controllers
{
    ICameraController::ICameraController()  = default;
    ICameraController::~ICameraController() = default;

    bool ICameraController::SetProjectionType(Rendering::Cameras::CameraType)
    {
        return false;
    }

    void ICameraController::SetViewportFromUI(const float rect[4], const float input_scale[2])
    {
        const float sx = std::isfinite(input_scale[0]) && input_scale[0] > 0.f ? input_scale[0] : 1.f;
        const float sy = std::isfinite(input_scale[1]) && input_scale[1] > 0.f ? input_scale[1] : 1.f;
        const float x0 = rect[0] / sx;
        const float y0 = rect[1] / sy;
        const float x1 = rect[2] / sx;
        const float y1 = rect[3] / sy;
        SetViewportRect(x0, y0, x1, y1);
        if (x1 > x0 && y1 > y0)
        {
            SetViewport(x1 - x0, y1 - y0);
        }
    }

    void ICameraController::SetInputCapture(bool, bool) {}

    void ICameraController::ResetForInputTransition() {}

    void ICameraController::SetInputWindow(Windows::CoreWindow* window)
    {
        if (m_window != window)
        {
            ResetForInputTransition();
            m_window = window;
        }
    }

    CameraControllerType ICameraController::GetControllerType() const
    {
        return m_controller_type;
    }
} // namespace ZEngine::Controllers
