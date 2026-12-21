#pragma once
#include <cstdint>

namespace ZEngine::ECS
{
    class Scene;
    class ActorManager;
    class WorldTick;
    class WorldCommands;
} // namespace ZEngine::ECS

namespace Tetragrama
{
    inline constexpr char PLAY_MATERIAL_OVERRIDE_UNSUPPORTED[] = "This scene contains per-entity material overrides, which are not yet supported in Play.";

    enum class PlayService : uint32_t
    {
        Gameplay               = 1u << 0,
        ActorRestoration       = 1u << 1,
        Physics                = 1u << 2,
        UnclassifiedComponents = 1u << 3,
        MaterialOverrides      = 1u << 4,
        LuaBehavior            = 1u << 5,
    };
    enum class PlayReservation : uint32_t
    {
        ReturnFrame           = 1u << 0,
        ReturnRenderResources = 1u << 1,
        RuntimeServices       = 1u << 2,
        RuntimeRetirement     = 1u << 3,
        ReturnResourceSlot    = 1u << 4,
        ReturnFrameBinding    = 1u << 5,
        RuntimeFrame          = 1u << 6,
        InputRouting          = 1u << 7,
        PublicControls        = 1u << 8,
        OverlapBudget         = 1u << 9,
        RegistryIsolation     = 1u << 10,
        AssetValidation       = 1u << 11,
    };
    constexpr uint32_t PlayBit(PlayService value) noexcept
    {
        return static_cast<uint32_t>(value);
    }
    constexpr uint32_t PlayBit(PlayReservation value) noexcept
    {
        return static_cast<uint32_t>(value);
    }

    /// A report is not an activation permit. The runtime-service reservation
    /// alone does not establish gameplay completeness or the dual-world budget.
    struct EditorPlayAdmissionReport
    {
        enum class Outcome : uint8_t
        {
            NotPrepared,
            Invalidated,
            PendingCommands,
            UnsupportedServices,
            MissingCapacity,
            Busy,
            Ready
        };
        Outcome            Result                     = Outcome::NotPrepared;
        uint32_t           RequiredServices           = 0;
        uint32_t           UnsupportedServices        = 0;
        uint32_t           MissingReservations        = 0;
        uint32_t           ActorCount                 = 0;
        uint32_t           EditorProxyCount           = 0;
        uint32_t           SystemCount                = 0;
        uint32_t           RigidBodyCount             = 0;
        uint32_t           MaterialOverrideCount      = 0;
        uint32_t           UnclassifiedEntityCount    = 0;
        uint64_t           CpuArenaReservedBytes      = 0;
        uint64_t           CpuArenaTrackingBytes      = 0;
        uint64_t           CpuConfiguredBytes         = 0;
        uint64_t           CpuConfiguredReservedBytes = 0;
        uint64_t           CpuConfiguredTrackingBytes = 0;
        uint64_t           CpuPreviewScratchBytes     = 0;
        uint64_t           CpuLimitBytes              = 0;
        uint64_t           CpuOwnerOverheadBytes      = 0;
        uint64_t           GpuAdmittedBytes           = 0;
        uint64_t           GpuLimitBytes              = 0;
        uint32_t           RetirementReserved         = 0;
        uint32_t           RetirementQueued           = 0;
        uint32_t           RetirementDraining         = 0;
        bool               CpuOwnersBounded           = false;
        bool               GpuLedgerBounded           = false;
        [[nodiscard]] bool CanActivate() const noexcept
        {
            return Result == Outcome::Ready && !UnsupportedServices && !MissingReservations;
        }
    };

    struct PlaySceneCapabilities
    {
        uint32_t RigidBodyCount          = 0;
        uint32_t MaterialOverrideCount   = 0;
        uint32_t UnclassifiedEntityCount = 0;
        bool     HasLuaAttachment        = false;
    };

    /// Inspects only the live authoring world. Unknown component types are
    /// conservatively reported as unclassified; actor types are never inferred.
    [[nodiscard]] PlaySceneCapabilities     InspectPlaySceneCapabilities(const ZEngine::ECS::Scene&) noexcept;
    [[nodiscard]] EditorPlayAdmissionReport InspectPlayServices(const PlaySceneCapabilities&, const ZEngine::ECS::ActorManager&, const ZEngine::ECS::WorldTick&, const ZEngine::ECS::WorldCommands&) noexcept;
    [[nodiscard]] EditorPlayAdmissionReport InspectPlayServices(const ZEngine::ECS::Scene&, const ZEngine::ECS::ActorManager&, const ZEngine::ECS::WorldTick&, const ZEngine::ECS::WorldCommands&) noexcept;
} // namespace Tetragrama
