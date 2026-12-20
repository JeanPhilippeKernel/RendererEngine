#pragma once
#include <ZEngine/UI/GameplayStatusOverlay.h>
#include "GameplayMovementFixture.h"

namespace ZEngine::Tests::GameplayStatusOverlay
{
    inline void Draw(UI::ZUIContext& ctx, float x, float y, float available_width)
    {
        const auto* active = GameplayMovementFixture::Presented;
        if (active)
        {
            UI::DrawGameplayStatus(ctx, active->Text.data(), x, y, available_width);
        }
    }

    inline void DrawStandalone(UI::ZUIContext& ctx)
    {
        Draw(ctx, 0.f, 0.f, static_cast<float>(ctx.ScreenW));
    }
} // namespace ZEngine::Tests::GameplayStatusOverlay
