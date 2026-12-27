#include <Tetragrama/EditorPlayAssets.h>
#include <Tetragrama/EditorPlayCaptureHost.h>
#include <Tetragrama/EditorScene.h>
#include <Tetragrama/EditorSession.h>
#include <Tetragrama/Thumbnails/ThumbnailService.h>
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/Applications/GameApplication.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/Profiling/Profiling.h>
#include <ZEngine/Profiling/ThreadCpuTime.h>
#include <algorithm>
#include <chrono>
#include <limits>
#include <mutex>
#include <utility>

using ZEngine::ECS::SceneComponentSchemaRegistry;
using ZEngine::ECS::SceneDiagnosticCode;
using ZEngine::ECS::SceneDiagnosticError;
using ZEngine::ECS::SceneDiagnostics;
using ZEngine::ECS::SceneRequestId;
using ZEngine::ECS::SystemFn;
using CaptureOutcome = ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome;
using RefreshState   = ZEngine::Applications::AppRenderPipeline::ReturnViewRefreshState;

namespace Tetragrama
{
    void EditorPlayCaptureHost::InspectCpuOverlap(const ZEngine::EngineContext& engine, const EditorScene& authoring, const ZEngine::Managers::AssetManager& assets, const EditorSceneCandidate* candidate, EditorPlayAdmissionReport& result)
    {
        if (!engine.App || !engine.App->Memory || !engine.Scene)
        {
            return;
        }
        const auto*                                               manager    = engine.App->Memory;
        ZEngine::Core::Memory::MemoryManager::ReservationSnapshot memory     = {};
        ZEngine::Core::Memory::MemoryManager::ReservationSnapshot configured = {};
        if (!manager->GetReservationSnapshot(&memory) || !manager->GetConfiguredReservationSnapshot(&configured))
        {
            return;
        }
        result.CpuArenaReservedBytes      = memory.ReservedBytes;
        result.CpuArenaTrackingBytes      = memory.TrackingBytes;
        result.CpuConfiguredBytes         = manager->Budget.TotalCapacity();
        result.CpuConfiguredReservedBytes = configured.ReservedBytes;
        result.CpuConfiguredTrackingBytes = configured.TrackingBytes;
        result.CpuLimitBytes              = manager->ReservationCeiling();
        // Fixed-size independently mapped owners have no heap metadata.
        const auto page_size              = manager->NativePageSize();
        const auto instance_bytes         = ZEngine::Core::Memory::NativePageFootprint(sizeof(ZEngine::ECS::SceneInstance), page_size);
        const auto candidate_bytes        = ZEngine::Core::Memory::NativePageFootprint(sizeof(EditorSceneCandidate), page_size);
        const auto capture_bytes          = ZEngine::Core::Memory::NativePageFootprint(sizeof(ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture), page_size);
        const bool owners_bounded         = alignof(ZEngine::ECS::SceneInstance) <= page_size && alignof(EditorSceneCandidate) <= page_size && alignof(ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture) <= page_size && instance_bytes && candidate_bytes && capture_bytes && instance_bytes <= SIZE_MAX - candidate_bytes && static_cast<uint64_t>(instance_bytes + candidate_bytes) <= (UINT64_MAX - static_cast<uint64_t>(capture_bytes)) / 2;
        if (owners_bounded)
        {
            result.CpuOwnerOverheadBytes = static_cast<uint64_t>(instance_bytes + candidate_bytes) * 2 + capture_bytes;
        }
        size_t     preview_reserved = 0;
        size_t     preview_tracking = 0;
        const bool preview_bounded  = ZEngine::Core::Memory::ArenaAllocator::CalculateRootReservation(Thumbnails::ThumbnailService::MaterialScratchBytes, manager->NativePageSize(), &preview_reserved, &preview_tracking) && preview_reserved <= SIZE_MAX - preview_tracking && static_cast<uint64_t>(preview_reserved + preview_tracking) <= UINT64_MAX / Thumbnails::ThumbnailService::MaxAssetLoads;
        if (preview_bounded)
        {
            result.CpuPreviewScratchBytes = static_cast<uint64_t>(preview_reserved + preview_tracking) * Thumbnails::ThumbnailService::MaxAssetLoads;
        }
        result.CpuOwnersBounded = owners_bounded && preview_bounded && result.CpuConfiguredBytes && memory.UsableBytes <= result.CpuConfiguredBytes && manager->OwnsArena(engine.Scene->GetArena()) && (!candidate || manager->OwnsArena(candidate->Instance().Arena())) && manager->OwnsArena(authoring.LocalArena) && manager->OwnsArena(assets.Arena) && manager->OwnsArena(&engine.ImportPipelineArena) && manager->OwnsArena(&engine.VulkanDeviceArena);
        const auto cpu_base     = std::max(result.CpuConfiguredReservedBytes, result.CpuArenaReservedBytes);
        const auto tracking     = std::max(result.CpuConfiguredTrackingBytes, result.CpuArenaTrackingBytes);
        result.CpuOwnersBounded = result.CpuOwnersBounded && result.CpuLimitBytes && cpu_base <= result.CpuLimitBytes && tracking <= result.CpuLimitBytes - cpu_base && result.CpuPreviewScratchBytes <= result.CpuLimitBytes - cpu_base - tracking && result.CpuOwnerOverheadBytes <= result.CpuLimitBytes - cpu_base - tracking - result.CpuPreviewScratchBytes;
    }

    bool EditorPlayCaptureHost::Begin(EditorSession& session, EditorScene& owner, ZEngine::EngineContext& engine, const SceneComponentSchemaRegistry& schemas, size_t working_bytes, const ZEngine::Managers::AssetCacheLease* first, const ZEngine::Managers::AssetCacheLease* second, ZEngine::Managers::AssetManager& assets, SceneDiagnostics* diagnostics)
    {
        if (m_state != State::Idle || engine.RuntimeServices || !engine.App || !engine.App->RenderPipeline || !engine.RenderResourceManager)
        {
            return false;
        }
        if (engine.SceneSchemas != &schemas || !schemas.Frozen())
        {
            SceneDiagnosticError(diagnostics, "Play snapshot codecs must be frozen for worker use.", SceneDiagnosticCode::UnsupportedCapability);
            return false;
        }
        ZEngine::Importers::ImportCoordinator::DispatchPause import_pause = {};
        if (engine.ImportCoordinator && !engine.ImportCoordinator->TryPauseDispatch(&import_pause))
        {
            SceneDiagnosticError(diagnostics, "Play preparation requires active imports to finish before authoring is suspended.", SceneDiagnosticCode::InvalidData);
            return false;
        }
        ZEngine::Core::VFS::VFSWatchDeferral watch_deferral = {};
        if (!watch_deferral.TryAcquire(engine.VFS))
        {
            SceneDiagnosticError(diagnostics, engine.VFS && engine.VFS->WatchRecoveryRequired() ? PLAY_WATCH_LOSS_MESSAGE : "Play preparation requires watcher changes and project scans to be quiescent.", SceneDiagnosticCode::InvalidData);
            return false;
        }
        SceneRequestId request = {};
        if (!m_preparation.Begin(session, owner, engine, schemas, working_bytes, &request, diagnostics, true))
        {
            if (request && m_preparation.Mode() == EditorPlayCoordinator::Mode::EnterError)
            {
                m_request        = request;
                m_engine         = &engine;
                m_session        = &session;
                m_authoring      = &owner;
                m_assets         = &assets;
                m_pipeline       = engine.App->RenderPipeline;
                m_import_pause   = std::move(import_pause);
                m_watch_deferral = std::move(watch_deferral);
                m_state          = State::Recovery;
            }
            else
            {
                m_source_load_pause.Reset();
                if (request)
                {
                    (void) m_preparation.Acknowledge(request);
                }
            }
            return false;
        }
        m_request               = request;
        m_engine                = &engine;
        m_session               = &session;
        m_authoring             = &owner;
        m_assets                = &assets;
        m_pipeline              = engine.App->RenderPipeline;
        m_import_pause          = std::move(import_pause);
        m_watch_deferral        = std::move(watch_deferral);
        m_generation            = engine.ScenePublication.Generation();
        m_capabilities          = {};
        m_capabilities_ready    = false;
        m_validated_candidate   = nullptr;
        m_cpu_work.Stage        = CpuStage::Snapshot;
        m_cpu_work.Storage      = std::move(m_preparation.m_reserved_storage);
        m_cpu_work.Source       = m_preparation.m_world;
        m_cpu_work.Schemas      = &schemas;
        m_cpu_work.Settings     = m_preparation.m_settings;
        m_cpu_work.SourcePath   = m_preparation.m_source;
        m_cpu_work.Assets       = &assets;
        m_cpu_work.First        = first;
        m_cpu_work.Second       = second;
        m_cpu_work.WorkingBytes = working_bytes;
        m_cpu_work.Diagnostics.Clear();
        m_cpu_work.Ready.value.store(false, std::memory_order_relaxed);
        m_cpu_work.Cancelled.value.store(false, std::memory_order_relaxed);
        m_cpu_work.Submitted             = false;
        m_cpu_work.Succeeded             = false;
        m_preparation.m_external_pending = true;
        m_state                          = State::PreparingResources;
        return true;
    }

    void EditorPlayCaptureHost::RunCpuWork(void* context)
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Worker.Preparation");
#if ZENGINE_PROFILING
        const auto wall_begin = std::chrono::steady_clock::now();
        const auto cpu_begin  = ZEngine::Profiling::ReadThreadCpuTime();
#endif
        auto& work = *static_cast<CpuWork*>(context);
        if (!work.Cancelled.value.load(std::memory_order_acquire))
        {
            if (work.Stage == CpuStage::Snapshot)
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Worker.Snapshot");
                work.Succeeded = ZEngine::ECS::SceneInstance::Create(std::move(work.Storage), &work.Snapshot, &work.Diagnostics) && work.Snapshot->CaptureAuthoring(*work.Source, work.Settings, *work.Schemas, work.WorkingBytes, &work.Diagnostics);
                if (work.Succeeded && !work.Cancelled.value.load(std::memory_order_acquire))
                {
                    work.Capabilities = InspectPlaySceneCapabilities(*work.Source);
                    auto& lease       = work.Snapshot->SourceAssets();
                    work.Succeeded    = lease.Initialize(work.Snapshot->Arena()) && lease.MergeExact(work.First, work.Second);
                    if (!work.Succeeded)
                    {
                        SceneDiagnosticError(&work.Diagnostics, "The Play snapshot could not retain the authoring asset versions.", SceneDiagnosticCode::AllocationFailed);
                    }
                }
            }
            else if (work.Stage == CpuStage::Candidate)
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Worker.Candidate");
                work.Succeeded = PrepareRetainedPlayCandidate(work.Snapshot, work.SourcePath, *work.Assets, &work.Candidate, &work.Diagnostics);
            }
            else if (work.Stage == CpuStage::Validate)
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Worker.Validate");
                work.Succeeded = ValidateFrozenPlayCandidate(*work.ValidationCandidate, *work.Assets, *work.Freeze, work.Cancelled.value, &work.Diagnostics);
            }
        }
#if ZENGINE_PROFILING
        const auto cpu_end = ZEngine::Profiling::ReadThreadCpuTime();
        const auto wall_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - wall_begin).count());
        if (wall_ns >= 1'000'000)
        {
            const auto execution = ZEngine::Profiling::ThreadExecutionTimes::Between(cpu_begin, cpu_end, wall_ns);
            if (execution.Valid)
            {
                ZENGINE_PROFILE_VALUE("SceneLoad.Play.Worker.WallMs", wall_ns / 1'000'000.0);
                ZENGINE_PROFILE_VALUE("SceneLoad.Play.Worker.CpuMs", execution.CpuNanoseconds / 1'000'000.0);
                ZENGINE_PROFILE_VALUE("SceneLoad.Play.Worker.NonCpuMs", execution.NonCpuNanoseconds / 1'000'000.0);
            }
            else
            {
                ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Worker.CpuClockUnavailable");
            }
        }
#endif
        work.Ready.value.store(true, std::memory_order_release);
    }

    void EditorPlayCaptureHost::ResetCpuWork()
    {
        m_cpu_work.Snapshot.reset();
        m_cpu_work.Candidate.reset();
        m_cpu_work.Storage             = {};
        m_cpu_work.Stage               = CpuStage::None;
        m_cpu_work.Source              = nullptr;
        m_cpu_work.Schemas             = nullptr;
        m_cpu_work.Assets              = nullptr;
        m_cpu_work.ValidationCandidate = nullptr;
        m_cpu_work.Freeze              = nullptr;
        m_cpu_work.First               = nullptr;
        m_cpu_work.Second              = nullptr;
        m_cpu_work.Submitted           = false;
    }

    void EditorPlayCaptureHost::PumpCpuWork(SceneDiagnostics* diagnostics)
    {
        if (m_cpu_work.Stage == CpuStage::None || !m_session || !m_session->OnOwnerThread() || !m_engine || !m_authoring || !m_assets)
        {
            return;
        }
        if (m_cpu_work.Stage == CpuStage::Snapshot && !m_cpu_work.Submitted)
        {
            if (!m_source_load_pause && !m_assets->TryPauseSourceLoads(&m_source_load_pause))
            {
                return;
            }
            if (!m_source_load_pause.Drained())
            {
                return;
            }
            EditorPlayAdmissionReport budget = {};
            InspectCpuOverlap(*m_engine, *m_authoring, *m_assets, nullptr, budget);
            if (!budget.CpuOwnersBounded)
            {
                SceneDiagnosticError(diagnostics, "The retained-world CPU reservation is unavailable or exceeds its configured budget.", SceneDiagnosticCode::AllocationFailed);
                Fail();
                return;
            }
        }
        if (!m_cpu_work.Submitted)
        {
            auto* pool = ZEngine::Helpers::ThreadPoolHelper::Pool.get();
            if (!pool)
            {
                SceneDiagnosticError(diagnostics, "The Play preparation worker pool is unavailable.", SceneDiagnosticCode::InvalidData);
                Fail();
                return;
            }
            for (uint32_t i = 0; i < pool->WorkerCount; ++i)
            {
                if (pool->SubmitToWorker(i, &m_cpu_work, &EditorPlayCaptureHost::RunCpuWork))
                {
                    m_cpu_work.Submitted = true;
                    break;
                }
            }
            return;
        }
        if (!m_cpu_work.Ready.value.load(std::memory_order_acquire))
        {
            return;
        }
        if (!m_cpu_work.Succeeded || !m_preparation.AuthoringIntact())
        {
            if (diagnostics && m_cpu_work.Diagnostics.Count)
            {
                *diagnostics = m_cpu_work.Diagnostics;
            }
            else
            {
                SceneDiagnosticError(diagnostics, "Play CPU preparation failed or its authoring owner changed.", SceneDiagnosticCode::InvalidData);
            }
            Fail();
            return;
        }
        if (m_cpu_work.Stage == CpuStage::Validate)
        {
            m_validated_candidate = m_cpu_work.ValidationCandidate;
            ResetCpuWork();
            return;
        }
        if (m_cpu_work.Stage == CpuStage::Snapshot)
        {
            m_capabilities                   = m_cpu_work.Capabilities;
            m_capabilities_ready             = true;
            m_preparation.m_external_pending = false;
            m_preparation.m_snapshot         = std::move(m_cpu_work.Snapshot);
            if (!m_preparation.TakeSnapshot(m_request, &m_cpu_work.Snapshot))
            {
                Fail();
                return;
            }
            m_cpu_work.Stage = CpuStage::Candidate;
            m_cpu_work.Diagnostics.Clear();
            m_cpu_work.Ready.value.store(false, std::memory_order_relaxed);
            m_cpu_work.Cancelled.value.store(false, std::memory_order_relaxed);
            m_cpu_work.Submitted = false;
            m_cpu_work.Succeeded = false;
            return;
        }
        if (!m_preparation.ReturnCandidate(m_request, m_cpu_work.Candidate) || !m_preparation.TakeCandidate(m_request, &m_candidate))
        {
            SceneDiagnosticError(diagnostics, "The prepared Play candidate lost its original owner.", SceneDiagnosticCode::InvalidData);
            Fail();
            return;
        }
        ResetCpuWork();
    }

    void EditorPlayCaptureHost::Pump(const ZEngine::Rendering::Scenes::SceneInitialView& view, SceneDiagnostics* diagnostics, const ZEngine::Applications::RenderFrameState* current_view)
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.Pump");
        if (m_state == State::Returning)
        {
            (void) AdvanceReturn(current_view, diagnostics);
            return;
        }
        if (m_state == State::Retiring)
        {
            PumpRetirement();
            return;
        }
        if (m_state == State::Cancelling && m_cpu_work.Stage != CpuStage::None)
        {
            FinishCancellation();
            return;
        }
        if (m_state == State::PreparingResources || m_state == State::Capturing || m_state == State::WaitingResources || m_state == State::Ready)
        {
            if (!m_session || !m_session->OnOwnerThread())
            {
                return;
            }
            if (ExternalChangesPending())
            {
                SceneDiagnosticError(diagnostics, m_watch_deferral.Overflowed() ? PLAY_WATCH_LOSS_MESSAGE : "External project changes arrived during Play preparation; the retained authoring snapshot must be prepared again.", SceneDiagnosticCode::InvalidData);
                Fail();
                return;
            }
            if (!m_preparation.AuthoringIntact())
            {
                SceneDiagnosticError(diagnostics, "The retained authoring owner changed during Play preparation.", SceneDiagnosticCode::InvalidData);
                Fail();
                return;
            }
        }
        if (m_state == State::PreparingResources)
        {
            if (m_cpu_work.Stage != CpuStage::None)
            {
                PumpCpuWork(diagnostics);
                return;
            }
            if (!view.Captured || !view.Width || !view.Height)
            {
                return;
            }
            bool terminal              = false;
            auto runtime_view          = view;
            runtime_view.ShowGrid      = false;
            runtime_view.GridLabelFont = {};
            if (!m_candidate->PrepareRenderResources(*m_engine->RenderResourceManager, m_request, m_generation, runtime_view, nullptr, &terminal))
            {
                if (terminal)
                {
                    Fail();
                }
                return;
            }
            if (!m_candidate->ResourceInstancesCollected())
            {
                return;
            }
            if (!m_preparation.BeginExternalFrameCaptureForHost(m_request, *m_candidate, *m_pipeline, &m_capture_ticket))
            {
                Fail();
                return;
            }
            m_state = State::Capturing;
        }
        if (m_state == State::Capturing)
        {
            CaptureOutcome outcome = {};
            if (!m_preparation.PollExternalFrameCapture(&outcome))
            {
                Fail();
                return;
            }
            if (outcome == CaptureOutcome::Pending)
            {
                return;
            }
            if (outcome != CaptureOutcome::Captured || !m_preparation.ReturnCandidate(m_request, m_candidate))
            {
                Fail();
                return;
            }
            m_capture_ticket = 0;
            m_state          = State::WaitingResources;
        }
        if (m_state == State::WaitingResources)
        {
            ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationResult result = {};
            if (!m_preparation.Candidate() || !m_preparation.Candidate()->PollRenderResources(&result) || result.State == ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationState::Failed)
            {
                Fail();
                return;
            }
            if (result.State == ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationState::ResourcesRetained && (result.Environment == ZEngine::Rendering::RenderResourceManager::SceneEnvironmentPreparationState::Ready || result.Environment == ZEngine::Rendering::RenderResourceManager::SceneEnvironmentPreparationState::NotRequested))
            {
                m_state = State::Ready;
            }
        }
        if (m_state == State::Ready && m_return_resources.Status() != EditorPlayReturnResources::State::Idle && !m_return_resources.Pump())
        {
            SceneDiagnosticError(diagnostics, "The retained authoring return resources could not be prepared.", SceneDiagnosticCode::InvalidData);
            Fail();
            return;
        }
        if (m_state == State::Cancelling)
        {
            FinishCancellation();
        }
    }

    void EditorPlayCaptureHost::TagAuthoringFrame(ZEngine::Applications::RenderFrameState& frame) const
    {
        frame.AuthoringMaterialCapture = 0;
        if (m_state == State::Capturing)
        {
            (void) m_preparation.TagAuthoringFrame(frame);
        }
        else if (m_state == State::Ready)
        {
            m_return_resources.TagFrame(frame);
        }
    }

    bool EditorPlayCaptureHost::Cancel()
    {
        if (m_state == State::Failed)
        {
            m_failure_after_cleanup = false;
            m_state                 = State::Idle;
            return true;
        }
        if (m_state == State::Idle || m_state == State::Cancelling || m_state == State::Recovery || m_state == State::Playing || m_state == State::Returning || m_state == State::ReturnError || m_state == State::Retiring)
        {
            return false;
        }
        if (m_cpu_work.Stage != CpuStage::None)
        {
            m_cpu_work.Cancelled.value.store(true, std::memory_order_release);
            m_state = State::Cancelling;
            FinishCancellation();
            return true;
        }
        if (m_return_resources.Status() != EditorPlayReturnResources::State::Idle && !m_return_resources.Cancel())
        {
            return false;
        }
        if (m_services_prepared)
        {
            if (!m_services.Release())
            {
                return false;
            }
            m_services_prepared = false;
        }
        m_return_frame.Reset();
        m_runtime_frame.Reset();
        m_return_frame_has_resources = false;
        m_return_resource_slot.Reset();
        const bool restored = m_preparation.Cancel();
        m_state             = restored ? State::Cancelling : State::Recovery;
        if (restored)
        {
            FinishCancellation();
        }
        return restored;
    }

    void EditorPlayCaptureHost::Fail()
    {
        m_failure_after_cleanup = true;
        (void) Cancel();
    }

    bool EditorPlayCaptureHost::RetryRecovery()
    {
        if (m_state != State::Recovery)
        {
            return false;
        }
        if (m_return_resources.Status() != EditorPlayReturnResources::State::Idle)
        {
            if (!m_return_resources.Pump() || m_return_resources.Status() != EditorPlayReturnResources::State::Idle)
            {
                return false;
            }
        }
        if (m_capture_ticket)
        {
            CaptureOutcome outcome = {};
            if (!m_preparation.PollExternalFrameCapture(&outcome) || outcome == CaptureOutcome::Pending)
            {
                return false;
            }
        }
        if (m_candidate)
        {
            m_candidate.reset();
            if (!m_preparation.FinishExternalCleanup(m_request))
            {
                return false;
            }
            m_capture_ticket = 0;
        }
        if (!m_preparation.RetryRecovery())
        {
            return false;
        }
        m_source_freeze.Reset();
        m_source_load_pause.Reset();
        m_import_pause.Reset();
        m_watch_deferral.Reset();
        (void) m_preparation.Acknowledge(m_request);
        m_request               = {};
        m_engine                = nullptr;
        m_session               = nullptr;
        m_authoring             = nullptr;
        m_assets                = nullptr;
        m_pipeline              = nullptr;
        m_failure_after_cleanup = false;
        m_state                 = State::Idle;
        return true;
    }

    void EditorPlayCaptureHost::FinishCancellation()
    {
        if (m_state != State::Cancelling)
        {
            return;
        }
        if (m_cpu_work.Stage != CpuStage::None)
        {
            if (m_cpu_work.Submitted && !m_cpu_work.Ready.value.load(std::memory_order_acquire))
            {
                return;
            }
            const bool validating = m_cpu_work.Stage == CpuStage::Validate;
            ResetCpuWork();
            if (validating)
            {
                m_state = State::Ready;
                if (!Cancel())
                {
                    m_state = State::Recovery;
                }
                return;
            }
            m_preparation.m_external_pending   = false;
            m_preparation.m_external_snapshot  = nullptr;
            m_preparation.m_external_candidate = nullptr;
            const auto mode                    = m_preparation.Mode();
            if (mode == EditorPlayCoordinator::Mode::EnterError || (mode == EditorPlayCoordinator::Mode::Starting && !m_preparation.Cancel()))
            {
                m_state = State::Recovery;
                return;
            }
            if (mode != EditorPlayCoordinator::Mode::Starting && mode != EditorPlayCoordinator::Mode::Edit)
            {
                m_state = State::Recovery;
                return;
            }
        }
        if (m_return_resources.Status() != EditorPlayReturnResources::State::Idle)
        {
            if (!m_return_resources.Pump() || m_return_resources.Status() != EditorPlayReturnResources::State::Idle)
            {
                return;
            }
        }
        if (m_capture_ticket)
        {
            CaptureOutcome outcome = {};
            if (!m_preparation.PollExternalFrameCapture(&outcome) || outcome == CaptureOutcome::Pending)
            {
                return;
            }
        }
        if (m_candidate)
        {
            m_candidate.reset();
            if (!m_preparation.FinishExternalCleanup(m_request))
            {
                m_state = State::Recovery;
                return;
            }
        }
        (void) m_preparation.Acknowledge(m_request);
        m_source_freeze.Reset();
        m_source_load_pause.Reset();
        m_import_pause.Reset();
        m_watch_deferral.Reset();
        m_request             = {};
        m_capture_ticket      = 0;
        m_engine              = nullptr;
        m_session             = nullptr;
        m_authoring           = nullptr;
        m_assets              = nullptr;
        m_pipeline            = nullptr;
        m_validated_candidate = nullptr;
        m_state               = m_failure_after_cleanup ? State::Failed : State::Idle;
    }

    void EditorPlayCaptureHost::ShutdownAfterReadersJoined()
    {
        if (m_cpu_work.Stage == CpuStage::Validate)
        {
            ResetCpuWork();
            if (m_state == State::Cancelling)
            {
                m_state = State::Ready;
            }
        }
        if (m_cpu_work.Stage != CpuStage::None)
        {
            ResetCpuWork();
            m_preparation.m_external_pending   = false;
            m_preparation.m_external_snapshot  = nullptr;
            m_preparation.m_external_candidate = nullptr;
            (void) m_preparation.AbandonAfterReadersJoined();
            m_source_freeze.Reset();
            m_source_load_pause.Reset();
            m_import_pause.Reset();
            m_watch_deferral.Reset();
            m_request   = {};
            m_engine    = nullptr;
            m_session   = nullptr;
            m_authoring = nullptr;
            m_assets    = nullptr;
            m_pipeline  = nullptr;
            m_state     = State::Idle;
            return;
        }
        if (RuntimeActive() || m_state == State::Retiring)
        {
            if (m_pipeline)
            {
                m_pipeline->DrainReturnViewRefreshAfterReadersJoined();
            }
            m_return_resources.ShutdownAfterReadersJoined();
            m_return_frame.Reset();
            m_runtime_frame.Reset();
            m_return_resource_slot.Reset();
            if (RuntimeActive() && !m_preparation.DetachRuntimeAfterReadersJoined(m_services))
            {
                return;
            }
            m_services_prepared = false;
            if (!m_preparation.AbandonAfterReadersJoined())
            {
                return;
            }
            m_source_freeze.Reset();
            m_source_load_pause.Reset();
            m_import_pause.Reset();
            m_watch_deferral.Reset();
            m_request   = {};
            m_engine    = nullptr;
            m_session   = nullptr;
            m_authoring = nullptr;
            m_assets    = nullptr;
            m_pipeline  = nullptr;
            m_state     = State::Idle;
            return;
        }
        m_return_resources.ShutdownAfterReadersJoined();
        if (m_services_prepared)
        {
            if (m_engine && m_engine->RuntimeServices == &m_services)
            {
                m_engine->RuntimeServices = nullptr;
            }
            if (!m_services.Release())
            {
                return;
            }
            m_services_prepared = false;
        }
        m_return_frame.Reset();
        m_runtime_frame.Reset();
        m_return_frame_has_resources = false;
        m_return_resource_slot.Reset();
        if (m_state == State::Failed)
        {
            m_state                 = State::Idle;
            m_failure_after_cleanup = false;
            return;
        }
        if (m_state != State::Idle && m_state != State::Cancelling && m_state != State::Recovery)
        {
            (void) Cancel();
        }
        if (m_pipeline)
        {
            m_pipeline->DrainAuthoringMaterialCaptureAfterReadersJoined();
        }
        if (m_state == State::Cancelling)
        {
            FinishCancellation();
        }
        if (m_state == State::Recovery)
        {
            if (m_candidate)
            {
                m_candidate.reset();
                (void) m_preparation.FinishExternalCleanup(m_request);
            }
            (void) m_preparation.AbandonAfterReadersJoined();
            m_source_freeze.Reset();
            m_source_load_pause.Reset();
            m_import_pause.Reset();
            m_watch_deferral.Reset();
            m_failure_after_cleanup = false;
            m_state                 = State::Idle;
        }
    }

    bool EditorPlayCaptureHost::ReserveReturnFrameSlot(const ZEngine::Applications::RenderFrameState& input)
    {
        const bool resources_ready = m_return_resources.Ready();
        if (m_state != State::Ready || m_watch_deferral.Changed() || (m_return_frame && !resources_ready) || !m_engine || !m_session || !m_session->OnOwnerThread() || !m_authoring || !m_pipeline || !m_assets || !m_engine->App || m_engine->App->CurrentScene != m_authoring || !input.RenderTargetW || !input.RenderTargetH || m_generation > std::numeric_limits<uint64_t>::max() - 2 || !m_preparation.AuthoringIntact())
        {
            return false;
        }
        if (resources_ready)
        {
            ZEngine::Rendering::Scenes::PreparedSceneFrame     initial = {};
            const ZEngine::Rendering::Scenes::SceneInitialView current = {input.Camera, input.RenderTargetW, input.RenderTargetH, input.ResizeSequence, input.ShowGrid, true, input.GridLabelFont};
            if (!m_engine->RenderResourceManager || !m_engine->RenderResourceManager->GetPreparedSceneFrame(m_return_resources.Id(), &initial) || !ZEngine::Rendering::Scenes::MatchesPreparedPresentation(initial.View, current))
            {
                // An earlier reservation must not be admitted with a stale camera or viewport.
                m_return_frame.Reset();
                m_return_frame_has_resources = false;
                return false;
            }
        }
        auto frame                     = input;
        frame.SceneGeneration          = m_generation + 2;
        frame.SceneResources           = resources_ready ? m_return_resources.Id() : ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId{};
        frame.AuthoringMaterialCapture = 0;
        frame.ObjectPick               = {};
        frame.HoverPick                = {};
        frame.SceneCapture             = {};
        frame.Gizmo.Reset();
        const bool captured = m_return_frame ? m_return_frame.Rewrite(frame, m_authoring) : m_pipeline->PrepareFrameState(frame, m_authoring, &m_return_frame);
        if (!captured)
        {
            return false;
        }
        m_return_frame_has_resources = resources_ready;
        return true;
    }

    bool EditorPlayCaptureHost::ReserveReturnResourceSlot()
    {
        if (m_state != State::Ready || m_watch_deferral.Changed() || m_return_resource_slot || m_return_resources.Status() != EditorPlayReturnResources::State::Idle || !m_engine || !m_session || !m_session->OnOwnerThread() || !m_assets || !m_engine->RenderResourceManager || !m_preparation.AuthoringIntact())
        {
            return false;
        }
        return m_engine->RenderResourceManager->TryReserveScenePreparationSlot(&m_return_resource_slot);
    }

    bool EditorPlayCaptureHost::BeginReturnResources(const ZEngine::Rendering::Scenes::SceneInitialView& view)
    {
        return BeginReturnResourcesImpl(view, true);
    }

    bool EditorPlayCaptureHost::BeginReturnResourcesImpl(const ZEngine::Rendering::Scenes::SceneInitialView& view, bool validate_assets)
    {
        if (m_state != State::Ready || m_watch_deferral.Changed() || !m_return_resource_slot || !m_engine || !m_session || !m_session->OnOwnerThread() || !m_authoring || !m_pipeline || !m_assets || !m_engine->RenderResourceManager || !m_preparation.AuthoringIntact() || (validate_assets && !m_preparation.ValidateRetainedCandidate(*m_assets, nullptr)))
        {
            return false;
        }
        const auto* candidate = m_preparation.Candidate();
        return candidate && m_return_resources.Begin(*m_engine->RenderResourceManager, *m_pipeline, *m_authoring, *candidate, m_generation, view, m_return_resource_slot);
    }

    bool EditorPlayCaptureHost::PrepareRuntimeServices(std::span<const SystemFn> systems, uint32_t max_commands)
    {
        if (m_state != State::Ready || m_services_prepared || m_watch_deferral.Changed() || !m_engine || !m_session || !m_session->OnOwnerThread() || !m_assets || !m_preparation.AuthoringIntact())
        {
            return false;
        }
        m_services_prepared = m_preparation.PrepareRuntimeServices(m_services, systems, max_commands);
        return m_services_prepared;
    }

    bool EditorPlayCaptureHost::PrepareRegisteredRuntimeServices()
    {
        return m_engine && m_engine->RuntimeSystems.Sealed() && PrepareRuntimeServices(m_engine->RuntimeSystems.Systems(), m_engine->RuntimeSystems.MaxCommands());
    }

    bool EditorPlayCaptureHost::ReserveRuntimeFrameSlot(const ZEngine::Applications::RenderFrameState& frame)
    {
        return m_state == State::Ready && !m_runtime_frame && !m_watch_deferral.Changed() && m_engine && m_session && m_session->OnOwnerThread() && m_assets && m_preparation.AuthoringIntact() && m_preparation.PrepareRuntimeFrame(frame, &m_runtime_frame);
    }

    EditorPlayCaptureHost::EntryResult EditorPlayCaptureHost::PrepareEntry(const ZEngine::Applications::RenderFrameState& frame, EditorPlayAdmissionReport* report, SceneDiagnostics* diagnostics)
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.PrepareEntry");
        if (!report || !m_session || !m_session->OnOwnerThread())
        {
            return EntryResult::Rejected;
        }
        if (m_state != State::Ready)
        {
            return m_state == State::PreparingResources || m_state == State::Capturing || m_state == State::WaitingResources ? EntryResult::Waiting : EntryResult::Rejected;
        }
        if (!InspectAdmissionImpl(report, diagnostics, &frame, false) || report->Result == EditorPlayAdmissionReport::Outcome::Invalidated || report->Result == EditorPlayAdmissionReport::Outcome::PendingCommands)
        {
            return EntryResult::Rejected;
        }
        if (report->UnsupportedServices & PlayBit(PlayService::ActorRestoration))
        {
            SceneDiagnosticError(diagnostics, "This scene contains gameplay actors; actor restoration is not yet supported in Play.", SceneDiagnosticCode::UnsupportedCapability);
            return EntryResult::Rejected;
        }
        if (report->UnsupportedServices & PlayBit(PlayService::Physics))
        {
            SceneDiagnosticError(diagnostics, "This scene requires physics, which is not yet supported in Play.", SceneDiagnosticCode::UnsupportedCapability);
            return EntryResult::Rejected;
        }
        if (report->UnsupportedServices & PlayBit(PlayService::MaterialOverrides))
        {
            SceneDiagnosticError(diagnostics, PLAY_MATERIAL_OVERRIDE_UNSUPPORTED, SceneDiagnosticCode::UnsupportedCapability);
            return EntryResult::Rejected;
        }
        if (report->UnsupportedServices & PlayBit(PlayService::UnclassifiedComponents))
        {
            SceneDiagnosticError(diagnostics, "This scene contains components without an approved Play service contract.", SceneDiagnosticCode::UnsupportedCapability);
            return EntryResult::Rejected;
        }
        if (report->UnsupportedServices & PlayBit(PlayService::LuaBehavior))
        {
            SceneDiagnosticError(diagnostics, "This scene declares Lua gameplay but no Play behavior backend is installed.", SceneDiagnosticCode::UnsupportedCapability);
            return EntryResult::Rejected;
        }
        if (report->UnsupportedServices & ~PlayBit(PlayService::Gameplay))
        {
            SceneDiagnosticError(diagnostics, "This scene requires an unsupported Play service.", SceneDiagnosticCode::UnsupportedCapability);
            return EntryResult::Rejected;
        }
        if (!m_engine || !m_engine->RuntimeSystems.Sealed())
        {
            SceneDiagnosticError(diagnostics, "Play requires a sealed gameplay system catalog.", SceneDiagnosticCode::UnsupportedCapability);
            return EntryResult::Rejected;
        }
        if (!m_services_prepared && !PrepareRegisteredRuntimeServices())
        {
            SceneDiagnosticError(diagnostics, "The registered runtime services could not be prepared.", SceneDiagnosticCode::UnsupportedCapability);
            return EntryResult::Rejected;
        }
        if (!m_return_frame && !ReserveReturnFrameSlot(frame))
        {
            if (m_return_resources.Ready())
            {
                SceneDiagnosticError(diagnostics, "The editor view changed while Play was being prepared; retry Play.", SceneDiagnosticCode::InvalidData);
                return EntryResult::Rejected;
            }
            return EntryResult::Waiting;
        }
        if (m_return_resources.Status() == EditorPlayReturnResources::State::Idle)
        {
            if (!m_return_resource_slot && !ReserveReturnResourceSlot())
            {
                return EntryResult::Waiting;
            }
            const ZEngine::Rendering::Scenes::SceneInitialView view = {frame.Camera, frame.RenderTargetW, frame.RenderTargetH, frame.ResizeSequence, frame.ShowGrid, true, frame.GridLabelFont};
            if (!BeginReturnResourcesImpl(view, false))
            {
                SceneDiagnosticError(diagnostics, "The retained authoring return resources could not be reserved.", SceneDiagnosticCode::AllocationFailed);
                return EntryResult::Rejected;
            }
        }
        if (!m_return_resources.Ready())
        {
            return EntryResult::Waiting;
        }
        if (!m_return_frame_has_resources && !ReserveReturnFrameSlot(frame))
        {
            SceneDiagnosticError(diagnostics, "The editor view changed while Play was being prepared; retry Play.", SceneDiagnosticCode::InvalidData);
            return EntryResult::Rejected;
        }
        if (!m_runtime_frame && !ReserveRuntimeFrameSlot(frame))
        {
            const auto*                                                               candidate = m_preparation.Candidate();
            ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationResult runtime   = {};
            ZEngine::Rendering::Scenes::PreparedSceneFrame                            initial   = {};
            if (!candidate || !candidate->PollRenderResources(&runtime) || !m_engine->RenderResourceManager->GetPreparedSceneFrame(runtime.Id, &initial) || !ZEngine::Rendering::Scenes::MatchesPreparedView(initial.View, frame.Camera, frame.RenderTargetW, frame.RenderTargetH, frame.ResizeSequence))
            {
                SceneDiagnosticError(diagnostics, "The viewport changed while Play was being prepared; retry Play.", SceneDiagnosticCode::InvalidData);
                return EntryResult::Rejected;
            }
            return EntryResult::Waiting;
        }
        if (!m_source_freeze && !m_assets->TryFreezeSources(&m_source_freeze))
        {
            return EntryResult::Waiting;
        }
        if (!m_validated_candidate)
        {
            if (m_cpu_work.Stage == CpuStage::None)
            {
                m_cpu_work.Stage               = CpuStage::Validate;
                m_cpu_work.ValidationCandidate = m_preparation.m_candidate.get();
                m_cpu_work.Assets              = m_assets;
                m_cpu_work.Freeze              = &m_source_freeze;
                m_cpu_work.Diagnostics.Clear();
                m_cpu_work.Ready.value.store(false, std::memory_order_relaxed);
                m_cpu_work.Cancelled.value.store(false, std::memory_order_relaxed);
                m_cpu_work.Submitted = false;
                m_cpu_work.Succeeded = false;
            }
            PumpCpuWork(diagnostics);
            if (m_state != State::Ready)
            {
                return EntryResult::Rejected;
            }
            if (!m_validated_candidate)
            {
                return EntryResult::Waiting;
            }
        }
        if (m_validated_candidate != m_preparation.Candidate() || !m_source_freeze.StillHeldFor(*m_assets))
        {
            SceneDiagnosticError(diagnostics, "The validated Play assets lost their source freeze or candidate owner.", SceneDiagnosticCode::InvalidData);
            return EntryResult::Rejected;
        }
        if (!InspectAdmissionImpl(report, diagnostics, &frame, false))
        {
            return EntryResult::Rejected;
        }
        if (report->CanActivate())
        {
            return EntryResult::Ready;
        }
        if (report->UnsupportedServices)
        {
            SceneDiagnosticError(diagnostics, "The scene requires unavailable runtime services.", SceneDiagnosticCode::UnsupportedCapability);
        }
        else if (report->MissingReservations & PlayBit(PlayReservation::OverlapBudget))
        {
            SceneDiagnosticError(diagnostics, "The retained-world memory budget is not yet admitted.", SceneDiagnosticCode::AllocationFailed);
        }
        else if (report->MissingReservations & PlayBit(PlayReservation::InputRouting))
        {
            SceneDiagnosticError(diagnostics, "The runtime input route is unavailable.", SceneDiagnosticCode::UnsupportedCapability);
        }
        else if (report->MissingReservations & PlayBit(PlayReservation::RegistryIsolation))
        {
            SceneDiagnosticError(diagnostics, "Project registry isolation is unavailable.", SceneDiagnosticCode::UnsupportedCapability);
        }
        else
        {
            SceneDiagnosticError(diagnostics, "The Play transition is missing a required reservation.", SceneDiagnosticCode::AllocationFailed);
        }
        return EntryResult::Rejected;
    }

    bool EditorPlayCaptureHost::Enter(const ZEngine::Applications::RenderFrameState& frame, EditorPlayAdmissionReport* report, SceneDiagnostics* diagnostics)
    {
        if (!m_assets || !report)
        {
            return false;
        }
        std::unique_lock lock(m_assets->IngestMutex, std::try_to_lock);
        if (!lock.owns_lock())
        {
            report->Result = EditorPlayAdmissionReport::Outcome::Busy;
            return false;
        }
        return m_validated_candidate && m_validated_candidate == m_preparation.Candidate() && m_source_freeze.StillHeldFor(*m_assets) && InspectAdmissionImpl(report, diagnostics, &frame, false) && report->CanActivate() && PublishPreparedRuntime(frame, true);
    }

    bool EditorPlayCaptureHost::StopRuntime(const ZEngine::Applications::RenderFrameState& view)
    {
        if (m_state != State::Playing && m_state != State::ReturnError)
        {
            return false;
        }
        const bool committed = PublishPreparedReturn(view);
        return committed || m_state == State::Returning;
    }

    EditorPlayCoordinator::Mode EditorPlayCaptureHost::Mode() const noexcept
    {
        return m_preparation.Mode();
    }

    bool EditorPlayCaptureHost::PublishPreparedRuntime(const ZEngine::Applications::RenderFrameState& view, bool assets_validated)
    {
        if (m_state != State::Ready || m_watch_deferral.Changed() || !m_services_prepared || !m_return_frame_has_resources || !m_return_resources.Ready() || !m_engine || !m_session || !m_session->OnOwnerThread() || !m_assets || !m_preparation.AuthoringIntact() || (!assets_validated && !m_preparation.ValidateRetainedCandidate(*m_assets, nullptr)))
        {
            return false;
        }
        if (!m_preparation.CommitRuntime(m_services, m_runtime_frame, m_return_frame, m_return_resources.Id(), view))
        {
            return false;
        }
        m_request = {};
        m_state   = State::Playing;
        return true;
    }

    bool EditorPlayCaptureHost::PublishPreparedReturn(const ZEngine::Applications::RenderFrameState& view)
    {
        if ((m_state != State::Playing && m_state != State::ReturnError) || !m_services_prepared || !m_session || !m_session->OnOwnerThread() || !m_engine || m_engine->SimulationInProgress)
        {
            return false;
        }
        if (m_preparation.Mode() == EditorPlayCoordinator::Mode::Stepping && !m_preparation.FinishRuntimeStep())
        {
            return false;
        }
        if (m_preparation.Mode() == EditorPlayCoordinator::Mode::Play && !m_preparation.PauseRuntime())
        {
            return false;
        }
        m_services.RevokeInput();
        m_state = State::Returning;
        return AdvanceReturn(&view, nullptr);
    }

    void EditorPlayCaptureHost::FailReturn(SceneDiagnostics* diagnostics)
    {
        SceneDiagnosticError(diagnostics, "The retained authoring return view could not be prepared; Play remains paused and Stop may be retried.", SceneDiagnosticCode::InvalidData);
        (void) m_preparation.RecordReturnFailure();
        m_state = State::ReturnError;
    }

    bool EditorPlayCaptureHost::AdvanceReturn(const ZEngine::Applications::RenderFrameState* current_view, SceneDiagnostics* diagnostics)
    {
        if (m_state != State::Returning || !m_engine || !m_engine->RenderResourceManager || !m_pipeline || !m_authoring || !m_session || !m_session->OnOwnerThread())
        {
            return false;
        }
        const auto refresh = m_pipeline->PollReturnViewRefresh();
        if (refresh == RefreshState::Queued || refresh == RefreshState::Preparing)
        {
            return false;
        }
        if (refresh == RefreshState::Failed)
        {
            (void) m_pipeline->AcknowledgeReturnViewRefresh();
            FailReturn(diagnostics);
            return false;
        }
        if (refresh == RefreshState::Ready && !m_pipeline->AcknowledgeReturnViewRefresh())
        {
            FailReturn(diagnostics);
            return false;
        }
        if (!current_view || !current_view->RenderTargetW || !current_view->RenderTargetH)
        {
            return false;
        }
        const auto*                                                               candidate = m_preparation.Candidate();
        ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationResult runtime   = {};
        ZEngine::Rendering::Scenes::SceneSubmissionProgress::Snapshot             submitted = {};
        if (!candidate || !candidate->PollRenderResources(&runtime) || runtime.Environment != ZEngine::Rendering::RenderResourceManager::SceneEnvironmentPreparationState::Activated || !runtime.FrameRecorded || !m_pipeline->SceneSubmissions().TryRead(&submitted) || submitted.Generation != m_generation + 1 || !submitted.Count)
        {
            return false;
        }
        auto frame                     = *current_view;
        frame.SceneGeneration          = m_generation + 2;
        frame.AuthoringMaterialCapture = 0;
        frame.ObjectPick               = {};
        frame.HoverPick                = {};
        frame.SceneCapture             = {};
        frame.SelectionOutline         = {};
        frame.Gizmo.Reset();
        ZEngine::Rendering::Scenes::PreparedSceneFrame     prepared = {};
        const bool                                         ready    = m_return_resources.Ready() && m_engine->RenderResourceManager->GetPreparedSceneFrame(m_return_resources.Id(), &prepared);
        const ZEngine::Rendering::Scenes::SceneInitialView next     = {frame.Camera, frame.RenderTargetW, frame.RenderTargetH, frame.ResizeSequence, frame.ShowGrid, true, frame.GridLabelFont};
        if (!ready || !ZEngine::Rendering::Scenes::MatchesPreparedPresentation(prepared.View, next))
        {
            frame.SceneResources = {};
            const bool reserved  = m_return_frame ? m_return_frame.Rewrite(frame, m_authoring) : m_pipeline->PrepareFrameState(frame, m_authoring, &m_return_frame);
            if (!reserved)
            {
                return false;
            }
            m_return_frame_has_resources = false;
            if (!m_pipeline->BeginReturnViewRefresh(m_return_resources.Id(), next))
            {
                FailReturn(diagnostics);
            }
            return false;
        }
        frame.SceneResources = m_return_resources.Id();
        const bool reserved  = m_return_frame ? m_return_frame.Rewrite(frame, m_authoring) : m_pipeline->PrepareFrameState(frame, m_authoring, &m_return_frame);
        if (!reserved)
        {
            return false;
        }
        m_return_frame_has_resources = true;
        if (!m_preparation.CommitReturn(m_services, m_return_frame, m_return_resources.Id(), frame))
        {
            FailReturn(diagnostics);
            return false;
        }
        m_services_prepared      = false;
        m_runtime_retired        = false;
        m_return_release_started = false;
        m_state                  = State::Retiring;
        return true;
    }

    bool EditorPlayCaptureHost::PauseRuntime()
    {
        if (m_state != State::Playing)
        {
            return false;
        }
        const bool failed_step = m_services.Failed() && m_preparation.Mode() == EditorPlayCoordinator::Mode::Stepping;
        if (failed_step ? !m_preparation.FinishRuntimeStep() : !m_preparation.PauseRuntime())
        {
            return false;
        }
        m_services.RevokeInput();
        return true;
    }

    bool EditorPlayCaptureHost::ResumeRuntime()
    {
        return m_state == State::Playing && m_engine && m_services.IsActive(*m_engine) && m_preparation.ResumeRuntime();
    }

    bool EditorPlayCaptureHost::StepRuntime()
    {
        return m_state == State::Playing && m_engine && m_services.IsActive(*m_engine) && m_preparation.BeginRuntimeStep();
    }

    void EditorPlayCaptureHost::RouteRuntimeInput(const ZEngine::Input::InputFrame& frame, bool granted) noexcept
    {
        if (m_engine && m_services_prepared && m_session && m_session->OnOwnerThread())
        {
            m_services.SampleInput(*m_engine, frame, granted && ShouldSimulate());
        }
    }

    bool EditorPlayCaptureHost::ShouldSimulate() const noexcept
    {
        const auto* candidate = m_preparation.Candidate();
        return m_state == State::Playing && m_services_prepared && m_engine && m_engine->App && candidate && m_engine->App->CurrentScene == &candidate->Render() && m_services.IsActive(*m_engine) && m_preparation.Mode() == EditorPlayCoordinator::Mode::Play;
    }

    bool EditorPlayCaptureHost::RuntimeActive() const noexcept
    {
        return m_state == State::Playing || m_state == State::Returning || m_state == State::ReturnError;
    }

    bool EditorPlayCaptureHost::MaintainBehavior(void* request) noexcept
    {
        const auto mode = m_preparation.Mode();
        return m_state == State::Playing && m_services_prepared && m_engine && m_session && m_session->OnOwnerThread() && (mode == EditorPlayCoordinator::Mode::Play || mode == EditorPlayCoordinator::Mode::Paused) && m_services.Maintain(*m_engine, request);
    }

    bool EditorPlayCaptureHost::CanCloseCleanAuthoring() const
    {
        return RuntimeActive() && m_session && m_session->OnOwnerThread() && m_session->SuspendedAuthoringIntact() && m_authoring && m_authoring->Session == m_session && !m_authoring->IsDirty();
    }

    bool EditorPlayCaptureHost::RuntimeHealthy() const noexcept
    {
        return m_state == State::Playing && m_services_prepared && m_engine && m_services.IsActive(*m_engine);
    }

    bool EditorPlayCaptureHost::ShouldStepSimulation() const noexcept
    {
        const auto* candidate = m_preparation.Candidate();
        return m_state == State::Playing && m_services_prepared && m_engine && m_engine->App && candidate && m_engine->App->CurrentScene == &candidate->Render() && m_services.IsActive(*m_engine) && m_preparation.Mode() == EditorPlayCoordinator::Mode::Stepping;
    }

    void EditorPlayCaptureHost::OnSingleSimulationStepCompleted()
    {
        if (m_state == State::Playing && m_engine && m_engine->RuntimeServices == &m_services && m_engine->SimulationInProgress)
        {
            (void) m_preparation.FinishRuntimeStep();
        }
    }

    ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId EditorPlayCaptureHost::ActiveSceneResources() const noexcept
    {
        if (!m_engine || !m_session || !m_session->OnOwnerThread())
        {
            return {};
        }
        if (RuntimeActive())
        {
            const auto*                                                               candidate = m_preparation.Candidate();
            ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationResult result    = {};
            if (candidate && m_engine->ScenePublication.Generation() == m_generation + 1 && candidate->PollRenderResources(&result) && result.ExpectedGeneration == m_generation && result.State == ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationState::ResourcesRetained)
            {
                return result.Id;
            }
        }
        if (m_state == State::Retiring && !m_return_release_started && m_engine->ScenePublication.Generation() == m_generation + 2)
        {
            return m_return_resources.Id();
        }
        return {};
    }

    void EditorPlayCaptureHost::PumpRetirement()
    {
        if (m_state != State::Retiring || !m_session || !m_session->OnOwnerThread() || !m_engine || !m_pipeline || !m_engine->RenderResourceManager)
        {
            return;
        }
        if (!m_runtime_retired)
        {
            m_runtime_retired = m_preparation.RetireReturnedCandidate();
        }
        if (!m_return_release_started)
        {
            ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationResult result    = {};
            ZEngine::Rendering::Scenes::SceneSubmissionProgress::Snapshot             submitted = {};
            if (!m_engine->RenderResourceManager->PollSceneResourcePreparation(m_return_resources.Id(), &result) || result.Environment != ZEngine::Rendering::RenderResourceManager::SceneEnvironmentPreparationState::Activated || !result.FrameRecorded || !m_pipeline->SceneSubmissions().TryRead(&submitted) || submitted.Generation != m_generation + 2 || !submitted.Count || !m_return_resources.Cancel())
            {
                return;
            }
            m_return_release_started = true;
        }
        if (!m_return_resources.Pump() || m_return_resources.Status() != EditorPlayReturnResources::State::Idle || !m_runtime_retired)
        {
            return;
        }
        m_source_freeze.Reset();
        m_source_load_pause.Reset();
        m_import_pause.Reset();
        m_watch_deferral.Reset();
        m_return_resource_slot.Reset();
        m_engine                     = nullptr;
        m_session                    = nullptr;
        m_authoring                  = nullptr;
        m_assets                     = nullptr;
        m_pipeline                   = nullptr;
        m_generation                 = 0;
        m_validated_candidate        = nullptr;
        m_return_frame_has_resources = false;
        m_runtime_retired            = false;
        m_return_release_started     = false;
        m_state                      = State::Idle;
    }

    bool EditorPlayCaptureHost::InspectAdmission(EditorPlayAdmissionReport* output, SceneDiagnostics* diagnostics, const ZEngine::Applications::RenderFrameState* current_view)
    {
        return InspectAdmissionImpl(output, diagnostics, current_view, true);
    }

    bool EditorPlayCaptureHost::InspectAdmissionImpl(EditorPlayAdmissionReport* output, SceneDiagnostics* diagnostics, const ZEngine::Applications::RenderFrameState* current_view, bool validate_assets)
    {
        if (!output)
        {
            return false;
        }
        EditorPlayAdmissionReport result = {};
        if (m_state != State::Ready)
        {
            *output = result;
            return true;
        }
        if (ExternalChangesPending())
        {
            result.Result = EditorPlayAdmissionReport::Outcome::Invalidated;
            *output       = result;
            return true;
        }
        const auto* candidate = m_preparation.Candidate();
        if (!m_capabilities_ready || !candidate || !m_engine || !m_session || !m_session->OnOwnerThread() || !m_authoring || !m_pipeline || !m_assets || !m_engine->App || m_engine->App->CurrentScene != m_authoring || m_engine->Scene != m_session->Scene() || !m_engine->ActorManager || m_engine->ActorManager->BoundScene() != m_engine->Scene || !m_engine->WorldTick || !m_engine->WorldCommands || !m_preparation.AuthoringIntact() || (validate_assets && !m_preparation.ValidateRetainedCandidate(*m_assets, diagnostics)) || &candidate->World() == m_engine->Scene ||
            candidate->Actors().BoundScene() != &candidate->World() || (!m_services_prepared && candidate->Actors().Count()) || !candidate->Commands().IsEmpty() || candidate->Tick().SystemCount() || (m_services_prepared && !m_services.PreparedFor(*m_engine, candidate->Instance(), m_generation + 1)))
        {
            result.Result = EditorPlayAdmissionReport::Outcome::Invalidated;
            *output       = result;
            return true;
        }
        result = InspectPlayServices(m_capabilities, *m_engine->ActorManager, *m_engine->WorldTick, *m_engine->WorldCommands);
        if (m_engine->RuntimeSystems.Behavior().Prepare)
        {
            result.UnsupportedServices &= ~PlayBit(PlayService::LuaBehavior);
        }
        InspectCpuOverlap(*m_engine, *m_authoring, *m_assets, candidate, result);
        if (m_engine->Device)
        {
            const auto gpu            = m_engine->Device->GpuMem.GetAllocationStatistics();
            const auto limits         = m_engine->Device->GpuMem.GetAllocationLimits();
            const auto retirement     = m_engine->Device->PendingFree.GetStatistics();
            result.GpuAdmittedBytes   = gpu.AdmittedBytes;
            result.GpuLimitBytes      = limits.TotalBytes;
            result.RetirementReserved = retirement.Reserved;
            result.RetirementQueued   = retirement.Queued;
            result.RetirementDraining = retirement.Draining;
            const uint64_t occupied   = static_cast<uint64_t>(retirement.Reserved) + retirement.Queued + retirement.Draining;
            result.GpuLedgerBounded   = m_pipeline->Device == m_engine->Device && m_engine->Device->GpuMem.Allocator && limits.TotalBytes && gpu.Capacity && gpu.ReservedRecords <= gpu.Capacity && gpu.AdmittedBytes <= limits.TotalBytes && occupied <= retirement.Capacity;
            for (uint32_t domain = 0; domain < static_cast<uint32_t>(ZEngine::Core::Memory::GpuMemoryDomain::Count); ++domain)
            {
                result.GpuLedgerBounded = result.GpuLedgerBounded && limits.DomainBytes[domain] && gpu.DomainAdmittedBytes[domain] <= limits.DomainBytes[domain];
            }
        }
        if (m_services_prepared && m_engine->WorldTick->SystemCount() == 0 && m_services.MatchesCatalog(m_engine->RuntimeSystems))
        {
            result.UnsupportedServices &= ~PlayBit(PlayService::Gameplay);
            if (!result.UnsupportedServices && result.Result == EditorPlayAdmissionReport::Outcome::UnsupportedServices)
            {
                result.Result = EditorPlayAdmissionReport::Outcome::MissingCapacity;
            }
        }
        const auto view_matches = [&](ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId id, bool presentation) {
            ZEngine::Rendering::Scenes::PreparedSceneFrame initial = {};
            if (!current_view || !current_view->RenderTargetW || !current_view->RenderTargetH || !m_engine->RenderResourceManager || !m_engine->RenderResourceManager->GetPreparedSceneFrame(id, &initial))
            {
                return false;
            }
            const ZEngine::Rendering::Scenes::SceneInitialView current = {current_view->Camera, current_view->RenderTargetW, current_view->RenderTargetH, current_view->ResizeSequence, current_view->ShowGrid, true, current_view->GridLabelFont};
            return presentation ? ZEngine::Rendering::Scenes::MatchesPreparedPresentation(initial.View, current) : ZEngine::Rendering::Scenes::MatchesPreparedView(initial.View, current.Camera, current.Width, current.Height, current.ResizeSequence);
        };
        if (m_return_frame && m_return_frame_has_resources && !view_matches(m_return_resources.Id(), true))
        {
            m_return_frame.Reset();
            m_return_frame_has_resources = false;
        }
        ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationResult runtime       = {};
        const bool                                                                runtime_ready = candidate->PollRenderResources(&runtime);
        if (m_runtime_frame && (!runtime_ready || !view_matches(runtime.Id, false)))
        {
            m_runtime_frame.Reset();
        }
        if (m_return_frame)
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::ReturnFrame);
        }
        if (m_return_frame && m_return_frame_has_resources && m_return_resources.Ready())
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::ReturnFrameBinding);
        }
        if (m_return_resource_slot || m_return_resources.Status() != EditorPlayReturnResources::State::Idle)
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::ReturnResourceSlot);
        }
        if (m_return_resources.Ready())
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::ReturnRenderResources);
        }
        if (m_services_prepared)
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::RuntimeServices);
        }
        if (m_services_prepared && m_services.InputReady(*m_engine) && m_pipeline->ZUICtx)
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::InputRouting);
        }
        result.MissingReservations &= ~PlayBit(PlayReservation::PublicControls);
        if (m_runtime_frame && runtime_ready && m_runtime_frame.Matches(*m_pipeline, &candidate->Render(), m_generation + 1, runtime.Id))
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::RuntimeFrame);
        }
        if (m_services_prepared && m_runtime_frame && runtime_ready && candidate->HasRenderResourcePreparation() && m_return_resources.Ready())
        {
            // The candidate and its existing resource record are retained in
            // this host until readers drain; no separate retirement allocation
            // is needed, and another entry cannot use their storage meanwhile.
            result.MissingReservations &= ~PlayBit(PlayReservation::RuntimeRetirement);
        }
        if (result.CpuOwnersBounded && result.GpuLedgerBounded && m_services_prepared && m_runtime_frame && m_return_frame_has_resources && m_return_resources.Ready())
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::OverlapBudget);
        }
        if (m_source_freeze.StillHeld())
        {
            result.MissingReservations &= ~PlayBit(PlayReservation::RegistryIsolation);
            if (m_validated_candidate == candidate)
            {
                result.MissingReservations &= ~PlayBit(PlayReservation::AssetValidation);
            }
        }
        if (result.Result == EditorPlayAdmissionReport::Outcome::MissingCapacity && !result.UnsupportedServices && !result.MissingReservations)
        {
            result.Result = EditorPlayAdmissionReport::Outcome::Ready;
        }
        *output = result;
        return true;
    }
} // namespace Tetragrama
