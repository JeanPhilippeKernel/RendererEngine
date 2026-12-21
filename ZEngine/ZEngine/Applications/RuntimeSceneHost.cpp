#include <ZEngine/Applications/GameApplication.h>
#include <ZEngine/Applications/RuntimeSceneHost.h>
#include <ZEngine/ECS/SceneRuntimeCamera.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Profiling/Profiling.h>
#include <limits>
#include <utility>

namespace ZEngine::Applications
{
    RuntimeSceneHost::~RuntimeSceneHost()
    {
        ZENGINE_VALIDATE_ASSERT(!m_active, "Runtime scene host must retire its scene after readers join")
    }

    bool RuntimeSceneHost::Publish(EngineContext& engine, GameApplication& app, Helpers::Scope<Rendering::Scenes::RuntimeScene>& candidate, ECS::SceneRequestId request, uint64_t generation, const uuids::uuid& camera, RenderFrameState frame, ECS::SceneDiagnostics* diagnostics)
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Main.RuntimePublication");
        if (!candidate || !request || !generation || generation == std::numeric_limits<uint64_t>::max() || !engine.ScenePublication.Idle() || engine.ScenePublication.Generation() != generation || engine.CloseRequested.value.load(std::memory_order_acquire) || !app.RenderPipeline || !engine.RenderResourceManager || !frame.RenderTargetW || !frame.RenderTargetH)
        {
            return false;
        }
        if (m_active && (engine.Scene != &m_active->Instance().World() || engine.ActorManager != &m_active->Instance().Actors() || engine.WorldCommands != &m_active->Instance().Commands() || engine.WorldTick != &m_active->Instance().Tick() || app.CurrentScene != &m_active->Render()))
        {
            return false;
        }
        if (engine.RuntimeServices != m_active_gameplay || engine.SimulationInProgress)
        {
            return false;
        }
        Rendering::RenderResourceManager::SceneResourcePreparationResult result = {};
        if (!candidate->Resources().Poll(&result) || result.Id.Request != request || result.ExpectedGeneration != generation || result.State != Rendering::RenderResourceManager::SceneResourcePreparationState::ResourcesRetained)
        {
            return false;
        }
        if (!ECS::CaptureSceneRuntimeCamera(candidate->Instance().World(), camera, frame.RenderTargetW, frame.RenderTargetH, &frame.Camera, diagnostics))
        {
            return false;
        }
        frame.SceneGeneration = generation + 1;
        frame.SceneResources  = candidate->Resources().InitialResources();
        frame.ShowGrid        = false;
        frame.Gizmo.Reset();
        frame.RenderOverlay                            = app.EnableRenderOverlay;
        frame.FramebufferW                             = app.CurrentWindow ? app.CurrentWindow->GetWidth() : 0;
        frame.FramebufferH                             = app.CurrentWindow ? app.CurrentWindow->GetHeight() : 0;
        AppRenderPipeline::PreparedFrameState prepared = {};
        if (!app.RenderPipeline->PrepareFrameState(frame, &candidate->Render(), &prepared))
        {
            return false;
        }
        auto* const                previous_gameplay = m_active_gameplay;
        ECS::RuntimeWorldServices* next_gameplay     = nullptr;
        const auto                 systems           = engine.RuntimeSystems.Systems();
        const auto                 resources         = candidate->BehaviorResources();
        if (!resources.Type.empty() && !engine.RuntimeSystems.Behavior().Prepare)
        {
            ECS::SceneDiagnosticError(diagnostics, "Cooked scene declares gameplay but no runtime behavior backend is installed.");
            return false;
        }
        if (!systems.empty() || engine.RuntimeSystems.Behavior().Prepare)
        {
            next_gameplay = previous_gameplay == &m_gameplay_services[0] ? &m_gameplay_services[1] : &m_gameplay_services[0];
            if (!next_gameplay->Prepare(engine, candidate->Instance(), generation + 1, systems, engine.RuntimeSystems.MaxCommands(), previous_gameplay, resources))
            {
                return false;
            }
        }
        ECS::ScenePublication::Transition               transition = {};
        Helpers::Scope<Rendering::Scenes::RuntimeScene> retired    = {};
        // Preparation above can fail. Once the generation and request guards
        // are held, switch all bindings and publish the reserved frame together.
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Main.RuntimeGuardedCommit");
            if (!engine.ScenePublication.TryBegin(generation, &transition) || !engine.SceneLoads.BeginCommit(request, generation))
            {
                if (next_gameplay)
                {
                    const bool released = next_gameplay->Release();
                    ZENGINE_VALIDATE_ASSERT(released, "Unpublished gameplay services must release before candidate teardown")
                    (void) released;
                }
                return false;
            }
            if (!m_active)
            {
                m_original_world    = engine.Scene;
                m_original_actors   = engine.ActorManager;
                m_original_commands = engine.WorldCommands;
                m_original_tick     = engine.WorldTick;
                m_original_render   = app.CurrentScene;
            }
            retired                = std::move(m_active);
            m_active               = std::move(candidate);
            engine.Scene           = &m_active->Instance().World();
            engine.ActorManager    = &m_active->Instance().Actors();
            engine.WorldCommands   = &m_active->Instance().Commands();
            engine.WorldTick       = &m_active->Instance().Tick();
            engine.RuntimeServices = next_gameplay;
            m_active_gameplay      = next_gameplay;
            app.CurrentScene       = &m_active->Render();
            transition.Publish();
            prepared.Publish();
            const bool committed = engine.SceneLoads.Commit(request, engine.ScenePublication.Generation());
            ZENGINE_VALIDATE_ASSERT(committed, "Runtime scene publication lost its admitted result")
            (void) committed;
        }
        if (previous_gameplay)
        {
            const bool released = previous_gameplay->Release();
            ZENGINE_VALIDATE_ASSERT(released, "Retired gameplay services must release before scene teardown")
            (void) released;
        }
        return true;
    }

    bool RuntimeSceneHost::ShutdownAfterReadersJoined(EngineContext& engine, GameApplication& app) noexcept
    {
        if (!m_active)
        {
            return true;
        }
        if (engine.Scene != &m_active->Instance().World() || engine.ActorManager != &m_active->Instance().Actors() || engine.WorldCommands != &m_active->Instance().Commands() || engine.WorldTick != &m_active->Instance().Tick() || app.CurrentScene != &m_active->Render())
        {
            return false;
        }
        if (engine.RuntimeServices != m_active_gameplay || (m_active_gameplay && !m_active_gameplay->QuiescentForStop(engine, m_active->Instance())))
        {
            return false;
        }
        if (m_active_gameplay)
        {
            engine.RuntimeServices = nullptr;
            if (!m_active_gameplay->Release())
            {
                engine.RuntimeServices = m_active_gameplay;
                return false;
            }
            m_active_gameplay = nullptr;
        }
        engine.Scene         = m_original_world;
        engine.ActorManager  = m_original_actors;
        engine.WorldCommands = m_original_commands;
        engine.WorldTick     = m_original_tick;
        app.CurrentScene     = m_original_render;
        m_active.reset();
        m_original_world    = nullptr;
        m_original_actors   = nullptr;
        m_original_commands = nullptr;
        m_original_tick     = nullptr;
        m_original_render   = nullptr;
        return true;
    }
    Rendering::Scenes::RuntimeScene* RuntimeSceneHost::Active() const noexcept
    {
        return m_active.get();
    }

} // namespace ZEngine::Applications
