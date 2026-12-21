#pragma once
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIWidgets.h>
#include <algorithm>
#include <string_view>

namespace ZEngine::UI
{
    inline void DrawGameplayStatus(UI::ZUIContext& ctx, std::string_view text, float x, float y, float available_width)
    {
        if (text.empty() || available_width <= 0.f)
        {
            return;
        }
        constexpr float Margin       = 12.f;
        constexpr float MarkerWidth  = 300.f;
        constexpr float MarkerHeight = 34.f;
        const auto      scale        = ctx.UIScale;
        if (available_width <= 2.f * Margin * scale)
        {
            return;
        }
        auto*          parent = UI::ZUIBeginForeground(&ctx);
        constexpr char Key[]  = "##gameplay_status";
        auto*          box    = UI::ZUIPushBox(&ctx, Key, sizeof(Key) - 1, UI::ZUI_FloatX | UI::ZUI_FloatY | UI::ZUI_DrawText | UI::ZUI_DrawBackground | UI::ZUI_ClipChildren);
        box->Size[0]          = UI::ZPx(std::min(MarkerWidth * scale, available_width - 2.f * Margin * scale));
        box->Size[1]          = UI::ZPx(MarkerHeight * scale);
        box->FloatPos[0]      = x + Margin * scale;
        box->FloatPos[1]      = y + Margin * scale;
        box->Label            = UI::ZUIPushStr(&ctx.FrameArena, text.data(), static_cast<uint32_t>(text.size()));
        box->TextAlign        = UI::ZUITextAlign::Center;
        box->FontSize         = UI::ZUIFontSize::Header;
        box->TextColor[0] = box->TextColor[1] = box->TextColor[2] = box->TextColor[3] = 1.f;
        UI::ZUIBoxSetColor(box, .10f, .17f, .26f, .95f);
        UI::ZUIBoxSetCornerRadius(box, 4.f * scale);
        UI::ZUIPopBox(&ctx);
        UI::ZUIEndForeground(&ctx, parent);
    }
} // namespace ZEngine::UI
