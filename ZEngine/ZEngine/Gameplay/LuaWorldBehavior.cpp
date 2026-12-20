#include <ZEngine/Gameplay/LuaWorldBehavior.h>
#include <cstdio>
#include <new>

namespace ZEngine::Gameplay
{
    LuaWorldState* PrepareLuaWorld(ECS::Scene& world, std::span<const LuaWorldSource> cooked_sources, const std::filesystem::path& manifest_path) noexcept
    {
        Gameplay::LuaWorldBindings bindings = {};
        if (!Gameplay::CollectLuaWorldBindings(world, bindings) || (!cooked_sources.empty() && cooked_sources.size() != bindings.Count))
        {
            std::fprintf(stderr, "Lua movement: expected declared behaviors with verified source\n");
            return nullptr;
        }
        if (!bindings.Count)
        {
            return new (std::nothrow) LuaWorldState{};
        }
        const auto                                                      authoring_sources = cooked_sources.empty() ? ReadLuaProjectSources(manifest_path) : LuaProjectSources{};
        Core::Containers::FixedArray<std::string_view, MaxLuaInstances> sources           = {};
        for (size_t i = 0; i < bindings.Count; ++i)
        {
            const auto& binding = bindings.Entries[i];
            if (!world.GetComponent<ECS::Components::TransformComponent>(binding.Target))
            {
                return nullptr;
            }
            if (cooked_sources.empty())
            {
                sources[i] = authoring_sources.Find(binding.Component->ManifestUUID, binding.Component->Behavior.data());
                if (sources[i].empty())
                {
                    return nullptr;
                }
            }
            else
            {
                if (cooked_sources[i].Target != binding.Target)
                {
                    return nullptr;
                }
                sources[i] = cooked_sources[i].Source;
            }
        }
        auto* state = new (std::nothrow) LuaWorldState{};
        if (!state || !state->Script.PrepareAll({sources.data(), bindings.Count}))
        {
            delete state;
            return nullptr;
        }
        state->Count           = bindings.Count;
        const auto* action_map = cooked_sources.empty() ? &authoring_sources.Catalog.Manifest.Actions : cooked_sources.front().Actions;
        if (action_map)
        {
            state->Actions = *action_map;
        }
        for (size_t i = 0; i < bindings.Count; ++i)
        {
            const auto& binding     = *bindings.Entries[i].Component;
            state->Targets[i]       = bindings.Entries[i].Target;
            const auto* declaration = cooked_sources.empty() ? authoring_sources.Catalog.Manifest.Find(binding.Behavior.data()) : nullptr;
            if (cooked_sources.empty() && !declaration)
            {
                delete state;
                return nullptr;
            }
            state->ReferenceSchemas[i] = declaration ? declaration->References : cooked_sources[i].References;
            const auto& numbers        = declaration ? declaration->Numbers : cooked_sources[i].Numbers;
            state->NumberCounts[i]     = numbers.Count;
            cstring field              = nullptr;
            if (const auto* error = Gameplay::ResolveLuaReferences(world, binding, state->ReferenceSchemas[i], state->Tracked[i], field))
            {
                std::fprintf(stderr, "Lua behavior %s.%s: %s\n", binding.Behavior.data(), field, error);
                delete state;
                return nullptr;
            }
            if (const auto* error = Gameplay::ResolveLuaNumbers(binding, numbers, state->Numbers[i], field))
            {
                std::fprintf(stderr, "Lua behavior %s.%s: %s\n", binding.Behavior.data(), field, error);
                delete state;
                return nullptr;
            }
        }
        return state;
    }
    static bool ResolveTrackedEntities(LuaWorldState& state, ECS::Scene& world) noexcept
    {
        bool needs_lookup = false;
        for (size_t i = 0; i < state.Count; ++i)
        {
            const auto uuids = state.Script.TrackedEntityUUIDs(i);
            if (state.NumberCounts[i] && !state.Script.UsesEntityAPI(i))
            {
                std::fprintf(stderr, "Lua entity behavior: numeric parameters require {update}\n");
                return false;
            }
            if (state.ReferenceSchemas[i].Count && (!state.Script.UsesEntityAPI(i) || (!uuids.empty() && !uuids.front().is_nil())))
            {
                std::fprintf(stderr, "Lua entity behavior: named references require {update} without embedded UUIDs\n");
                return false;
            }
            needs_lookup = needs_lookup || (!uuids.empty() && !uuids.front().is_nil());
        }
        if (needs_lookup)
        {
            world.ForEach<ECS::Components::UUIDComponent, ECS::Components::TransformComponent>([&](ECS::EntityID entity, const auto& identity, const auto&) {
                for (size_t i = 0; i < state.Count; ++i)
                {
                    const auto uuids = state.Script.TrackedEntityUUIDs(i);
                    for (size_t slot = 0; slot < uuids.size() && !uuids[slot].is_nil(); ++slot)
                    {
                        if (identity.Value == uuids[slot])
                        {
                            state.Tracked[i][slot] = entity;
                        }
                    }
                }
            });
        }
        for (size_t i = 0; i < state.Count; ++i)
        {
            const auto uuids = state.Script.TrackedEntityUUIDs(i);
            for (size_t slot = 0; slot < uuids.size() && !uuids[slot].is_nil(); ++slot)
            {
                if (!state.Tracked[i][slot].IsValid())
                {
                    std::fprintf(stderr, "Lua entity behavior: tracked entity has no transform in this scene\n");
                    return false;
                }
            }
        }
        return true;
    }

    bool StartLuaWorld(LuaWorldState& state, ECS::Scene& world) noexcept
    {
        if (state.Count && !state.Started)
        {
            state.Started = state.Script.Start() && ResolveTrackedEntities(state, world);
            return state.Started;
        }
        return true;
    }

    namespace Detail
    {
        std::optional<LuaEntityResult> EvaluateEntity(LuaWorldState& state, ECS::Scene& world, size_t index, float dt, LuaPosition position, std::span<const LuaActionValue> actions) noexcept
        {
            Core::Containers::FixedArray<LuaPosition, LuaFixedBehavior::MaxTrackedEntities> tracked_positions = {};
            size_t                                                                          tracked_count     = 0;
            for (const auto entity : state.Tracked[index])
            {
                if (!entity.IsValid())
                {
                    break;
                }
                const auto* tracked = world.GetComponent<ECS::Components::TransformComponent>(entity);
                if (!tracked)
                {
                    return std::nullopt;
                }
                const auto tracked_position = ReadPosition(*tracked);
                if (!tracked_position.IsFinite())
                {
                    return std::nullopt;
                }
                tracked_positions[tracked_count++] = tracked_position;
            }
            return state.Script.EvaluateEntity(
                dt,
                index,
                {
                .Actions      = actions,
                .Tracked      = {                  tracked_positions.data(),                       tracked_count},
                .Self         = position,
                .Bindings     = &state.Actions,
                .TrackedNames = {state.ReferenceSchemas[index].Names.data(), state.ReferenceSchemas[index].Count},
                .Numbers      = {               state.Numbers[index].data(),           state.NumberCounts[index]},
            });
        }

        std::optional<LuaPosition> EvaluateLegacyMovement(LuaFixedBehavior& script, size_t index, float dt, LuaPosition position, LuaMovementInput input) noexcept
        {
            input.LocalX      = position.X;
            const auto result = script.Evaluate(dt, index, input);
            if (!result || !std::isfinite(input.LocalX + result->Displacement))
            {
                return std::nullopt;
            }
            return LuaPosition{input.LocalX + result->Displacement, position.Y, position.Z};
        }
    } // namespace Detail
} // namespace ZEngine::Gameplay
