#include <GLFW/glfw3.h>
#include <ZEngine/Applications/GameApplication.h>
#include <ZEngine/Core/EngineAssetRoot.h>
#include <ZEngine/Core/MainThreadScheduler.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSDiskBackend.h>
#include <ZEngine/Core/VFS/VFSPath.h>
#include <ZEngine/ECS/BuiltInSceneComponentSchemas.h>
#include <ZEngine/ECS/Reflection/BuiltInComponentReflection.h>
#include <ZEngine/ECS/Reflection/ComponentReflectionRegistry.h>
#include <ZEngine/ECS/RuntimeWorldServices.h>
#include <ZEngine/ECS/Systems/HierarchySystem.h>
#include <ZEngine/ECS/Systems/LightSyncSystem.h>
#include <ZEngine/ECS/Systems/TransformSyncSystem.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Engine/FixedTimestepAccumulator.h>
#include <ZEngine/Engine/FrameRateCap.h>
#include <ZEngine/Engine/FrameTimer.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Input/InputManager.h>
#include <ZEngine/Logging/Logger.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/Profiling/MemoryProfiler.h>
#include <ZEngine/Profiling/Profiling.h>
#include <ZEngine/Rendering/EnvironmentLighting.h>
#include <ZEngine/Rendering/Renderers/Pipelines/PSOCache.h>
#include <ZEngine/Windows/GameWindow.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>

#ifdef __APPLE__
#include <mach/mach.h>
#include <pthread/pthread.h>
#endif

using namespace std::chrono_literals;

namespace ZEngine
{
    static EngineContextPtr g_engine_ctx            = nullptr;
    static bool             g_device_teardown_ready = false;

    // Read memory.geometry_streaming_mb from a project.json file.
    // Returns 0 if the file is absent, unparseable, or the key is missing — callers
    // treat 0 as "use auto-detection from device VRAM".
    static VkDeviceSize     ReadGeometryBudgetOverride(cstring config_file)
    {
        if (!config_file || config_file[0] == '\0')
        {
            return 0;
        }
        std::ifstream f(config_file);
        if (!f.is_open())
        {
            return 0;
        }
        auto json = nlohmann::json::parse(f, nullptr, /*exceptions=*/false);
        if (json.is_discarded() || !json.contains("memory"))
        {
            return 0;
        }
        const auto& mem = json["memory"];
        if (!mem.contains("geometry_streaming_mb"))
        {
            return 0;
        }
        return static_cast<VkDeviceSize>(mem["geometry_streaming_mb"].get<uint32_t>()) << 20;
    }

    // Read rendering.environment_lighting_quality from a project.json file.
    // Missing, malformed, or unrecognized values retain the documented Standard tier.
    static Rendering::EnvironmentLightingBakeSettings ReadEnvironmentLightingQuality(cstring config_file)
    {
        const auto fallback = Rendering::ResolveEnvironmentLightingQuality(Rendering::EnvironmentLightingQualityTier::Standard);
        if (!config_file || config_file[0] == '\0')
        {
            return fallback;
        }

        std::ifstream file(config_file);
        if (!file.is_open())
        {
            return fallback;
        }

        const auto json = nlohmann::json::parse(file, nullptr, /*exceptions=*/false);
        if (json.is_discarded() || !json.contains("rendering") || !json["rendering"].is_object())
        {
            return fallback;
        }

        const auto& rendering = json["rendering"];
        if (!rendering.contains("environment_lighting_quality") || !rendering["environment_lighting_quality"].is_string())
        {
            return fallback;
        }

        const std::string quality = rendering["environment_lighting_quality"].get<std::string>();
        if (quality == "low")
        {
            return Rendering::ResolveEnvironmentLightingQuality(Rendering::EnvironmentLightingQualityTier::Low);
        }
        if (quality == "high")
        {
            return Rendering::ResolveEnvironmentLightingQuality(Rendering::EnvironmentLightingQualityTier::High);
        }
        return fallback;
    }

    // Read rendering.environment_lighting_budget_mb from project.json.
    // Missing, malformed, zero, and overflowing values retain the documented default.
    static VkDeviceSize ReadEnvironmentLightingMemoryBudget(cstring config_file)
    {
        if (!config_file || config_file[0] == '\0')
        {
            return Rendering::DefaultEnvironmentLightingMemoryBudget;
        }

        std::ifstream file(config_file);
        if (!file.is_open())
        {
            return Rendering::DefaultEnvironmentLightingMemoryBudget;
        }

        const auto json = nlohmann::json::parse(file, nullptr, /*exceptions=*/false);
        if (json.is_discarded() || !json.contains("rendering") || !json["rendering"].is_object())
        {
            return Rendering::DefaultEnvironmentLightingMemoryBudget;
        }

        const auto& rendering = json["rendering"];
        if (!rendering.contains("environment_lighting_budget_mb") || !rendering["environment_lighting_budget_mb"].is_number_unsigned())
        {
            return Rendering::DefaultEnvironmentLightingMemoryBudget;
        }

        constexpr uint64_t bytes_per_megabyte = 1024ULL * 1024ULL;
        const uint64_t     megabytes          = rendering["environment_lighting_budget_mb"].get<uint64_t>();
        if (megabytes == 0 || megabytes > std::numeric_limits<uint64_t>::max() / bytes_per_megabyte)
        {
            return Rendering::DefaultEnvironmentLightingMemoryBudget;
        }
        return megabytes * bytes_per_megabyte;
    }

    void Engine::Initialize(Core::Memory::MemoryManager* memory, Windows::WindowConfigurationPtr window_cfg_ptr, Applications::GameApplicationPtr app)
    {
        g_device_teardown_ready = false;
        ZENGINE_VALIDATE_ASSERT(memory != nullptr, "Engine::Initialize: memory is null — Obelisk must call MemoryManager::Initialize first")
        ZENGINE_VALIDATE_ASSERT(Logging::Logger::IsInitialized(), "Engine::Initialize: Logger not initialized — Obelisk must call Logger::Initialize first")
        ZENGINE_VALIDATE_ASSERT(Helpers::ThreadPoolHelper::IsInitialized(), "Engine::Initialize: ThreadPool not initialized — Obelisk must call ThreadPoolHelper::Initialize first")

        const Core::EngineAssetRootResolution resolved_asset_root  = Core::ResolveEngineAssetRoot();
        const Core::EngineAssetRootResolution validated_asset_root = resolved_asset_root.Succeeded() ? Core::ValidateEngineAssetRoot(resolved_asset_root.Root) : resolved_asset_root;
        if (!validated_asset_root.Succeeded())
        {
            ZENGINE_CORE_CRITICAL("Engine startup aborted: {}", validated_asset_root.Diagnostic)
            ZENGINE_EXIT_FAILURE();
        }

        auto& arena                          = memory->BootstrapArena;

        g_engine_ctx                         = ZPushStructCtor<EngineContext>(&arena);
        const std::string engine_assets_path = validated_asset_root.Root.string();
        g_engine_ctx->EngineAssetsNativeRoot = ZPushString(&arena, engine_assets_path.size() + 1);
        ZENGINE_VALIDATE_ASSERT(Helpers::secure_memcpy(g_engine_ctx->EngineAssetsNativeRoot, engine_assets_path.size() + 1, engine_assets_path.c_str(), engine_assets_path.size() + 1) == Helpers::MEMORY_OP_SUCCESS, "Engine::Initialize: failed to persist engine asset root")

        auto window = ZPushStructCtor<Windows::GameWindow>(&arena);
        window->SetCallbackFunction([](Core::CoreEvent& event, void* context) { static_cast<Applications::GameApplication*>(context)->ProcessEvent(event); }, app);
        window->Initialize(&arena, *window_cfg_ptr);
        g_engine_ctx->Window = window;

        // Device-owned CPU state (command buffers, shaders, render graph, and
        // swapchain state) must consume the declared VulkanDevice budget rather
        // than silently taking unbounded capacity from the bootstrap owner.
        memory->CreateBudgetedArena(memory->Budget.VulkanDevice, &g_engine_ctx->VulkanDeviceArena);
        g_engine_ctx->Device                              = ZPushStructCtor<Hardwares::VulkanDevice>(&g_engine_ctx->VulkanDeviceArena);
        uint32_t worker_thread_count                      = Helpers::ThreadPoolHelper::RenderWorkerCount();
        g_engine_ctx->Device->EnableAuxiliaryPresentation = app->EnableRenderOverlay;
        g_engine_ctx->Device->Initialize(&g_engine_ctx->VulkanDeviceArena, window, worker_thread_count, window_cfg_ptr->PreferredGpuId);

        memory->CreateBudgetedArena(memory->Budget.VirtualFS, &g_engine_ctx->VFSArena);
        auto vfs_ctx = ZPushStructCtor<Core::VFS::VFSContext>(&g_engine_ctx->VFSArena);
        vfs_ctx->Initialize(&g_engine_ctx->VFSArena);
        g_engine_ctx->VFS = vfs_ctx;
        if (app->WantsSourceIndependenceAudit())
        {
            vfs_ctx->EnableEngineOnlyAudit();
        }

        {
            g_engine_ctx->EngineAssetsBackend.Initialize(g_engine_ctx->EngineAssetsNativeRoot, Core::VFS::VFSBackendCaps::Read | Core::VFS::VFSBackendCaps::Write | Core::VFS::VFSBackendCaps::List, &g_engine_ctx->VFSArena);
            auto mount_path = Core::VFS::VFSPath::Parse("/ZodiacEngine");
            if (mount_path.Failed() || vfs_ctx->Mount(&g_engine_ctx->EngineAssetsBackend, mount_path.Value(), -1).Failed())
            {
                ZENGINE_CORE_CRITICAL("Engine startup aborted: failed to mount engine assets at /ZodiacEngine from {}", g_engine_ctx->EngineAssetsNativeRoot)
                ZENGINE_EXIT_FAILURE();
            }

            const bool has_writable_workspace = app->WorkingSpacePath && app->WorkingSpacePath[0] != '\0' && app->VFSBackend && Core::VFS::HasCap(app->VFSBackend->Capabilities(), Core::VFS::VFSBackendCaps::Write);
            const auto cache_mount_path       = Core::VFS::VFSPath::Parse("/cache/pso");
            if (has_writable_workspace && cache_mount_path.Succeeded())
            {
                const std::filesystem::path cache_directory  = std::filesystem::path(app->WorkingSpacePath) / ".zodiacengine" / "cache" / "pso";
                const std::string           native_cache_dir = cache_directory.string();
                g_engine_ctx->PipelineCacheBackend.Initialize(native_cache_dir.c_str(), Core::VFS::VFSBackendCaps::Read | Core::VFS::VFSBackendCaps::Write | Core::VFS::VFSBackendCaps::List, &g_engine_ctx->VFSArena);
                if (vfs_ctx->Mount(&g_engine_ctx->PipelineCacheBackend, cache_mount_path.Value(), 1).Succeeded() && vfs_ctx->CreateDir(cache_mount_path.Value()).Succeeded())
                {
                    g_engine_ctx->PipelineCachePersistenceEnabled = true;
                }
            }

            if (!g_engine_ctx->PipelineCachePersistenceEnabled)
            {
                ZENGINE_CORE_WARN("PSO disk cache is disabled because no writable project VFS cache mount is configured")
            }

            if (g_engine_ctx->PipelineCachePersistenceEnabled && g_engine_ctx->Device->PipelineStateCache)
            {
                g_engine_ctx->Device->PipelineStateCache->LoadDriverPipelineCache(*vfs_ctx);
                g_engine_ctx->Device->PipelineStateCache->LoadWarmupRecipes(*vfs_ctx);
            }
        }

        memory->CreateBudgetedArena(memory->Budget.AssetManager, &g_engine_ctx->AssetArena);
        Managers::AssetManager::Initialize(&g_engine_ctx->AssetArena, g_engine_ctx->Device, app->WorkingSpacePath);
        if (app->WantsSourceIndependenceAudit())
        {
            Managers::AssetManager::Instance()->Registry->EnableLookupDenialAudit();
        }

        memory->CreateBudgetedArena(memory->Budget.Input, &g_engine_ctx->InputArena);
        g_engine_ctx->InputManager = ZPushStructCtor<Input::InputManager>(&arena);
        g_engine_ctx->InputManager->Initialize(&g_engine_ctx->InputArena);

        memory->CreateBudgetedArena(memory->Budget.ECSScene, &g_engine_ctx->ECSArena);
        g_engine_ctx->Scene = ZPushStructCtor<ECS::Scene>(&g_engine_ctx->ECSArena);
        g_engine_ctx->Scene->Initialize(&g_engine_ctx->ECSArena);
        g_engine_ctx->ActorManager = ZPushStructCtor<ECS::ActorManager>(&g_engine_ctx->ECSArena);
        g_engine_ctx->ActorManager->Initialize(&g_engine_ctx->ECSArena, *g_engine_ctx->Scene);
        g_engine_ctx->WorldCommands = ZPushStructCtor<ECS::WorldCommands>(&g_engine_ctx->ECSArena);
        g_engine_ctx->WorldCommands->Initialize(&g_engine_ctx->ECSArena);
        g_engine_ctx->WorldTick = ZPushStructCtor<ECS::WorldTick>(&g_engine_ctx->ECSArena);
        g_engine_ctx->WorldTick->Initialize(&g_engine_ctx->ECSArena);

        g_engine_ctx->SceneSchemas = ZPushStructCtor<ECS::SceneComponentSchemaRegistry>(&g_engine_ctx->ECSArena);
        g_engine_ctx->SceneSchemas->Initialize(&g_engine_ctx->ECSArena);
        ZENGINE_VALIDATE_ASSERT(g_engine_ctx->SceneSchemas->IsInitialized(), "Engine::Initialize: scene schema registry could not be initialized")
        ZENGINE_VALIDATE_ASSERT(ECS::RegisterBuiltInSceneComponentSchemas(*g_engine_ctx->SceneSchemas), "Engine::Initialize: built-in scene codecs could not be registered")
        g_engine_ctx->SceneMigrations = ZPushStructCtor<ECS::SceneMigrationRegistry>(&g_engine_ctx->ECSArena);
        ZENGINE_VALIDATE_ASSERT(g_engine_ctx->SceneMigrations->Initialize(&g_engine_ctx->ECSArena), "Engine::Initialize: scene migration registry could not be initialized")
        // No guessed legacy formats: register only documented, fixture-covered
        // migrations here as real schema versions are introduced.

        ECS::ComponentReflectionRegistry::Get().Initialize(&g_engine_ctx->ECSArena);
        ECS::Components::RegisterBuiltInComponentReflection();

        // ImportPipeline owns importer sub-arenas and the bounded CPU decode slabs used
        // by RenderResourceManager. Decode reservation is fixed by the four-job policy,
        // not by the machine's worker count.
        memory->CreateBudgetedArena(memory->Budget.ImportPipeline, &g_engine_ctx->ImportPipelineArena);
        memory->CreateBudgetedArena(memory->Budget.UIContext, &g_engine_ctx->UIContextArena);
        if (memory->Budget.EditorSceneLoadA.SizeBytes > 0)
        {
            memory->CreateBudgetedArena(memory->Budget.EditorSceneLoadA, &g_engine_ctx->EditorSceneLoadArenaA);
        }
        if (memory->Budget.EditorSceneLoadB.SizeBytes > 0)
        {
            memory->CreateBudgetedArena(memory->Budget.EditorSceneLoadB, &g_engine_ctx->EditorSceneLoadArenaB);
        }
        g_engine_ctx->ImportCoordinator = ZPushStructCtor<Importers::ImportCoordinator>(&g_engine_ctx->AssetArena);
        g_engine_ctx->ImportCoordinator->Initialize(&g_engine_ctx->AssetArena, g_engine_ctx->VFS, Managers::AssetManager::Instance()->Registry);
        if (app->WantsSourceIndependenceAudit())
        {
            g_engine_ctx->ImportCoordinator->EnableImportDenialAudit();
        }

        g_engine_ctx->GltfImporter.Initialize(&g_engine_ctx->ImportPipelineArena);
        g_engine_ctx->FbxImporter.Initialize(&g_engine_ctx->ImportPipelineArena);
        g_engine_ctx->AssimpImporter.Initialize(&g_engine_ctx->ImportPipelineArena);
        g_engine_ctx->EnvironmentMapImporter.Initialize(&g_engine_ctx->ImportPipelineArena);
        g_engine_ctx->TextureImporter.Initialize(&g_engine_ctx->ImportPipelineArena);
        g_engine_ctx->ImportCoordinator->RegisterImporter(&g_engine_ctx->GltfImporter);
        g_engine_ctx->ImportCoordinator->RegisterImporter(&g_engine_ctx->FbxImporter);
        g_engine_ctx->ImportCoordinator->RegisterImporter(&g_engine_ctx->AssimpImporter);
        g_engine_ctx->ImportCoordinator->RegisterImporter(&g_engine_ctx->EnvironmentMapImporter);
        g_engine_ctx->ImportCoordinator->RegisterImporter(&g_engine_ctx->TextureImporter);

        // Geometry streaming budget — auto-detected from device VRAM, overridable via
        // project.json "memory.geometry_streaming_mb". Must be set before RRM::Initialize
        // since InitGlobalBuffers reads it during VkBuffer allocation.
        g_engine_ctx->Device->GeometryStreamingBudget         = ReadGeometryBudgetOverride(app->ConfigFile);
        g_engine_ctx->Device->EnvironmentLightingBakeSettings = ReadEnvironmentLightingQuality(app->ConfigFile);
        g_engine_ctx->Device->EnvironmentLightingMemoryBudget = ReadEnvironmentLightingMemoryBudget(app->ConfigFile);

        // RenderResourceManager — GPU lifetime authority, bridges asset layer and VulkanDevice
        g_engine_ctx->RenderResourceManager                   = ZPushStructCtor<Rendering::RenderResourceManager>(&g_engine_ctx->AssetArena);
        g_engine_ctx->RenderResourceManager->Initialize(g_engine_ctx->Device, Managers::AssetManager::Instance()->Registry, &g_engine_ctx->ImportPipelineArena);
        g_engine_ctx->Device->RRM = g_engine_ctx->RenderResourceManager;

        // Now that RRM is live, create the hot-pink fallback texture for missing assets
        Managers::AssetManager::InitFallbackTexture();

        // Wire FileWatcher: Modified → AssetRegistry + ImportCoordinator::Enqueue(Immediate)
        if (app->WorkingSpacePath && app->WorkingSpacePath[0] != '\0')
        {
            g_engine_ctx->VFSDirectoryCache.Initialize(&g_engine_ctx->AssetArena);
            g_engine_ctx->VFSScanner.Initialize(&g_engine_ctx->AssetArena);
            g_engine_ctx->VFSScanner.SetAssetRegistry(Managers::AssetManager::Instance()->Registry);

            static_cast<Core::VFS::VFSContext*>(g_engine_ctx->VFS)->InitWatcher(app->WorkingSpacePath, &g_engine_ctx->VFSDirectoryCache, &g_engine_ctx->VFSScanner, Managers::AssetManager::Instance()->Registry, g_engine_ctx->ImportCoordinator, &Engine::OnWatchedFileChanged, g_engine_ctx);
        }

        Core::MainThreadScheduler::Initialize(&arena);

        app->CurrentWindow = g_engine_ctx->Window;
        g_engine_ctx->App  = app;

        ZENGINE_CORE_INFO("Engine initialized")
    }

    void Engine::Deinitialize()
    {
        // Step 1 — signal all loops to exit
        g_engine_ctx->SceneLoads.Shutdown();
        g_engine_ctx->App->RenderPipeline->CookedSceneUploads.Seal();
        g_engine_ctx->RequestTerminate.value.store(true, std::memory_order_release);
        g_engine_ctx->VFSScanner.Cancel();
        if (g_engine_ctx->ImportCoordinator)
        {
            g_engine_ctx->ImportCoordinator->BeginShutdown();
        }

        // Step 2 — join render thread before any GPU resource is destroyed
        if (g_engine_ctx->RenderThread.joinable())
        {
            g_engine_ctx->RenderThread.join();
        }

        // Import and VFS work run on this pool. Join it while the scheduler and
        // every engine-owned service are still valid, so an in-flight import cannot
        // publish a completion into torn-down state.
        Helpers::ThreadPoolHelper::Shutdown();
        if (g_engine_ctx->ImportCoordinator)
        {
            while (!g_engine_ctx->ImportCoordinator->FinishShutdown())
            {
                std::this_thread::yield();
            }
        }

        const bool renderer_recovered = g_engine_ctx->App->RenderPipeline->RecoverAbandonedFrame();

        auto&      cooked_uploads     = g_engine_ctx->App->RenderPipeline->CookedSceneUploads;
        if (renderer_recovered && !cooked_uploads.Drained())
        {
            // The render owner has joined and producers can no longer publish.
            // No recorded upload may be submitted after this idle/loss barrier.
            const VkResult idle = vkDeviceWaitIdle(g_engine_ctx->Device->LogicalDevice);
            if (idle == VK_ERROR_DEVICE_LOST)
            {
                g_engine_ctx->Device->CheckDeviceLost(idle, "Cooked scene shutdown");
            }
            ZENGINE_VALIDATE_ASSERT(idle == VK_SUCCESS || idle == VK_ERROR_DEVICE_LOST, "Cannot retire cooked scene uploads without a quiescent device")
            const bool drained = (idle == VK_SUCCESS || idle == VK_ERROR_DEVICE_LOST) && cooked_uploads.DrainAfterDeviceIdle();
            ZENGINE_VALIDATE_ASSERT(drained, "Cooked scene uploads survived joined-owner shutdown")
            (void) drained;
        }
        else if (!renderer_recovered && !cooked_uploads.Drained())
        {
            ZENGINE_CORE_ERROR("Retaining cooked uploads because render recovery did not reach a safe point")
        }

        Core::MainThreadScheduler::Shutdown();

        if (!renderer_recovered)
        {
            // Workers are joined, but GPU-owned resources cannot safely be
            // destroyed without a successful idle or a confirmed device loss.
            ZENGINE_CORE_ERROR("Cannot safely destroy renderer resources while an abandoned frame is in flight")
            g_engine_ctx->App->RenderPipeline->Shutdown(false);
            return;
        }

        g_engine_ctx->App->OnWorldShutdown(*g_engine_ctx);
        ZENGINE_VALIDATE_ASSERT(g_engine_ctx->SceneLoads.Drained(), "Scene work survived shutdown of its owning application")

        // Step 3 — ECS shutdown: ActorManager before Scene (lifecycle order)
        if (g_engine_ctx->ActorManager)
        {
            g_engine_ctx->ActorManager->Shutdown();
        }
        if (g_engine_ctx->Scene)
        {
            g_engine_ctx->Scene->Shutdown();
        }

        // Step 4 — shut down RRM before pipeline teardown (GPU must still be alive)
        g_engine_ctx->App->RenderPipeline->ReleaseSceneResourceFramesAfterReadersJoined();
        if (g_engine_ctx->RenderResourceManager)
        {
            g_engine_ctx->RenderResourceManager->Shutdown();
        }

        // Step 4 — destroy framebuffers, render passes, descriptor sets
        g_engine_ctx->App->RenderPipeline->Shutdown(true);

        // CPU source leases owned by pending renderer/preview tasks must retire
        // before their shared cache slab. Render/import readers already joined.
        Managers::AssetManager::Shutdown();

        // Step 12 — close VFS file handles
        if (g_engine_ctx->VFS)
        {
            if (g_engine_ctx->PipelineCachePersistenceEnabled && g_engine_ctx->Device && g_engine_ctx->Device->PipelineStateCache)
            {
                g_engine_ctx->Device->PipelineStateCache->SaveWarmupRecipes(*g_engine_ctx->VFS);
                g_engine_ctx->Device->PipelineStateCache->SaveDriverPipelineCache(*g_engine_ctx->VFS);
                g_engine_ctx->Device->PipelineStateCache->LogTelemetry();
            }
            g_engine_ctx->VFS->Shutdown();
        }

        // Step 13 — destroy logical device, queues, command pools
        g_engine_ctx->Device->Deinitialize();
        g_device_teardown_ready = true;

        // Step 14 — destroy OS window and Vulkan surface (must follow device)
        if (g_engine_ctx->Window)
        {
            g_engine_ctx->Window->Deinitialize();
        }
    }

    void Engine::Dispose()
    {
        if (!g_device_teardown_ready)
        {
            ZENGINE_CORE_ERROR("Skipping device destruction because renderer shutdown did not reach a safe point")
            return;
        }
        g_engine_ctx->Device->Dispose();
        g_device_teardown_ready = false;

        ZENGINE_CORE_INFO("Engine destroyed")
    }

    EngineContextPtr Engine::GetContext()
    {
        return g_engine_ctx;
    }

    bool Engine::OnEngineClosed(Event::EngineClosedEvent& event)
    {
        RequestApplicationClose();
        return true;
    }

    void Engine::RequestClose()
    {
        g_engine_ctx->CloseRequested.value.store(true, std::memory_order_release);
    }

    void Engine::RequestApplicationClose()
    {
        if (g_engine_ctx)
        {
            g_engine_ctx->ApplicationCloseRequested.value.store(true, std::memory_order_release);
        }
    }

    bool Engine::ProcessApplicationCloseRequest(EngineContext& context)
    {
        // Idle frames only read the intent; do not write an otherwise quiet
        // cross-thread cache line with an unconditional atomic exchange.
        if (!context.CloseRequested.value.load(std::memory_order_acquire) && context.ApplicationCloseRequested.value.load(std::memory_order_acquire) && context.ApplicationCloseRequested.value.exchange(false, std::memory_order_acq_rel) && (!context.App || context.App->OnCloseRequested()))
        {
            context.CloseRequested.value.store(true, std::memory_order_release);
        }
        return context.CloseRequested.value.load(std::memory_order_acquire);
    }

    float Engine::AdvanceSimulation(EngineContext& context, Timing::FixedTimestepAccumulator& accumulator, float raw_dt)
    {
        if (!context.ScenePublication.Idle())
        {
            accumulator.Reset();
            return 1.f;
        }
        if (context.SimulationInProgress)
        {
            return 1.f;
        }
        struct SimulationGuard
        {
            bool& Active;
            ~SimulationGuard()
            {
                Active = false;
            }
        } guard{context.SimulationInProgress};
        context.SimulationInProgress = true;
        accumulator.BindSceneGeneration(context.ScenePublication.Generation());
        // Fail closed before touching runtime state. An editor's authored world
        // must stay unchanged even if a plugin registered systems or queued commands.
        if (!context.App || context.CloseRequested.value.load(std::memory_order_acquire) || !context.Scene || !context.WorldTick || !context.WorldCommands || !context.ActorManager || context.ActorManager->BoundScene() != context.Scene || !std::isfinite(raw_dt) || raw_dt < 0.f)
        {
            accumulator.Reset();
            return 1.f;
        }
        const bool running     = context.App->ShouldSimulate();
        const bool single_step = !running && context.App->ShouldStepSimulation();
        if (!running && !single_step)
        {
            accumulator.Reset();
            return 1.f;
        }
        const bool has_systems = context.RuntimeServices ? context.RuntimeServices->SystemCount() != 0 : context.WorldTick->SystemCount() != 0;
        // No runtime work: avoid walking a static world's transforms every step.
        // Actor-only and deferred-command-only applications still advance normally.
        if (!single_step && !has_systems && !context.ActorManager->Count() && context.WorldCommands->IsEmpty())
        {
            accumulator.Reset();
            return 1.f;
        }
        if (single_step)
        {
            accumulator.Reset();
            accumulator.Accumulate(accumulator.FixedDt());
        }
        else
        {
            accumulator.Accumulate(raw_dt);
        }
        while (accumulator.ShouldStep())
        {
            const float fixed_dt = accumulator.FixedDt();
            if (context.RuntimeServices)
            {
                if (!context.RuntimeServices->Step(context, fixed_dt))
                {
                    accumulator.Reset();
                    return 1.f;
                }
            }
            else
            {
                if (has_systems)
                {
                    context.WorldTick->Tick(*context.Scene, fixed_dt, *context.WorldCommands);
                }
                context.WorldCommands->Flush(*context.Scene);
                context.ActorManager->Tick(fixed_dt);
                context.Scene->SnapshotTransforms();
            }
            accumulator.ConsumeStep();
            if (single_step)
            {
                accumulator.Reset();
                context.App->OnSingleSimulationStepCompleted();
                return 1.f;
            }
            // A completed runtime step may request pause/close. Finish that step
            // coherently, but do not execute more catch-up steps afterwards.
            if (context.CloseRequested.value.load(std::memory_order_acquire) || !context.App->ShouldSimulate())
            {
                accumulator.Reset();
                return 1.f;
            }
        }
        return accumulator.Alpha();
    }

    void Engine::MainThreadRun()
    {
        Timing::FrameTimer               frame_timer;
        Timing::FixedTimestepAccumulator accumulator;
        Timing::FrameRateCap             frame_cap;

        uint64_t                         frame_index         = 0;
        // Reuse fixed gizmo storage; only live counts are reset for each update.
        Applications::RenderFrameState   state               = {};
        Applications::RenderFrameState   minimized_state     = {};
        auto                             previous_main_start = std::chrono::steady_clock::now();

        ZENGINE_CORE_INFO("Engine main loop starting — FixedDT={:.4f}s MaxSteps=5", accumulator.FixedDt())

        while (!g_engine_ctx->CloseRequested.value.load(std::memory_order_acquire))
        {
            if (!g_engine_ctx || !g_engine_ctx->Window || !g_engine_ctx->Device)
            {
                break;
            }

            auto window = g_engine_ctx->Window;

            //  Frame bookkeeping
            frame_timer.Begin();
            frame_cap.MarkFrameStart();
            ++frame_index;
            const auto main_work_start = std::chrono::steady_clock::now();
            ZENGINE_PROFILE_VALUE("SceneLoad.Main.FrameIntervalMs", (std::chrono::duration<double, std::milli>(main_work_start - previous_main_start).count()));
            previous_main_start = main_work_start;

            //  Platform events
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Main.PlatformEvents");
                window->PollEvent();
            }

            if (ProcessApplicationCloseRequest(*g_engine_ctx))
            {
                break;
            }

            // Pump VFS FileWatcher — drains debounce window, fires Modified/Deleted/Renamed callbacks
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Main.VfsTick");
                static_cast<Core::VFS::VFSContext*>(g_engine_ctx->VFS)->Tick();
            }

            const bool primary_minimized = window->IsMinimized();
            if (primary_minimized && !g_engine_ctx->App->HasVisibleDetachedViewport())
            {
                accumulator.Reset(); // hidden time must never become simulation debt
                // Input/lifecycle cancellation and async save consent must keep
                // progressing even when there is no drawable overlay/viewport.
                Core::MainThreadScheduler::Drain();
                g_engine_ctx->App->Update(0.f);
                if (g_engine_ctx->CloseRequested.value.load(std::memory_order_acquire))
                {
                    break;
                }
                // Publish a zero-size snapshot so the render thread pauses too;
                // retaining the last visible extent is not sufficient on Wayland.
                minimized_state.SceneGeneration = g_engine_ctx->ScenePublication.Generation();
                g_engine_ctx->App->RenderPipeline->PublishFrameState(minimized_state);
                frame_cap.WaitForFrameBudget();
                continue;
            }

            //  Measure raw delta
            const float raw_dt = frame_timer.End();
            g_engine_ctx->App->PollFrameInput();
            g_engine_ctx->App->OnSimulationInput(*g_engine_ctx);
            const float alpha = AdvanceSimulation(*g_engine_ctx, accumulator, raw_dt);

            if (g_engine_ctx->RuntimeServices && g_engine_ctx->App->ShouldSimulate())
            {
                (void) g_engine_ctx->RuntimeServices->Frame(*g_engine_ctx, raw_dt);
            }

            // Import coordinator (up to JOBS_PER_TICK jobs per frame)
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Main.ImportTick");
                if (g_engine_ctx->ImportCoordinator)
                {
                    g_engine_ctx->ImportCoordinator->Tick();
                }
            }

            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Main.SchedulerDrain");
                Core::MainThreadScheduler::Drain();
            }

#if ZENGINE_PROFILING
            // Sample named CPU owners at a single main-thread frame boundary so
            // the editor profiler's current and peak values represent workload
            // usage rather than only arena registration capacity.
            Profiling::MemoryProfiler::Update();
#endif

            // Application update (non-ECS game logic)
            g_engine_ctx->App->Update(raw_dt);

            if (g_engine_ctx->CloseRequested.value.load(std::memory_order_acquire))
            {
                break;
            }

            auto pipeline = g_engine_ctx->App->RenderPipeline;

            // UI is presentation-paced and double-buffered independently from
            // camera state. It may retain its previous frame without delaying
            // input, simulation, or the state read by the render thread.
            if (!primary_minimized && g_engine_ctx->App->EnableRenderOverlay)
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Main.OverlayBuild");
                uint32_t                        overlay_slot = 0;
                Applications::OverlayPayloadPtr overlay      = nullptr;
                if (pipeline->BeginOverlayWrite(overlay, overlay_slot))
                {
                    pipeline->BeginOverlayFrame(raw_dt);
                    g_engine_ctx->App->OnRenderUI();
                    pipeline->EndOverlayFrame();
                    pipeline->FillOverlayPayload(*overlay, overlay_slot);
                    pipeline->PublishOverlay(overlay_slot);
                }
            }

            if (g_engine_ctx->Scene && g_engine_ctx->App->CurrentScene && g_engine_ctx->App->ShouldSynchronizeScene())
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Main.SceneSynchronization");
                ECS::Systems::SyncHierarchy(*g_engine_ctx->Scene);
                ECS::Systems::SyncECSToRenderScene(*g_engine_ctx->Scene, alpha, *g_engine_ctx->App->CurrentScene);
                ECS::Systems::SyncECSToLights(*g_engine_ctx->Scene, *g_engine_ctx->App->CurrentScene);
            }

            state.Gizmo.Reset();
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Main.PrepareScene");
                g_engine_ctx->App->PrepareScene(state);
            }
            state.SceneGeneration = g_engine_ctx->ScenePublication.Generation();
            g_engine_ctx->App->PrepareScenePublication(state);
            state.FramebufferW         = primary_minimized ? 0 : window->GetWidth();
            state.FramebufferH         = primary_minimized ? 0 : window->GetHeight();
            state.RenderWithoutPrimary = primary_minimized && g_engine_ctx->App->HasVisibleDetachedViewport();
            state.RenderOverlay        = !primary_minimized && g_engine_ctx->App->EnableRenderOverlay;
            // Transient mailbox pressure is expected; the consumer retains its valid frame.
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Main.PublishFrame");
                pipeline->PublishFrameState(state, g_engine_ctx->App->CurrentScene);
            }
            ZENGINE_PROFILE_VALUE("SceneLoad.Main.FrameWorkMs", (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - main_work_start).count()));

            //  Frame rate cap — applied unconditionally.
            //  Vsync throttles the GPU present in the render thread; the main loop
            //  still needs a cap so physics/animation receive a sensible raw_dt
            //  and the CPU is not burned spinning the mailbox at 100k+ Hz.
            frame_cap.WaitForFrameBudget();
        }

        ZENGINE_CORE_INFO("Engine main loop exited after {} frames", frame_index)
    }

    void Engine::RenderThreadRun()
    {
        // Measures wall-clock time between consecutive EndFrame() calls, which
        // includes the vsync wait. This is the true GPU presentation rate.
        Timing::FrameTimer render_timer;

#ifdef __APPLE__
        pthread_setname_np("RenderThread");
        thread_port_t                        thread_port = pthread_mach_thread_np(pthread_self());
        thread_time_constraint_policy_data_t policy;
        policy.period      = 50000;
        policy.computation = 20000;
        policy.constraint  = 40000;
        policy.preemptible = 1;

        kern_return_t kr   = thread_policy_set(thread_port, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t) &policy, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
#endif
        uint32_t                        retained_overlay_slot   = Applications::AppRenderPipeline::MaxOverlayBufferCount;
        Applications::OverlayPayloadPtr retained_overlay        = nullptr;
        Applications::RenderFrameState  retained_frame_state    = {};
        bool                            has_frame_state         = false;
        uint64_t                        applied_resize_sequence = 0;
        auto                            previous_render_end     = std::chrono::steady_clock::now();

        while (true)
        {
            if (g_engine_ctx->RequestTerminate.value.load(std::memory_order_acquire) || g_engine_ctx->CloseRequested.value.load(std::memory_order_acquire))
            {
                break;
            }

            auto pipeline = g_engine_ctx->App->RenderPipeline;

            // Stop submitting Vulkan work after device loss. Auxiliary windows
            // still need their render owner to retire their swapchains and leases.
            if (pipeline->Device && pipeline->Device->IsDeviceLost.load(std::memory_order_acquire))
            {
                g_engine_ctx->App->RenderAuxiliaryWindows();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }

            if (pipeline->TryReadFrameState(retained_frame_state))
            {
                has_frame_state = true;
            }
            if (!has_frame_state)
            {
                std::this_thread::sleep_for(std::chrono::microseconds(50));
                continue;
            }

            ZENGINE_PROFILE_SCOPE("ThumbnailProfile.RenderFrame");
            const auto                      render_work_start = std::chrono::steady_clock::now();
            uint32_t                        next_overlay_slot = 0;
            Applications::OverlayPayloadPtr next_overlay      = nullptr;
            const bool                      has_next_overlay  = pipeline->BeginOverlayRead(next_overlay, next_overlay_slot);
            Applications::RenderFrameState  state             = retained_frame_state;
            // Do not overwrite the retained latest mailbox view. Once the first
            // prepared frame records, its newer resize sequence must still apply.
            pipeline->ResolvePreparedSceneView(state);

            const auto target_ready = [&]() {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Render.ResizePreparation");
                return pipeline->ApplyRenderTargetResize(state, applied_resize_sequence);
            }();

            pipeline->Device->SwapchainPtr->UpdateFramebufferExtent(state.FramebufferW, state.FramebufferH);
            // Cancellation drains existing work without recording uploads. Service it before
            // acquisition, which can wait on the presentation system or have no valid frame.
            const bool cancellation_pumped = !pipeline->Device->IsDeviceLost.load(std::memory_order_acquire) && pipeline->CookedSceneUploads.PumpOne(0, pipeline->RenderMainThreadIndex, true);
            const bool frame_valid         = pipeline->BeginFrame(state.RenderWithoutPrimary);
            if (frame_valid && !cancellation_pumped)
            {
                (void) pipeline->CookedSceneUploads.PumpOne(pipeline->Device->SwapchainPtr->CurrentFrame->Index, pipeline->RenderMainThreadIndex);
            }
            if (frame_valid && target_ready && state.Scene.HasScene)
            {
                const auto* overlay = state.RenderOverlay ? (has_next_overlay ? &next_overlay->ZUIOverlay : (retained_overlay ? &retained_overlay->ZUIOverlay : nullptr)) : nullptr;
                pipeline->RenderScene(state, overlay);
            }
            pipeline->EndFrame();
            g_engine_ctx->App->RenderAuxiliaryWindows();
            const auto render_end = std::chrono::steady_clock::now();
            ZENGINE_PROFILE_VALUE("SceneLoad.Render.FrameWorkMs", (std::chrono::duration<double, std::milli>(render_end - render_work_start).count()));
            ZENGINE_PROFILE_VALUE("SceneLoad.Render.FrameIntervalMs", (std::chrono::duration<double, std::milli>(render_end - previous_render_end).count()));
            previous_render_end = render_end;
            if (state.RenderWithoutPrimary)
            {
                // There is no primary present to pace scene graphics submissions.
                constexpr auto frame_period = std::chrono::nanoseconds(1'000'000'000 / 60);
                std::this_thread::sleep_until(render_work_start + frame_period);
            }
            else if (!frame_valid)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }

            // Update SmoothedDeltaTime with the render thread's smoothed frame time.
            // End() is called after EndFrame() so the vsync wait is included in the sample.
            render_timer.End();
            if (g_engine_ctx)
            {
                g_engine_ctx->SmoothedDeltaTime = render_timer.SmoothedDelta();
            }

            if (has_next_overlay)
            {
                if (retained_overlay)
                {
                    pipeline->EndOverlayRead(retained_overlay_slot);
                }
                retained_overlay_slot = next_overlay_slot;
                retained_overlay      = next_overlay;
            }
            pipeline->NotifyOverlayFrameComplete();

            const uint32_t buffered_frame_count = pipeline->Device->SwapchainPtr->BufferredFrameCount;
            pipeline->CurrentFrameContextIndex  = buffered_frame_count > 0 ? (pipeline->CurrentFrameContextIndex + 1) % buffered_frame_count : 0;
        }

        while (!g_engine_ctx->App->ShutdownAuxiliaryWindows())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (retained_overlay)
        {
            g_engine_ctx->App->RenderPipeline->EndOverlayRead(retained_overlay_slot);
        }
        g_engine_ctx->App->RenderPipeline->ReleaseFrameState();
    }

    void Engine::OnWatchedFileChanged(void* context, const Core::VFS::VFSPath& path, Core::VFS::WatchEventKind kind)
    {
        if (kind != Core::VFS::WatchEventKind::Modified)
        {
            return;
        }

        const Core::VFS::VFSPathComponent extension = path.Extension();
        if (!extension.Data || extension.Length != 4 || extension.Data[0] != '.' || extension.Data[1] != 's' || extension.Data[2] != 'p' || extension.Data[3] != 'v')
        {
            return;
        }

        EngineContext* engine_context = static_cast<EngineContext*>(context);
        if (engine_context && engine_context->Device)
        {
            engine_context->Device->RequestShaderReload(path.CStr());
        }
    }

    void Engine::Run()
    {

        g_engine_ctx->RenderThread = std::thread(Engine::RenderThreadRun);
        MainThreadRun();

        // OnClosing fires while all subsystems are live; Deinitialize sets RequestTerminate
        g_engine_ctx->App->OnClosing();

        Deinitialize();
    }
} // namespace ZEngine
