#pragma once
#include <ZEngine/Controllers/CameraControllerTypeEnums.h>
#include <ZEngine/Controllers/IController.h>
#include <ZEngine/Rendering/Cameras/Camera.h>
#include <ZEngine/Windows/CoreWindow.h>

namespace ZEngine::Controllers
{

    struct ICameraController : public IController
    {
        ICameraController();
        virtual ~ICameraController();

        virtual Core::Maths::Vec3f            GetPosition() const                             = 0;
        virtual void                          SetPosition(const Core::Maths::Vec3f& position) = 0;
        /// @brief Explicit editor-view choice; unsupported controllers preserve their camera.
        [[nodiscard]] virtual bool            SetProjectionType(Rendering::Cameras::CameraType type);
        virtual Rendering::Cameras::CameraPtr GetCamera() const                                       = 0;
        virtual void                          Update(Core::TimeStep dt)                               = 0;
        virtual bool                          OnEvent(Core::CoreEvent&)                               = 0;

        virtual void                          SetViewport(float logicalW, float logicalH)             = 0;
        virtual void                          SetViewportOrigin(float x, float y)                     = 0;
        /// @brief Notify the controller of the viewport's screen rect each frame.
        ///        Used for self-contained hover detection — no ZUI hit-test dependency.
        /// @param x0 Left edge in GLFW window coordinates.
        /// @param y0 Top edge in GLFW window coordinates.
        /// @param x1 Right edge in GLFW window coordinates.
        /// @param y1 Bottom edge in GLFW window coordinates.
        virtual void                          SetViewportRect(float x0, float y0, float x1, float y1) = 0;
        /// @brief Converts UI bounds and extent to the same window coordinates as cursor input.
        /// @param input_scale UI coordinates per GLFW window coordinate, independently per axis.
        void                                  SetViewportFromUI(const float rect[4], const float input_scale[2]);
        /// @brief Inform the controller that the UI owns one or both input channels.
        /// @param pointer_captured True while a non-viewport UI control owns pointer input.
        /// @param keyboard_captured True while a UI control, popup, or modal owns keyboard input.
        virtual void                          SetInputCapture(bool pointer_captured, bool keyboard_captured);
        /// Cancel cursor capture and prevent held inputs from crossing a world transition.
        virtual void                          ResetForInputTransition();
        void                                  SetInputWindow(Windows::CoreWindow* window);
        virtual void                          ResumeEventProcessing() = 0;
        virtual void                          PauseEventProcessing()  = 0;

        CameraControllerType                  GetControllerType() const;

    protected:
        CameraControllerType   m_controller_type{CameraControllerType::UNDEFINED};
        Windows::CoreWindowPtr m_window = nullptr;
    };
    ZDEFINE_PTR(ICameraController);
} // namespace ZEngine::Controllers
