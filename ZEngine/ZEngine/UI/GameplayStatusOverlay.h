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
        constexpr float Margin             = 12.f;
        constexpr float MarkerWidth        = 300.f;
        constexpr float MarkerHeight       = 34.f;
        constexpr float CornerRadius       = 4.f;
        constexpr float BackgroundRed      = .10f;
        constexpr float BackgroundGreen    = .17f;
        constexpr float BackgroundBlue     = .26f;
        constexpr float BackgroundAlpha    = .95f;
        const auto      scale              = ctx.UIScale;
        const auto      horizontal_margins = (Margin + Margin) * scale;
        if (available_width <= horizontal_margins)
        {
            return;
        }
        auto*          parent = UI::ZUIBeginForeground(&ctx);
        constexpr char Key[]  = "##gameplay_status";
        auto*          box    = UI::ZUIPushBox(&ctx, Key, sizeof(Key) - 1, UI::ZUI_FloatX | UI::ZUI_FloatY | UI::ZUI_DrawText | UI::ZUI_DrawBackground | UI::ZUI_ClipChildren);
        box->Size[0]          = UI::ZPx(std::min(MarkerWidth * scale, available_width - horizontal_margins));
        box->Size[1]          = UI::ZPx(MarkerHeight * scale);
        box->FloatPos[0]      = x + Margin * scale;
        box->FloatPos[1]      = y + Margin * scale;
        box->Label            = UI::ZUIPushStr(&ctx.FrameArena, text.data(), static_cast<uint32_t>(text.size()));
        box->TextAlign        = UI::ZUITextAlign::Center;
        box->FontSize         = UI::ZUIFontSize::Header;
        for (auto& channel : box->TextColor)
        {
            channel = 1.f;
        }
        UI::ZUIBoxSetColor(box, BackgroundRed, BackgroundGreen, BackgroundBlue, BackgroundAlpha);
        UI::ZUIBoxSetCornerRadius(box, CornerRadius * scale);
        UI::ZUIPopBox(&ctx);
        UI::ZUIEndForeground(&ctx, parent);
    }
} // namespace ZEngine::UI
