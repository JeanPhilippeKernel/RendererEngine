#pragma once
#include <ZEngine/Applications/GameApplication.h>
#include <ZEngine/ECS/Components/TransformComponent.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <cstdio>
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
#include <ZEngine/Engine.h>
#include <ZEngine/Gameplay/LuaWorldBehavior.h>
#include <utility>
#endif

namespace ZEngine::Tests::GameplayMovementFixture
{
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
    inline constexpr float       StepDelta             = 0.05f; // Right held for one 60 Hz step at three units/sec.
    inline constexpr char        Backend[]             = "lua";
    inline constexpr float       DriftStartX           = 4.f;
    inline constexpr float       DriftDelta            = 2.f;
    inline const auto            DriftEntity           = uuids::uuid::from_string("ffffffff-ffff-ffff-ffff-fffffffffff0").value();
    inline Core::VFS::VFSPath    AuthoringManifestPath = {}; // Set only by the editor test executable.
    static_assert(Gameplay::MaxLuaInstances == Gameplay::LuaFixedBehavior::MaxInstances);

    // Process-wide counters are observation only; the VM belongs to each world.
    struct LifecycleObservations
    {
        uint32_t Prepared = 0;
        uint32_t Started  = 0;
        uint32_t Released = 0;
        uint32_t Updates  = 0;
    };
    inline LifecycleObservations        Observations      = {};
    inline bool                         FaultOnNextUpdate = false; // Desktop test injection only.

    inline Gameplay::LuaKeyboardActions Keyboard          = {};

    using LuaFixtureState                                 = Gameplay::LuaWorldState;
    inline const LuaFixtureState* Presented               = nullptr;

    template <bool UseKeyboard>
    inline void* Prepare(void*, ECS::Scene& world, ECS::ActorManager& actors, ECS::RuntimeBehaviorResources resources) noexcept
    {
        std::span<const Gameplay::LuaWorldSource> cooked_sources = {};
        if (!resources.Read(Gameplay::LuaWorldSourceType, cooked_sources))
        {
            return nullptr;
        }
        if constexpr (UseKeyboard)
        {
            if (!Keyboard.Ready())
            {
                return nullptr;
            }
        }
        auto* engine = Engine::GetContext();
        const Gameplay::LuaProjectVFS project = {engine ? engine->VFS : nullptr, AuthoringManifestPath};
        auto*                         state   = Gameplay::PrepareLuaWorld(world, actors, cooked_sources, &project);
        if (state && state->Count)
        {
            ++Observations.Prepared;
        }
        return state;
    }

    inline void Release(void* state) noexcept
    {
        if (Presented == state)
        {
            Presented = nullptr;
        }
        if (static_cast<LuaFixtureState*>(state)->Count)
        {
            ++Observations.Released;
        }
        delete static_cast<LuaFixtureState*>(state);
    }
#else
    inline constexpr char Backend[] = "cpp";
#endif

    inline void PrintObservation(const char* host, float before, float after)
    {
        std::fprintf(stderr, "gameplay parity: host=%s backend=%s steps=1 before=%.9g after=%.9g\n", host, Backend, static_cast<double>(before), static_cast<double>(after));
    }

    inline void ApplyMovement(ECS::Scene& world, float displacement)
    {
        world.ForEach<ECS::Components::TransformComponent>([=](ECS::EntityID, ECS::Components::TransformComponent& transform) { transform.Position.x += displacement; });
    }

#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
    template <bool UseKeyboard, ECS::SystemFn Before, ECS::SystemFn After>
    [[nodiscard]] bool Update(void* state, ECS::Scene& world, float dt, ECS::WorldCommands& commands) noexcept
    {
        auto& fixture = *static_cast<LuaFixtureState*>(state);
        if (!fixture.Count)
        {
            return true;
        }
        if (!fixture.Started)
        {
            if (!Gameplay::StartLuaWorld(fixture, world))
            {
                return false;
            }
            ++Observations.Started;
        }
        if constexpr (Before != nullptr)
        {
            Before(world, dt, commands);
        }
        const auto inject_fault = std::exchange(FaultOnNextUpdate, false);
        ++Observations.Updates;
        const auto read_key = [&](Gameplay::LuaKey key) {
            if constexpr (UseKeyboard)
            {
                return Keyboard.Read(key, commands.RuntimeInput());
            }
            return Input::InputButtonState{.Held = key == Gameplay::LuaKey::Right};
        };
        const auto step_delta = [&](size_t index) { return inject_fault && index + 1 == fixture.Count ? -dt : dt; };
        if (!Gameplay::Detail::StepLuaWorld(fixture, world, read_key, step_delta, false, &commands))
        {
            return false;
        }
        Presented = &fixture;
        if constexpr (After != nullptr)
        {
            After(world, dt, commands);
        }
        return true;
    }

    template <ECS::SystemFn Before = nullptr, ECS::SystemFn After = nullptr, bool UseKeyboard = false>
    [[nodiscard]] bool Configure(Applications::GameApplication& app)
    {
        const ECS::RuntimeWorldBehavior behavior = {
            .Prepare = Prepare<UseKeyboard>,
            .Update  = Update<UseKeyboard, Before, After>,
            .Release = Release,
            .FrameUpdate =
                +[](void* opaque, ECS::Scene& world, float dt, ECS::WorldCommands& commands) noexcept {
                    auto& state = *static_cast<LuaFixtureState*>(opaque);
                    if (!state.Count)
                    {
                        return true;
                    }
                    if (!state.Started)
                    {
                        if (!Gameplay::StartLuaWorld(state, world))
                        {
                            return false;
                        }
                        ++Observations.Started;
                    }
                    const auto read_key = [&](Gameplay::LuaKey key) {
                        if constexpr (UseKeyboard)
                        {
                            return Keyboard.Read(key, commands.RuntimeInput());
                        }
                        return Input::InputButtonState{.Held = key == Gameplay::LuaKey::Right};
                    };
                    return Gameplay::FrameLuaWorld(state, world, dt, read_key, &commands);
                },
        };
        return app.ConfigureGameplay({}, ECS::WorldCommands::DEFAULT_COMMAND_CAPACITY, behavior, ECS::RegisterLuaBehaviorSceneSchema) == Gameplay::ScheduleInstallResult::Installed;
    }

    [[nodiscard]] inline bool ConfigurePlayable(Applications::GameApplication& app)
    {
        return Configure<nullptr, nullptr, true>(app);
    }
#else
    inline constexpr float StepDelta = 1.f;
    inline void            Move(ECS::Scene& world, float, ECS::WorldCommands&)
    {
        ApplyMovement(world, StepDelta);
    }

    [[nodiscard]] inline bool Configure(Applications::GameApplication& app)
    {
        const Gameplay::FixedSystemDefinition movement{"fixture.move", Move};
        const Gameplay::FixedPhaseDefinition  phase{
            {&movement, 1},
            "movement"
        };
        return app.ConfigureGameplay({&phase, 1}, 0) == Gameplay::ScheduleInstallResult::Installed;
    }
#endif

    [[nodiscard]] inline bool FindPosition(ECS::Scene& scene, const uuids::uuid& uuid, float* position)
    {
        bool found = false;
        scene.ForEach<ECS::Components::UUIDComponent, ECS::Components::TransformComponent>([&](ECS::EntityID, const auto& identity, const auto& transform) {
            if (identity.Value == uuid)
            {
                *position = transform.Position.x;
                found     = true;
            }
        });
        return found;
    }
} // namespace ZEngine::Tests::GameplayMovementFixture
