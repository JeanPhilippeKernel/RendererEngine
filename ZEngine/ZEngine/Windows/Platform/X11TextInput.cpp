#include <ZEngine/Windows/Platform/X11TextInput.h>

#if defined(__linux__)

#include <GLFW/glfw3.h>
#include <X11/Xlib.h>
#undef None
#include <ZEngine/Helpers/UTF8.h>
#include <ZEngine/UI/ZUIInput.h>
#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cwchar>
#include <string>

extern "C"
{
    void zengineInstallX11TextInputHooks(XIC (*create)(GLFWwindow*, XIM, Window, XIMCallback*), int (*has_preedit)(Window));
    void zengineRecreateX11InputContext(GLFWwindow* window);
}

namespace ZEngine::Windows
{
    struct X11TextInput
    {
        GLFWwindow*     Window          = nullptr;
        ::Window        NativeWindow    = 0;
        UI::ZUIContext* Context         = nullptr;
        XIC             IC              = nullptr;
        uint64_t        Field           = 0;
        XPoint          Caret           = {};
        bool            Preview         = false;
        bool            ShowMarkedCaret = true;
        size_t          MarkedCaret     = 0;
        std::u32string  Marked{};
    };

    // XIM callbacks and GLFW polling share the main thread. Only the focused
    // editor field uses a callback-style XIC.
    static X11TextInput s_text_input{};
    static XIMProc      s_original_destroy = nullptr;

    static void         ClearX11Preedit()
    {
        auto& input = s_text_input;
        UI::ZUISetTextComposition(input.Context, input.Field, {});
        input.Marked.clear();
        input.Preview         = false;
        input.ShowMarkedCaret = true;
        input.MarkedCaret     = 0;
    }

    static void ResetX11TextInput(bool restore_default)
    {
        auto& input  = s_text_input;
        auto* window = input.Window;
        ClearX11Preedit();
        input = {};
        if (window && restore_default)
        {
            zengineRecreateX11InputContext(window);
        }
    }

    static int X11PreeditStart(XIC context, XPointer, XPointer)
    {
        if (context == s_text_input.IC)
        {
            ClearX11Preedit();
        }
        return -1;
    }

    static void X11PreeditDone(XIM context, XPointer, XPointer)
    {
        if (reinterpret_cast<XIC>(context) == s_text_input.IC)
        {
            ClearX11Preedit();
        }
    }

    static void PublishX11Preedit(X11TextInput& input)
    {
        std::string utf8{};
        size_t      caret_bytes = 0;
        for (size_t i = 0; i < input.Marked.size(); ++i)
        {
            char       bytes[4]{};
            const auto count = Helpers::EncodeUTF8(static_cast<uint32_t>(input.Marked[i]), bytes);
            utf8.append(bytes, count);
            if (i < input.MarkedCaret)
            {
                caret_bytes += count;
            }
        }
        const auto cursor = input.ShowMarkedCaret ? static_cast<int32_t>(std::min(caret_bytes, static_cast<size_t>(INT_MAX))) : -1;
        UI::ZUISetTextComposition(input.Context, input.Field, utf8, cursor, cursor);
        input.Preview = UI::ZUIGetTextFieldTarget(input.Context).HasComposition;
    }

    static void X11PreeditDraw(XIM context, XPointer, XPointer data)
    {
        auto& input = s_text_input;
        if (!data || !input.Field || reinterpret_cast<XIC>(context) != input.IC || UI::ZUIGetTextFieldTarget(input.Context).Key != input.Field)
        {
            return;
        }

        const auto& change = *reinterpret_cast<XIMPreeditDrawCallbackStruct*>(data);
        if (change.chg_first < 0 || change.chg_length < 0)
        {
            return;
        }

        // XIM incremental replacements are indexed in characters, even when
        // the callback delivers a multibyte string.
        const auto first = static_cast<size_t>(change.chg_first);
        const auto count = static_cast<size_t>(change.chg_length);
        if (first > input.Marked.size() || count > input.Marked.size() - first)
        {
            ClearX11Preedit();
            return;
        }

        std::u32string replacement{};
        if (const auto* text = change.text; text && (text->encoding_is_wchar ? text->string.wide_char != nullptr : text->string.multi_byte != nullptr))
        {
            replacement.reserve(text->length);
            cstring        next       = text->encoding_is_wchar ? nullptr : text->string.multi_byte;
            std::mbstate_t conversion = {};
            for (unsigned int index = 0; index < text->length; ++index)
            {
                wchar_t character = 0;
                if (text->encoding_is_wchar)
                {
                    character = text->string.wide_char[index];
                }
                else
                {
                    const size_t bytes = std::mbrtowc(&character, next, MB_CUR_MAX, &conversion);
                    if (bytes == 0 || bytes == static_cast<size_t>(-1) || bytes == static_cast<size_t>(-2))
                    {
                        break;
                    }
                    next += bytes;
                }
                replacement.push_back(static_cast<char32_t>(character));
            }
        }
        input.Marked.replace(first, count, replacement);
        if (change.caret >= 0)
        {
            input.MarkedCaret = static_cast<size_t>(change.caret);
        }
        input.MarkedCaret = std::min(input.MarkedCaret, input.Marked.size());
        PublishX11Preedit(input);
    }

    static void X11PreeditCaret(XIM context, XPointer, XPointer data)
    {
        auto& input = s_text_input;
        if (!data || !input.Field || reinterpret_cast<XIC>(context) != input.IC || UI::ZUIGetTextFieldTarget(input.Context).Key != input.Field)
        {
            return;
        }
        auto& caret = *reinterpret_cast<XIMPreeditCaretCallbackStruct*>(data);
        switch (caret.direction)
        {
            case XIMAbsolutePosition:
                input.MarkedCaret = static_cast<size_t>(std::max(0, caret.position));
                break;
            case XIMForwardChar:
                ++input.MarkedCaret;
                break;
            case XIMBackwardChar:
            {
                if (input.MarkedCaret)
                {
                    --input.MarkedCaret;
                }
                break;
            }
            case XIMLineStart:
                input.MarkedCaret = 0;
                break;
            case XIMLineEnd:
                input.MarkedCaret = input.Marked.size();
                break;
            default:
                break;
        }
        input.MarkedCaret     = std::min(input.MarkedCaret, input.Marked.size());
        input.ShowMarkedCaret = caret.style != XIMIsInvisible;
        caret.position        = static_cast<int>(std::min(input.MarkedCaret, static_cast<size_t>(INT_MAX)));
        PublishX11Preedit(input);
    }

    static void X11InputDestroyed(XIM im, XPointer client_data, XPointer call_data)
    {
        auto& input = s_text_input;
        if (reinterpret_cast<XIC>(im) == input.IC)
        {
            input.IC = nullptr;
            ClearX11Preedit();
        }
        s_original_destroy(im, client_data, call_data);
    }

    static void SetX11Caret(X11TextInput& input)
    {
        if (!input.IC)
        {
            return;
        }

        auto* attributes = XVaCreateNestedList(0, XNSpotLocation, &input.Caret, nullptr);
        if (attributes)
        {
            XSetICValues(input.IC, XNPreeditAttributes, attributes, nullptr);
            XFree(attributes);
        }
    }

    static XIC CreateX11InputContext(GLFWwindow* window, XIM method, Window native_window, XIMCallback* destroy)
    {
        auto& input = s_text_input;
        if (window != input.Window)
        {
            return nullptr;
        }

        XIMCallback start      = {nullptr, reinterpret_cast<XIMProc>(X11PreeditStart)};
        XIMCallback done       = {nullptr, X11PreeditDone};
        XIMCallback draw       = {nullptr, X11PreeditDraw};
        XIMCallback caret      = {nullptr, X11PreeditCaret};
        auto*       attributes = XVaCreateNestedList(0, XNPreeditStartCallback, &start, XNPreeditDoneCallback, &done, XNPreeditDrawCallback, &draw, XNPreeditCaretCallback, &caret, nullptr);
        if (!attributes)
        {
            return nullptr;
        }

        input.NativeWindow   = native_window;
        s_original_destroy   = destroy->callback;
        XIMCallback teardown = {destroy->client_data, X11InputDestroyed};
        input.IC             = XCreateIC(method, XNInputStyle, XIMPreeditCallbacks | XIMStatusNothing, XNClientWindow, native_window, XNFocusWindow, native_window, XNDestroyCallback, &teardown, XNPreeditAttributes, attributes, nullptr);
        XFree(attributes);
        SetX11Caret(input);
        return input.IC;
    }

    static int HasX11Preedit(Window native_window)
    {
        const auto& input = s_text_input;
        return native_window == input.NativeWindow && UI::ZUIGetTextFieldTarget(input.Context).HasComposition;
    }

    void InstallX11TextInput()
    {
        zengineInstallX11TextInputHooks(CreateX11InputContext, HasX11Preedit);
    }

    void UpdateX11TextInput(GLFWwindow* window, UI::ZUIContext* context)
    {
        auto&      input       = s_text_input;
        const auto target      = UI::ZUIGetTextFieldTarget(context);
        const bool same_window = input.Window == window;
        const bool same_target = same_window && input.Context == context && input.Field == target.Key && (!input.Preview || target.HasComposition);
        if (!same_target)
        {
            const bool activate = target.Key && glfwGetWindowAttrib(window, GLFW_FOCUSED) == GLFW_TRUE;
            if (same_window || activate)
            {
                ResetX11TextInput(!same_window || (context && !activate));
            }
            if (!activate)
            {
                return;
            }
        }

        const auto x = static_cast<short>(std::clamp(target.X, static_cast<float>(SHRT_MIN), static_cast<float>(SHRT_MAX)));
        const auto y = static_cast<short>(std::clamp(target.Y + target.Height, static_cast<float>(SHRT_MIN), static_cast<float>(SHRT_MAX)));
        if (!same_target)
        {
            input.Window  = window;
            input.Context = context;
            input.Field   = target.Key;
            input.Caret   = {x, y};
            zengineRecreateX11InputContext(window);
        }
        else if (input.Caret.x != x || input.Caret.y != y)
        {
            input.Caret = {x, y};
            SetX11Caret(input);
        }
    }
} // namespace ZEngine::Windows

#endif
