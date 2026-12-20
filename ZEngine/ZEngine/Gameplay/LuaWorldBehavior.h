#pragma once
#include <ZEngine/Core/Memory/NativePages.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/Gameplay/LuaFixedBehavior.h>
#include <ZEngine/Gameplay/LuaKeyboardActions.h>
#include <ZEngine/Gameplay/LuaProjectSources.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <ZEngine/Gameplay/LuaWorldBindings.h>

namespace ZEngine::Gameplay
{
    static_assert(MaxLuaInstances == LuaFixedBehavior::MaxInstances);

    struct LuaWorldState final : Core::Memory::NativePageObject<LuaWorldState>
    {
        LuaWorldState()  = default;
        using TrackedIDs = Gameplay::LuaReferenceTargets;
        static_assert(Gameplay::MaxLuaEntityReferences == Gameplay::LuaFixedBehavior::MaxTrackedEntities);
        Gameplay::LuaFixedBehavior                                                                  Script{};
        const LuaKeyboardActions*                                                                   Keyboard         = nullptr;
        Gameplay::LuaActionMap                                                                      Actions          = {};
        Core::Containers::FixedArray<ECS::EntityID, Gameplay::MaxLuaInstances>                      Targets          = {};
        Core::Containers::FixedArray<TrackedIDs, Gameplay::MaxLuaInstances>                         Tracked          = {};
        Core::Containers::FixedArray<Gameplay::LuaEntityReferenceSchema, Gameplay::MaxLuaInstances> ReferenceSchemas = {};
        Core::Containers::FixedArray<Gameplay::LuaNumberValues, Gameplay::MaxLuaInstances>          Numbers          = {};
        Core::Containers::FixedArray<size_t, Gameplay::MaxLuaInstances>                             NumberCounts     = {};
        decltype(Gameplay::LuaEntityResult::Status)                                                 Text             = {};
        size_t                                                                                      Count            = 0;
        bool                                                                                        Started          = false;
    };

    [[nodiscard]] LuaWorldState*     PrepareLuaWorld(ECS::Scene& world, std::span<const LuaWorldSource> cooked_sources, const std::filesystem::path& manifest_path) noexcept;
    [[nodiscard]] inline LuaPosition ReadPosition(const ECS::Components::TransformComponent& transform) noexcept
    {
        return {transform.Position.x, transform.Position.y, transform.Position.z};
    }
    [[nodiscard]] bool StartLuaWorld(LuaWorldState& state, ECS::Scene& world) noexcept;

    namespace Detail
    {
        [[nodiscard]] std::optional<LuaEntityResult> EvaluateEntity(LuaWorldState& state, ECS::Scene& world, size_t index, float dt, LuaPosition position, std::span<const LuaActionValue> actions) noexcept;
        [[nodiscard]] std::optional<LuaPosition>     EvaluateLegacyMovement(LuaFixedBehavior& script, size_t index, float dt, LuaPosition position, LuaMovementInput input) noexcept;

        template <typename ReadKey, typename StepDelta>
        [[nodiscard]] bool StepLuaWorld(LuaWorldState& state, ECS::Scene& world, ReadKey read_key, StepDelta step_delta) noexcept
        {

            Core::Containers::FixedArray<ECS::Components::TransformComponent*, Gameplay::MaxLuaInstances> targets   = {};
            Core::Containers::FixedArray<Gameplay::LuaPosition, Gameplay::MaxLuaInstances>                positions = {};
            Gameplay::LuaKeyboardActions::Values                                                          actions   = {};
            Gameplay::LuaKeyboardActions::Sample(state.Actions, read_key, actions);
            Gameplay::LuaMovementInput input = {
                .Actions = {actions.data(), state.Actions.Count}
            };
            if (!state.Actions.Count)
            {
                // v1 prototype compatibility; v2 content names its own controls.
                input.MoveX        = static_cast<float>(read_key(Gameplay::LuaKey::Right).Held) - static_cast<float>(read_key(Gameplay::LuaKey::Left).Held);
                input.ResetPressed = read_key(Gameplay::LuaKey::R).JustDown;
            }
            decltype(state.Text) text = {};
            for (size_t i = 0; i < state.Count; ++i)
            {
                targets[i] = world.GetComponent<ECS::Components::TransformComponent>(state.Targets[i]);
                if (!targets[i])
                {
                    return false;
                }
                const auto position = ReadPosition(*targets[i]);
                if (!position.IsFinite())
                {
                    return false;
                }
                const float step = step_delta(i);
                if (state.Script.UsesEntityAPI(i))
                {
                    const auto result = EvaluateEntity(state, world, i, step, position, input.Actions);
                    if (!result)
                    {
                        return false;
                    }
                    positions[i] = result->Position.value_or(position);
                    if (!text[0] && result->Status[0])
                    {
                        text = result->Status;
                    }
                    continue;
                }
                const auto legacy_position = EvaluateLegacyMovement(state.Script, i, step, position, input);
                if (!legacy_position)
                {
                    return false;
                }
                positions[i] = *legacy_position;
            }
            for (size_t i = 0; i < state.Count; ++i)
            {
                const auto& position = positions[i];
                targets[i]->Position = {position.X, position.Y, position.Z};
            }
            state.Text = text;
            return true;
        }
    } // namespace Detail

    template <typename ReadKey>
    [[nodiscard]] bool StepLuaWorld(LuaWorldState& state, ECS::Scene& world, float dt, ReadKey read_key) noexcept
    {
        return Detail::StepLuaWorld(state, world, read_key, [dt](size_t) { return dt; });
    }
} // namespace ZEngine::Gameplay
