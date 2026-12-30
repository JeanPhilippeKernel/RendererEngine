#include <CLI/CLI.hpp>
#include <ZEngine/Applications/StandaloneRuntimeApplication.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/ECS/Components/MeshComponent.h>
#include <ZEngine/ECS/Components/TransformComponent.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Logging/Logger.h>
#include <ZEngine/Profiling/MemoryProfiler.h>
#include <cmath>
#include <cstdio>
#include <string>

// Test-only runtime: one opaque mesh moves continuously while the camera is
// fixed. A normal cooked scene supplies all rendering and temporal resources.
namespace
{
    constexpr uint32_t DefaultFrames   = 180;
    constexpr uint32_t MinimumFrames   = 30;
    constexpr uint32_t MaximumFrames   = 240;
    constexpr uint32_t MinimumSteps    = 4;
    constexpr uint64_t MemoryGiB       = 8;
    constexpr float    MinimumDistance = 0.1f;
    constexpr int      Failure         = 2;
    bool               MoveMesh        = false;
    bool               Valid           = true;
    uint32_t           Steps           = 0;
    float              OriginX         = 0.f;
    float              Distance        = 0.f;
    bool               HasOrigin       = false;
    uuids::uuid        Target          = {};

    void               Animate(ZEngine::ECS::Scene& world, float dt, ZEngine::ECS::WorldCommands&)
    {
        uint32_t count = 0;
        world.ForEach<ZEngine::ECS::Components::TransformComponent, ZEngine::ECS::Components::MeshComponent, ZEngine::ECS::Components::UUIDComponent>([&](auto, auto& transform, auto&, const auto& identity) {
            if (!Target.is_nil() && identity.Value != Target)
            {
                return;
            }
            ++count;
            if (!HasOrigin)
            {
                OriginX   = transform.Position.x;
                HasOrigin = true;
            }
            if (MoveMesh)
            {
                constexpr float Speed        = 0.6f;
                constexpr float StartOffset  = -1.f;
                Distance                    += Speed * dt;
                transform.Position.x         = OriginX + StartOffset + Distance;
            }
        });
        Valid = Valid && count == 1 && std::isfinite(dt) && dt > 0.f;
        ++Steps;
    }
} // namespace

int main(int argc, char* argv[])
{
    CLI::App cli{"Temporal AA moving-mesh capture fixture"};
    argv = cli.ensure_utf8(argv);
    std::string package, scene, capture, logs, actor;
    uint32_t    frames         = DefaultFrames;
    uint32_t    expected_draws = 1;
    cli.add_option("--package", package)->required();
    cli.add_option("--scene", scene)->required();
    cli.add_option("--capture", capture)->required();
    cli.add_option("--logs", logs)->required();
    cli.add_option("--actor", actor, "UUID of the mesh to move; omitted for a one-mesh fixture");
    cli.add_option("--expected-draws", expected_draws)->check(CLI::PositiveNumber);
    cli.add_option("--frames", frames)->check(CLI::Range(MinimumFrames, MaximumFrames));
    cli.add_flag("--move", MoveMesh);
    CLI11_PARSE(cli, argc, argv);
    const auto scene_id = uuids::uuid::from_string(scene);
    if (!scene_id || scene_id->is_nil())
    {
        return Failure;
    }
    if (!actor.empty())
    {
        const auto actor_id = uuids::uuid::from_string(actor);
        if (!actor_id || actor_id->is_nil())
        {
            return Failure;
        }
        Target = *actor_id;
    }

    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZGiga(MemoryGiB), Core::Memory::MemoryBudgetConfig::Editor());
#if ZENGINE_PROFILING
    Profiling::MemoryProfiler::Initialize(&memory.BootstrapArena);
#endif
    Helpers::ThreadPoolHelper::Initialize();
    Core::Memory::ArenaAllocator logger_arena = {};
    memory.CreateBudgetedArena(memory.Budget.Logging, &logger_arena);
    Logging::LoggerConfiguration logger_config = {};
    logger_config.OutputDirectory              = logs;
    Logging::Logger::Initialize(&logger_arena, logger_config);

    auto*                                 app = ZPushStructCtor<Applications::StandaloneRuntimeApplication>(&memory.BootstrapArena);
    const Gameplay::FixedSystemDefinition system{"fixture.temporal.motion", Animate};
    const Gameplay::FixedPhaseDefinition  phase{
        {&system, 1},
        "temporal motion"
    };
    const bool configured = app->ConfigureGameplay({&phase, 1}, 0) == Gameplay::ScheduleInstallResult::Installed;
    if (configured)
    {
        app->Configure(package, *scene_id, {}, true, expected_draws);
        app->ConfigureSteadyFrames(frames);
        app->ConfigureCapture(capture);
        app->EnableFixedTestWindow();
        app->EnableSourceIndependenceAudit();
        app->Initialize(&memory);
        app->Run();
    }
    const bool frame_recorded = configured && app->FrameRecorded();
    const bool failed         = !configured || app->Failed();
    if (configured)
    {
        app->Shutdown();
    }
    const bool audit = configured && app->SourceAuditPassed();
    std::fprintf(stderr, "[TemporalMotionFixture] moving=%u steps=%u distance=%.6f valid=%u\n", MoveMesh ? 1u : 0u, Steps, static_cast<double>(Distance), Valid && HasOrigin ? 1u : 0u);
    Logging::Logger::Flush();
    Logging::Logger::Dispose();
    if (configured)
    {
        app->OnClosed();
    }
    memory.Shutdown();
    return frame_recorded && !failed && audit && Valid && HasOrigin && Steps >= MinimumSteps && (!MoveMesh || Distance > MinimumDistance) ? 0 : Failure;
}
