#include <Tetragrama/EditorPlayAssets.h>
#include <Tetragrama/EditorPlayPreparation.h>
#include <Tetragrama/EditorPlaySnapshot.h>
#include <Tetragrama/EditorScene.h>
#include <Tetragrama/EditorSceneIO.h>
#include <Tetragrama/EditorSession.h>
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/Applications/GameApplication.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Profiling/Profiling.h>
#include <algorithm>
#include <limits>

using ZEngine::ECS::RuntimeWorldServices;
using ZEngine::ECS::SceneCancelResult;
using ZEngine::ECS::SceneComponentSchemaRegistry;
using ZEngine::ECS::SceneDiagnosticCode;
using ZEngine::ECS::SceneDiagnosticError;
using ZEngine::ECS::SceneDiagnostics;
using ZEngine::ECS::SceneInstance;
using ZEngine::ECS::SceneLoadError;
using ZEngine::ECS::SceneLoadOutcome;
using ZEngine::ECS::SceneLoadResult;
using ZEngine::ECS::SceneLoadStage;
using ZEngine::ECS::SceneRequestId;
using ZEngine::ECS::SceneStorageAdmission;
using ZEngine::ECS::SceneStorageLease;
using ZEngine::ECS::SystemFn;
using ZEngine::Rendering::RenderResourceManager;
using CaptureOutcome = ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome;

namespace Tetragrama
{

    EditorPlayPreparation::~EditorPlayPreparation()
    {
        if (m_session && m_coordinator.CurrentMode() == EditorPlayCoordinator::Mode::Starting)
        {
            (void) Cancel();
        }
        else if (m_session && m_coordinator.CurrentMode() == EditorPlayCoordinator::Mode::EnterError)
        {
            (void) RetryRecovery();
        }
    }

    bool EditorPlayPreparation::RetainedOwnerIntact() const
    {
        if (!m_session || !m_owner || !m_engine || !m_session->SuspendedAuthoringIntact() || m_session->Scene() != m_world || m_engine->SceneSchemas != m_engine_schemas || m_engine->App != m_application || m_engine->RenderResourceManager != m_resources || m_engine->Device != m_device || m_engine->ImportCoordinator != m_import_coordinator || m_engine->VFS != m_vfs || (m_application && m_application->RenderPipeline != m_original_pipeline) || (m_original_pipeline && m_original_pipeline->Device != m_pipeline_device) || m_owner->Session != m_session ||
            m_owner->ExternalRevision() != m_external_revision || !m_engine->ScenePublication.Idle() || !m_engine->SceneLoads.Drained())
        {
            return false;
        }
        if (!m_settings_valid)
        {
            return true;
        }
        std::string_view name = {};
        return TrySceneSourceName(m_owner->Name, &name) && name == m_settings.Name && m_owner->UUID == m_settings.UUID && m_owner->SourcePath == m_source && EqualSceneGridSettings(m_owner->AuthoredGrid, m_settings.Grid) && m_owner->Sky == m_settings.Sky;
    }

    bool EditorPlayPreparation::OwnerIntact() const
    {
        return RetainedOwnerIntact() && !m_engine->RuntimeServices && m_engine->Scene == m_world && m_engine->ActorManager == m_actors && m_engine->WorldCommands == m_commands && m_engine->WorldTick == m_tick && (!m_application || m_application->CurrentScene == m_owner) && m_engine->ScenePublication.Generation() == m_publication_generation;
    }

    bool EditorPlayPreparation::RestoreAuthoring()
    {
        if (!OwnerIntact() || !m_session->ResumeAuthoring())
        {
            return false;
        }
        m_session = nullptr;
        return true;
    }

    void EditorPlayPreparation::Fail(SceneLoadStage stage, SceneLoadError error)
    {
        m_candidate.reset();
        m_snapshot.reset();
        const bool restored = RestoreAuthoring();
        (void) m_coordinator.FailEnter(m_request, stage, error, restored);
        if (!m_external_pending)
        {
            (void) m_coordinator.FinishCleanup(m_request);
        }
    }

    bool EditorPlayPreparation::Begin(EditorSession& session, EditorScene& owner, ZEngine::EngineContext& engine, const SceneComponentSchemaRegistry& schemas, size_t working_bytes, SceneRequestId* request, SceneDiagnostics* diagnostics, bool defer_snapshot)
    {
        if (!request || m_session || m_snapshot || m_candidate || m_external_pending || engine.RuntimeServices || !session.InMutationPhase() || !session.Editable() || owner.Session != &session || engine.Scene != session.Scene() || (engine.App && engine.App->CurrentScene != &owner) || !engine.ScenePublication.Idle() || !engine.SceneLoads.Drained() || !schemas.IsInitialized() || !working_bytes)
        {
            SceneDiagnosticError(diagnostics, "Play preparation requires an idle editable authoring scene and valid inputs.", SceneDiagnosticCode::InvalidArgument);
            return false;
        }
        const auto     publication_generation = engine.ScenePublication.Generation();
        SceneRequestId admitted               = {};
        if (!m_coordinator.BeginEnter(&admitted))
        {
            return false;
        }
        m_request = admitted;
        *request  = admitted;
        if (!session.SuspendAuthoring())
        {
            (void) m_coordinator.FailEnter(admitted, SceneLoadStage::Preparation, SceneLoadError::Unavailable);
            (void) m_coordinator.FinishCleanup(admitted);
            return false;
        }
        m_session                = &session;
        m_owner                  = &owner;
        m_engine                 = &engine;
        m_world                  = session.Scene();
        m_actors                 = engine.ActorManager;
        m_commands               = engine.WorldCommands;
        m_tick                   = engine.WorldTick;
        m_engine_schemas         = engine.SceneSchemas;
        m_application            = engine.App;
        m_original_pipeline      = engine.App ? engine.App->RenderPipeline : nullptr;
        m_resources              = engine.RenderResourceManager;
        m_device                 = engine.Device;
        m_import_coordinator     = engine.ImportCoordinator;
        m_vfs                    = engine.VFS;
        m_pipeline_device        = m_original_pipeline ? m_original_pipeline->Device : nullptr;
        m_external_revision      = owner.ExternalRevision();
        m_publication_generation = publication_generation;
        m_settings_valid         = false;
        std::string_view name    = {};
        if (!TrySceneSourceName(owner.Name, &name))
        {
            SceneDiagnosticError(diagnostics, "The authoring scene name exceeds the snapshot limit.", SceneDiagnosticCode::InvalidArgument);
            Fail(SceneLoadStage::Preparation, SceneLoadError::Source);
            return false;
        }
        m_name.fill('\0');
        std::copy(name.begin(), name.end(), m_name.begin());
        m_settings = {
            .UUID = owner.UUID, .Name = {m_name.data(), name.size()},
                 .Grid = owner.AuthoredGrid, .Sky = owner.Sky
        };
        m_source                  = owner.SourcePath;
        m_settings_valid          = true;
        SceneStorageLease storage = {};
        if (engine.AdmitSceneStorage(&storage) != SceneStorageAdmission::Acquired)
        {
            SceneDiagnosticError(diagnostics, "No bounded storage is available for the Play snapshot.", SceneDiagnosticCode::AllocationFailed);
            Fail(SceneLoadStage::Admission, SceneLoadError::Resources);
            return false;
        }
        if (defer_snapshot)
        {
            m_reserved_storage = std::move(storage);
            return true;
        }
        if (!CapturePlaySnapshot(session, m_coordinator, admitted, std::move(storage), m_settings, schemas, working_bytes, &m_snapshot, diagnostics))
        {
            Fail(SceneLoadStage::Preparation, OwnerIntact() ? SceneLoadError::Unavailable : SceneLoadError::Invalidated);
            return false;
        }
        if (!OwnerIntact())
        {
            SceneDiagnosticError(diagnostics, "The retained authoring owner changed during Play preparation.", SceneDiagnosticCode::InvalidData);
            Fail(SceneLoadStage::Preparation, SceneLoadError::Invalidated);
            return false;
        }
        return true;
    }

    bool EditorPlayPreparation::RetainCpuVersions(const ZEngine::Managers::AssetCacheLease* first, const ZEngine::Managers::AssetCacheLease* second, SceneDiagnostics* diagnostics)
    {
        if (!m_session || !m_session->OnOwnerThread() || !m_coordinator.CanPrepareEnter(m_request) || !m_snapshot || m_external_pending)
        {
            return false;
        }
        if (!OwnerIntact())
        {
            SceneDiagnosticError(diagnostics, "The retained authoring owner changed before CPU asset retention.", SceneDiagnosticCode::InvalidData);
            Fail(SceneLoadStage::Assets, SceneLoadError::Invalidated);
            return false;
        }
        auto& target = m_snapshot->SourceAssets();
        if (!target.Initialize(m_snapshot->Arena()))
        {
            SceneDiagnosticError(diagnostics, "The Play snapshot cannot reserve CPU asset pin storage.", SceneDiagnosticCode::AllocationFailed);
            Fail(SceneLoadStage::Admission, SceneLoadError::Resources);
            return false;
        }
        if (!target.MergeExact(first, second))
        {
            SceneDiagnosticError(diagnostics, "Authoring asset owners have conflicting or unavailable CPU versions.", SceneDiagnosticCode::InvalidData);
            Fail(SceneLoadStage::Assets, SceneLoadError::Invalidated);
            return false;
        }
        return true;
    }

    bool EditorPlayPreparation::PrepareCandidate(const EditorSceneAssetResolver& assets, SceneDiagnostics* diagnostics, const EditorSceneCandidateLimits& limits)
    {
        if (!m_session || !m_session->OnOwnerThread() || !m_coordinator.CanPrepareEnter(m_request) || !m_snapshot || m_candidate)
        {
            return false;
        }
        if (!OwnerIntact())
        {
            SceneDiagnosticError(diagnostics, "The retained authoring owner changed before Play candidate preparation.", SceneDiagnosticCode::InvalidData);
            Fail(SceneLoadStage::Preparation, SceneLoadError::Invalidated);
            return false;
        }
        if (!EditorSceneCandidate::PreparePopulatedForPlay(std::move(m_snapshot), m_source, assets, &m_candidate, diagnostics, limits))
        {
            Fail(SceneLoadStage::Assets, OwnerIntact() ? SceneLoadError::Resources : SceneLoadError::Invalidated);
            return false;
        }
        if (!OwnerIntact())
        {
            SceneDiagnosticError(diagnostics, "The retained authoring owner changed during Play candidate preparation.", SceneDiagnosticCode::InvalidData);
            Fail(SceneLoadStage::Preparation, SceneLoadError::Invalidated);
            return false;
        }
        return true;
    }

    bool EditorPlayPreparation::PrepareRetainedCandidate(ZEngine::Managers::AssetManager& assets, SceneDiagnostics* diagnostics, const EditorSceneCandidateLimits& limits)
    {
        if (!m_session || !m_session->OnOwnerThread() || !m_coordinator.CanPrepareEnter(m_request) || !m_snapshot || m_candidate)
        {
            return false;
        }
        if (!OwnerIntact())
        {
            SceneDiagnosticError(diagnostics, "The retained authoring owner changed before Play candidate preparation.", SceneDiagnosticCode::InvalidData);
            Fail(SceneLoadStage::Preparation, SceneLoadError::Invalidated);
            return false;
        }
        if (!PrepareRetainedPlayCandidate(m_snapshot, m_source, assets, &m_candidate, diagnostics, limits) || !OwnerIntact())
        {
            Fail(SceneLoadStage::Assets, SceneLoadError::Invalidated);
            return false;
        }
        return true;
    }

    bool EditorPlayPreparation::ValidateRetainedCandidate(ZEngine::Managers::AssetManager& assets, SceneDiagnostics* diagnostics)
    {
        if (!m_session || !m_session->OnOwnerThread() || !m_coordinator.CanPrepareEnter(m_request) || !m_candidate || !OwnerIntact())
        {
            return false;
        }
        return ValidateRetainedPlayCandidate(*m_candidate, assets, diagnostics) && OwnerIntact();
    }

    bool EditorPlayPreparation::AuthoringIntact() const
    {
        return m_session && m_session->OnOwnerThread() && m_coordinator.CanPrepareEnter(m_request) && OwnerIntact();
    }

    bool EditorPlayPreparation::PrepareRuntimeServices(RuntimeWorldServices& services, std::span<const SystemFn> systems, uint32_t max_commands)
    {
        if (!AuthoringIntact() || !m_candidate || m_external_pending || m_engine->RuntimeServices)
        {
            return false;
        }
        return services.Prepare(*m_engine, m_candidate->Instance(), m_publication_generation + 1, systems, max_commands);
    }

    bool EditorPlayPreparation::PrepareRuntimeFrame(const ZEngine::Applications::RenderFrameState& input, ZEngine::Applications::AppRenderPipeline::PreparedFrameState* output)
    {
        if (!output || *output || !AuthoringIntact() || !m_candidate || m_external_pending || !m_original_pipeline || !m_resources || m_publication_generation == std::numeric_limits<uint64_t>::max())
        {
            return false;
        }
        ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationResult result  = {};
        ZEngine::Rendering::Scenes::PreparedSceneFrame                            initial = {};
        if (!m_candidate->PollRenderResources(&result) || result.ExpectedGeneration != m_publication_generation || result.State != ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationState::ResourcesRetained || result.Environment != ZEngine::Rendering::RenderResourceManager::SceneEnvironmentPreparationState::Ready || !m_resources->GetPreparedSceneFrame(result.Id, &initial) || !ZEngine::Rendering::Scenes::MatchesPreparedView(initial.View, input.Camera, input.RenderTargetW, input.RenderTargetH, input.ResizeSequence))
        {
            return false;
        }
        auto frame                     = input;
        frame.SceneGeneration          = m_publication_generation + 1;
        frame.SceneResources           = result.Id;
        frame.AuthoringMaterialCapture = 0;
        frame.SelectionOutline         = {};
        frame.ObjectPick               = {};
        frame.HoverPick                = {};
        frame.SceneCapture             = {};
        frame.Gizmo.Reset();
        frame.ShowGrid = false;
        return m_original_pipeline->PrepareFrameState(frame, &m_candidate->Render(), output);
    }

    bool EditorPlayPreparation::CommitRuntime(RuntimeWorldServices& services, ZEngine::Applications::AppRenderPipeline::PreparedFrameState& runtime_frame, const ZEngine::Applications::AppRenderPipeline::PreparedFrameState& return_frame, ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId return_id, const ZEngine::Applications::RenderFrameState& current_view)
    {
        if (!AuthoringIntact() || !m_candidate || !m_application || !m_original_pipeline || !m_resources || !m_actors || m_actors->BoundScene() != m_world || !m_commands || !m_commands->IsEmpty() || m_commands->Failed() || !m_tick || m_engine->CloseRequested.value.load(std::memory_order_acquire) || m_publication_generation > std::numeric_limits<uint64_t>::max() - 2 || !services.PreparedFor(*m_engine, m_candidate->Instance(), m_publication_generation + 1))
        {
            return false;
        }
        RenderResourceManager::SceneResourcePreparationResult runtime            = {};
        RenderResourceManager::SceneResourcePreparationResult returning          = {};
        RenderResourceManager::SceneEnvironmentPreparation    return_environment = {};
        ZEngine::Rendering::Scenes::PreparedSceneFrame        runtime_initial    = {};
        ZEngine::Rendering::Scenes::PreparedSceneFrame        return_initial     = {};
        if (!m_candidate->PollRenderResources(&runtime) || runtime.ExpectedGeneration != m_publication_generation || runtime.State != RenderResourceManager::SceneResourcePreparationState::ResourcesRetained || runtime.Environment != RenderResourceManager::SceneEnvironmentPreparationState::Ready || !m_resources->PollSceneResourcePreparation(return_id, &returning) || returning.ExpectedGeneration != m_publication_generation + 1 || returning.State != RenderResourceManager::SceneResourcePreparationState::ResourcesRetained ||
            returning.Environment != RenderResourceManager::SceneEnvironmentPreparationState::Ready || !m_resources->GetSceneEnvironmentPreparation(return_id, &return_environment) || return_environment.Cancelled || return_environment.Input.SharedSource != runtime.Id || !runtime_frame.Matches(*m_original_pipeline, &m_candidate->Render(), m_publication_generation + 1, runtime.Id) || !return_frame.Matches(*m_original_pipeline, m_owner, m_publication_generation + 2, return_id))
        {
            return false;
        }
        const ZEngine::Rendering::Scenes::SceneInitialView current = {current_view.Camera, current_view.RenderTargetW, current_view.RenderTargetH, current_view.ResizeSequence, current_view.ShowGrid, true, current_view.GridLabelFont};
        if (!m_resources->GetPreparedSceneFrame(runtime.Id, &runtime_initial) || !m_resources->GetPreparedSceneFrame(return_id, &return_initial) || !ZEngine::Rendering::Scenes::MatchesPreparedView(runtime_initial.View, current.Camera, current.Width, current.Height, current.ResizeSequence) || !ZEngine::Rendering::Scenes::MatchesPreparedPresentation(return_initial.View, current))
        {
            return false;
        }
        const auto request = m_request;
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.EnterGuardedCommit");
            ZEngine::ECS::ScenePublication::Transition transition = {};
            if (!m_engine->ScenePublication.TryBegin(m_publication_generation, &transition) || !m_coordinator.BeginEnterCommit(request, m_coordinator.Generation()))
            {
                return false;
            }
            m_engine->Scene             = &m_candidate->World();
            m_engine->ActorManager      = &m_candidate->Actors();
            m_engine->WorldCommands     = &m_candidate->Commands();
            m_engine->WorldTick         = &m_candidate->Tick();
            m_engine->RuntimeServices   = &services;
            m_application->CurrentScene = &m_candidate->Render();
            transition.Publish();
            runtime_frame.Publish();
            const bool committed = m_coordinator.FinishEnterCommit(request);
            ZENGINE_VALIDATE_ASSERT(committed, "Prepared Play publication lost its transition")
        }
        const bool cleaned      = m_coordinator.FinishCleanup(request);
        const bool acknowledged = m_coordinator.Acknowledge(request);
        ZENGINE_VALIDATE_ASSERT(cleaned && acknowledged, "Published Play preparation lost its cleanup record")
        m_request = {};
        return true;
    }

    bool EditorPlayPreparation::CommitReturn(RuntimeWorldServices& services, ZEngine::Applications::AppRenderPipeline::PreparedFrameState& return_frame, ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId return_id, const ZEngine::Applications::RenderFrameState& current_view)
    {
        const auto mode = m_coordinator.CurrentMode();
        if ((mode != EditorPlayCoordinator::Mode::Play && mode != EditorPlayCoordinator::Mode::Paused && mode != EditorPlayCoordinator::Mode::ReturnError) || !RetainedOwnerIntact() || !m_candidate || !m_application || !m_original_pipeline || !m_resources || !m_actors || m_actors->BoundScene() != m_world || !m_commands || !m_commands->IsEmpty() || m_commands->Failed() || !m_tick || m_application->CurrentScene != &m_candidate->Render() || m_engine->ScenePublication.Generation() != m_publication_generation + 1 ||
            !services.QuiescentForStop(*m_engine, m_candidate->Instance()))
        {
            return false;
        }
        RenderResourceManager::SceneResourcePreparationResult         runtime            = {};
        RenderResourceManager::SceneResourcePreparationResult         returning          = {};
        RenderResourceManager::SceneEnvironmentPreparation            return_environment = {};
        ZEngine::Rendering::Scenes::SceneSubmissionProgress::Snapshot submitted          = {};
        if (!m_candidate->PollRenderResources(&runtime) || runtime.State != RenderResourceManager::SceneResourcePreparationState::ResourcesRetained || runtime.Environment != RenderResourceManager::SceneEnvironmentPreparationState::Activated || !runtime.FrameRecorded || !m_original_pipeline->SceneSubmissions().TryRead(&submitted) || submitted.Generation != m_publication_generation + 1 || !submitted.Count || !m_resources->PollSceneResourcePreparation(return_id, &returning) || returning.ExpectedGeneration != m_publication_generation + 1 ||
            returning.State != RenderResourceManager::SceneResourcePreparationState::ResourcesRetained || returning.Environment != RenderResourceManager::SceneEnvironmentPreparationState::Ready || !m_resources->GetSceneEnvironmentPreparation(return_id, &return_environment) || return_environment.Cancelled || return_environment.Input.SharedSource != runtime.Id || !return_frame.Matches(*m_original_pipeline, m_owner, m_publication_generation + 2, return_id))
        {
            return false;
        }
        ZEngine::Rendering::Scenes::PreparedSceneFrame     return_initial = {};
        const ZEngine::Rendering::Scenes::SceneInitialView current        = {current_view.Camera, current_view.RenderTargetW, current_view.RenderTargetH, current_view.ResizeSequence, current_view.ShowGrid, true, current_view.GridLabelFont};
        if (!m_resources->GetPreparedSceneFrame(return_id, &return_initial) || !ZEngine::Rendering::Scenes::MatchesPreparedPresentation(return_initial.View, current))
        {
            return false;
        }
        SceneRequestId request = {};
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.StopGuardedCommit");
            ZEngine::ECS::ScenePublication::Transition transition = {};
            if (!m_engine->ScenePublication.TryBegin(m_publication_generation + 1, &transition) || !m_coordinator.BeginStop(&request))
            {
                return false;
            }
            if (!m_coordinator.BeginStopCommit(request, m_coordinator.Generation()))
            {
                (void) m_coordinator.FailStop(request, SceneLoadStage::Publication, SceneLoadError::Invalidated);
                (void) m_coordinator.FinishCleanup(request);
                (void) m_coordinator.Acknowledge(request);
                return false;
            }
            m_engine->Scene             = m_world;
            m_engine->ActorManager      = m_actors;
            m_engine->WorldCommands     = m_commands;
            m_engine->WorldTick         = m_tick;
            m_engine->RuntimeServices   = nullptr;
            m_application->CurrentScene = m_owner;
            transition.Publish();
            return_frame.Publish();
            const bool resumed   = m_session->ResumeAuthoring();
            const bool committed = m_coordinator.FinishStopCommit(request);
            ZENGINE_VALIDATE_ASSERT(resumed && committed, "Prepared authoring return lost its retained session")
        }
        const bool released = services.Release();
        ZENGINE_VALIDATE_ASSERT(released, "Returned Play world lost its service ownership")
        m_session = nullptr;
        m_request = request;
        // The candidate and its CPU asset leases stay alive until the resource
        // manager confirms that delayed render readers and GPU work are gone.
        (void) m_candidate->BeginRenderRetirement();
        return true;
    }

    bool EditorPlayPreparation::RetireReturnedCandidate()
    {
        if (m_owner_thread != std::this_thread::get_id() || m_session || !m_candidate || !m_request || m_coordinator.CurrentMode() != EditorPlayCoordinator::Mode::Edit)
        {
            return false;
        }
        SceneLoadResult result = {};
        if (!m_coordinator.Poll(m_request, &result) || result.Outcome != SceneLoadOutcome::Committed || !result.CleanupPending || !m_candidate->BeginRenderRetirement() || !m_candidate->FinishRenderRetirement())
        {
            return false;
        }
        m_candidate.reset();
        const bool cleaned      = m_coordinator.FinishCleanup(m_request);
        const bool acknowledged = m_coordinator.Acknowledge(m_request);
        ZENGINE_VALIDATE_ASSERT(cleaned && acknowledged, "Retired Play world lost its cleanup record")
        m_request = {};
        return cleaned && acknowledged;
    }

    bool EditorPlayPreparation::DetachRuntimeAfterReadersJoined(RuntimeWorldServices& services)
    {
        if (m_owner_thread != std::this_thread::get_id() || !m_candidate || !m_engine || !m_application || m_engine->SimulationInProgress || !m_engine->ScenePublication.Idle() || m_engine->Scene != &m_candidate->World() || m_engine->ActorManager != &m_candidate->Actors() || m_engine->WorldCommands != &m_candidate->Commands() || m_engine->WorldTick != &m_candidate->Tick() || m_engine->RuntimeServices != &services || m_application->CurrentScene != &m_candidate->Render())
        {
            return false;
        }
        // Shutdown has joined every reader; no new simulation or frames can
        // observe these bindings while the remaining owners are dismantled.
        m_engine->Scene             = m_world;
        m_engine->ActorManager      = m_actors;
        m_engine->WorldCommands     = m_commands;
        m_engine->WorldTick         = m_tick;
        m_engine->RuntimeServices   = nullptr;
        m_application->CurrentScene = m_owner;
        return services.Release();
    }

    bool EditorPlayPreparation::PauseRuntime()
    {
        return m_session && m_session->OnOwnerThread() && m_engine && !m_engine->SimulationInProgress && m_coordinator.Pause();
    }

    bool EditorPlayPreparation::ResumeRuntime()
    {
        return m_session && m_session->OnOwnerThread() && m_engine && !m_engine->SimulationInProgress && m_coordinator.Resume();
    }

    bool EditorPlayPreparation::BeginRuntimeStep()
    {
        return m_session && m_session->OnOwnerThread() && m_engine && !m_engine->SimulationInProgress && m_coordinator.BeginStep();
    }

    bool EditorPlayPreparation::FinishRuntimeStep()
    {
        return m_session && m_session->OnOwnerThread() && m_engine && m_coordinator.FinishStep();
    }

    bool EditorPlayPreparation::RecordReturnFailure()
    {
        if (!m_session || !m_session->OnOwnerThread() || !m_engine || m_engine->SimulationInProgress)
        {
            return false;
        }
        if (m_coordinator.CurrentMode() == EditorPlayCoordinator::Mode::ReturnError)
        {
            return true;
        }
        SceneRequestId request = {};
        if (!m_coordinator.BeginStop(&request) || !m_coordinator.FailStop(request, SceneLoadStage::Preparation, SceneLoadError::Resources))
        {
            return false;
        }
        const bool cleaned      = m_coordinator.FinishCleanup(request);
        const bool acknowledged = m_coordinator.Acknowledge(request);
        return cleaned && acknowledged;
    }

    bool EditorPlayPreparation::TakeSnapshot(SceneRequestId request, std::unique_ptr<SceneInstance>* output)
    {
        if (!output || *output || request != m_request || !m_session || !m_coordinator.CanPrepareEnter(request) || !OwnerIntact() || !m_snapshot || m_external_pending)
        {
            return false;
        }
        m_external_snapshot = m_snapshot.get();
        *output             = std::move(m_snapshot);
        m_external_pending  = true;
        return true;
    }

    bool EditorPlayPreparation::ReturnSnapshot(SceneRequestId request, std::unique_ptr<SceneInstance>& snapshot)
    {
        if (request != m_request || !m_session || !m_coordinator.CanPrepareEnter(request) || !OwnerIntact() || !m_external_pending || !snapshot || snapshot.get() != m_external_snapshot || m_snapshot || m_candidate)
        {
            return false;
        }
        m_snapshot          = std::move(snapshot);
        m_external_snapshot = nullptr;
        m_external_pending  = false;
        return true;
    }

    bool EditorPlayPreparation::TakeCandidate(SceneRequestId request, ZEngine::Helpers::Scope<EditorSceneCandidate>* output)
    {
        if (!output || *output || request != m_request || !m_session || !m_coordinator.CanPrepareEnter(request) || !OwnerIntact() || !m_candidate || m_external_pending)
        {
            return false;
        }
        m_external_candidate = m_candidate.get();
        *output              = std::move(m_candidate);
        m_external_pending   = true;
        return true;
    }

    bool EditorPlayPreparation::BeginExternalFrameCapture(SceneRequestId request, EditorSceneCandidate& candidate, ZEngine::Applications::AppRenderPipeline& pipeline, ZEngine::Managers::AssetManager& assets, uint64_t* ticket, SceneDiagnostics* diagnostics)
    {
        return BeginExternalFrameCaptureImpl(request, candidate, pipeline, ticket, &assets, diagnostics);
    }

    bool EditorPlayPreparation::BeginExternalFrameCaptureForHost(SceneRequestId request, EditorSceneCandidate& candidate, ZEngine::Applications::AppRenderPipeline& pipeline, uint64_t* ticket)
    {
        return BeginExternalFrameCaptureImpl(request, candidate, pipeline, ticket, nullptr, nullptr);
    }

    bool EditorPlayPreparation::BeginExternalFrameCaptureImpl(SceneRequestId request, EditorSceneCandidate& candidate, ZEngine::Applications::AppRenderPipeline& pipeline, uint64_t* ticket, ZEngine::Managers::AssetManager* assets, SceneDiagnostics* diagnostics)
    {
        if (!ticket || *ticket || m_capture_ticket || request != m_request || !m_session || !m_coordinator.CanPrepareEnter(request) || !OwnerIntact() || !m_external_pending || m_external_candidate != &candidate || !m_engine->App || !m_engine->RenderResourceManager || m_engine->App->RenderPipeline != &pipeline || !candidate.HasRetainedMaterialBindings() || !candidate.HasRetainedMeshVersions() || !candidate.ResourceInstancesCollected())
        {
            return false;
        }
        if (assets && !ValidateRetainedPlayCandidate(candidate, *assets, diagnostics))
        {
            return false;
        }
        const auto target   = candidate.InitialRenderResources();
        uint64_t   admitted = 0;
        if (!target || !pipeline.BeginAuthoringMaterialCapture(*m_engine->RenderResourceManager, target, m_publication_generation, candidate.RetainedMaterialBindings(), &admitted))
        {
            return false;
        }
        m_capture_pipeline = &pipeline;
        m_capture_ticket   = admitted;
        *ticket            = admitted;
        return true;
    }

    bool EditorPlayPreparation::TagAuthoringFrame(ZEngine::Applications::RenderFrameState& frame) const
    {
        frame.AuthoringMaterialCapture = 0;
        CaptureOutcome outcome         = {};
        if (!m_capture_pipeline || !m_capture_ticket || !m_session || !m_coordinator.CanPrepareEnter(m_request) || !OwnerIntact() || frame.SceneGeneration != m_publication_generation || !m_capture_pipeline->PollAuthoringMaterialCapture(m_capture_ticket, &outcome) || outcome != CaptureOutcome::Pending)
        {
            return false;
        }
        frame.AuthoringMaterialCapture = m_capture_ticket;
        return true;
    }

    bool EditorPlayPreparation::PollExternalFrameCapture(ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome* out) const noexcept
    {
        return m_capture_pipeline && m_capture_ticket && m_capture_pipeline->PollAuthoringMaterialCapture(m_capture_ticket, out);
    }

    bool EditorPlayPreparation::ReturnCandidate(SceneRequestId request, ZEngine::Helpers::Scope<EditorSceneCandidate>& candidate)
    {
        if (request != m_request || !m_session || !m_coordinator.CanPrepareEnter(request) || !OwnerIntact() || !m_external_pending || !candidate || (candidate.get() != m_external_candidate && &candidate->Instance() != m_external_snapshot) || m_candidate || m_snapshot)
        {
            return false;
        }
        if (m_capture_ticket)
        {
            ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome outcome = {};
            if (!PollExternalFrameCapture(&outcome) || outcome != ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome::Captured || !m_capture_pipeline->AcknowledgeAuthoringMaterialCapture(m_capture_ticket))
            {
                return false;
            }
            m_capture_pipeline = nullptr;
            m_capture_ticket   = 0;
        }
        m_candidate          = std::move(candidate);
        m_external_candidate = nullptr;
        m_external_snapshot  = nullptr;
        m_external_pending   = false;
        return true;
    }

    bool EditorPlayPreparation::FinishExternalCleanup(SceneRequestId request)
    {
        if (!m_external_pending || request != m_request)
        {
            return false;
        }
        SceneLoadResult result = {};
        if (!m_coordinator.Poll(request, &result) || result.Outcome == SceneLoadOutcome::Pending || !result.CleanupPending)
        {
            return false;
        }
        if (m_capture_ticket)
        {
            ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome outcome = {};
            if (!PollExternalFrameCapture(&outcome) || outcome == ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome::Pending || !m_capture_pipeline->AcknowledgeAuthoringMaterialCapture(m_capture_ticket))
            {
                return false;
            }
            m_capture_pipeline = nullptr;
            m_capture_ticket   = 0;
        }
        if (!m_coordinator.FinishCleanup(request))
        {
            return false;
        }
        m_external_candidate = nullptr;
        m_external_snapshot  = nullptr;
        m_external_pending   = false;
        return true;
    }

    bool EditorPlayPreparation::Cancel()
    {
        if (!m_session || !m_session->OnOwnerThread() || !m_coordinator.CanPrepareEnter(m_request))
        {
            return false;
        }
        if (m_capture_ticket)
        {
            (void) m_capture_pipeline->CancelAuthoringMaterialCapture(m_capture_ticket);
        }
        m_reserved_storage = {};
        m_candidate.reset();
        m_snapshot.reset();
        const bool restored = RestoreAuthoring();
        const auto result   = m_coordinator.CancelEnter(m_request, restored);
        if (!m_external_pending)
        {
            (void) m_coordinator.FinishCleanup(m_request);
        }
        return result == SceneCancelResult::Cancelled && restored;
    }

    bool EditorPlayPreparation::RetryRecovery()
    {
        if (!m_session || m_external_pending || m_coordinator.CurrentMode() != EditorPlayCoordinator::Mode::EnterError || !OwnerIntact() || !m_session->ResumeAuthoring())
        {
            return false;
        }
        if (!m_coordinator.CompleteEnterRecovery())
        {
            return false;
        }
        m_session = nullptr;
        return true;
    }

    bool EditorPlayPreparation::AbandonAfterReadersJoined()
    {
        if (m_external_pending || m_capture_ticket)
        {
            return false;
        }
        m_candidate.reset();
        m_snapshot.reset();
        m_reserved_storage  = {};
        m_session           = nullptr;
        m_owner             = nullptr;
        m_engine            = nullptr;
        m_world             = nullptr;
        m_actors            = nullptr;
        m_commands          = nullptr;
        m_tick              = nullptr;
        m_engine_schemas    = nullptr;
        m_application       = nullptr;
        m_original_pipeline = nullptr;
        m_resources         = nullptr;
        m_device            = nullptr;
        m_pipeline_device   = nullptr;
        return true;
    }

    bool EditorPlayPreparation::Poll(SceneRequestId request, SceneLoadResult* out) const noexcept
    {
        return m_coordinator.Poll(request, out);
    }

    bool EditorPlayPreparation::Acknowledge(SceneRequestId request) noexcept
    {
        return m_coordinator.Acknowledge(request);
    }

    EditorPlayCoordinator::Mode EditorPlayPreparation::Mode() const noexcept
    {
        return m_coordinator.CurrentMode();
    }

    const SceneInstance* EditorPlayPreparation::Snapshot() const noexcept
    {
        return m_snapshot.get();
    }

    const EditorSceneCandidate* EditorPlayPreparation::Candidate() const noexcept
    {
        return m_candidate.get();
    }
} // namespace Tetragrama
