#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/UTF8.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIInput.h>
#include <algorithm>

namespace ZEngine::UI
{
    void ZUIFeedBeginFrame(ZUIContext* ctx)
    {
        if (!ctx)
        {
            return;
        }
        ctx->MousePressed[0] = ctx->MousePressed[1] = ctx->MousePressed[2] = false;
        ctx->MouseReleased[0] = ctx->MouseReleased[1] = ctx->MouseReleased[2] = false;
        ctx->ScrollDelta                                                      = 0.f;
        ctx->TextInputLen                                                     = 0;
        ctx->TextInput[0]                                                     = '\0';
        ctx->BackspacePressed                                                 = false;
    }

    void ZUIFeedFocusLost(ZUIContext* ctx)
    {
        if (!ctx)
        {
            return;
        }
        for (uint32_t button = 0; button < 3; ++button)
        {
            ctx->MouseDown[button] = ctx->MousePressed[button] = ctx->MouseReleased[button] = false;
            ctx->MousePressAlt[button] = ctx->MousePressCtrl[button] = ctx->MousePressShift[button] = false;
            ctx->MouseReleaseCtrl[button] = ctx->MouseReleaseShift[button] = false;
        }
        // Retain serials so a pre-loss press cannot alias a later genuine press.
        // A platform's synthetic release after loss must not become a click/drop.
        ctx->PrevMousePos[0] = ctx->MousePos[0];
        ctx->PrevMousePos[1] = ctx->MousePos[1];
        ctx->ScrollDelta     = 0.f;
        ctx->HotKey = ctx->ActiveKey = 0;
        ctx->CtrlDown = ctx->ShiftDown = ctx->AltDown = false;
        ctx->BackspacePressed = ctx->BackspaceHeld = false;
        ctx->TabPressed = ctx->ShiftTabPressed = ctx->EscapePressed = ctx->EnterPressed = ctx->SpacePressed = false;
        ctx->ArrowUpPressed = ctx->ArrowDownPressed = ctx->ArrowLeftPressed = ctx->ArrowRightPressed = false;
        ctx->HomePressed = ctx->EndPressed = false;
        ctx->CtrlCPressed = ctx->CtrlXPressed = ctx->CtrlBackspacePressed = ctx->CtrlAPressed = ctx->CtrlZPressed = ctx->CtrlYPressed = false;
        ctx->DeletePressed = ctx->F2Pressed = false;
        ctx->ArrowLeftHeld = ctx->ArrowRightHeld = ctx->ArrowUpHeld = ctx->ArrowDownHeld = ctx->DeleteHeld = false;
        ctx->ArrowRepeatTimer = ctx->KeyRepeatTimer = 0.f;
        ctx->TextInputLen                           = 0;
        ctx->TextInput[0]                           = '\0';
        ctx->TextFieldKey                           = 0;
        ctx->TextFieldReplacement.Field             = 0;
        ZUISetTextComposition(ctx, 0, {});
        ctx->DragSourceKey = ctx->DragTargetKey = 0;
        ctx->DragDropFired                      = false;
        ctx->DragPayloadLen                     = 0;
        ctx->DragPayload[0]                     = '\0';
        ctx->DragPayloadKind                    = ZUIDragPayloadKind::Opaque;
    }

    void ZUIFeedMousePos(ZUIContext* ctx, float x, float y)
    {
        if (!ctx)
        {
            return;
        }
        ctx->MousePos[0] = x;
        ctx->MousePos[1] = y;
    }

    void ZUIFeedMouseButton(ZUIContext* ctx, int btn, bool pressed)
    {
        if (!ctx || btn < 0 || btn > 2 || ctx->MouseDown[btn] == pressed)
        {
            return;
        }
        if (pressed)
        {
            ctx->MousePressPos[btn][0] = ctx->MousePos[0];
            ctx->MousePressPos[btn][1] = ctx->MousePos[1];
            ctx->MousePressAlt[btn]    = ctx->AltDown;
            ctx->MousePressCtrl[btn]   = ctx->CtrlDown;
            ctx->MousePressShift[btn]  = ctx->ShiftDown;
            ++ctx->MousePressSerial[btn];
            ctx->MouseDown[btn]    = true;
            ctx->MousePressed[btn] = true;
        }
        else
        {
            ctx->MouseReleasePos[btn][0] = ctx->MousePos[0];
            ctx->MouseReleasePos[btn][1] = ctx->MousePos[1];
            ctx->MouseReleaseSerial[btn] = ctx->MousePressSerial[btn];
            ctx->MouseReleaseCtrl[btn]   = ctx->CtrlDown;
            ctx->MouseReleaseShift[btn]  = ctx->ShiftDown;
            ctx->MouseDown[btn]          = false;
            ctx->MouseReleased[btn]      = true;
        }
    }

    void ZUIFeedScroll(ZUIContext* ctx, float delta)
    {
        if (!ctx)
        {
            return;
        }
        ctx->ScrollDelta += delta;
    }

    void ZUIFeedText(ZUIContext* ctx, uint32_t codepoint)
    {
        char bytes[4] = {};
        ZUIFeedText(ctx, std::string_view(bytes, Helpers::EncodeUTF8(codepoint, bytes)));
    }

    static size_t CompleteUTF8Prefix(std::string_view text, size_t available)
    {
        size_t length = 0;
        while (length < text.size() && length < available)
        {
            uint32_t   codepoint = 0;
            const auto count     = Helpers::DecodeUTF8(text.data() + length, text.size() - length, codepoint);
            if (!count || count > available - length)
            {
                break;
            }
            length += count;
        }
        return length;
    }

    void ZUISetTextComposition(ZUIContext* ctx, uint64_t field, std::string_view text, int32_t cursor_begin, int32_t cursor_end)
    {
        if (!ctx || (field && (ctx->TextFieldKey != field || ctx->FocusKey != field)))
        {
            return;
        }
        const auto length = field ? CompleteUTF8Prefix(text, sizeof(ctx->TextComposition) - 1) : 0;
        if (length)
        {
            Helpers::secure_memcpy(ctx->TextComposition, sizeof(ctx->TextComposition), text.data(), length);
        }
        ctx->TextComposition[length]    = '\0';
        ctx->TextCompositionLen         = static_cast<uint32_t>(length);
        ctx->TextCompositionKey         = length ? field : 0;
        ctx->TextCompositionCursorBegin = -1;
        ctx->TextCompositionCursorEnd   = -1;
        if (length && cursor_begin >= 0 && cursor_end >= 0)
        {
            // Clamp to the retained UTF-8 prefix, rounding down to a character boundary.
            const auto retained             = text.substr(0, length);
            ctx->TextCompositionCursorBegin = static_cast<int32_t>(CompleteUTF8Prefix(retained, static_cast<size_t>(cursor_begin)));
            ctx->TextCompositionCursorEnd   = static_cast<int32_t>(CompleteUTF8Prefix(retained, static_cast<size_t>(cursor_end)));
        }
    }

    ZUITextFieldTarget ZUIGetTextFieldTarget(const ZUIContext* ctx)
    {
        if (!ctx || !ctx->TextFieldKey || ctx->TextFieldKey != ctx->FocusKey)
        {
            return {};
        }
        return {
            .Key                  = ctx->TextFieldKey,
            .SurroundingText      = ctx->TextFieldSurrounding.Available ? ctx->TextFieldSurrounding.Text : nullptr,
            .X                    = ctx->TextFieldCaret[0] / ctx->InputScale[0],
            .Y                    = ctx->TextFieldCaret[1] / ctx->InputScale[1],
            .Height               = ctx->TextFieldCaret[2] / ctx->InputScale[1],
            .Cursor               = ctx->TextFieldSurrounding.Cursor,
            .Anchor               = ctx->TextFieldSurrounding.Anchor,
            .HasComposition       = ctx->TextCompositionKey == ctx->TextFieldKey && ctx->TextCompositionLen != 0,
            .ChangedByInputMethod = ctx->TextFieldSurrounding.ChangedByInputMethod,
        };
    }

    bool ZUIQueueTextReplacement(ZUIContext* ctx, uint64_t field, uint32_t before, uint32_t after, std::string_view commit)
    {
        const auto target = ZUIGetTextFieldTarget(ctx);
        if (!field || target.Key != field || !target.SurroundingText || ctx->TextFieldReplacement.Field || commit.size() >= sizeof(ctx->TextFieldReplacement.Commit) || !Helpers::IsValidUTF8(commit.data(), commit.size()))
        {
            return false;
        }
        const auto& surrounding = ctx->TextFieldSurrounding;
        const auto  low         = std::min(surrounding.Cursor, surrounding.Anchor);
        const auto  high        = std::max(surrounding.Cursor, surrounding.Anchor);
        if (before > low || after > surrounding.Length - high || CompleteUTF8Prefix(target.SurroundingText, low - before) != low - before || CompleteUTF8Prefix(target.SurroundingText, high + after) != high + after)
        {
            return false;
        }
        auto& replacement  = ctx->TextFieldReplacement;
        replacement.Field  = field;
        replacement.Before = before;
        replacement.After  = after;
        if (!commit.empty())
        {
            Helpers::secure_memcpy(replacement.Commit, sizeof(replacement.Commit), commit.data(), commit.size());
        }
        replacement.Commit[commit.size()] = '\0';
        return true;
    }
    void ZUIFeedText(ZUIContext* ctx, std::string_view text)
    {
        if (!ctx)
        {
            return;
        }
        const size_t available = sizeof(ctx->TextInput) - ctx->TextInputLen - 1;
        const size_t length    = CompleteUTF8Prefix(text, available);
        if (length)
        {
            Helpers::secure_memcpy(ctx->TextInput + ctx->TextInputLen, available + 1, text.data(), length);
            ctx->TextInputLen                 += static_cast<uint32_t>(length);
            ctx->TextInput[ctx->TextInputLen]  = '\0';
        }
    }

    void ZUIFeedKey(ZUIContext* ctx, ZUIKey key, bool pressed, bool ctrl, bool shift, bool alt)
    {
        if (!ctx)
        {
            return;
        }

        ctx->CtrlDown  = ctrl;
        ctx->ShiftDown = shift;
        ctx->AltDown   = alt;

        if (key == ZUIKey::Backspace)
        {
            ctx->BackspaceHeld    = pressed;
            ctx->BackspacePressed = pressed;
            if (!pressed)
            {
                ctx->KeyRepeatTimer = 0.f;
            }
        }
        if (key == ZUIKey::F2 && pressed)
        {
            ctx->F2Pressed = true;
        }
    }

} // namespace ZEngine::UI
