#include <ZEngine/Windows/Platform/Win32Bitmap.h>

#if defined(_WIN32)
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <windows.h>
#include <limits>
#endif

namespace ZEngine::Windows
{
#if defined(_WIN32)
    struct WindowDpiContext
    {
        explicit WindowDpiContext(HWND window)
        {
            const auto context = GetWindowDpiAwarenessContext(window);
            if (context && !AreDpiAwarenessContextsEqual(context, GetThreadDpiAwarenessContext()))
            {
                Previous = SetThreadDpiAwarenessContext(context);
            }
        }

        ~WindowDpiContext()
        {
            if (Previous)
            {
                SetThreadDpiAwarenessContext(Previous);
            }
        }

        WindowDpiContext(const WindowDpiContext&)                = delete;
        WindowDpiContext&     operator=(const WindowDpiContext&) = delete;

        DPI_AWARENESS_CONTEXT Previous                           = nullptr;
    };

    void* GetWin32BitmapWindow(GLFWwindow* window)
    {
        return window ? glfwGetWin32Window(window) : nullptr;
    }

    bool PresentWin32Bitmap(void* native_window, const uint8_t* pixels, uint32_t width, uint32_t height)
    {
        constexpr auto coordinate_limit = static_cast<uint32_t>(std::numeric_limits<LONG>::max());
        const auto     window           = static_cast<HWND>(native_window);
        if (!window || !pixels || !width || !height || width > coordinate_limit || height > coordinate_limit)
        {
            return false;
        }

        // Match the window thread's DPI context so client coordinates and
        // the drawing context use the same units as GLFW's framebuffer.
        const WindowDpiContext dpi(window);
        RECT                   client = {};
        if (!GetClientRect(window, &client))
        {
            return false;
        }
        if (IsIconic(window) || client.right != static_cast<LONG>(width) || client.bottom != static_cast<LONG>(height))
        {
            // A resize can supersede the frame while the GPU copies it.
            return true;
        }

        BITMAPINFO info              = {};
        info.bmiHeader.biSize        = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth       = static_cast<LONG>(width);
        info.bmiHeader.biHeight      = -static_cast<LONG>(height);
        info.bmiHeader.biPlanes      = 1;
        info.bmiHeader.biBitCount    = 32;
        info.bmiHeader.biCompression = BI_RGB;

        // GLFW uses CS_OWNDC. Ask for an independent cached DC so the worker
        // has no access to the window thread's private drawing context.
        const HDC dc                 = GetDCEx(window, nullptr, DCX_CACHE | DCX_CLIPCHILDREN | DCX_CLIPSIBLINGS);
        if (!dc)
        {
            return false;
        }

        const int  copied    = StretchDIBits(dc, 0, 0, client.right, client.bottom, 0, 0, client.right, client.bottom, pixels, &info, DIB_RGB_COLORS, SRCCOPY);
        const bool completed = GdiFlush() != FALSE;
        ReleaseDC(window, dc);
        // A fully clipped window can legitimately have zero copied scanlines.
        return completed && copied != static_cast<int>(GDI_ERROR);
    }
#else
    void* GetWin32BitmapWindow(GLFWwindow*)
    {
        return nullptr;
    }
    bool PresentWin32Bitmap(void*, const uint8_t*, uint32_t, uint32_t)
    {
        return false;
    }
#endif
} // namespace ZEngine::Windows
