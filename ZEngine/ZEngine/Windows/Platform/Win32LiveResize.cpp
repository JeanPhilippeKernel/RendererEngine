#include <ZEngine/Windows/Platform/NativeLiveResize.h>

#if defined(_WIN32)

#include <windows.h>

// Common controls require the base Win32 declarations above.
#include <commctrl.h>
#include <new>

namespace ZEngine::Windows
{
    struct Win32LiveResize
    {
        LiveResizeCallback Callback = nullptr;
        void*              Context  = nullptr;
        ULONGLONG          LastTick = 0;
        bool               Tracking = false;
        bool               Resizing = false;
    };

    static constexpr UINT LiveResizeIntervalMs = 33;

    static void           TickLiveResize(Win32LiveResize& resize)
    {
        const auto now = GetTickCount64();
        if (resize.Tracking && resize.Resizing && now - resize.LastTick >= LiveResizeIntervalMs)
        {
            resize.LastTick = now;
            resize.Callback(resize.Context);
        }
    }

    static LRESULT CALLBACK LiveResizeSubclass(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data)
    {
        auto*      resize = reinterpret_cast<Win32LiveResize*>(data);
        const auto timer  = reinterpret_cast<UINT_PTR>(resize);
        switch (message)
        {
            case WM_ENTERSIZEMOVE:
            {
                resize->Tracking = true;
                resize->Resizing = false;
                resize->LastTick = 0;
                break;
            }
            case WM_SIZING:
            {
                if (resize->Tracking && !resize->Resizing)
                {
                    resize->Resizing = true;
                    SetTimer(window, timer, LiveResizeIntervalMs, nullptr);
                }
                break;
            }
            case WM_SIZE:
            {
                // GLFW records the new framebuffer size before the editor lays it out.
                const LRESULT result  = DefSubclassProc(window, message, wparam, lparam);
                DWORD_PTR     current = 0;
                if (GetWindowSubclass(window, LiveResizeSubclass, id, &current) && current == data)
                {
                    TickLiveResize(*resize);
                }
                return result;
            }
            case WM_TIMER:
            {
                if (wparam == timer)
                {
                    TickLiveResize(*resize);
                    return 0;
                }
                break;
            }
            case WM_EXITSIZEMOVE:
            {
                KillTimer(window, timer);
                resize->Tracking = false;
                resize->Resizing = false;
                break;
            }
            case WM_NCDESTROY:
            {
                KillTimer(window, timer);
                RemoveWindowSubclass(window, LiveResizeSubclass, id);
                delete resize;
                break;
            }
        }
        return DefSubclassProc(window, message, wparam, lparam);
    }

    void SetNativeLiveResizeCallback(void* native_window, LiveResizeCallback callback, void* context)
    {
        static constexpr UINT_PTR subclass_id = 1;
        const auto                window      = static_cast<HWND>(native_window);
        DWORD_PTR                 data        = 0;
        GetWindowSubclass(window, LiveResizeSubclass, subclass_id, &data);
        auto* resize = reinterpret_cast<Win32LiveResize*>(data);
        if (resize)
        {
            KillTimer(window, reinterpret_cast<UINT_PTR>(resize));
            RemoveWindowSubclass(window, LiveResizeSubclass, subclass_id);
            delete resize;
        }
        if (callback)
        {
            resize = new (std::nothrow) Win32LiveResize{.Callback = callback, .Context = context};
            if (resize && !SetWindowSubclass(window, LiveResizeSubclass, subclass_id, reinterpret_cast<DWORD_PTR>(resize)))
            {
                delete resize;
            }
        }
    }
} // namespace ZEngine::Windows

#endif
