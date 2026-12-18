#include <ZEngine/Windows/Platform/X11Bitmap.h>

#if defined(__linux__)
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <xcb/xcb.h>
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <memory>
#endif

namespace ZEngine::Windows
{
#if defined(__linux__)
    X11Bitmap::~X11Bitmap()
    {
        if (m_connection)
        {
            xcb_disconnect(m_connection);
        }
    }

    X11BitmapTarget GetX11BitmapTarget(GLFWwindow* window)
    {
        if (!window || glfwGetPlatform() != GLFW_PLATFORM_X11)
        {
            return {};
        }

        auto*             display    = glfwGetX11Display();
        const auto        native     = glfwGetX11Window(window);
        XWindowAttributes attributes = {};
        if (!native || !XGetWindowAttributes(display, native, &attributes) || ImageByteOrder(display) != LSBFirst || attributes.depth < 24)
        {
            return {};
        }
        const auto& visual = *attributes.visual;
        if (visual.c_class != TrueColor || visual.red_mask != 0x00ff0000 || visual.green_mask != 0x0000ff00 || visual.blue_mask != 0x000000ff)
        {
            return {};
        }

        int                                                    count = 0;
        std::unique_ptr<XPixmapFormatValues, decltype(&XFree)> formats(XListPixmapFormats(display, &count), &XFree);
        for (int i = 0; formats && i < count; ++i)
        {
            const auto& format = formats.get()[i];
            if (format.depth == attributes.depth && format.bits_per_pixel == 32 && format.scanline_pad == 32)
            {
                return {.Window = static_cast<uint32_t>(native), .Depth = static_cast<uint8_t>(attributes.depth)};
            }
        }
        return {};
    }

    bool X11Bitmap::Open(X11BitmapTarget target)
    {
        m_connection = xcb_connect(nullptr, nullptr);
        if (!m_connection || xcb_connection_has_error(m_connection))
        {
            return false;
        }

        m_gc                                                                          = xcb_generate_id(m_connection);
        constexpr uint32_t                                         graphics_exposures = 0;
        const auto                                                 gc_cookie          = xcb_create_gc_checked(m_connection, m_gc, target.Window, XCB_GC_GRAPHICS_EXPOSURES, &graphics_exposures);
        std::unique_ptr<xcb_generic_error_t, decltype(&std::free)> error(xcb_request_check(m_connection, gc_cookie), &std::free);
        return !error && !xcb_connection_has_error(m_connection);
    }

    bool X11Bitmap::Present(X11BitmapTarget target, const uint8_t* pixels, uint32_t width, uint32_t height)
    {
        constexpr auto max_coordinate = static_cast<uint32_t>(std::numeric_limits<int16_t>::max());
        if (!target.Window || !pixels || !width || !height || width > max_coordinate || height > max_coordinate || (!m_connection && !Open(target)))
        {
            return false;
        }

        const auto     stride        = width * 4;
        const auto     request_bytes = uint64_t{xcb_get_maximum_request_length(m_connection)} * 4;
        constexpr auto overhead      = sizeof(xcb_put_image_request_t) + sizeof(uint32_t);
        if (request_bytes < overhead + stride)
        {
            return false;
        }
        const auto chunk_height = static_cast<uint32_t>(std::min<uint64_t>(height, (request_bytes - overhead) / stride));
        for (uint32_t y = 0; y < height;)
        {
            const auto rows = std::min(chunk_height, height - y);
            xcb_put_image(m_connection, XCB_IMAGE_FORMAT_Z_PIXMAP, target.Window, m_gc, static_cast<uint16_t>(width), static_cast<uint16_t>(rows), 0, static_cast<int16_t>(y), 0, target.Depth, stride * rows, pixels + size_t{stride} * y);
            y += rows;
        }

        // Bound outstanding X server work to one bitmap. Any socket or
        // compositor wait here belongs to the presentation worker alone.
        const auto                                                         cookie = xcb_get_input_focus(m_connection);
        std::unique_ptr<xcb_get_input_focus_reply_t, decltype(&std::free)> complete(xcb_get_input_focus_reply(m_connection, cookie, nullptr), &std::free);
        bool                                                               success = complete && !xcb_connection_has_error(m_connection);
        while (auto* event = xcb_poll_for_event(m_connection))
        {
            success &= event->response_type != 0;
            std::free(event);
        }
        return success;
    }
#else
    X11Bitmap::~X11Bitmap() = default;

    X11BitmapTarget GetX11BitmapTarget(GLFWwindow*)
    {
        return {};
    }

    bool X11Bitmap::Present(X11BitmapTarget, const uint8_t*, uint32_t, uint32_t)
    {
        return false;
    }
#endif
} // namespace ZEngine::Windows
