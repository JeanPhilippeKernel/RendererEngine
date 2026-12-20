#include <ZEngine/Windows/Platform/WaylandTextInput.h>

#if defined(__linux__)

#include <GLFW/glfw3.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIInput.h>
#undef GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>
#include <algorithm>
#include <string>
#include <string_view>
#include "text-input-unstable-v3-client-protocol.h"

namespace ZEngine::Windows
{
    struct WaylandTextInput
    {
        wl_registry*               Registry           = nullptr;
        wl_seat*                   Seat               = nullptr;
        zwp_text_input_manager_v3* Manager            = nullptr;
        zwp_text_input_v3*         Input              = nullptr;
        wl_surface*                FocusSurface       = nullptr;
        UI::ZUIContext*            Context            = nullptr;
        uint64_t                   Field              = 0;
        uint32_t                   CommitSerial       = 0;
        uint32_t                   EnableSerial       = 0;
        uint32_t                   SeatName           = 0;
        uint32_t                   ManagerName        = 0;
        int32_t                    X                  = 0;
        int32_t                    Y                  = 0;
        int32_t                    Height             = 0;
        int32_t                    PreeditCursorBegin = -1;
        int32_t                    PreeditCursorEnd   = -1;
        bool                       Preview            = false;
        bool                       HasSurrounding     = false;
        bool                       AwaitingDone       = false;
        uint32_t                   SurroundingSerial  = 0;
        uint32_t                   Cursor             = 0;
        uint32_t                   Anchor             = 0;
        uint32_t                   DeleteBefore       = 0;
        uint32_t                   DeleteAfter        = 0;
        std::string                Surrounding{};
        std::string                PendingPreedit{};
        std::string                PendingCommit{};

        void                       ClearPending()
        {
            PendingPreedit.clear();
            PendingCommit.clear();
            PreeditCursorBegin = -1;
            PreeditCursorEnd   = -1;
            DeleteBefore = DeleteAfter = 0;
        }

        void ClearFocus()
        {
            if (Context && Field)
            {
                UI::ZUISetTextComposition(Context, Field, {});
                if (Context->TextFieldReplacement.Field == Field)
                {
                    Context->TextFieldReplacement.Field = 0;
                }
            }
            Context        = nullptr;
            Field          = 0;
            Preview        = false;
            HasSurrounding = AwaitingDone = false;
            Surrounding.clear();
            ClearPending();
        }

        void Commit()
        {
            zwp_text_input_v3_commit(Input);
            ++CommitSerial;
        }

        void Disable()
        {
            if (Field)
            {
                zwp_text_input_v3_disable(Input);
                Commit();
            }
            ClearFocus();
        }

        void DestroyInput()
        {
            ClearFocus();
            FocusSurface = nullptr;
            if (Input)
            {
                zwp_text_input_v3_destroy(Input);
                Input = nullptr;
            }
            CommitSerial = 0;
        }
    };

    // Use the same display, default event queue and first seat as GLFW.
    static WaylandTextInput s_text_input{};

    static void             OnEnter(void* data, zwp_text_input_v3*, wl_surface* surface)
    {
        auto& input = *static_cast<WaylandTextInput*>(data);
        input.ClearFocus();
        input.FocusSurface = surface;
    }

    static void OnLeave(void* data, zwp_text_input_v3*, wl_surface*)
    {
        auto& input = *static_cast<WaylandTextInput*>(data);
        input.ClearFocus();
        input.FocusSurface = nullptr;
    }

    static void OnPreedit(void* data, zwp_text_input_v3*, const char* text, int32_t cursor_begin, int32_t cursor_end)
    {
        auto& input              = *static_cast<WaylandTextInput*>(data);
        input.PendingPreedit     = text ? text : "";
        input.PreeditCursorBegin = cursor_begin;
        input.PreeditCursorEnd   = cursor_end;
    }

    static void OnCommit(void* data, zwp_text_input_v3*, const char* text)
    {
        static_cast<WaylandTextInput*>(data)->PendingCommit = text ? text : "";
    }

    static void OnDeleteSurrounding(void* data, zwp_text_input_v3*, uint32_t before, uint32_t after)
    {
        auto& input        = *static_cast<WaylandTextInput*>(data);
        input.DeleteBefore = before;
        input.DeleteAfter  = after;
    }

    static void OnDone(void* data, zwp_text_input_v3*, uint32_t serial)
    {
        auto&      input  = *static_cast<WaylandTextInput*>(data);
        const auto target = UI::ZUIGetTextFieldTarget(input.Context);
        // A caret update can advance the serial while an edit is in flight.
        // Accept that edit only if it belongs to the current enable interval.
        if (input.Field && input.Field == target.Key && serial - input.EnableSerial <= input.CommitSerial - input.EnableSerial && (!input.Preview || target.HasComposition))
        {
            input.AwaitingDone = serial != input.CommitSerial;
            bool accepted      = true;
            if (input.DeleteBefore || input.DeleteAfter)
            {
                accepted = input.HasSurrounding && target.SurroundingText && serial - input.SurroundingSerial <= input.CommitSerial - input.SurroundingSerial && target.Cursor == input.Cursor && target.Anchor == input.Anchor && input.Surrounding == target.SurroundingText && UI::ZUIQueueTextReplacement(input.Context, input.Field, input.DeleteBefore, input.DeleteAfter, input.PendingCommit);
            }
            else if (!input.PendingCommit.empty() && !UI::ZUIQueueTextReplacement(input.Context, input.Field, 0, 0, input.PendingCommit))
            {
                UI::ZUIFeedText(input.Context, input.PendingCommit);
            }
            if (accepted)
            {
                UI::ZUISetTextComposition(input.Context, input.Field, input.PendingPreedit, input.PreeditCursorBegin, input.PreeditCursorEnd);
                input.Preview = UI::ZUIGetTextFieldTarget(input.Context).HasComposition;
            }
        }
        input.ClearPending();
    }

    static void OnSeatCapabilities(void*, wl_seat*, uint32_t)
    {
        // Text-input enter and leave events determine the target surface.
    }

    static void OnRegistryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t)
    {
        auto&                  input = *static_cast<WaylandTextInput*>(data);
        const std::string_view type  = interface;
        if (!input.Seat && type == wl_seat_interface.name)
        {
            static constexpr wl_seat_listener listener = {.capabilities = OnSeatCapabilities, .name = nullptr};
            input.Seat                                 = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1));
            input.SeatName                             = name;
            wl_seat_add_listener(input.Seat, &listener, nullptr);
        }
        else if (!input.Manager && type == zwp_text_input_manager_v3_interface.name)
        {
            input.Manager     = static_cast<zwp_text_input_manager_v3*>(wl_registry_bind(registry, name, &zwp_text_input_manager_v3_interface, 1));
            input.ManagerName = name;
        }

        if (input.Seat && input.Manager && !input.Input)
        {
            static constexpr zwp_text_input_v3_listener listener = {
                .enter                   = OnEnter,
                .leave                   = OnLeave,
                .preedit_string          = OnPreedit,
                .commit_string           = OnCommit,
                .delete_surrounding_text = OnDeleteSurrounding,
                .done                    = OnDone,
            };
            input.Input = zwp_text_input_manager_v3_get_text_input(input.Manager, input.Seat);
            zwp_text_input_v3_add_listener(input.Input, &listener, &input);
        }
    }

    static void OnRegistryRemove(void* data, wl_registry*, uint32_t name)
    {
        auto& input = *static_cast<WaylandTextInput*>(data);
        if (input.Seat && name == input.SeatName)
        {
            input.DestroyInput();
            wl_seat_destroy(input.Seat);
            input.Seat = nullptr;
        }
        if (input.Manager && name == input.ManagerName)
        {
            input.DestroyInput();
            zwp_text_input_manager_v3_destroy(input.Manager);
            input.Manager = nullptr;
        }
    }

    void UpdateWaylandTextInput(GLFWwindow* window, UI::ZUIContext* context)
    {
        auto& input = s_text_input;
        if (!input.Registry && context)
        {
            static constexpr wl_registry_listener listener = {.global = OnRegistryGlobal, .global_remove = OnRegistryRemove};
            input.Registry                                 = wl_display_get_registry(glfwGetWaylandDisplay());
            wl_registry_add_listener(input.Registry, &listener, &input);
        }
        auto* surface = glfwGetWaylandWindow(window);
        if (!input.Input || !surface || surface != input.FocusSurface)
        {
            return;
        }

        const auto target  = UI::ZUIGetTextFieldTarget(context);
        const bool changed = input.Context != context || input.Field != target.Key || (input.Preview && !target.HasComposition) || input.HasSurrounding != (target.SurroundingText != nullptr);
        if (changed)
        {
            input.Disable();
            if (target.Key)
            {
                zwp_text_input_v3_enable(input.Input);
                input.Context      = context;
                input.Field        = target.Key;
                input.EnableSerial = input.CommitSerial + 1;
            }
        }
        if (!input.Field || input.AwaitingDone)
        {
            if (!context)
            {
                input.FocusSurface = nullptr;
            }
            return;
        }

        const auto x                   = static_cast<int32_t>(target.X);
        const auto y                   = static_cast<int32_t>(target.Y);
        const auto height              = std::max(1, static_cast<int32_t>(target.Height));
        const bool moved               = changed || x != input.X || y != input.Y || height != input.Height;
        const bool surrounding_changed = target.SurroundingText && (changed || target.Cursor != input.Cursor || target.Anchor != input.Anchor || input.Surrounding != target.SurroundingText);
        if (surrounding_changed)
        {
            input.HasSurrounding    = true;
            input.Surrounding       = target.SurroundingText;
            input.Cursor            = target.Cursor;
            input.Anchor            = target.Anchor;
            input.SurroundingSerial = input.CommitSerial + 1;
            zwp_text_input_v3_set_surrounding_text(input.Input, target.SurroundingText, static_cast<int32_t>(target.Cursor), static_cast<int32_t>(target.Anchor));
            zwp_text_input_v3_set_text_change_cause(input.Input, target.ChangedByInputMethod ? ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_INPUT_METHOD : ZWP_TEXT_INPUT_V3_CHANGE_CAUSE_OTHER);
        }
        if (moved)
        {
            input.X      = x;
            input.Y      = y;
            input.Height = height;
            zwp_text_input_v3_set_cursor_rectangle(input.Input, x, y, 1, height);
        }
        if (moved || surrounding_changed)
        {
            input.Commit();
        }
    }

    void ShutdownWaylandTextInput()
    {
        auto& input = s_text_input;
        input.DestroyInput();
        if (input.Manager)
        {
            zwp_text_input_manager_v3_destroy(input.Manager);
        }
        if (input.Seat)
        {
            wl_seat_destroy(input.Seat);
        }
        if (input.Registry)
        {
            wl_registry_destroy(input.Registry);
        }
        input = {};
    }
} // namespace ZEngine::Windows

#endif
