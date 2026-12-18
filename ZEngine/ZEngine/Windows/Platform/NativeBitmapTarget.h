#pragma once
#include <ZEngine/Windows/Platform/Win32Bitmap.h>
#include <ZEngine/Windows/Platform/X11Bitmap.h>

namespace ZEngine::Windows
{
    struct WaylandBitmap;
    struct MacOSBitmap;

    struct NativeBitmapTarget
    {
        X11BitmapTarget        X11     = {};
        WaylandBitmap*         Wayland = nullptr;
        MacOSBitmap*           MacOS   = nullptr;
        void*                  Win32   = nullptr;

        [[nodiscard]] explicit operator bool() const
        {
            return X11.Window || Wayland || MacOS || Win32;
        }
    };
} // namespace ZEngine::Windows
