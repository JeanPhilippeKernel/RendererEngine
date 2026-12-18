#pragma once
#include <cstdint>

struct GLFWwindow;
struct xcb_connection_t;

namespace ZEngine::Windows
{
    struct X11BitmapTarget
    {
        uint32_t Window = 0;
        uint8_t  Depth  = 0;
    };

    [[nodiscard]] X11BitmapTarget GetX11BitmapTarget(GLFWwindow* window);

    // Owned by the detached presentation worker. The native window outlives
    // the worker and the connection is separate from GLFW's event connection.
    struct X11Bitmap
    {
        X11Bitmap() = default;
        ~X11Bitmap();
        X11Bitmap(const X11Bitmap&)                    = delete;
        X11Bitmap&         operator=(const X11Bitmap&) = delete;

        [[nodiscard]] bool Present(X11BitmapTarget target, const uint8_t* pixels, uint32_t width, uint32_t height);

    private:
        [[nodiscard]] bool Open(X11BitmapTarget target);
        xcb_connection_t*  m_connection = nullptr;
        uint32_t           m_gc         = 0;
    };
} // namespace ZEngine::Windows
