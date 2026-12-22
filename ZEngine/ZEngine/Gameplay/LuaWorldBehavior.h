#pragma once
#include <ZEngine/Core/Memory/NativePages.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/Gameplay/LuaFixedBehavior.h>
#include <ZEngine/Gameplay/LuaKeyboardActions.h>
#include <ZEngine/Gameplay/LuaProjectSources.h>
#include <ZEngine/Gameplay/LuaScriptBackend.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <ZEngine/Gameplay/LuaWorldBindings.h>
#include <ZEngine/Gameplay/ScriptBackendHost.h>
#include <chrono>
#include <cmath>

namespace ZEngine::Gameplay
{
    static_assert(MaxLuaInstances == LuaFixedBehavior::MaxInstances);
    inline constexpr size_t MaxLuaWorldHandles = MaxLuaInstances * (MaxLuaEntityReferences + 1);

    struct LuaWorldEntityHandle
    {
        ZE_ScriptEntityHandle Handle = 0;
        ECS::EntityID         Entity = {};
    };

    struct LuaWorldStepContext
    {
        ECS::Scene*                                                             World        = nullptr;
        Core::Containers::FixedArray<LuaActionValue, MaxLuaActions>             Actions      = {};
        Core::Containers::FixedArray<LuaPosition, MaxLuaInstances>              Positions    = {};
        Core::Containers::FixedArray<ECS::EntityID, MaxLuaEntityReferences + 1> Allowed      = {};
        Core::Containers::FixedArray<char, LuaStatusCapacity>                   Text         = {};
        ZE_ScriptCallToken                                                      Token        = 0;
        size_t                                                                  Current      = 0;
        size_t                                                                  AllowedCount = 0;
        float                                                                   LegacyMove   = 0.f;
        bool                                                                    LegacyReset  = false;
    };

    /// Owns the last admitted project snapshot and reload reconciliation state.
    struct LuaLiveReloadSnapshot
    {
        Core::Memory::ArenaAllocator                          Storage           = {};
        LuaProjectCatalog                                     Catalog           = {};
        Core::Containers::FixedArray<char*, MaxLuaBehaviors>  Sources           = {};
        Core::Containers::FixedArray<size_t, MaxLuaBehaviors> Sizes             = {};
        std::chrono::steady_clock::time_point                 RetryAfter        = {};
        uint64_t                                              SeenRevision      = 1;
        uint64_t                                              RequestGeneration = 0;
        uint64_t                                              ReportedRevision  = 0;
        bool                                                  Captured          = false;
        bool                                                  CoverageReported  = false;
    };

    /// Borrowed editor watch observation used to validate one maintenance pass.
    struct LuaLiveReloadPoll
    {
        LuaProjectVFS Project                       = {};
        bool (*IsCurrent)(void*, uint64_t) noexcept = nullptr;
        void*    Context                            = nullptr;
        uint64_t WatchRevision                      = 0;
        bool     WatchCovered                       = false;
    };

    /// Owner-thread Lua world, including its backend and staged update state.
    struct LuaWorldState final : Core::Memory::NativePageObject<LuaWorldState>
    {
        LuaWorldState()  = default;
        using TrackedIDs = Gameplay::LuaReferenceTargets;
        static_assert(Gameplay::MaxLuaEntityReferences == Gameplay::LuaFixedBehavior::MaxTrackedEntities);
        const LuaKeyboardActions*                                                                                     Keyboard                    = nullptr;
        ECS::Scene*                                                                                                   BoundWorld                  = nullptr;
        LuaWorldStepContext*                                                                                          ActiveStep                  = nullptr;
        Gameplay::LuaActionMap                                                                                        Actions                     = {};
        Core::Containers::FixedArray<ECS::EntityID, Gameplay::MaxLuaInstances>                                        Targets                     = {};
        Core::Containers::FixedArray<ZE_ScriptInstanceId, Gameplay::MaxLuaInstances>                                  InstanceIds                 = {};
        Core::Containers::FixedArray<uint64_t, Gameplay::MaxLuaInstances>                                             BehaviorLifetimes           = {};
        Core::Containers::FixedArray<uint64_t, Gameplay::MaxLuaInstances>                                             TransformLifetimes          = {};
        Core::Containers::FixedArray<Core::Containers::FixedArray<uint64_t, MaxLuaEntityReferences>, MaxLuaInstances> ReferenceTransformLifetimes = {};
        Core::Containers::FixedArray<Core::Containers::FixedArray<uint64_t, MaxLuaEntityReferences>, MaxLuaInstances> EmbeddedTransformLifetimes  = {};
        Core::Containers::FixedArray<LuaReferenceName, Gameplay::MaxLuaInstances>                                     BehaviorNames               = {};
        Core::Containers::FixedArray<LuaWorldEntityHandle, MaxLuaWorldHandles>                                        EntityHandles               = {};
        Core::Containers::FixedArray<TrackedIDs, Gameplay::MaxLuaInstances>                                           Tracked                     = {};
        Core::Containers::FixedArray<TrackedIDs, Gameplay::MaxLuaInstances>                                           Embedded                    = {};
        Core::Containers::FixedArray<Gameplay::LuaEntityReferenceSchema, Gameplay::MaxLuaInstances>                   ReferenceSchemas            = {};
        Core::Containers::FixedArray<Gameplay::LuaNumberValues, Gameplay::MaxLuaInstances>                            Numbers                     = {};
        Core::Containers::FixedArray<size_t, Gameplay::MaxLuaInstances>                                               NumberCounts                = {};
        Core::Containers::FixedArray<char, LuaStatusCapacity>                                                         Text                        = {};
        size_t                                                                                                        Count                       = 0;
        size_t                                                                                                        EntityHandleCount           = 0;
        bool                                                                                                          Started                     = false;
        bool                                                                                                          LifecycleLogging            = false;
        ZE_ScriptWorldId                                                                                              WorldId                     = 0;
        LuaLiveReloadSnapshot                                                                                         Reload                      = {};
        // Destroy the backend before its host context and borrowed world state.
        Gameplay::ScriptBackendHost                                                                                   Script{};
    };

    /// Prepare a world from cooked sources or a project VFS; optionally capture reload state.
    /// The caller owns the returned state and must keep its world alive until destruction.
    [[nodiscard]] LuaWorldState* PrepareLuaWorld(ECS::Scene& world, std::span<const LuaWorldSource> cooked_sources, const LuaProjectVFS* project = nullptr, bool capture_reload = false) noexcept;
    /// Activate the prepared backend for its bound world.
    [[nodiscard]] bool           StartLuaWorld(LuaWorldState& state, ECS::Scene& world) noexcept;
    /// Reconcile source changes at an owner-thread boundary between fixed steps.
    void                         MaintainLuaWorld(LuaWorldState& state, ECS::Scene& world, const LuaLiveReloadPoll& poll) noexcept;

    namespace Detail
    {
        void                             CaptureLuaLiveReload(LuaWorldState& state, const LuaProjectSources& sources, const LuaWorldBindings& bindings, std::span<const LuaWorldSource> cooked_sources, std::span<const std::string_view> admitted_sources, std::span<const uuids::uuid> script_ids) noexcept;
        [[nodiscard]] ZE_ScriptCallToken ReserveLuaWorldTokens(uint64_t count) noexcept;
        [[nodiscard]] bool               RunLuaBackendStep(LuaWorldState& state, size_t instance, float dt, ZE_ScriptCallToken token) noexcept;

        struct LuaWorldStepLease
        {
            LuaWorldState* State = nullptr;
            ~LuaWorldStepLease()
            {
                if (State)
                {
                    State->ActiveStep = nullptr;
                }
            }
        };

        template <typename ReadKey, typename StepDelta>
        [[nodiscard]] bool StepLuaWorld(LuaWorldState& state, ECS::Scene& world, ReadKey read_key, StepDelta step_delta) noexcept
        {
            if (state.ActiveStep || state.BoundWorld != &world)
            {
                return false;
            }
            if (!state.Count)
            {
                state.Text = {};
                return true;
            }
            if (!state.Started)
            {
                return false;
            }
            LuaWorldStepContext step = {};
            step.World               = &world;
            const auto first_token   = ReserveLuaWorldTokens(state.Count);
            if (!first_token)
            {
                return false;
            }
            LuaKeyboardActions::Sample(state.Actions, read_key, step.Actions);
            if (!state.Actions.Count)
            {
                step.LegacyMove  = static_cast<float>(read_key(LuaKey::Right).Held) - static_cast<float>(read_key(LuaKey::Left).Held);
                step.LegacyReset = read_key(LuaKey::R).JustDown;
            }
            Core::Containers::FixedArray<ECS::Components::TransformComponent*, MaxLuaInstances> targets = {};
            for (size_t i = 0; i < state.Count; ++i)
            {
                targets[i] = world.GetComponent<ECS::Components::TransformComponent>(state.Targets[i]);
                if (!targets[i])
                {
                    return false;
                }
                const auto& position = targets[i]->Position;
                step.Positions[i]    = {position.x, position.y, position.z};
                if (!step.Positions[i].IsFinite())
                {
                    return false;
                }
            }
            state.ActiveStep = &step;
            LuaWorldStepLease lease{&state};
            for (size_t i = 0; i < state.Count; ++i)
            {
                step.Current       = i;
                step.Token         = first_token + i;
                step.AllowedCount  = 1;
                step.Allowed[0]    = state.Targets[i];
                const bool updated = RunLuaBackendStep(state, i, step_delta(i), step.Token);
                step.Token         = 0;
                if (!updated)
                {
                    return false;
                }
            }
            for (size_t i = 0; i < state.Count; ++i)
            {
                const auto& position = step.Positions[i];
                targets[i]->Position = {position.X, position.Y, position.Z};
            }
            state.Text = step.Text;
            return true;
        }
    } // namespace Detail

    /// Update all Lua instances and publish their staged positions only on success.
    template <typename ReadKey>
    [[nodiscard]] bool StepLuaWorld(LuaWorldState& state, ECS::Scene& world, float dt, ReadKey read_key) noexcept
    {
        return Detail::StepLuaWorld(state, world, read_key, [dt](size_t) { return dt; });
    }
} // namespace ZEngine::Gameplay
