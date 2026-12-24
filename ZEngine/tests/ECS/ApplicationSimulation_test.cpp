#include <ZEngine/ECS/Components/TransformComponent.h>
#include <ZEngine/ECS/RuntimeWorldServices.h>
#include <ZEngine/ECS/SceneInstance.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Engine/FixedTimestepAccumulator.h>
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <new>

using namespace ZEngine;
using namespace ZEngine::ECS;
using namespace ZEngine::ECS::Components;

namespace
{
    struct SimulationApplication : Applications::GameApplication
    {
        bool     Enabled        = true;
        bool     StepRequested  = false;
        uint32_t CompletedSteps = 0;
        void     OverrideWindowConfiguration() override {}
        void     OnInitializing() override {}
        void     OnInitialized() override {}
        void     OnEvent(Core::CoreEvent&) override {}
        void     OnUpdate(float) override {}
        void     OnPreRender() override {}
        void     OnPostRender() override {}
        void     OnRenderUI() override {}
        void     OnClosing() override {}
        void     OnClosed() override {}
        bool     ShouldSimulate() const override
        {
            return Enabled;
        }
        bool ShouldStepSimulation() const override
        {
            return StepRequested;
        }
        void OnSingleSimulationStepCompleted() override
        {
            StepRequested = false;
            ++CompletedSteps;
        }
    };

    struct SimulationMarker
    {
        uint32_t Steps  = 0;
        float    LastDt = 0.f;
    };

    struct RebindingProbe
    {
        EngineContext*                    Context     = nullptr;
        Scene*                            World       = nullptr;
        WorldTick*                        Tick        = nullptr;
        WorldCommands*                    Commands    = nullptr;
        ActorManager*                     Actors      = nullptr;
        Timing::FixedTimestepAccumulator* Accumulator = nullptr;
    };
    RebindingProbe* g_rebinding_probe = nullptr;

    struct SimulationActor : Actor
    {
        uint32_t Steps      = 0;
        float    LastDt     = 0.f;
        bool     SawCommand = false;
        void     OnCreate() override
        {
            AddComponent<TransformComponent>({});
        }
        void OnTick(float dt) override
        {
            ++Steps;
            LastDt                                          = dt;
            SawCommand                                      = HasComponent<SimulationMarker>();
            GetComponent<TransformComponent>()->Position.y += 2.f;
        }
    };

    struct StopSimulationActor : SimulationActor
    {
        SimulationApplication* App     = nullptr;
        EngineContext*         Context = nullptr;
        void                   OnTick(float dt) override
        {
            SimulationActor::OnTick(dt);
            if (App)
                App->Enabled = false;
            if (Context)
                Context->CloseRequested.value.store(true, std::memory_order_release);
        }
    };

    class ApplicationSimulationTest : public testing::Test
    {
    protected:
        Core::Memory::MemoryManager      Memory   = {};
        Scene                            World    = {};
        WorldTick                        Tick     = {};
        WorldCommands                    Commands = {};
        ActorManager                     Actors   = {};
        SimulationApplication            App      = {};
        std::unique_ptr<EngineContext>   Context  = {};
        Timing::FixedTimestepAccumulator Accumulator{};
        EntityID                         Entity          = {};
        Core::Memory::ArenaAllocator     RuntimeArena    = {};
        PaddedAtomic<bool>               RuntimeOccupied = {};
        SceneStorageSlot                 RuntimeSlot     = {};
        std::unique_ptr<SceneInstance>   Runtime         = {};
        RuntimeWorldServices             Services        = {};

        void                             SetUp() override
        {
            Memory.Initialize(ZMega(64), {});
            World.Initialize(&Memory.MainArena);
            Tick.Initialize(&Memory.MainArena);
            Commands.Initialize(&Memory.MainArena);
            Actors.Initialize(&Memory.MainArena, World);
            Context                = std::make_unique<EngineContext>();
            Context->App           = &App;
            Context->Scene         = &World;
            Context->WorldTick     = &Tick;
            Context->WorldCommands = &Commands;
            Context->ActorManager  = &Actors;
            Entity                 = World.CreateEntity();
            World.AddComponent<TransformComponent>(
                Entity,
                {
                .Position = { 4.f, 0.f, 0.f},
                  .PreviousPosition = {-7.f, 0.f, 0.f}
            });
            World.AddComponent<SimulationMarker>(Entity, {});
        }
        void TearDown() override
        {
            if (Runtime)
            {
                Context->RuntimeServices = nullptr;
                (void) Services.Release();
                Runtime.reset();
            }
            Commands.Clear();
            Actors.Shutdown();
            World.Shutdown();
            Context.reset();
            Memory.Shutdown();
        }
        void RegisterSystem()
        {
            (void) Tick.RegisterSystem(
                [](Scene& world, float dt, WorldCommands&) {
                    world.ForEach<TransformComponent, SimulationMarker>([](EntityID, TransformComponent& transform, SimulationMarker& marker) {
                        transform.Position.x += 1.f;
                        ++marker.Steps;
                    });
                    world.ForEach<SimulationMarker>([&](EntityID, SimulationMarker& marker) { marker.LastDt = dt; });
                },
                {.WriteMask = MaskBit(ComponentTypeOf<TransformComponent>()) | MaskBit(ComponentTypeOf<SimulationMarker>())});
            Tick.Commit();
        }
        float Advance(float dt)
        {
            return Engine::AdvanceSimulation(*Context, Accumulator, dt);
        }
        bool CreateRuntime()
        {
            Memory.MainArena.CreateSubArena(ZMega(16), &RuntimeArena, "RuntimeWorldServicesTest");
            RuntimeSlot                   = {&RuntimeArena, &RuntimeOccupied};
            SceneStorageLease lease       = {};
            SceneDiagnostics  diagnostics = {};
            return SceneStorageLease::Acquire({&RuntimeSlot, 1}, &lease) && SceneInstance::Create(std::move(lease), &Runtime, &diagnostics);
        }
        bool ActivateRuntime()
        {
            ScenePublication::Transition transition = {};
            if (!Context->ScenePublication.TryBegin(Context->ScenePublication.Generation(), &transition))
            {
                return false;
            }
            Context->Scene           = &Runtime->World();
            Context->WorldTick       = &Runtime->Tick();
            Context->WorldCommands   = &Runtime->Commands();
            Context->ActorManager    = &Runtime->Actors();
            Context->RuntimeServices = &Services;
            transition.Publish();
            return true;
        }
    };
} // namespace

TEST_F(ApplicationSimulationTest, PreparedRuntimeServicesExecuteOnlyOnThePublishedWorldInOrder)
{
    ASSERT_TRUE(CreateRuntime());
    const auto runtime_entity = Runtime->World().CreateEntity();
    Runtime->World().AddComponent<SimulationMarker>(runtime_entity, {});
    const std::array<SystemFn, 2> systems = {
        +[](Scene& world, float, WorldCommands&) { world.ForEach<SimulationMarker>([](EntityID, SimulationMarker& marker) { marker.Steps += 2; }); },
        +[](Scene& world, float, WorldCommands& commands) {
            world.ForEach<SimulationMarker>([&](EntityID id, SimulationMarker& marker) {
                marker.Steps *= 3;
                commands.AddComponent<TransformComponent>(id, {});
            });
        }};
    ASSERT_TRUE(Context->RuntimeSystems.Register(systems[0]));
    ASSERT_TRUE(Context->RuntimeSystems.Register(systems[1]));
    ASSERT_TRUE(Context->RuntimeSystems.Seal(4));
    EXPECT_FALSE(Context->RuntimeSystems.Register(systems[0]));
    EXPECT_FALSE(Context->RuntimeSystems.Seal(4));
    EXPECT_FALSE(Context->RuntimeSystems.Matches(systems, 3));
    std::atomic<bool> foreign_access = true;
    std::thread       other([&] { foreign_access.store(Context->RuntimeSystems.Sealed(), std::memory_order_release); });
    other.join();
    EXPECT_FALSE(foreign_access.load(std::memory_order_acquire));
    ASSERT_TRUE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, systems, 4));
    EXPECT_TRUE(Services.MatchesCatalog(Context->RuntimeSystems));
    RuntimeSystemCatalog different = {};
    ASSERT_TRUE(different.Register(systems[1]));
    ASSERT_TRUE(different.Register(systems[0]));
    ASSERT_TRUE(different.Seal(4));
    EXPECT_FALSE(Services.MatchesCatalog(different));
    EXPECT_TRUE(Services.PreparedFor(*Context, *Runtime, Context->ScenePublication.Generation() + 1));
    EXPECT_FALSE(Services.PreparedFor(*Context, *Runtime, Context->ScenePublication.Generation()));
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 0u);
    EXPECT_EQ(Runtime->World().GetComponent<SimulationMarker>(runtime_entity)->Steps, 0u);
    ASSERT_TRUE(ActivateRuntime());
    EXPECT_FALSE(Services.PreparedFor(*Context, *Runtime, Context->ScenePublication.Generation()));
    App.Enabled       = false;
    App.StepRequested = true;
    EXPECT_FLOAT_EQ(Advance(0.f), 1.f);
    EXPECT_EQ(Runtime->World().GetComponent<SimulationMarker>(runtime_entity)->Steps, 6u);
    EXPECT_TRUE(Runtime->World().HasComponent<TransformComponent>(runtime_entity));
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 0u);
    EXPECT_EQ(App.CompletedSteps, 1u);
    EXPECT_FALSE(Services.Failed());
    EXPECT_FALSE(Services.Release());
}

TEST_F(ApplicationSimulationTest, ReplacementGameplayStaysDormantUntilItsWorldIsPublished)
{
    ASSERT_TRUE(CreateRuntime());
    const auto first_entity = Runtime->World().CreateEntity();
    Runtime->World().AddComponent<SimulationMarker>(first_entity, {});
    const std::array systems{
        Gameplay::FixedSystemDefinition{"game.count", +[](Scene& world, float dt, WorldCommands&) {
                                            world.ForEach<SimulationMarker>([dt](EntityID, SimulationMarker& marker) {
                                                ++marker.Steps;
                                                marker.LastDt = dt;
                                            });
                                        }}
    };
    const std::array phases{
        Gameplay::FixedPhaseDefinition{systems, "game.simulate"}
    };
    auto& catalog = Context->RuntimeSystems;
    ASSERT_EQ(Gameplay::InstallFixedSchedule(catalog, phases, 0), Gameplay::ScheduleInstallResult::Installed);
    ASSERT_TRUE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, catalog.Systems(), catalog.MaxCommands()));
    ASSERT_TRUE(ActivateRuntime());

    Core::Memory::ArenaAllocator   next_arena            = {};
    PaddedAtomic<bool>             occupied              = {};
    SceneStorageSlot               slot                  = {};
    SceneStorageLease              lease                 = {};
    SceneDiagnostics               diagnostics           = {};
    std::unique_ptr<SceneInstance> next                  = {};
    RuntimeWorldServices           next_services         = {};
    constexpr auto                 ReplacementArenaBytes = ZMega(16);
    Memory.MainArena.CreateSubArena(ReplacementArenaBytes, &next_arena, "ReplacementGameplayTest");
    slot = {&next_arena, &occupied};
    ASSERT_TRUE(SceneStorageLease::Acquire({&slot, 1}, &lease));
    ASSERT_TRUE(SceneInstance::Create(std::move(lease), &next, &diagnostics));
    const auto next_entity = next->World().CreateEntity();
    next->World().AddComponent<SimulationMarker>(next_entity, {});

    const auto generation = Context->ScenePublication.Generation();
    EXPECT_FALSE(next_services.Prepare(*Context, *next, generation + 1, catalog.Systems(), catalog.MaxCommands()));
    ASSERT_TRUE(next_services.Prepare(*Context, *next, generation + 1, catalog.Systems(), catalog.MaxCommands(), &Services));
    Context->RuntimeServices = nullptr;
    EXPECT_FALSE(next_services.PreparedFor(*Context, *next, generation + 1));
    Context->RuntimeServices = &Services;
    EXPECT_TRUE(next_services.PreparedFor(*Context, *next, generation + 1));
    (void) Advance(Accumulator.FixedDt());
    EXPECT_EQ(Runtime->World().GetComponent<SimulationMarker>(first_entity)->Steps, 1u);
    EXPECT_EQ(next->World().GetComponent<SimulationMarker>(next_entity)->Steps, 0u);

    {
        ScenePublication::Transition transition = {};
        ASSERT_TRUE(Context->ScenePublication.TryBegin(generation, &transition));
        Context->Scene           = &next->World();
        Context->WorldTick       = &next->Tick();
        Context->WorldCommands   = &next->Commands();
        Context->ActorManager    = &next->Actors();
        Context->RuntimeServices = &next_services;
        transition.Publish();
    }
    EXPECT_TRUE(Services.Release());
    (void) Advance(Accumulator.FixedDt());
    EXPECT_EQ(next->World().GetComponent<SimulationMarker>(next_entity)->Steps, 1u);
    EXPECT_FLOAT_EQ(next->World().GetComponent<SimulationMarker>(next_entity)->LastDt, Accumulator.FixedDt());
    EXPECT_EQ(Runtime->World().GetComponent<SimulationMarker>(first_entity)->Steps, 1u);
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 0u);

    EXPECT_TRUE(next_services.QuiescentForStop(*Context, *next));
    Context->RuntimeServices = nullptr;
    EXPECT_TRUE(next_services.Release());
    Context->Scene         = &World;
    Context->WorldTick     = &Tick;
    Context->WorldCommands = &Commands;
    Context->ActorManager  = &Actors;
}

TEST_F(ApplicationSimulationTest, RuntimeCommandSaturationNeverFlushesAPartialBatch)
{
    ASSERT_TRUE(CreateRuntime());
    const auto                    runtime_entity = Runtime->World().CreateEntity();
    const std::array<SystemFn, 1> systems        = {+[](Scene&, float, WorldCommands& commands) {
        commands.SpawnEntity();
        commands.SpawnEntity();
    }};
    ASSERT_TRUE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, systems, 1));
    ASSERT_TRUE(ActivateRuntime());
    App.Enabled       = false;
    App.StepRequested = true;
    EXPECT_FLOAT_EQ(Advance(0.f), 1.f);
    EXPECT_TRUE(Services.Failed());
    EXPECT_TRUE(Runtime->World().IsAlive(runtime_entity));
    EXPECT_EQ(Runtime->World().AliveCount(), 1u);
    EXPECT_TRUE(World.IsAlive(Entity));
    EXPECT_EQ(App.CompletedSteps, 0u);
    EXPECT_TRUE(App.StepRequested);
    // A failed command batch must not prevent Stop from reclaiming the world.
    // Release discards the unflushed commands after the world is unbound.
    EXPECT_TRUE(Services.QuiescentForStop(*Context, *Runtime));
    Context->SimulationInProgress = true;
    EXPECT_FALSE(Services.QuiescentForStop(*Context, *Runtime));
    Context->SimulationInProgress = false;
    Context->Scene                = &World;
    EXPECT_FALSE(Services.QuiescentForStop(*Context, *Runtime));
    Context->Scene           = &Runtime->World();
    Context->RuntimeServices = nullptr;
    EXPECT_TRUE(Services.Release());
    EXPECT_TRUE(Runtime->Commands().IsEmpty());
    EXPECT_FALSE(Runtime->Commands().IsBounded());
    EXPECT_EQ(Runtime->World().AliveCount(), 1u);
}

TEST_F(ApplicationSimulationTest, FailedWorldBehaviorDiscardsCommandsAndReleasesItsState)
{
    static uint32_t releases                        = 0;
    releases                                        = 0;
    static constexpr uint32_t  InitialBehaviorState = 41;
    uint32_t                   initial              = InitialBehaviorState;
    const RuntimeWorldBehavior behavior{
        .Prepare = +[](void* context, Scene&, ActorManager&, RuntimeBehaviorResources) noexcept -> void* { return new (std::nothrow) uint32_t{*static_cast<const uint32_t*>(context)}; },
        .Update =
            +[](void* state, Scene&, float, WorldCommands& commands) noexcept {
                ++*static_cast<uint32_t*>(state);
                EXPECT_TRUE(commands.TrySpawnEntity());
                return false;
            },
        .Release =
            +[](void* state) noexcept {
                EXPECT_EQ(*static_cast<uint32_t*>(state), InitialBehaviorState + 1);
                delete static_cast<uint32_t*>(state);
                ++releases;
            },
        .StatusText = +[](const void* state) noexcept -> std::string_view { return *static_cast<const uint32_t*>(state) == InitialBehaviorState ? "ready" : "updated"; },
        .Context    = &initial,
    };
    ASSERT_TRUE(CreateRuntime());
    ASSERT_TRUE(Context->RuntimeSystems.Seal({}, 1, behavior));
    ASSERT_TRUE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, {}, 1));
    EXPECT_EQ(Services.SystemCount(), 1u);
    EXPECT_TRUE(Services.StatusText(*Context).empty());
    ASSERT_TRUE(ActivateRuntime());
    EXPECT_EQ(Services.StatusText(*Context), "ready");
    App.Enabled       = false;
    App.StepRequested = true;
    (void) Advance(0.f);
    (void) Advance(0.f);
    EXPECT_TRUE(Services.Failed());
    EXPECT_EQ(App.CompletedSteps, 0u);
    EXPECT_EQ(Runtime->World().AliveCount(), 0u);
    EXPECT_TRUE(Runtime->Commands().IsEmpty());
    EXPECT_TRUE(Services.QuiescentForStop(*Context, *Runtime));
    Context->RuntimeServices = nullptr;
    EXPECT_TRUE(Services.StatusText(*Context).empty());
    ASSERT_TRUE(Services.Release());
    EXPECT_FALSE(Services.Release());
    EXPECT_EQ(releases, 1u);
}

TEST_F(ApplicationSimulationTest, RejectedWorldBehaviorDoesNotBindTheCandidate)
{
    const RuntimeWorldBehavior behavior{
        .Prepare = +[](void*, Scene&, ActorManager&, RuntimeBehaviorResources) noexcept -> void* { return nullptr; },
        .Update  = +[](void*, Scene&, float, WorldCommands&) noexcept { return true; },
        .Release = +[](void*) noexcept {},
    };
    ASSERT_TRUE(CreateRuntime());
    ASSERT_TRUE(Context->RuntimeSystems.Seal({}, 1, behavior));
    EXPECT_FALSE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, {}, 1));
    EXPECT_FALSE(Runtime->Commands().IsBounded());
    EXPECT_EQ(Context->Scene, &World);
    EXPECT_FALSE(Services.Release());
}

TEST_F(ApplicationSimulationTest, FrameCallbacksRunOnceWhilePlayingAndNotDuringPausedStep)
{
    struct Probe
    {
        uint32_t Frames         = 0;
        uint32_t FixedSteps     = 0;
        float    LastFrameDelta = 0.f;
    } probe;
    const RuntimeWorldBehavior behavior{
        .Prepare = +[](void* context, Scene&, ActorManager&, RuntimeBehaviorResources) noexcept -> void* { return context; },
        .Update =
            +[](void* state, Scene&, float, WorldCommands&) noexcept {
                ++static_cast<Probe*>(state)->FixedSteps;
                return true;
            },
        .Release = +[](void*) noexcept {},
        .Context = &probe,
        .FrameUpdate =
            +[](void* state, Scene&, float dt, WorldCommands&) noexcept {
                auto& value = *static_cast<Probe*>(state);
                ++value.Frames;
                value.LastFrameDelta = dt;
                return true;
            },
    };
    ASSERT_TRUE(CreateRuntime());
    ASSERT_TRUE(Context->RuntimeSystems.Seal({}, 0, behavior));
    ASSERT_TRUE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, {}, 0));
    ASSERT_TRUE(ActivateRuntime());
    ASSERT_TRUE(Services.Frame(*Context, 0.012f));
    EXPECT_EQ(probe.Frames, 1u);
    EXPECT_FLOAT_EQ(probe.LastFrameDelta, 0.012f);

    App.Enabled       = false;
    App.StepRequested = true;
    (void) Advance(0.f);
    ASSERT_TRUE(Services.Frame(*Context, 0.02f));
    EXPECT_EQ(probe.Frames, 1u);
    EXPECT_EQ(probe.FixedSteps, 1u);
    EXPECT_EQ(App.CompletedSteps, 1u);

    App.Enabled = true;
    ASSERT_TRUE(Services.Frame(*Context, 0.02f));
    EXPECT_EQ(probe.Frames, 2u);
}

TEST_F(ApplicationSimulationTest, BehaviorMaintenanceRunsOnlyBetweenSteps)
{
    struct Probe
    {
        RuntimeWorldServices* Services        = nullptr;
        uint32_t              Calls           = 0;
        bool                  ReleaseRejected = false;
    } probe{.Services = &Services};
    const RuntimeWorldBehavior behavior{
        .Prepare = +[](void* context, Scene&, ActorManager&, RuntimeBehaviorResources) noexcept -> void* { return context; },
        .Update  = +[](void*, Scene&, float, WorldCommands&) noexcept { return true; },
        .Release = +[](void*) noexcept {},
        .Context = &probe,
        .Maintain =
            +[](void* state, Scene&, void*) noexcept {
                auto& value = *static_cast<Probe*>(state);
                ++value.Calls;
                value.ReleaseRejected = !value.Services->Release();
            },
    };
    ASSERT_TRUE(CreateRuntime());
    ASSERT_TRUE(Context->RuntimeSystems.Seal({}, 0, behavior));
    ASSERT_TRUE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, {}, 0));
    EXPECT_FALSE(Services.Maintain(*Context, nullptr));
    ASSERT_TRUE(ActivateRuntime());
    Context->SimulationInProgress = true;
    EXPECT_FALSE(Services.Maintain(*Context, nullptr));
    Context->SimulationInProgress = false;
    EXPECT_TRUE(Services.Maintain(*Context, nullptr));
    EXPECT_EQ(probe.Calls, 1u);
    EXPECT_TRUE(probe.ReleaseRejected);
    EXPECT_EQ(App.CompletedSteps, 0u);
}

TEST_F(ApplicationSimulationTest, RuntimeServiceRejectsInvalidPreparationWithoutRunningCallbacks)
{
    ASSERT_TRUE(CreateRuntime());
    const std::array<SystemFn, 1> systems = {nullptr};
    EXPECT_FALSE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, systems, 1));
    EXPECT_FALSE(Runtime->Commands().IsBounded());
    const std::array<SystemFn, 1> valid = {+[](Scene&, float, WorldCommands&) {}};
    EXPECT_FALSE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation(), valid, 1));
    EXPECT_FALSE(Runtime->Commands().IsBounded());
}

TEST_F(ApplicationSimulationTest, RuntimeRejectsDeferredSpawnCallbacksBeforeFlushing)
{
    ASSERT_TRUE(CreateRuntime());
    uint32_t         callbacks            = 0;
    static uint32_t* callback_count       = nullptr;
    callback_count                        = &callbacks;
    const std::array<SystemFn, 1> systems = {+[](Scene&, float, WorldCommands& commands) { commands.SpawnEntity({callback_count, [](void* context, EntityID) { ++*static_cast<uint32_t*>(context); }}); }};
    ASSERT_TRUE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, systems, 2));
    ASSERT_TRUE(ActivateRuntime());
    App.Enabled       = false;
    App.StepRequested = true;
    EXPECT_FLOAT_EQ(Advance(0.f), 1.f);
    EXPECT_TRUE(Services.Failed());
    EXPECT_EQ(Runtime->World().AliveCount(), 0u);
    EXPECT_EQ(callbacks, 0u);
    EXPECT_EQ(App.CompletedSteps, 0u);
    callback_count = nullptr;
}

TEST_F(ApplicationSimulationTest, RuntimeBindingChangesAndRecursiveAdvanceCannotFlushIntoAuthoring)
{
    ASSERT_TRUE(CreateRuntime());
    const auto runtime_entity = Runtime->World().CreateEntity();
    Commands.DestroyEntity(Entity);
    RebindingProbe probe                  = {Context.get(), &World, &Tick, &Commands, &Actors, &Accumulator};
    g_rebinding_probe                     = &probe;
    const std::array<SystemFn, 1> systems = {+[](Scene& world, float dt, WorldCommands& commands) {
        world.ForEachEntity([&](EntityID id) { commands.DestroyEntity(id); });
        auto& probe                    = *g_rebinding_probe;
        probe.Context->Scene           = probe.World;
        probe.Context->WorldTick       = probe.Tick;
        probe.Context->WorldCommands   = probe.Commands;
        probe.Context->ActorManager    = probe.Actors;
        probe.Context->RuntimeServices = nullptr;
        (void) Engine::AdvanceSimulation(*probe.Context, *probe.Accumulator, dt);
    }};
    ASSERT_TRUE(Services.Prepare(*Context, *Runtime, Context->ScenePublication.Generation() + 1, systems, 4));
    ASSERT_TRUE(ActivateRuntime());
    EXPECT_FLOAT_EQ(Advance(Accumulator.FixedDt()), 1.f);
    EXPECT_TRUE(Services.Failed());
    EXPECT_TRUE(World.IsAlive(Entity));
    EXPECT_TRUE(Runtime->World().IsAlive(runtime_entity));
    EXPECT_FALSE(Commands.IsEmpty());
    EXPECT_EQ(Accumulator.StepCount(), 0u);
    g_rebinding_probe = nullptr;
}

TEST_F(ApplicationSimulationTest, RuntimeApplicationsSimulateByDefault)
{
    EXPECT_TRUE(App.GameApplication::ShouldSimulate());
    RegisterSystem();
    const auto dt = Accumulator.FixedDt();
    EXPECT_NEAR(Advance(2.5f * dt), .5f, 1.e-5f);
    EXPECT_EQ(Accumulator.StepCount(), 2u);
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 2u);
    EXPECT_FLOAT_EQ(World.GetComponent<SimulationMarker>(Entity)->LastDt, dt);
    EXPECT_FLOAT_EQ(World.GetComponent<TransformComponent>(Entity)->Position.x, 6.f);
}

TEST_F(ApplicationSimulationTest, PublicationAndRetirementCannotRunSimulation)
{
    RegisterSystem();
    Commands.DestroyEntity(Entity);
    {
        ScenePublication::Transition transition = {};
        ASSERT_TRUE(Context->ScenePublication.TryBegin(Context->ScenePublication.Generation(), &transition));
        EXPECT_FLOAT_EQ(Advance(1.f), 1.f);
        EXPECT_TRUE(World.IsAlive(Entity));
        EXPECT_EQ(Accumulator.StepCount(), 0u);
        transition.Publish();
        EXPECT_FLOAT_EQ(Advance(1.f), 1.f);
        EXPECT_TRUE(World.IsAlive(Entity));
        EXPECT_EQ(Accumulator.StepCount(), 0u);
    }
    EXPECT_FALSE(Commands.IsEmpty());
}

TEST_F(ApplicationSimulationTest, NewActivationDiscardsThePreviousWorldFractionalTime)
{
    RegisterSystem();
    const auto dt = Accumulator.FixedDt();
    EXPECT_NEAR(Advance(.75f * dt), .75f, 1.e-5f);
    {
        ScenePublication::Transition transition = {};
        ASSERT_TRUE(Context->ScenePublication.TryBegin(Context->ScenePublication.Generation(), &transition));
        transition.Publish();
    }
    EXPECT_NEAR(Advance(.5f * dt), .5f, 1.e-5f);
    EXPECT_EQ(Accumulator.StepCount(), 0u);
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 0u);
}

TEST_F(ApplicationSimulationTest, SuspendedFramesCannotRunSystemsActorsCommandsOrTransformSnapshots)
{
    RegisterSystem();
    const auto handle = Actors.Create<SimulationActor>();
    auto*      actor  = static_cast<SimulationActor*>(Actors.Access(handle));
    Commands.DestroyEntity(Entity);
    uint32_t callbacks = 0;
    Commands.SpawnEntity({&callbacks, [](void* context, EntityID) { ++*static_cast<uint32_t*>(context); }});
    App.Enabled = false;
    Accumulator.Accumulate(Accumulator.FixedDt() * .75f);
    const auto bytes = Memory.MainArena.m_current_offset;
    for (uint32_t frame = 0; frame < 2000; ++frame)
        EXPECT_FLOAT_EQ(Advance(10.f), 1.f);
    EXPECT_EQ(Memory.MainArena.m_current_offset, bytes);
    EXPECT_EQ(Accumulator.StepCount(), 0u);
    EXPECT_FLOAT_EQ(Accumulator.Alpha(), 0.f);
    EXPECT_TRUE(World.IsAlive(Entity));
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 0u);
    EXPECT_FLOAT_EQ(World.GetComponent<TransformComponent>(Entity)->Position.x, 4.f);
    EXPECT_FLOAT_EQ(World.GetComponent<TransformComponent>(Entity)->PreviousPosition.x, -7.f);
    EXPECT_EQ(actor->Steps, 0u);
    EXPECT_EQ(callbacks, 0u);
    EXPECT_FALSE(Commands.IsEmpty()); // lifecycle owner decides how to retire queued work
}

TEST_F(ApplicationSimulationTest, ResumeDoesNotAccumulatePausedTimeOrRetainAFractionalStep)
{
    RegisterSystem();
    const auto dt = Accumulator.FixedDt();
    EXPECT_NEAR(Advance(.75f * dt), .75f, 1.e-5f);
    App.Enabled = false;
    EXPECT_FLOAT_EQ(Advance(3600.f), 1.f);
    App.Enabled = true;
    EXPECT_NEAR(Advance(.5f * dt), .5f, 1.e-5f);
    EXPECT_EQ(Accumulator.StepCount(), 0u);
    EXPECT_NEAR(Advance(.75f * dt), .25f, 1.e-5f);
    EXPECT_EQ(Accumulator.StepCount(), 1u);
}

TEST_F(ApplicationSimulationTest, PausedSingleStepRunsExactlyOneFullWaveAndDiscardsWallTime)
{
    const auto handle = Actors.Create<SimulationActor>();
    auto*      actor  = static_cast<SimulationActor*>(Actors.Access(handle));
    (void) Tick.RegisterSystem(
        [](Scene& world, float, WorldCommands& commands) {
            world.ForEach<TransformComponent>([&](EntityID entity, TransformComponent& transform) {
                transform.Position.x += 3.f;
                if (!world.HasComponent<SimulationMarker>(entity))
                {
                    commands.AddComponent<SimulationMarker>(entity, {});
                }
            });
        },
        {.ReadMask = MaskBit(ComponentTypeOf<SimulationMarker>()), .WriteMask = MaskBit(ComponentTypeOf<TransformComponent>()), .UsesCommands = true});
    Tick.Commit();
    App.Enabled       = false;
    App.StepRequested = true;
    Accumulator.Accumulate(.75f * Accumulator.FixedDt());
    EXPECT_FLOAT_EQ(Advance(3600.f), 1.f);
    EXPECT_EQ(actor->Steps, 1u);
    EXPECT_TRUE(actor->SawCommand);
    EXPECT_EQ(Accumulator.StepCount(), 1u);
    EXPECT_FLOAT_EQ(Accumulator.Alpha(), 0.f);
    EXPECT_EQ(App.CompletedSteps, 1u);
    EXPECT_FALSE(App.StepRequested);
    const auto* transform = World.GetComponent<TransformComponent>(actor->GetEntityID());
    EXPECT_FLOAT_EQ(transform->PreviousPosition.x, 3.f);
    EXPECT_FLOAT_EQ(transform->PreviousPosition.y, 2.f);
    EXPECT_FLOAT_EQ(Advance(100.f), 1.f);
    EXPECT_EQ(actor->Steps, 1u);
    App.Enabled = true;
    EXPECT_NEAR(Advance(.5f * Accumulator.FixedDt()), .5f, 1.e-5f);
    EXPECT_EQ(actor->Steps, 1u);
}

TEST_F(ApplicationSimulationTest, SingleStepRemainsPendingUntilWorldAndPublicationAreReady)
{
    RegisterSystem();
    App.Enabled            = false;
    App.StepRequested      = true;
    Context->WorldCommands = nullptr;
    EXPECT_FLOAT_EQ(Advance(1.f), 1.f);
    EXPECT_TRUE(App.StepRequested);
    EXPECT_EQ(App.CompletedSteps, 0u);
    Context->WorldCommands = &Commands;
    {
        ScenePublication::Transition transition = {};
        ASSERT_TRUE(Context->ScenePublication.TryBegin(Context->ScenePublication.Generation(), &transition));
        EXPECT_FLOAT_EQ(Advance(1.f), 1.f);
        EXPECT_TRUE(App.StepRequested);
        EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 0u);
    }
    EXPECT_FLOAT_EQ(Advance(0.f), 1.f);
    EXPECT_FALSE(App.StepRequested);
    EXPECT_EQ(App.CompletedSteps, 1u);
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 1u);
}

TEST_F(ApplicationSimulationTest, SingleStepCompletesForAnIdleWorld)
{
    App.Enabled       = false;
    App.StepRequested = true;
    EXPECT_FLOAT_EQ(Advance(0.f), 1.f);
    EXPECT_EQ(App.CompletedSteps, 1u);
    EXPECT_EQ(Accumulator.StepCount(), 1u);
    EXPECT_FALSE(App.StepRequested);
}

TEST_F(ApplicationSimulationTest, SingleStepTouchesOnlyTheBoundRuntimeWorld)
{
    Scene         runtime          = {};
    WorldTick     runtime_tick     = {};
    WorldCommands runtime_commands = {};
    ActorManager  runtime_actors   = {};
    runtime.Initialize(&Memory.MainArena);
    runtime_tick.Initialize(&Memory.MainArena);
    runtime_commands.Initialize(&Memory.MainArena);
    runtime_actors.Initialize(&Memory.MainArena, runtime);
    const auto runtime_entity = runtime.CreateEntity();
    runtime.AddComponent<TransformComponent>(runtime_entity, {});
    (void) runtime_tick.RegisterSystem([](Scene& scene, float, WorldCommands&) { scene.ForEach<TransformComponent>([](EntityID, TransformComponent& value) { value.Position.x += 1.f; }); }, {.WriteMask = MaskBit(ComponentTypeOf<TransformComponent>())});
    runtime_tick.Commit();
    Commands.DestroyEntity(Entity);
    Context->Scene         = &runtime;
    Context->WorldTick     = &runtime_tick;
    Context->WorldCommands = &runtime_commands;
    Context->ActorManager  = &runtime_actors;
    App.Enabled            = false;
    App.StepRequested      = true;
    EXPECT_FLOAT_EQ(Advance(0.f), 1.f);
    EXPECT_FLOAT_EQ(runtime.GetComponent<TransformComponent>(runtime_entity)->Position.x, 1.f);
    EXPECT_TRUE(World.IsAlive(Entity));
    EXPECT_FLOAT_EQ(World.GetComponent<TransformComponent>(Entity)->Position.x, 4.f);
    EXPECT_FALSE(Commands.IsEmpty());
    Context->Scene         = &World;
    Context->WorldTick     = &Tick;
    Context->WorldCommands = &Commands;
    Context->ActorManager  = &Actors;
    runtime_commands.Clear();
    runtime_actors.Shutdown();
    runtime.Shutdown();
}

TEST_F(ApplicationSimulationTest, RuntimeStepFlushesCommandsBeforeActorsAndSnapshotsAfterActors)
{
    const auto handle = Actors.Create<SimulationActor>();
    auto*      actor  = static_cast<SimulationActor*>(Actors.Access(handle));
    const auto id     = actor->GetEntityID();
    (void) Tick.RegisterSystem(
        [](Scene& world, float, WorldCommands& commands) {
            world.ForEach<TransformComponent>([&](EntityID entity, TransformComponent& transform) {
                transform.Position.x += 3.f;
                if (!world.HasComponent<SimulationMarker>(entity))
                    commands.AddComponent<SimulationMarker>(entity, {});
            });
        },
        {.ReadMask = MaskBit(ComponentTypeOf<SimulationMarker>()), .WriteMask = MaskBit(ComponentTypeOf<TransformComponent>()), .UsesCommands = true});
    Tick.Commit();
    (void) Advance(Accumulator.FixedDt());
    EXPECT_EQ(actor->Steps, 1u);
    EXPECT_FLOAT_EQ(actor->LastDt, Accumulator.FixedDt());
    EXPECT_TRUE(actor->SawCommand);
    const auto* transform = World.GetComponent<TransformComponent>(id);
    EXPECT_FLOAT_EQ(transform->Position.x, 3.f);
    EXPECT_FLOAT_EQ(transform->Position.y, 2.f);
    EXPECT_FLOAT_EQ(transform->PreviousPosition.x, 3.f);
    EXPECT_FLOAT_EQ(transform->PreviousPosition.y, 2.f);
    EXPECT_TRUE(Commands.IsEmpty());
}

TEST_F(ApplicationSimulationTest, ActorOnlyApplicationsDoNotRequireAnyECSSystems)
{
    const auto handle = Actors.Create<SimulationActor>();
    auto*      actor  = static_cast<SimulationActor*>(Actors.Access(handle));
    EXPECT_EQ(Tick.SystemCount(), 0u);
    EXPECT_NEAR(Advance(2.5f * Accumulator.FixedDt()), .5f, 1.e-5f);
    EXPECT_EQ(actor->Steps, 2u);
    EXPECT_FLOAT_EQ(World.GetComponent<TransformComponent>(actor->GetEntityID())->Position.y, 4.f);
}

TEST_F(ApplicationSimulationTest, CommandOnlyApplicationsFlushAtTheFixedStepBoundary)
{
    EntityID spawned = {};
    Commands.SpawnEntity({&spawned, [](void* context, EntityID entity) { *static_cast<EntityID*>(context) = entity; }});
    const auto dt = Accumulator.FixedDt();
    (void) Advance(.5f * dt);
    EXPECT_FALSE(spawned.IsValid());
    EXPECT_FALSE(Commands.IsEmpty());
    (void) Advance(.5f * dt);
    EXPECT_TRUE(World.IsAlive(spawned));
    EXPECT_TRUE(Commands.IsEmpty());
    EXPECT_EQ(Accumulator.StepCount(), 1u);
}

TEST_F(ApplicationSimulationTest, IdleRuntimeWorldSkipsTransformWalkAndElapsedTimeDebt)
{
    const auto bytes = Memory.MainArena.m_current_offset;
    for (uint32_t frame = 0; frame < 2000; ++frame)
        EXPECT_FLOAT_EQ(Advance(100.f), 1.f);
    EXPECT_EQ(Memory.MainArena.m_current_offset, bytes);
    EXPECT_EQ(Accumulator.StepCount(), 0u);
    EXPECT_FLOAT_EQ(World.GetComponent<TransformComponent>(Entity)->PreviousPosition.x, -7.f);
    RegisterSystem();
    (void) Advance(Accumulator.FixedDt() * .5f);
    EXPECT_EQ(Accumulator.StepCount(), 0u);
}

TEST_F(ApplicationSimulationTest, InvalidElapsedTimeResetsDebtWithoutPoisoningLaterFrames)
{
    RegisterSystem();
    const float invalid[] = {-1.f, std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()};
    for (const auto dt : invalid)
    {
        Accumulator.Accumulate(.75f * Accumulator.FixedDt());
        EXPECT_FLOAT_EQ(Advance(dt), 1.f);
        EXPECT_FLOAT_EQ(Accumulator.Alpha(), 0.f);
        EXPECT_EQ(Accumulator.StepCount(), 0u);
    }
    (void) Advance(Accumulator.FixedDt());
    EXPECT_EQ(Accumulator.StepCount(), 1u);
}

TEST_F(ApplicationSimulationTest, ForcedCloseAndIncompleteWorldServicesFailClosed)
{
    RegisterSystem();
    const auto rejected = [&] {
        Accumulator.Accumulate(.5f * Accumulator.FixedDt());
        EXPECT_FLOAT_EQ(Advance(10.f), 1.f);
        EXPECT_FLOAT_EQ(Accumulator.Alpha(), 0.f);
        EXPECT_EQ(Accumulator.StepCount(), 0u);
    };
    Context->CloseRequested.value.store(true);
    rejected();
    Context->CloseRequested.value.store(false);
    Context->App = nullptr;
    rejected();
    Context->App   = &App;
    Context->Scene = nullptr;
    rejected();
    Context->Scene     = &World;
    Context->WorldTick = nullptr;
    rejected();
    Context->WorldTick     = &Tick;
    Context->WorldCommands = nullptr;
    rejected();
    Context->WorldCommands = &Commands;
    Context->ActorManager  = nullptr;
    rejected();
    ActorManager unbound  = {};
    Context->ActorManager = &unbound;
    rejected();
    Context->ActorManager = &Actors;
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 0u);
}

TEST_F(ApplicationSimulationTest, ZeroElapsedTimePreservesRuntimeInterpolationButCannotStep)
{
    RegisterSystem();
    (void) Advance(.5f * Accumulator.FixedDt());
    EXPECT_FLOAT_EQ(Advance(0.f), .5f);
    EXPECT_EQ(Accumulator.StepCount(), 0u);
}

TEST_F(ApplicationSimulationTest, LongRuntimeFrameRetainsTheExistingFixedStepBudget)
{
    RegisterSystem();
    const auto alpha = Advance(100.f);
    EXPECT_EQ(Accumulator.StepCount(), 5u);
    EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, 5u);
    EXPECT_TRUE(std::isfinite(alpha));
    EXPECT_GE(alpha, 0.f);
    EXPECT_LT(alpha, 1.f);
}

TEST_F(ApplicationSimulationTest, RepeatedLongFramesAndResetsKeepCatchupBoundedWithoutTimestampOverflow)
{
    RegisterSystem();
    for (uint32_t frame = 0; frame < 32; ++frame)
    {
        const auto alpha = Advance(100.f);
        EXPECT_EQ(Accumulator.StepCount(), (frame + 1) * 5u);
        EXPECT_EQ(World.GetComponent<SimulationMarker>(Entity)->Steps, (frame + 1) * 5u);
        EXPECT_TRUE(std::isfinite(alpha));
        EXPECT_GE(alpha, 0.f);
        EXPECT_LT(alpha, 1.f);
        Accumulator.Reset();
    }
}

TEST_F(ApplicationSimulationTest, PauseRequestedByAnActorStopsFurtherCatchupSteps)
{
    const auto handle = Actors.Create<StopSimulationActor>();
    auto*      actor  = static_cast<StopSimulationActor*>(Actors.Access(handle));
    actor->App        = &App;
    EXPECT_FLOAT_EQ(Advance(4.f * Accumulator.FixedDt()), 1.f);
    EXPECT_EQ(actor->Steps, 1u);
    EXPECT_EQ(Accumulator.StepCount(), 1u);
    EXPECT_FLOAT_EQ(Accumulator.Alpha(), 0.f);
}

TEST_F(ApplicationSimulationTest, ForcedCloseRequestedByAnActorStopsFurtherCatchupSteps)
{
    const auto handle = Actors.Create<StopSimulationActor>();
    auto*      actor  = static_cast<StopSimulationActor*>(Actors.Access(handle));
    actor->Context    = Context.get();
    EXPECT_FLOAT_EQ(Advance(4.f * Accumulator.FixedDt()), 1.f);
    EXPECT_EQ(actor->Steps, 1u);
    EXPECT_EQ(Accumulator.StepCount(), 1u);
    EXPECT_TRUE(Context->CloseRequested.value.load());
}
