#include <ZEngine/Windows/Platform/Win32TextInput.h>

#if defined(_WIN32)

#include <ZEngine/UI/ZUIInput.h>
#include <windows.h>

// Common controls and IMM require the base Win32 declarations above.
#include <commctrl.h>
#include <imm.h>
#include <algorithm>
#include <iterator>
#include <new>

namespace ZEngine::Windows
{
    struct Win32TextInput
    {
        UI::ZUIContext* Context   = nullptr;
        uint64_t        Field     = 0;
        RECT            Caret     = {};
        bool            Composing = false;
        bool            Preview   = false;
    };

    static bool OwnsFocusedField(const Win32TextInput& input)
    {
        return input.Field && UI::ZUIGetTextFieldTarget(input.Context).Key == input.Field;
    }

    static void PositionIme(HWND window, const RECT& caret)
    {
        const HIMC context = ImmGetContext(window);
        if (!context)
        {
            return;
        }

        CANDIDATEFORM candidate = {};
        candidate.dwStyle       = CFS_EXCLUDE;
        candidate.ptCurrentPos  = {caret.left, caret.bottom};
        candidate.rcArea        = caret;
        ImmSetCandidateWindow(context, &candidate);

        COMPOSITIONFORM composition = {};
        composition.dwStyle         = CFS_POINT;
        composition.ptCurrentPos    = {caret.left, caret.top};
        ImmSetCompositionWindow(context, &composition);
        ImmReleaseContext(window, context);
    }

    static void ReadComposition(HWND window, Win32TextInput& input)
    {
        const HIMC context = ImmGetContext(window);
        if (!context)
        {
            return;
        }

        wchar_t    text[512] = {};
        const LONG bytes     = ImmGetCompositionStringW(context, GCS_COMPSTR, text, sizeof(text));
        const LONG cursor    = ImmGetCompositionStringW(context, GCS_CURSORPOS, nullptr, 0);
        ImmReleaseContext(window, context);
        if (!OwnsFocusedField(input))
        {
            return;
        }

        // Clamp to complete UTF-16 code points when an IME supplies a long draft.
        int units = static_cast<int>(std::clamp<LONG>(bytes, 0, static_cast<LONG>(sizeof(text))) / sizeof(wchar_t));
        if (units && text[units - 1] >= 0xd800 && text[units - 1] <= 0xdbff)
        {
            --units;
        }
        char      utf8[std::size(text) * 3] = {};
        const int length                    = units ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, units, utf8, sizeof(utf8), nullptr, nullptr) : 0;
        int       cursor_byte               = -1;
        if (cursor >= 0 && length)
        {
            int cursor_units = std::min(static_cast<int>(cursor), units);
            if (cursor_units > 0 && cursor_units < units && text[cursor_units] >= 0xdc00 && text[cursor_units] <= 0xdfff)
            {
                --cursor_units;
            }
            cursor_byte = cursor_units ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, cursor_units, nullptr, 0, nullptr, nullptr) : 0;
        }
        UI::ZUISetTextComposition(input.Context, input.Field, std::string_view(utf8, static_cast<size_t>(length)), cursor_byte, cursor_byte);
        input.Preview = UI::ZUIGetTextFieldTarget(input.Context).HasComposition;
    }

    static LRESULT CALLBACK TextInputSubclass(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data)
    {
        auto* input = reinterpret_cast<Win32TextInput*>(data);
        if (message == WM_NCDESTROY)
        {
            RemoveWindowSubclass(window, TextInputSubclass, id);
            delete input;
            return DefSubclassProc(window, message, wparam, lparam);
        }
        if (message == WM_KILLFOCUS)
        {
            if (input->Context)
            {
                UI::ZUISetTextComposition(input->Context, 0, {});
            }
            *input = {};
        }
        if (!OwnsFocusedField(*input))
        {
            return DefSubclassProc(window, message, wparam, lparam);
        }

        switch (message)
        {
            case WM_IME_SETCONTEXT:
            {
                lparam &= ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
                break;
            }
            case WM_IME_STARTCOMPOSITION:
            {
                input->Composing = true;
                PositionIme(window, input->Caret);
                return 0;
            }
            case WM_IME_COMPOSITION:
            {
                if ((lparam & GCS_RESULTSTR) || !lparam)
                {
                    UI::ZUISetTextComposition(input->Context, 0, {});
                    input->Preview = false;
                }
                if (lparam & (GCS_COMPSTR | GCS_CURSORPOS))
                {
                    ReadComposition(window, *input);
                }
                // DefWindowProc translates the result into committed characters.
                // ZUI already draws the marked string in the text field.
                if (!(lparam & GCS_RESULTSTR))
                {
                    return 0;
                }
                lparam = GCS_RESULTSTR;
                break;
            }
            case WM_IME_ENDCOMPOSITION:
            {
                UI::ZUISetTextComposition(input->Context, 0, {});
                input->Preview   = false;
                input->Composing = false;
                break;
            }
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            {
                if (input->Composing && wparam == VK_PROCESSKEY)
                {
                    // These keystrokes belong to the IME. Passing the scan code
                    // through GLFW can also edit or blur the underlying ZUI field.
                    return DefWindowProcW(window, message, wparam, lparam);
                }
                break;
            }
        }
        return DefSubclassProc(window, message, wparam, lparam);
    }

    void UpdateWin32TextInput(void* native_window, UI::ZUIContext* context)
    {
        static constexpr UINT_PTR subclass_id = 1;
        const auto                window      = static_cast<HWND>(native_window);
        DWORD_PTR                 data        = 0;
        GetWindowSubclass(window, TextInputSubclass, subclass_id, &data);
        auto* input = reinterpret_cast<Win32TextInput*>(data);
        if (!context)
        {
            if (input)
            {
                RemoveWindowSubclass(window, TextInputSubclass, subclass_id);
                delete input;
            }
            return;
        }

        const auto     target = UI::ZUIGetTextFieldTarget(context);
        const uint64_t field  = GetFocus() == window ? target.Key : 0;
        if (!input && field)
        {
            input = new (std::nothrow) Win32TextInput{};
            if (!input || !SetWindowSubclass(window, TextInputSubclass, subclass_id, reinterpret_cast<DWORD_PTR>(input)))
            {
                delete input;
                return;
            }
        }
        if (!input)
        {
            return;
        }

        if (input->Context != context || input->Field != field || (input->Preview && !target.HasComposition))
        {
            const bool composing = input->Composing;
            *input               = {};
            if (composing)
            {
                if (const HIMC ime = ImmGetContext(window))
                {
                    ImmNotifyIME(ime, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
                    ImmReleaseContext(window, ime);
                }
            }
            input->Context = context;
            input->Field   = field;
            UI::ZUISetTextComposition(context, 0, {});
        }
        if (!field)
        {
            return;
        }

        const auto x     = static_cast<LONG>(target.X);
        const RECT caret = {x, static_cast<LONG>(target.Y), x + 1, static_cast<LONG>(target.Y + target.Height)};
        if (!EqualRect(&input->Caret, &caret))
        {
            input->Caret = caret;
            PositionIme(window, caret);
        }
    }
} // namespace ZEngine::Windows

#endif
