#pragma once
#include <ZEngine/Gameplay/LuaBehaviorManifest.h>
#include <uuid.h>

namespace ZEngine::ECS
{
    class SceneValue;
    class SceneComponentSchemaRegistry;
    struct SceneDiagnostics;

    [[nodiscard]] bool RegisterLuaBehaviorSceneSchema(SceneComponentSchemaRegistry&, SceneDiagnostics* = nullptr);
} // namespace ZEngine::ECS

namespace ZEngine::ECS::Components
{
    // One named binding per entity. The project manifest owns the script UUID.
    struct LuaBehaviorComponent
    {
        struct EntityReference
        {
            uuids::uuid                Target                                   = {};
            Gameplay::LuaReferenceName Name                                     = {};

            bool                       operator==(const EntityReference&) const = default;
        };

        uuids::uuid                                                                     ManifestUUID = {};
        Core::Containers::FixedArray<char, Gameplay::MaxBehaviorNameBytes + 1>          Behavior     = {};
        Core::Containers::FixedArray<EntityReference, Gameplay::MaxLuaEntityReferences> References   = {};
        Gameplay::LuaNumberValues                                                       Numbers      = {};

        [[nodiscard]] uuids::uuid                                                       Reference(std::string_view name) const noexcept
        {
            for (const auto& reference : References)
            {
                if (name == reference.Name.data())
                {
                    return reference.Target;
                }
            }
            return {};
        }
    };
} // namespace ZEngine::ECS::Components

namespace ZEngine::ECS
{
    [[nodiscard]] bool ReadLuaBehaviorValue(const SceneValue&, Components::LuaBehaviorComponent&, SceneDiagnostics* = nullptr);
}
