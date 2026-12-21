#pragma once
#if defined(ZENGINE_GAMEPLAY_PARITY_FIXTURE)
#include <ZEngine/ECS/RuntimeWorldServices.h>
#include <ZEngine/Engine.h>
#include <cstdio>
#include "../../tests/scene/GameplayMovementFixture.h"

namespace ZEngine::Tests::GameplayParityProbe
{
    // The entities authored by SceneCookProcess write-gameplay.
    inline const auto      Entity       = uuids::uuid::from_string("20000000-0000-0000-0000-000000000002").value();
    inline constexpr float CookedStartX = 1.f;

    struct Observation
    {
        uint32_t BeforeCount = 0;
        uint32_t AfterCount  = 0;
        float    Before      = 0.f;
        float    After       = 0.f;
        bool     ValidBefore = false;
        bool     ValidAfter  = false;
    };
    inline Observation Result = {};

    inline void        Before(ECS::Scene& world, float dt, ECS::WorldCommands&)
    {
        ++Result.BeforeCount;
        const auto* engine = Engine::GetContext();
        float       drift  = 0.f;
        Result.ValidBefore = dt > 0.f && engine && engine->Scene == &world && engine->RuntimeServices && engine->RuntimeServices->IsActive(*engine) && GameplayMovementFixture::FindPosition(world, Entity, &Result.Before) && Result.Before == CookedStartX && GameplayMovementFixture::FindPosition(world, GameplayMovementFixture::DriftEntity, &drift) && drift == GameplayMovementFixture::DriftStartX;
    }

    inline void After(ECS::Scene& world, float, ECS::WorldCommands&)
    {
        ++Result.AfterCount;
        float drift       = 0.f;
        Result.ValidAfter = GameplayMovementFixture::FindPosition(world, Entity, &Result.After) && Result.After == Result.Before + GameplayMovementFixture::StepDelta && GameplayMovementFixture::FindPosition(world, GameplayMovementFixture::DriftEntity, &drift) && drift == GameplayMovementFixture::DriftStartX + GameplayMovementFixture::DriftDelta;
        Engine::RequestClose(); // End the test after this complete fixed step, even during catch-up.
    }

    [[nodiscard]] inline bool Verify()
    {
        const auto& lifecycle = GameplayMovementFixture::Observations;
        if (lifecycle.Prepared != 1 || lifecycle.Started != 1 || lifecycle.Released != 1 || lifecycle.Updates != 1 || Result.BeforeCount != 1 || Result.AfterCount != 1 || !Result.ValidBefore || !Result.ValidAfter)
        {
            std::fprintf(stderr, "gameplay parity: standalone expected one step starting at the cooked transform (before_count=%u after_count=%u before=%.9g after=%.9g)\n", Result.BeforeCount, Result.AfterCount, static_cast<double>(Result.Before), static_cast<double>(Result.After));
            return false;
        }
        GameplayMovementFixture::PrintObservation("standalone", Result.Before, Result.After);
        return true;
    }
} // namespace ZEngine::Tests::GameplayParityProbe

#endif // ZENGINE_GAMEPLAY_PARITY_FIXTURE
