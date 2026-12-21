#pragma once
#include <ZEngine/ECS/Components/LuaBehaviorComponent.h>
#include <ZEngine/ECS/Components/TransformComponent.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/ECS/Scene.h>

namespace ZEngine::Gameplay
{
    inline constexpr size_t MaxLuaInstances = 16;

    struct LuaWorldBinding
    {
        const ECS::Components::LuaBehaviorComponent* Component  = nullptr;
        uuids::uuid                                  EntityUUID = {};
        ECS::EntityID                                Target     = {};
    };

    struct LuaWorldBindings
    {
        Core::Containers::FixedArray<LuaWorldBinding, MaxLuaInstances> Entries = {};
        size_t                                                         Count   = 0;
    };

    using LuaReferenceTargets = Core::Containers::FixedArray<ECS::EntityID, MaxLuaEntityReferences>;
    using LuaReferenceUUIDs   = Core::Containers::FixedArray<uuids::uuid, MaxLuaEntityReferences>;

    [[nodiscard]] inline cstring ResolveLuaNumbers(const ECS::Components::LuaBehaviorComponent& binding, const LuaNumberSchema& schema, LuaNumberValues& output, cstring& field)
    {
        LuaNumberValues values = {};
        for (size_t i = 0; i < schema.Count; ++i)
        {
            values[i] = {schema.Entries[i].Name, schema.Entries[i].Default};
        }
        for (const auto& override_value : binding.Numbers)
        {
            if (!override_value.Name[0])
            {
                continue;
            }
            const auto* end       = schema.Entries.begin() + schema.Count;
            const auto* parameter = std::find_if(schema.Entries.begin(), end, [&](const auto& entry) { return entry.Name == override_value.Name; });
            if (parameter == end || !parameter->Accepts(override_value.Value))
            {
                field = override_value.Name.data();
                return parameter == end ? "numeric parameter is no longer declared" : "numeric override is outside its declared range";
            }
            values[parameter - schema.Entries.begin()] = override_value;
        }
        output = values;
        return nullptr;
    }

    [[nodiscard]] inline cstring CollectLuaReferenceUUIDs(const ECS::Components::LuaBehaviorComponent& binding, const LuaEntityReferenceSchema& schema, LuaReferenceUUIDs& output, cstring& field)
    {
        LuaReferenceUUIDs identities = {};
        for (const auto& assignment : binding.References)
        {
            if (assignment.Target.is_nil())
            {
                continue;
            }
            const auto* end   = schema.Names.begin() + schema.Count;
            const auto* found = std::find(schema.Names.begin(), end, assignment.Name);
            if (found == end || !identities[found - schema.Names.begin()].is_nil())
            {
                field = assignment.Name.data();
                return "unexpected entity reference assignment";
            }
            identities[found - schema.Names.begin()] = assignment.Target;
        }
        for (size_t i = 0; i < schema.Count; ++i)
        {
            if (identities[i].is_nil())
            {
                field = schema.Names[i].data();
                return "assign an entity from the Outliner";
            }
        }
        output = identities;
        return nullptr;
    }

    [[nodiscard]] inline cstring ResolveLuaReferenceTargets(ECS::Scene& scene, const LuaReferenceUUIDs& identities, const LuaEntityReferenceSchema& schema, LuaReferenceTargets& output, cstring& field)
    {
        LuaReferenceTargets targets = {};
        if (schema.Count)
        {
            scene.ForEach<ECS::Components::UUIDComponent, ECS::Components::TransformComponent>([&](ECS::EntityID entity, const auto& identity, const auto&) {
                for (size_t i = 0; i < schema.Count; ++i)
                {
                    if (identities[i] == identity.Value)
                    {
                        targets[i] = entity;
                    }
                }
            });
        }
        for (size_t i = 0; i < schema.Count; ++i)
        {
            if (!targets[i].IsValid())
            {
                field = schema.Names[i].data();
                return "target is missing or has no Transform";
            }
        }
        output = targets;
        return nullptr;
    }

    [[nodiscard]] inline cstring ResolveLuaReferences(ECS::Scene& scene, const ECS::Components::LuaBehaviorComponent& binding, const LuaEntityReferenceSchema& schema, LuaReferenceTargets& output, cstring& field)
    {
        LuaReferenceUUIDs identities = {};
        if (const auto* error = CollectLuaReferenceUUIDs(binding, schema, identities, field))
        {
            return error;
        }
        return ResolveLuaReferenceTargets(scene, identities, schema, output, field);
    }

    // Shared by Play preflight and cooking. Each host supplies its own target
    // lookup, because one inspects an ECS scene and the other a scene document.
    enum class LuaTargetValidationOrder : uint8_t
    {
        BeforeNumbers,
        AfterNumbers,
    };

    template <typename ValidateTargets>
    [[nodiscard]] cstring ValidateLuaBindingParameters(const ECS::Components::LuaBehaviorComponent& binding, const LuaBehaviorDeclaration& declaration, ValidateTargets validate_targets, LuaTargetValidationOrder order, cstring& field)
    {
        LuaReferenceUUIDs identities = {};
        if (const auto* error = CollectLuaReferenceUUIDs(binding, declaration.References, identities, field))
        {
            return error;
        }
        if (order == LuaTargetValidationOrder::BeforeNumbers)
        {
            if (const auto* error = validate_targets(identities, declaration.References, field))
            {
                return error;
            }
        }
        LuaNumberValues numbers = {};
        if (const auto* error = ResolveLuaNumbers(binding, declaration.Numbers, numbers, field))
        {
            return error;
        }
        return order == LuaTargetValidationOrder::AfterNumbers ? validate_targets(identities, declaration.References, field) : nullptr;
    }

    // Both hosts use the same bounded instance order, irrespective of ECS storage order.
    [[nodiscard]] inline bool CollectLuaWorldBindings(ECS::Scene& scene, LuaWorldBindings& output)
    {
        LuaWorldBindings pending = {};
        bool             valid   = true;
        scene.ForEach<ECS::Components::LuaBehaviorComponent>([&](ECS::EntityID entity, const auto& binding) {
            const auto* identity = scene.GetComponent<ECS::Components::UUIDComponent>(entity);
            const auto  name_end = std::find(binding.Behavior.begin(), binding.Behavior.end(), '\0');
            if (!valid || !identity || identity->Value.is_nil() || binding.ManifestUUID.is_nil() || pending.Count == MaxLuaInstances || !IsBehaviorName({binding.Behavior.data(), static_cast<size_t>(name_end - binding.Behavior.begin())}) || (pending.Count && binding.ManifestUUID != pending.Entries[0].Component->ManifestUUID))
            {
                valid = false;
                return;
            }
            pending.Entries[pending.Count++] = {&binding, identity->Value, entity};
        });
        if (!valid)
        {
            return false;
        }
        std::sort(pending.Entries.begin(), pending.Entries.begin() + pending.Count, [](const auto& a, const auto& b) { return a.EntityUUID < b.EntityUUID; });
        for (size_t i = 1; i < pending.Count; ++i)
        {
            if (pending.Entries[i - 1].EntityUUID == pending.Entries[i].EntityUUID)
            {
                return false;
            }
        }
        output = pending;
        return true;
    }
} // namespace ZEngine::Gameplay
