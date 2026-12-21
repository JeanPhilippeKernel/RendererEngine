#include <Tetragrama/EditorPlayAdmission.h>
#include <ZEngine/ECS/ActorManager.h>
#include <ZEngine/ECS/Components/CameraComponent.h>
#include <ZEngine/ECS/Components/LightComponent.h>
#include <ZEngine/ECS/Components/LuaBehaviorComponent.h>
#include <ZEngine/ECS/Components/MaterialComponent.h>
#include <ZEngine/ECS/Components/MeshComponent.h>
#include <ZEngine/ECS/Components/NameComponent.h>
#include <ZEngine/ECS/Components/ParentComponent.h>
#include <ZEngine/ECS/Components/RigidBodyComponent.h>
#include <ZEngine/ECS/Components/TransformComponent.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/ECS/Scene.h>
#include <ZEngine/ECS/WorldCommands.h>
#include <ZEngine/ECS/WorldTick.h>

using ZEngine::ECS::ActorManager;
using ZEngine::ECS::ARCHETYPE_MASK_CAPACITY;
using ZEngine::ECS::ArchetypeMask;
using ZEngine::ECS::ComponentTypeID;
using ZEngine::ECS::ComponentTypeOf;
using ZEngine::ECS::EntityID;
using ZEngine::ECS::Scene;
using ZEngine::ECS::WorldCommands;
using ZEngine::ECS::WorldTick;
using ZEngine::ECS::Components::CameraComponent;
using ZEngine::ECS::Components::LightComponent;
using ZEngine::ECS::Components::LuaBehaviorComponent;
using ZEngine::ECS::Components::MaterialComponent;
using ZEngine::ECS::Components::MeshComponent;
using ZEngine::ECS::Components::NameComponent;
using ZEngine::ECS::Components::ParentComponent;
using ZEngine::ECS::Components::RigidBodyComponent;
using ZEngine::ECS::Components::TransformComponent;
using ZEngine::ECS::Components::UUIDComponent;

namespace Tetragrama
{

    PlaySceneCapabilities InspectPlaySceneCapabilities(const Scene& scene) noexcept
    {
        PlaySceneCapabilities capabilities = {};
        ArchetypeMask         known        = 0;
        const ComponentTypeID types[]      = {ComponentTypeOf<UUIDComponent>(), ComponentTypeOf<NameComponent>(), ComponentTypeOf<ParentComponent>(), ComponentTypeOf<TransformComponent>(), ComponentTypeOf<MeshComponent>(), ComponentTypeOf<MaterialComponent>(), ComponentTypeOf<LightComponent>(), ComponentTypeOf<CameraComponent>(), ComponentTypeOf<RigidBodyComponent>(), ComponentTypeOf<LuaBehaviorComponent>()};
        for (const auto type : types)
        {
            if (type < ARCHETYPE_MASK_CAPACITY)
            {
                known |= ArchetypeMask{1} << type;
            }
        }
        scene.ForEachEntity([&](EntityID entity) {
            capabilities.HasLuaAttachment = capabilities.HasLuaAttachment || scene.HasComponent<LuaBehaviorComponent>(entity);
            if (scene.HasComponent<RigidBodyComponent>(entity))
            {
                ++capabilities.RigidBodyCount;
            }
            const auto* material = scene.GetComponent<MaterialComponent>(entity);
            if (material && !material->MaterialUUID.is_nil())
            {
                ++capabilities.MaterialOverrideCount;
            }
            if (scene.GetMask(entity) & ~known)
            {
                ++capabilities.UnclassifiedEntityCount;
            }
        });
        return capabilities;
    }

    EditorPlayAdmissionReport InspectPlayServices(const PlaySceneCapabilities& capabilities, const ActorManager& actors, const WorldTick& tick, const WorldCommands& commands) noexcept
    {
        EditorPlayAdmissionReport report = {};
        report.RequiredServices          = PlayBit(PlayService::Gameplay);
        if (capabilities.HasLuaAttachment)
        {
            report.RequiredServices |= PlayBit(PlayService::LuaBehavior);
        }
        report.ActorCount              = actors.Count();
        report.EditorProxyCount        = actors.EditorProxyCount();
        report.SystemCount             = tick.SystemCount();
        report.RigidBodyCount          = capabilities.RigidBodyCount;
        report.MaterialOverrideCount   = capabilities.MaterialOverrideCount;
        report.UnclassifiedEntityCount = capabilities.UnclassifiedEntityCount;
        if (report.ActorCount != report.EditorProxyCount)
        {
            report.RequiredServices |= PlayBit(PlayService::ActorRestoration);
        }
        if (report.RigidBodyCount)
        {
            report.RequiredServices |= PlayBit(PlayService::Physics);
        }
        if (report.MaterialOverrideCount)
        {
            report.RequiredServices |= PlayBit(PlayService::MaterialOverrides);
        }
        if (report.UnclassifiedEntityCount)
        {
            report.RequiredServices |= PlayBit(PlayService::UnclassifiedComponents);
        }
        // A world inspection alone cannot prove service ownership or gameplay
        // completeness. The host may clear capabilities after explicit checks.
        report.UnsupportedServices = report.RequiredServices;
        report.MissingReservations = PlayBit(PlayReservation::ReturnFrame) | PlayBit(PlayReservation::ReturnFrameBinding) | PlayBit(PlayReservation::ReturnResourceSlot) | PlayBit(PlayReservation::ReturnRenderResources) | PlayBit(PlayReservation::RuntimeServices) | PlayBit(PlayReservation::RuntimeRetirement) | PlayBit(PlayReservation::RuntimeFrame) | PlayBit(PlayReservation::InputRouting) | PlayBit(PlayReservation::PublicControls) | PlayBit(PlayReservation::OverlapBudget) | PlayBit(PlayReservation::RegistryIsolation) | PlayBit(PlayReservation::AssetValidation);
        report.Result              = commands.IsEmpty() && !commands.Failed() ? EditorPlayAdmissionReport::Outcome::UnsupportedServices : EditorPlayAdmissionReport::Outcome::PendingCommands;
        return report;
    }

    EditorPlayAdmissionReport InspectPlayServices(const Scene& scene, const ActorManager& actors, const WorldTick& tick, const WorldCommands& commands) noexcept
    {
        return InspectPlayServices(InspectPlaySceneCapabilities(scene), actors, tick, commands);
    }
} // namespace Tetragrama
