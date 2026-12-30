#include <GLFW/glfw3.h>
#include <Tetragrama/Editor.h>
#include <Tetragrama/Panels/ZUIPanelManagerComponent.h>
#include <ZEngine/ECS/Components/TransformComponent.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Hardwares/DeviceSwapchain.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Logging/Logger.h>
#include <ZEngine/Profiling/MemoryProfiler.h>
#include <ZEngine/Profiling/Profiling.h>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include "../../tests/scene/GameplayMovementFixture.h"
#include "SceneLifecycleInputPolicy.h"
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
#include "../../tests/scene/GameplayStatusOverlay.h"
#endif

using Clock = std::chrono::steady_clock;
using ZEngine::ECS::Components::TransformComponent;
using ZEngine::ECS::Components::UUIDComponent;
using Mode                = Tetragrama::EditorPlayCoordinator::Mode;
using PlayState           = Tetragrama::EditorPlayCaptureHost::State;
using ResourceManager     = ZEngine::Rendering::RenderResourceManager;
namespace MovementFixture = ZEngine::Tests::GameplayMovementFixture;
using MovementFixture::FindPosition;

namespace Tetragrama
{
    // Only the test executable accesses the lifecycle host's resource identity.
    struct EditorPlayTransitionTestAccess
    {
        static ResourceManager::SceneResourcePreparationId Resources(Editor& editor)
        {
            return editor.m_play_capture.ActiveSceneResources();
        }
        static bool CpuWorkSubmitted(Editor& editor, bool* ready)
        {
            const auto& work = editor.m_play_capture.m_cpu_work;
            if (!work.Submitted)
            {
                return false;
            }
            *ready = work.Ready.value.load(std::memory_order_acquire);
            return true;
        }
        static bool SnapshotGridMatches(Editor& editor, const ZEngine::ECS::SceneGridSettings& grid)
        {
            const auto* candidate = editor.m_play_capture.Candidate();
            const auto* settings  = candidate ? candidate->Document().Settings() : nullptr;
            return settings && ZEngine::ECS::EqualSceneGridSettings(settings->Grid, grid);
        }
        static bool RetainedMaterialCountMatches(Editor& editor, uint32_t expected)
        {
            const auto* candidate = editor.m_play_capture.Candidate();
            return candidate && candidate->HasRetainedMaterialBindings() && candidate->RetainedMaterialBindings().size() == expected;
        }
        static bool RequestWorkspaceReset(Editor& editor)
        {
            if (!editor.m_panel_manager)
            {
                return false;
            }
            editor.RequestResetDockWorkspace(editor.m_panel_manager->Manager);
            return true;
        }
        static EditorPlayAdmissionReport CpuOverlap(const ZEngine::EngineContext& engine, const EditorScene& authoring, const ZEngine::Managers::AssetManager& assets)
        {
            EditorPlayAdmissionReport report = {};
            EditorPlayCaptureHost::InspectCpuOverlap(engine, authoring, assets, nullptr, report);
            return report;
        }
    };
} // namespace Tetragrama

namespace
{
    struct LifecycleEditor final : Tetragrama::Editor
    {
        enum class SettingsSmokeStage : uint8_t
        {
            Begin,
            AwaitDetach,
            AwaitClose,
            AwaitReopen,
            AwaitReset,
            Complete
        };

        enum class Phase : uint8_t
        {
            Initial,
            Baseline,
            Enter,
            Pause,
            Step,
            Return,
            HeldReader,
            Drain,
            Cancel,
            CancelDispatched,
            FinalSteady,
            ShutdownPreparation,
            ShutdownPlaying,
            VisualBefore,
            VisualAfter
        };

        std::ofstream                   Samples                = {};
        uint32_t                        Cycles                 = 0;
        uint32_t                        Warmup                 = 0;
        uint32_t                        Completed              = 0;
        uint32_t                        ExpectedDraws          = 0;
        uint32_t                        ExpectedMaterials      = 0;
        uint32_t                        PausedUpdates          = 0;
        uint32_t                        HeldUpdates            = 0;
        Phase                           Current                = Phase::Initial;
        Clock::time_point               Started                = Clock::now();
        Clock::time_point               ReadySince             = {};
        Clock::time_point               BaselineStarted        = {};
        Clock::time_point               CycleStarted           = {};
        Clock::time_point               FinalSteadyStarted     = {};
        ZEngine::ECS::Scene*            AuthoringWorld         = nullptr;
        Tetragrama::EditorScene*        AuthoringOwner         = nullptr;
        uuids::uuid                     Entity                 = {};
        ZEngine::ECS::EntityID          AuthoringEntity        = {};
        ZEngine::ECS::SceneGridSettings Grid                   = {};
        ZEngine::ECS::SceneGridSettings OriginalGrid           = {};
        uint64_t                        Epoch                  = 0;
        uint64_t                        Revision               = 0;
        uint64_t                        Generation             = 0;
        uint64_t                        RuntimeFirstSubmission = 0;
        uint64_t                        RuntimeFirstTimeline   = 0;
        uint64_t                        RuntimeGpuCompletion   = 0;
        uint64_t                        InitialResizeSequence  = 0;
        uint32_t                        InitialFramebufferW    = 0;
        uint32_t                        InitialFramebufferH    = 0;
        uint32_t                        InitialViewportW       = 0;
        uint32_t                        InitialViewportH       = 0;
        uint32_t                        UndoCount              = 0;
        uint32_t                        RedoCount              = 0;
        float                           AuthoringPosition      = 0.f;
        float                           OriginalPosition       = 0.f;
        float                           PausedPosition         = 0.f;
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
        uint32_t PausedLuaUpdates      = 0;
        uint32_t LuaStartsAtCycleStart = 0;
        float    PausedDriftPosition   = 0.f;
        bool     FaultLastLuaStep      = false;
#endif
        ResourceManager::SceneResourcePreparationId                         RuntimeId              = {};
        ResourceManager::SceneResourceLease                                 Reader                 = {};
        std::array<uint64_t, 8>                                             Baseline               = {};
        std::array<uint64_t, 8>                                             LastLedger             = {};
        std::array<uint32_t, ZEngine::Managers::AssetCacheLease::SlotCount> BaselinePins           = {};
        bool                                                                HaveBaseline           = false;
        bool                                                                ZeroRetention          = false;
        bool                                                                CancelWorkerReady      = false;
        bool                                                                RuntimeIdentityChecked = false;
        bool                                                                Failed                 = false;
        bool                                                                Finished               = false;
        bool                                                                Trace                  = false;
        bool                                                                ResourceEvidence       = false;
        bool                                                                Immediate              = false;
        bool                                                                ShutdownPreparing      = false;
        bool                                                                ShutdownPlaying        = false;
        bool                                                                Visual                 = false;
        bool                                                                FixedWindow            = false;
        bool                                                                GeometryRecorded       = false;
        bool                                                                SettingsPanelSmoke     = false;
        SettingsSmokeStage                                                  SettingsPanelStage     = SettingsSmokeStage::Begin;
        uint32_t                                                            VisualFrames           = 0;
        uint32_t                                                            VisualBeforeCount      = 0;
        std::filesystem::path                                               EvidenceDirectory      = {};
        std::unique_ptr<uint8_t[]>                                          VisualPixels           = {};
        std::atomic<uint32_t>                                               VisualCaptureState     = 0;
        size_t                                                              VisualBytes            = 0;
        uint32_t                                                            VisualWidth            = 0;
        uint32_t                                                            VisualHeight           = 0;
        uint64_t                                                            VisualGeneration       = 0;

        bool                                                                WriteResourceEvidence(ZEngine::EngineContext& engine) const
        {
            if (!engine.App || !engine.App->Memory || !engine.Device || !engine.RenderResourceManager || !ZEngine::Managers::AssetManager::Instance() || !AuthoringOwner)
            {
                return false;
            }
            const auto overlap = Tetragrama::EditorPlayTransitionTestAccess::CpuOverlap(engine, *AuthoringOwner, *ZEngine::Managers::AssetManager::Instance());
            if (!overlap.CpuOwnersBounded)
            {
                return false;
            }
            ZEngine::Core::Memory::MemoryManager::ReservationSnapshot current    = {};
            ZEngine::Core::Memory::MemoryManager::ReservationSnapshot configured = {};
            if (!engine.App->Memory->GetReservationSnapshot(&current) || !engine.App->Memory->GetConfiguredReservationSnapshot(&configured))
            {
                return false;
            }
            const auto    cpu        = ZEngine::Managers::AssetManager::Instance()->ContainerSlab.GetStatistics();
            const auto    upload     = engine.RenderResourceManager->GetCpuUploadMemoryStatistics();
            const auto    gpu        = engine.Device->GpuMem.GetAllocationStatistics();
            const auto    limits     = engine.Device->GpuMem.GetAllocationLimits();
            const auto    retirement = engine.Device->PendingFree.GetStatistics();
            std::ofstream output(EvidenceDirectory / "play-resources.csv");
            output << "metric,value\n"
                   << "cpu_configured_reserved_bytes," << configured.ReservedBytes << '\n'
                   << "cpu_configured_tracking_bytes," << configured.TrackingBytes << '\n'
                   << "cpu_current_reserved_bytes," << current.ReservedBytes << '\n'
                   << "cpu_current_tracking_bytes," << current.TrackingBytes << '\n'
                   << "cpu_reservation_limit_bytes," << overlap.CpuLimitBytes << '\n'
                   << "cpu_preview_scratch_reservation_bytes," << overlap.CpuPreviewScratchBytes << '\n'
                   << "cpu_owner_overhead_reservation_bytes," << overlap.CpuOwnerOverheadBytes << '\n'
                   << "cpu_asset_slab_backing_bytes," << cpu.BackingBytes << '\n'
                   << "cpu_asset_slab_peak_live_bytes," << cpu.HighWaterLiveBytes << '\n'
                   << "cpu_upload_backing_bytes," << upload.BackingBytes << '\n'
                   << "cpu_upload_sum_pool_peaks_bytes," << upload.SumOfPoolHighWaterBytes << '\n'
                   << "gpu_peak_allocation_bytes," << gpu.PeakAllocationBytes << '\n'
                   << "gpu_peak_admitted_bytes," << gpu.PeakAdmittedBytes << '\n'
                   << "gpu_limit_bytes," << limits.TotalBytes << '\n'
                   << "gpu_peak_allocation_count," << gpu.PeakAllocationCount << '\n'
                   << "gpu_record_capacity," << gpu.Capacity << '\n'
                   << "retirement_peak_records," << retirement.HighWater << '\n'
                   << "retirement_capacity," << retirement.Capacity << '\n';
            for (uint32_t domain = 0; domain < static_cast<uint32_t>(ZEngine::Core::Memory::GpuMemoryDomain::Count); ++domain)
            {
                output << "gpu_domain_" << domain << "_peak_admitted_bytes," << gpu.DomainPeakAdmittedBytes[domain] << '\n' << "gpu_domain_" << domain << "_limit_bytes," << limits.DomainBytes[domain] << '\n' << "gpu_domain_" << domain << "_refusals," << gpu.DomainBudgetRefusals[domain] << '\n';
            }
            output.flush();
            return static_cast<bool>(output);
        }

        static bool BeginVisualCapture(void* context, uint32_t width, uint32_t height, uint64_t generation)
        {
            auto& self = *static_cast<LifecycleEditor*>(context);
            if (width != self.VisualWidth || height != self.VisualHeight || generation != self.VisualGeneration)
            {
                return false;
            }
            uint32_t requested = 1;
            return self.VisualCaptureState.compare_exchange_strong(requested, 2, std::memory_order_acq_rel);
        }

        static void CompleteVisualCapture(const void* data, size_t bytes, void* context)
        {
            auto&      self   = *static_cast<LifecycleEditor*>(context);
            const bool copied = data && bytes == self.VisualBytes && self.VisualPixels && ZEngine::Helpers::secure_memcpy(self.VisualPixels.get(), self.VisualBytes, data, bytes) == ZEngine::Helpers::MEMORY_OP_SUCCESS;
            self.VisualCaptureState.store(copied ? 3u : 4u, std::memory_order_release);
        }

        static void CancelVisualCapture(void* context)
        {
            static_cast<LifecycleEditor*>(context)->VisualCaptureState.store(4, std::memory_order_release);
        }

        void PrepareScene(ZEngine::Applications::RenderFrameState& state) override
        {
            Editor::PrepareScene(state);
            if (Visual && VisualCaptureState.load(std::memory_order_acquire) == 1)
            {
                state.SceneCapture = {this, &BeginVisualCapture, &CompleteVisualCapture, &CancelVisualCapture};
            }
        }

        bool CaptureVisual(const char* filename, uint64_t generation)
        {
            const uint32_t state = VisualCaptureState.load(std::memory_order_acquire);
            if (state == 4)
            {
                Fail("visual readback failed");
                return false;
            }
            if (state == 3)
            {
                const size_t count = size_t(VisualWidth) * VisualHeight;
                for (size_t i = 0; i < count; ++i)
                {
                    VisualPixels[3 * i]     = VisualPixels[4 * i];
                    VisualPixels[3 * i + 1] = VisualPixels[4 * i + 1];
                    VisualPixels[3 * i + 2] = VisualPixels[4 * i + 2];
                }
                std::ofstream image(EvidenceDirectory / filename, std::ios::binary | std::ios::trunc);
                image << "P6\n" << VisualWidth << ' ' << VisualHeight << "\n255\n";
                image.write(reinterpret_cast<const char*>(VisualPixels.get()), static_cast<std::streamsize>(count * 3));
                image.close();
                if (image.fail())
                {
                    Fail("cannot write visual capture");
                    return false;
                }
                VisualCaptureState.store(0, std::memory_order_release);
                VisualPixels.reset();
                VisualFrames = 0;
                return true;
            }
            if (state != 0 || !Submitted(generation, 8) || ++VisualFrames < 60)
            {
                return false;
            }
            ZEngine::Applications::RenderFrameState frame = {};
            if (!CaptureRenderView(frame) || !frame.RenderTargetW || !frame.RenderTargetH || uint64_t(frame.RenderTargetW) * frame.RenderTargetH > 32ULL * 1024 * 1024)
            {
                Fail("invalid visual capture dimensions");
                return false;
            }
            VisualWidth      = frame.RenderTargetW;
            VisualHeight     = frame.RenderTargetH;
            VisualGeneration = generation;
            VisualBytes      = size_t(VisualWidth) * VisualHeight * 4;
            VisualPixels.reset(new (std::nothrow) uint8_t[VisualBytes]);
            if (!VisualPixels)
            {
                Fail("cannot allocate visual readback");
                return false;
            }
            VisualCaptureState.store(1, std::memory_order_release);
            return false;
        }

        void OverrideWindowConfiguration() override
        {
            Editor::OverrideWindowConfiguration();
            WindowCfg.Width  = 1280;
            WindowCfg.Height = 720;
            if (FixedWindow)
            {
                WindowCfg.Maximize  = false;
                WindowCfg.Resizable = false;
            }
        }

        void OnInitialized() override
        {
            Editor::OnInitialized();
            if (CameraController)
            {
                CameraController->PauseEventProcessing();
            }
            if (CurrentWindow)
            {
                glfwSetScrollCallback(CurrentWindow->GetNativeWindow(), nullptr);
            }
        }

        void ProcessEvent(ZEngine::Core::CoreEvent& event) override
        {
            if (Tetragrama::Tests::IsSceneLifecycleInteractiveEvent(event.GetType()))
            {
                event.SetHandled(true);
                return;
            }
            Editor::ProcessEvent(event);
        }

        void Fail(const char* reason)
        {
            std::fprintf(stderr, "play lifecycle failed: cycle=%u phase=%u state=%u mode=%u: %s; editor: %s\n", Completed, static_cast<unsigned>(Current), static_cast<unsigned>(PlayCaptureState()), static_cast<unsigned>(PlayMode()), reason, PlayError());
            if (HaveBaseline)
            {
                for (size_t index = 0; index < Baseline.size(); ++index)
                {
                    std::fprintf(stderr, "ledger[%zu]: baseline=%llu observed=%llu\n", index, static_cast<unsigned long long>(Baseline[index]), static_cast<unsigned long long>(LastLedger[index]));
                }
            }
            Reader.Reset();
            Failed = true;
            ZEngine::Engine::RequestClose();
        }

        bool AuthoringIntact()
        {
            const auto* identity  = AuthoringWorld->GetComponent<UUIDComponent>(AuthoringEntity);
            const auto* transform = AuthoringWorld->GetComponent<TransformComponent>(AuthoringEntity);
            return Session.Scene() == AuthoringWorld && AuthoringScene() == AuthoringOwner && Session.SceneEpoch() == Epoch && Session.DocumentRevision() == Revision && Session.Dirty() && Session.History().UndoCount() == UndoCount && Session.History().RedoCount() == RedoCount && ZEngine::ECS::EqualSceneGridSettings(AuthoringOwner->AuthoredGrid, Grid) && identity && identity->Value == Entity && transform && transform->Position.x == AuthoringPosition;
        }

        bool VerifyHistoryRoundtrip()
        {
            if (!Session.BeginMutationPhase())
            {
                return false;
            }
            const bool  undo_grid          = Session.Undo();
            const bool  restored_grid      = ZEngine::ECS::EqualSceneGridSettings(AuthoringOwner->AuthoredGrid, OriginalGrid);
            const bool  undo_transform     = Session.Undo();
            const auto* transform          = AuthoringWorld->GetComponent<TransformComponent>(AuthoringEntity);
            const bool  restored_transform = transform && transform->Position.x == OriginalPosition;
            const bool  redo_transform     = Session.Redo();
            const bool  redo_grid          = Session.Redo();
            Session.EndMutationPhase();
            Revision = Session.DocumentRevision();
            return undo_grid && restored_grid && undo_transform && restored_transform && redo_transform && redo_grid && AuthoringIntact();
        }

        bool Submitted(uint64_t generation, uint64_t count = 1, uint64_t* first_submission_ns = nullptr, uint64_t* first_timeline_value = nullptr)
        {
            ZEngine::Rendering::Scenes::SceneSubmissionProgress::Snapshot submitted = {};
            if (!RenderPipeline->SceneSubmissions().TryRead(&submitted) || submitted.Generation != generation || submitted.Count < count)
            {
                return false;
            }
            if (ExpectedDraws && submitted.DrawCount != ExpectedDraws)
            {
                Fail("submitted draw count differs from the fixture");
                return false;
            }
            if (first_submission_ns)
            {
                *first_submission_ns = submitted.FirstTimestampNs;
            }
            if (first_timeline_value)
            {
                *first_timeline_value = submitted.FirstTimelineValue;
            }
            return true;
        }

        void StartCycle(ZEngine::EngineContext& engine)
        {
            if (!AuthoringIntact() || engine.Scene != AuthoringWorld || Session.AuthoringSuspended() || PlayCaptureState() != PlayState::Idle)
            {
                Fail("authoring state changed before entry");
                return;
            }
            Generation             = engine.ScenePublication.Generation();
            CycleStarted           = Clock::now();
            RuntimeFirstSubmission = 0;
            RuntimeFirstTimeline   = 0;
            RuntimeGpuCompletion   = 0;
            if (!RequestPlay())
            {
                Fail("Play request rejected");
                return;
            }
            CancelWorkerReady      = false;
            RuntimeIdentityChecked = false;
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
            LuaStartsAtCycleStart = MovementFixture::Observations.Started;
#endif
            if (Completed % 4 == 1)
            {
                if (!RequestStop())
                {
                    Fail("pre-publication cancellation rejected");
                    return;
                }
                Current = Phase::Cancel;
            }
            else if (Completed % 4 == 3)
            {
                Current = Phase::CancelDispatched;
            }
            else
            {
                Current = Phase::Enter;
            }
        }

        void FinishCycle(ZEngine::EngineContext& engine, bool cancelled)
        {
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
            const auto& lifecycle       = MovementFixture::Observations;
            const auto  expected_starts = LuaStartsAtCycleStart + (cancelled ? 0u : 1u);
            if (lifecycle.Prepared != lifecycle.Released || lifecycle.Started != expected_starts)
            {
                Fail("expected one fresh Lua VM per Play and no retained VM after Stop");
                return;
            }
#endif
            const auto expected = Generation + (cancelled ? 0 : 2);
            if (engine.ScenePublication.Generation() != expected || engine.Scene != AuthoringWorld || Session.AuthoringSuspended() || !AuthoringIntact())
            {
                Fail("authoring or generation was not preserved after cleanup");
                return;
            }
            if (ZeroRetention)
            {
                auto& assets = *ZEngine::Managers::AssetManager::Instance();
                (void) assets.TrimCpuCache();
                const auto cpu        = assets.ContainerSlab.GetStatistics();
                const auto upload     = engine.RenderResourceManager->GetCpuUploadMemoryStatistics();
                const auto gpu        = engine.Device->GpuMem.GetAllocationStatistics();
                const auto retirement = engine.Device->PendingFree.GetStatistics();
                if (upload.LiveBytes || upload.LiveBlocks || upload.ActiveDecodeLeases || upload.PendingWorkerTasks || retirement.Queued || retirement.Draining)
                {
                    return;
                }
                LastLedger = {cpu.LiveBytes, cpu.LiveBlocks, gpu.AllocationBytes, gpu.AdmittedBytes, gpu.AllocationCount, gpu.ReservedRecords, retirement.Reserved, static_cast<uint64_t>(engine.EditorSceneLoadArenaAInUse.value.load()) + static_cast<uint64_t>(engine.EditorSceneLoadArenaBInUse.value.load())};
                if (LastLedger[7] != 1)
                {
                    return;
                }
                if (Completed >= Warmup)
                {
                    if (!HaveBaseline)
                    {
                        Baseline = LastLedger;
                        for (size_t index = 0; index < BaselinePins.size(); ++index)
                        {
                            BaselinePins[index] = assets.CpuAssetOwnerPins[index].load(std::memory_order_acquire);
                        }
                        for (size_t index = 0; index < Baseline.size(); ++index)
                        {
                            std::fprintf(stderr, "zero-retention baseline ledger[%zu]=%llu\n", index, static_cast<unsigned long long>(Baseline[index]));
                        }
                        for (size_t index = 0; index < BaselinePins.size(); ++index)
                        {
                            if (BaselinePins[index])
                            {
                                std::fprintf(stderr, "zero-retention baseline pin[%zu]=%u\n", index, BaselinePins[index]);
                            }
                        }
                        HaveBaseline = true;
                    }
                    if (LastLedger != Baseline)
                    {
                        return;
                    }
                    for (size_t index = 0; index < BaselinePins.size(); ++index)
                    {
                        if (BaselinePins[index] != assets.CpuAssetOwnerPins[index].load(std::memory_order_acquire))
                        {
                            return;
                        }
                    }
                }
            }
            const auto  ended     = Clock::now();
            const auto  start_ns  = std::chrono::duration_cast<std::chrono::nanoseconds>(CycleStarted.time_since_epoch()).count();
            const auto  end_ns    = std::chrono::duration_cast<std::chrono::nanoseconds>(ended.time_since_epoch()).count();
            const char* operation = !cancelled ? "play" : Completed % 4 == 3 ? "cancel-dispatched" : "cancel";
            if ((!cancelled && (!RuntimeFirstSubmission || RuntimeFirstSubmission < static_cast<uint64_t>(start_ns) || RuntimeFirstSubmission > static_cast<uint64_t>(end_ns))) || (cancelled && RuntimeFirstSubmission) || (ResourceEvidence && !cancelled && (!RuntimeGpuCompletion || RuntimeGpuCompletion < RuntimeFirstSubmission || RuntimeGpuCompletion > static_cast<uint64_t>(end_ns))) || (cancelled && RuntimeGpuCompletion))
            {
                Fail("invalid first runtime submission or completion timestamp");
                return;
            }
            Samples << Completed << ',' << (Completed < Warmup ? "warmup" : "measured") << ',' << operation << ',' << std::chrono::duration<double, std::milli>(ended - CycleStarted).count() << ',' << Generation << ',' << expected << ',' << start_ns << ',' << end_ns << ',' << static_cast<unsigned>(CancelWorkerReady) << ',' << RuntimeFirstSubmission << ',' << RuntimeGpuCompletion << '\n';
            Samples.flush();
            if (!Samples)
            {
                Fail("cannot write evidence");
                return;
            }
            ++Completed;
            if (Completed == Warmup + Cycles)
            {
                if (ResourceEvidence && !WriteResourceEvidence(engine))
                {
                    Fail("cannot write resource evidence");
                    return;
                }
                if (!VerifyHistoryRoundtrip())
                {
                    Fail("retained undo/redo targets did not survive Play");
                    return;
                }
                if (Visual)
                {
                    CycleStarted = Clock::now();
                    Current      = Phase::VisualAfter;
                    return;
                }
                if (ShutdownPreparing || ShutdownPlaying)
                {
                    Generation   = engine.ScenePublication.Generation();
                    CycleStarted = Clock::now();
                    if (!RequestPlay())
                    {
                        Fail("final shutdown probe could not start Play");
                        return;
                    }
                    Current = ShutdownPreparing ? Phase::ShutdownPreparation : Phase::ShutdownPlaying;
                    return;
                }
                if (Trace)
                {
                    FinalSteadyStarted = Clock::now();
                    Current            = Phase::FinalSteady;
                    return;
                }
                Finished = true;
                ZEngine::Engine::RequestClose();
                return;
            }
            StartCycle(engine);
        }

#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
        bool AuthorLuaBindings(ZEngine::EngineContext& engine)
        {
            const auto* catalog = LuaAuthoringCatalog();
            if (!catalog || catalog->CatalogError())
            {
                return false;
            }
            ZEngine::ECS::EntityID primary = {}, drift = {};
            AuthoringWorld->ForEach<UUIDComponent, TransformComponent>([&](ZEngine::ECS::EntityID id, const auto& uuid, const auto&) {
                if (uuid.Value == MovementFixture::DriftEntity)
                {
                    drift = id;
                }
                else if (!primary.IsValid())
                {
                    primary = id;
                }
            });
            if (!primary.IsValid() || !drift.IsValid())
            {
                return false;
            }
            const auto manifest = catalog->ManifestUUID;
            const auto apply    = [&]() {
                if (!Session.BeginMutationPhase())
                {
                    return false;
                }
                const bool applied = Session.ProcessRequests();
                Session.EndMutationPhase();
                return applied;
            };
            if (!Session.RequestLuaBehavior(primary, manifest, "sample.undeclared") || !apply())
            {
                return false;
            }
            ZEngine::ECS::SceneDiagnostics diagnostics = {};
            if (BeginPlayCapture(engine, &diagnostics) || PlayMode() != Mode::Edit || !diagnostics.HasErrors() || std::string_view(diagnostics.Entries[0].Message).find("Behavior is not declared") == std::string_view::npos)
            {
                return false;
            }
            if (!Session.RequestLuaBehavior(primary, manifest, "sample.move") || !Session.RequestLuaBehavior(drift, manifest, "sample.drift") || !apply() || !Session.Dirty())
            {
                return false;
            }
            std::fprintf(stderr, "gameplay authoring: rejected invalid binding before Play and applied two named bindings\n");
            return true;
        }
#endif

        void OnUpdate(float dt) override
        {
            Editor::OnUpdate(dt);
            if (Failed || Finished)
            {
                return;
            }
            auto& engine = *ZEngine::Engine::GetContext();
            if (GeometryRecorded)
            {
                ZEngine::Applications::RenderFrameState frame    = {};
                const bool                              captured = CurrentWindow && CaptureRenderView(frame);
                if (!captured || CurrentWindow->GetWidth() != InitialFramebufferW || CurrentWindow->GetHeight() != InitialFramebufferH || frame.RenderTargetW != InitialViewportW || frame.RenderTargetH != InitialViewportH || frame.ResizeSequence != InitialResizeSequence)
                {
                    std::fprintf(stderr, "play geometry changed: framebuffer=%ux%u viewport=%ux%u resize_sequence=%llu\n", CurrentWindow ? CurrentWindow->GetWidth() : 0, CurrentWindow ? CurrentWindow->GetHeight() : 0, frame.RenderTargetW, frame.RenderTargetH, static_cast<unsigned long long>(frame.ResizeSequence));
                    Fail("fixed test geometry changed during measurement");
                    return;
                }
            }
            if (Clock::now() - Started > std::chrono::seconds(90) && Current == Phase::Initial)
            {
                Fail("startup deadline exceeded");
                return;
            }
            if (Current != Phase::Initial && Current != Phase::Baseline && Current != Phase::FinalSteady && Clock::now() - CycleStarted > std::chrono::seconds(90))
            {
                Fail("cycle deadline exceeded");
                return;
            }
            if (Current == Phase::Initial)
            {
                if (SceneOpenPending() || !Session.Scene() || !AuthoringScene() || !Submitted(engine.ScenePublication.Generation(), 8))
                {
                    ReadySince = {};
                    return;
                }
                if (SettingsPanelSmoke && SettingsPanelStage != SettingsSmokeStage::Complete)
                {
                    ZEngine::UI::ZUIPanelView* settings = nullptr;
                    for (auto* panel : RegisteredPanels())
                    {
                        if (panel->MatchesTitle("Engine Settings"))
                        {
                            settings = panel;
                            break;
                        }
                    }
                    if (!settings || !settings->Detachable)
                    {
                        Fail("settings panel was not registered as detachable");
                        return;
                    }
                    if (SettingsPanelStage == SettingsSmokeStage::Begin)
                    {
                        OpenEngineSettings();
                        SettingsPanelStage = SettingsSmokeStage::AwaitDetach;
                    }
                    else if (SettingsPanelStage == SettingsSmokeStage::AwaitDetach && IsPanelDetached(settings->Key))
                    {
                        ReadySince         = Clock::now();
                        SettingsPanelStage = SettingsSmokeStage::AwaitClose;
                    }
                    else if (SettingsPanelStage == SettingsSmokeStage::AwaitClose)
                    {
                        constexpr auto SettingsPanelDisplayTime = std::chrono::seconds(4);
                        if (Clock::now() - ReadySince < SettingsPanelDisplayTime)
                        {
                            return;
                        }
                        CloseEngineSettings();
                        if (!IsPanelDetached(settings->Key))
                        {
                            if (settings->Visible)
                            {
                                Fail("settings panel remained visible after closing");
                                return;
                            }
                            OpenEngineSettings();
                            SettingsPanelStage = SettingsSmokeStage::AwaitReopen;
                        }
                    }
                    else if (SettingsPanelStage == SettingsSmokeStage::AwaitReopen && IsPanelDetached(settings->Key))
                    {
                        if (!Tetragrama::EditorPlayTransitionTestAccess::RequestWorkspaceReset(*this))
                        {
                            Fail("could not request workspace reset");
                            return;
                        }
                        SettingsPanelStage = SettingsSmokeStage::AwaitReset;
                    }
                    else if (SettingsPanelStage == SettingsSmokeStage::AwaitReset && !IsPanelDetached(settings->Key))
                    {
                        if (settings->Visible)
                        {
                            Fail("settings panel remained visible after resetting the workspace");
                            return;
                        }
                        std::fprintf(stderr, "settings panel detached, closed and reset successfully\n");
                        ReadySince         = {};
                        SettingsPanelStage = SettingsSmokeStage::Complete;
                    }
                    return;
                }
                // Scene opening writes the recent-scenes list. Allow the normal
                // watcher debounce/import delivery to finish before measuring.
                // This is fixture settling, not evidence of race safety.
                if (!Immediate && ReadySince == Clock::time_point{})
                {
                    ReadySince = Clock::now();
                    return;
                }
                if (!Immediate && Clock::now() - ReadySince < std::chrono::seconds(3))
                {
                    return;
                }
                if (FixedWindow && !GeometryRecorded)
                {
                    ZEngine::Applications::RenderFrameState frame = {};
                    if (!CurrentWindow || !CaptureRenderView(frame) || !CurrentWindow->GetWidth() || !CurrentWindow->GetHeight() || !frame.RenderTargetW || !frame.RenderTargetH)
                    {
                        Fail("fixed test geometry is unavailable");
                        return;
                    }
                    InitialFramebufferW   = CurrentWindow->GetWidth();
                    InitialFramebufferH   = CurrentWindow->GetHeight();
                    InitialViewportW      = frame.RenderTargetW;
                    InitialViewportH      = frame.RenderTargetH;
                    InitialResizeSequence = frame.ResizeSequence;
                    GeometryRecorded      = true;
                    std::fprintf(stderr, "play geometry: framebuffer=%ux%u viewport=%ux%u resize_sequence=%llu\n", InitialFramebufferW, InitialFramebufferH, InitialViewportW, InitialViewportH, static_cast<unsigned long long>(InitialResizeSequence));
                }
                AuthoringWorld = Session.Scene();
                AuthoringOwner = AuthoringScene();
                if (!Configuration || Configuration->DefaultSceneName.empty() || !AuthoringOwner->SourcePath.IsValid() || !AuthoringOwner->SourcePath.Stem().Equals(Configuration->DefaultSceneName.c_str()))
                {
                    Fail("configured source scene was not published");
                    return;
                }
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
                if (!AuthorLuaBindings(engine))
                {
                    Fail("could not validate and attach named Lua behaviors through the editor mutation path");
                    return;
                }
#endif
                AuthoringWorld->ForEach<UUIDComponent, TransformComponent>([&](ZEngine::ECS::EntityID id, UUIDComponent& identity, TransformComponent& value) {
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
                    if (identity.Value == MovementFixture::DriftEntity || !AuthoringWorld->GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(id))
                    {
                        return;
                    }
#endif
                    if (Entity.is_nil() && !identity.Value.is_nil())
                    {
                        Entity           = identity.Value;
                        AuthoringEntity  = id;
                        OriginalPosition = value.Position.x;
                    }
                });
                if (Entity.is_nil() || !Session.BeginMutationPhase())
                {
                    Fail("fixture requires an editable entity with UUID and transform");
                    return;
                }
                const auto target            = Session.TargetFor(AuthoringEntity);
                auto       value             = ZEngine::ECS::CaptureLocalTransform(*AuthoringWorld->GetComponent<TransformComponent>(AuthoringEntity));
                value.Position.x            += 1.f;
                const bool transform_edited  = Session.BeginTransform({&target, 1}) && Session.PreviewTransforms({&value, 1}) && Session.Commit();
                AuthoringPosition            = value.Position.x;
                OriginalGrid                 = AuthoringOwner->AuthoredGrid;
                Grid                         = OriginalGrid;
                Grid.Origin.x               += 1.f;
                const bool edited            = transform_edited && Session.SetGridSettings(AuthoringOwner->AuthoredGrid, Grid);
                Session.EndMutationPhase();
                if (!edited || !Session.Dirty() || Session.History().UndoCount() < 2)
                {
                    Fail("could not create unsaved history fixture");
                    return;
                }
                Epoch     = Session.SceneEpoch();
                Revision  = Session.DocumentRevision();
                UndoCount = Session.History().UndoCount();
                RedoCount = Session.History().RedoCount();
                if (Trace)
                {
                    BaselineStarted = Clock::now();
                    Current         = Phase::Baseline;
                    return;
                }
                if (Visual)
                {
                    CycleStarted = Clock::now();
                    Current      = Phase::VisualBefore;
                    return;
                }
                StartCycle(engine);
                return;
            }
            if (PlayCaptureState() == PlayState::Failed || PlayCaptureState() == PlayState::Recovery || PlayCaptureState() == PlayState::ReturnError)
            {
                Fail("transition reported failure");
                return;
            }
            if (!AuthoringIntact())
            {
                Fail("retained authoring data changed during transition");
                return;
            }
            if (Current == Phase::VisualBefore)
            {
                const char* name = VisualBeforeCount == 0 ? "authoring-before-1.ppm" : "authoring-before-2.ppm";
                if (CaptureVisual(name, engine.ScenePublication.Generation()) && ++VisualBeforeCount == 2)
                {
                    StartCycle(engine);
                }
                return;
            }
            if (Current == Phase::VisualAfter)
            {
                if (CaptureVisual("authoring-after.ppm", engine.ScenePublication.Generation()))
                {
                    Finished = true;
                    ZEngine::Engine::RequestClose();
                }
                return;
            }
            if (Current == Phase::Baseline)
            {
                if (Clock::now() - BaselineStarted >= std::chrono::seconds(5))
                {
                    StartCycle(engine);
                }
                return;
            }
            if (Current == Phase::ShutdownPreparation)
            {
                if (PlayCaptureState() == PlayState::Idle)
                {
                    Fail("shutdown preparation ended before the probe");
                    return;
                }
                bool ready = false;
                if (Tetragrama::EditorPlayTransitionTestAccess::CpuWorkSubmitted(*this, &ready))
                {
                    std::fprintf(stderr, "shutdown probe: CPU work submitted, ready=%u\n", static_cast<unsigned>(ready));
                    Finished = true;
                    ZEngine::Engine::RequestClose();
                }
                return;
            }
            if (Current == Phase::ShutdownPlaying)
            {
                if (PlayCaptureState() == PlayState::Idle)
                {
                    Fail("shutdown Play ended before publication");
                    return;
                }
                if (PlayMode() == Mode::Play && Submitted(Generation + 1))
                {
                    if (engine.Scene == AuthoringWorld || !Session.AuthoringSuspended())
                    {
                        Fail("shutdown probe did not bind runtime");
                        return;
                    }
                    std::fprintf(stderr, "shutdown probe: runtime bound and first scene frame submitted\n");
                    Finished = true;
                    ZEngine::Engine::RequestClose();
                }
                return;
            }
            if (Current == Phase::FinalSteady)
            {
                if (Clock::now() - FinalSteadyStarted >= std::chrono::seconds(5))
                {
                    Finished = true;
                    ZEngine::Engine::RequestClose();
                }
                return;
            }
            if (Current == Phase::Cancel)
            {
                if (PlayCaptureState() == PlayState::Idle)
                {
                    FinishCycle(engine, true);
                }
                return;
            }
            if (Current == Phase::CancelDispatched)
            {
                if (PlayCaptureState() == PlayState::Idle)
                {
                    Fail("Play preparation ended before dispatched cancellation");
                    return;
                }
                if (Tetragrama::EditorPlayTransitionTestAccess::CpuWorkSubmitted(*this, &CancelWorkerReady))
                {
                    if (!RequestStop())
                    {
                        Fail("dispatched preparation cancellation rejected");
                        return;
                    }
                    Current = Phase::Cancel;
                }
                return;
            }
            if (Current == Phase::Enter)
            {
                if (PlayCaptureState() == PlayState::Idle)
                {
                    Fail("Play preparation ended before publication");
                    return;
                }
                if (PlayMode() != Mode::Play)
                {
                    return;
                }
                if (!RuntimeIdentityChecked)
                {
                    float initial_position = 0.f;
                    if (engine.Scene == AuthoringWorld || !FindPosition(*engine.Scene, Entity, &initial_position) || initial_position != AuthoringPosition || !Tetragrama::EditorPlayTransitionTestAccess::SnapshotGridMatches(*this, Grid))
                    {
                        Fail("runtime did not reconstruct the unsaved authoring values");
                        return;
                    }
                    RuntimeIdentityChecked = true;
                }
                if (!Submitted(Generation + 1, 1, &RuntimeFirstSubmission, &RuntimeFirstTimeline))
                {
                    return;
                }
                if (ResourceEvidence && !RuntimeGpuCompletion)
                {
                    if (!engine.Device || !engine.Device->SwapchainPtr || !engine.Device->SwapchainPtr->RenderTimeline || !RuntimeFirstTimeline)
                    {
                        Fail("first runtime submission has no render timeline");
                        return;
                    }
                    uint64_t completed = 0;
                    if (vkGetSemaphoreCounterValue(engine.Device->LogicalDevice, engine.Device->SwapchainPtr->RenderTimeline->GetHandle(), &completed) != VK_SUCCESS)
                    {
                        Fail("cannot observe first runtime GPU completion");
                        return;
                    }
                    if (completed < RuntimeFirstTimeline)
                    {
                        return;
                    }
                    RuntimeGpuCompletion = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
                }
                if (engine.Scene == AuthoringWorld || engine.ScenePublication.Generation() != Generation + 1 || !Session.AuthoringSuspended() || !FindPosition(*engine.Scene, Entity, &PausedPosition))
                {
                    Fail("runtime publication or entity invalid");
                    return;
                }
                if (PausedPosition <= AuthoringPosition)
                {
                    return; // Observe a real runtime tick before testing Pause.
                }
                RuntimeId = Tetragrama::EditorPlayTransitionTestAccess::Resources(*this);
                Reader    = engine.RenderResourceManager->AcquireSceneResourceLease(RuntimeId, Generation + 1);
                if (!Reader)
                {
                    Fail("could not retain runtime reader");
                    return;
                }
                if (ExpectedMaterials && !Tetragrama::EditorPlayTransitionTestAccess::RetainedMaterialCountMatches(*this, ExpectedMaterials))
                {
                    Fail("retained material count differs from the fixture");
                    return;
                }
                if (!RequestPause())
                {
                    Fail("could not pause runtime");
                    return;
                }
                PausedUpdates = 0;
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
                PausedLuaUpdates = MovementFixture::Observations.Updates;
                if (!FindPosition(*engine.Scene, MovementFixture::DriftEntity, &PausedDriftPosition) || PausedDriftPosition <= MovementFixture::DriftStartX)
                {
                    Fail("second Lua behavior did not run before Pause");
                    return;
                }
#endif
                Current = Phase::Pause;
                return;
            }
            if (Current == Phase::Pause)
            {
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
                if (MovementFixture::Observations.Updates != PausedLuaUpdates)
                {
                    Fail("Lua ran while paused");
                    return;
                }
                float drift = 0.f;
                if (!FindPosition(*engine.Scene, MovementFixture::DriftEntity, &drift) || drift != PausedDriftPosition)
                {
                    Fail("second Lua behavior ran while paused");
                    return;
                }
#endif
                float position = 0.f;
                if (PlayMode() != Mode::Paused || !FindPosition(*engine.Scene, Entity, &position) || position != PausedPosition)
                {
                    Fail("paused runtime advanced");
                    return;
                }
                if (++PausedUpdates >= 3 && (!Visual || CaptureVisual("runtime-paused.ppm", Generation + 1)))
                {
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
                    MovementFixture::FaultOnNextUpdate = FaultLastLuaStep && Completed + 1 == Cycles + Warmup;
#endif
                    if (!RequestStep())
                    {
                        Fail("single step rejected");
                        return;
                    }
                    Current = Phase::Step;
                }
                return;
            }
            if (Current == Phase::Step)
            {
                float position = 0.f;
                float expected = PausedPosition + MovementFixture::StepDelta;
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
                if (MovementFixture::Observations.Updates != PausedLuaUpdates + 1)
                {
                    Fail("Lua did not run exactly once on Step");
                    return;
                }
                const bool expected_fault = FaultLastLuaStep && Completed + 1 == Cycles + Warmup;
                if (!engine.RuntimeServices || engine.RuntimeServices->Failed() != expected_fault)
                {
                    Fail("unexpected Lua step failure state");
                    return;
                }
                if (expected_fault)
                {
                    expected = PausedPosition;
                }
                float      drift          = 0.f;
                const auto expected_drift = PausedDriftPosition + (expected_fault ? 0.f : MovementFixture::DriftDelta);
                if (!FindPosition(*engine.Scene, MovementFixture::DriftEntity, &drift) || drift != expected_drift)
                {
                    Fail("second Lua behavior applied an unexpected displacement");
                    return;
                }
#endif
                if (PlayMode() != Mode::Paused || !FindPosition(*engine.Scene, Entity, &position) || position != expected)
                {
                    Fail("single step did not run exactly once");
                    return;
                }
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
                if (expected_fault)
                {
                    std::fprintf(stderr, "gameplay parity: editor Lua fault paused without movement\n");
                }
                else
#endif
                {
                    MovementFixture::PrintObservation("editor", PausedPosition, position);
                }
                if (!RequestStop())
                {
                    Fail("Stop request rejected");
                    return;
                }
                Current = Phase::Return;
                return;
            }
            if (Current == Phase::Return)
            {
                if (PlayCaptureState() != PlayState::Retiring)
                {
                    return;
                }
                if (engine.Scene != AuthoringWorld || Session.AuthoringSuspended() || engine.ScenePublication.Generation() != Generation + 2)
                {
                    Fail("return did not restore authoring binding");
                    return;
                }
                HeldUpdates = 0;
                Current     = Phase::HeldReader;
                return;
            }
            if (Current == Phase::HeldReader)
            {
                ResourceManager::SceneResourcePreparationResult result = {};
                if (PlayCaptureState() != PlayState::Retiring || !engine.RenderResourceManager->PollSceneResourcePreparation(RuntimeId, &result))
                {
                    Fail("runtime resources retired while a reader was held");
                    return;
                }
                if (++HeldUpdates >= 4 && Submitted(Generation + 2))
                {
                    Reader.Reset();
                    Current = Phase::Drain;
                }
                return;
            }
            if (Current == Phase::Drain && PlayCaptureState() == PlayState::Idle)
            {
                ResourceManager::SceneResourcePreparationResult result = {};
                if (engine.RenderResourceManager->PollSceneResourcePreparation(RuntimeId, &result))
                {
                    Fail("runtime resources survived retirement");
                    return;
                }
                FinishCycle(engine, false);
            }
        }
    };

#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
    struct LuaAuthoringEditor final : Tetragrama::Editor
    {
        void OnInitialized() override
        {
            Editor::OnInitialized();
            (void) MovementFixture::Keyboard.Bind(*ZEngine::Engine::GetContext()->InputManager);
        }

        void OnRenderUI() override
        {
            Editor::OnRenderUI();
            auto*                                    ctx    = RenderPipeline ? RenderPipeline->ZUICtx : nullptr;
            ZEngine::Core::Maths::Geometry::Viewport bounds = {};
            if (PlayMode() != Mode::Edit && GizmoViewport.ReadBounds(ctx, bounds))
            {
                constexpr float ToolbarClearance = 36.f;
                ZEngine::Tests::GameplayStatusOverlay::Draw(*ctx, bounds.Origin.x, bounds.Origin.y + ToolbarClearance * ctx->UIScale, bounds.Size.x);
            }
        }
    };
#endif

    bool ParseCount(const char* text, uint32_t* output)
    {
        const std::string_view value(text);
        const auto             parsed = std::from_chars(value.data(), value.data() + value.size(), *output);
        return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && *output <= 100000;
    }
} // namespace

int main(int argc, char** argv)
{
    constexpr int      AuthorArgumentCount            = 4;
    constexpr int      RequiredArgumentCount          = 5;
    constexpr int      ModeArgumentIndex              = 5;
    constexpr int      ExpectedDrawsArgumentIndex     = 6;
    constexpr int      ExpectedMaterialsArgumentIndex = 7;
    constexpr int      MaximumArgumentCount           = ExpectedMaterialsArgumentIndex + 1;
    constexpr int      AuthorProjectArgumentIndex     = 2;
    constexpr int      AuthorEvidenceArgumentIndex    = 3;
    constexpr int      EvidenceArgumentIndex          = 2;
    constexpr int      CyclesArgumentIndex            = 3;
    constexpr int      WarmupArgumentIndex            = 4;
    constexpr int      FailureExitCode                = 2;
    constexpr uint32_t MinimumRetentionWarmups        = 8;

#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
    const bool author = argc == AuthorArgumentCount && std::string_view(argv[1]) == "--author";
#else
    constexpr bool author = false;
#endif
    if (!author && (argc < RequiredArgumentCount || argc > MaximumArgumentCount))
    {
        std::fprintf(
            stderr,
            "usage: PlayLifecycleProcess project.json evidence-directory measured-cycles warmup-cycles [trace|trace-visible|zero-retention|resources|resources-visible|immediate|shutdown-preparing|shutdown-playing|visual|visual-unlit [expected-draws [expected-materials]]]\nRequires desktop Vulkan and ZENGINE_ASSET_ROOT; never saves the project. Trace is intended for short runs and fails if the bounded capture is incomplete. trace-visible and resources-visible wait for a visible window on macOS. Zero-retention requires at least eight warmup cycles and checks "
            "warmed "
            "allocation/pin baselines. Resources records "
            "process-lifetime allocator peaks and configured ceilings. Immediate starts as soon as the first scene is rendered. Shutdown modes terminate with submitted preparation work or an active runtime frame. Visual requires one measured cycle and no warmup.\n");
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
        std::fprintf(stderr, "Interactive prototype: GameplayParityEditor --author project.json log-directory\n");
#endif
        return FailureExitCode;
    }
    const bool trace_visible      = argc > ModeArgumentIndex && std::string_view(argv[ModeArgumentIndex]) == "trace-visible";
    const bool trace              = argc > ModeArgumentIndex && (std::string_view(argv[ModeArgumentIndex]) == "trace" || trace_visible);
    const bool zero_retention     = argc > ModeArgumentIndex && std::string_view(argv[ModeArgumentIndex]) == "zero-retention";
    const bool resources_visible  = argc > ModeArgumentIndex && std::string_view(argv[ModeArgumentIndex]) == "resources-visible";
    const bool resources          = argc > ModeArgumentIndex && (std::string_view(argv[ModeArgumentIndex]) == "resources" || resources_visible);
    const bool immediate          = argc > ModeArgumentIndex && std::string_view(argv[ModeArgumentIndex]) == "immediate";
    const bool shutdown_preparing = argc > ModeArgumentIndex && std::string_view(argv[ModeArgumentIndex]) == "shutdown-preparing";
    const bool shutdown_playing   = argc > ModeArgumentIndex && std::string_view(argv[ModeArgumentIndex]) == "shutdown-playing";
    const bool unlit_visual       = argc > ModeArgumentIndex && std::string_view(argv[ModeArgumentIndex]) == "visual-unlit";
    const bool visual             = argc > ModeArgumentIndex && (std::string_view(argv[ModeArgumentIndex]) == "visual" || unlit_visual);
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
    const bool lua_fault = argc > ModeArgumentIndex && std::string_view(argv[ModeArgumentIndex]) == "lua-last-step-fault";
#else
    constexpr bool lua_fault = false;
#endif
    if (argc > ModeArgumentIndex && !trace && !zero_retention && !resources && !immediate && !shutdown_preparing && !shutdown_playing && !visual && !lua_fault)
    {
        return FailureExitCode;
    }
#if !ZENGINE_PROFILING || ZENGINE_TRACY
    if (trace)
    {
        std::fprintf(stderr, "trace requires the lightweight profiler\n");
        return FailureExitCode;
    }
#endif
#if !ZENGINE_PROFILING
    if (resources_visible)
    {
        std::fprintf(stderr, "resources-visible requires window visibility profiling\n");
        return FailureExitCode;
    }
#endif
#ifndef __APPLE__
    if (trace_visible || resources_visible)
    {
        std::fprintf(stderr, "visible modes require macOS window visibility tracking\n");
        return FailureExitCode;
    }
#endif
    uint32_t cycles = 0, warmup = 0, expected_draws = 0, expected_materials = 0;
    if (!author && (!ParseCount(argv[CyclesArgumentIndex], &cycles) || !cycles || !ParseCount(argv[WarmupArgumentIndex], &warmup) || (zero_retention && warmup < MinimumRetentionWarmups) || (visual && (cycles != 1 || warmup != 0)) || (argc > ExpectedDrawsArgumentIndex && (!ParseCount(argv[ExpectedDrawsArgumentIndex], &expected_draws) || !expected_draws || expected_draws > ResourceManager::SceneDrawCapacity)) ||
                    (argc == MaximumArgumentCount && (!ParseCount(argv[ExpectedMaterialsArgumentIndex], &expected_materials) || !expected_materials || expected_materials > ResourceManager::FrameMaterialCapacity || expected_materials > expected_draws))))
    {
        return FailureExitCode;
    }
    std::error_code             error   = {};
    const char*                 project = argv[author ? AuthorProjectArgumentIndex : 1];
    const std::filesystem::path evidence(argv[author ? AuthorEvidenceArgumentIndex : EvidenceArgumentIndex]);
    std::filesystem::create_directories(evidence, error);
    if (error || (!author && (std::filesystem::exists(evidence / "play-cycles.csv") || (resources && std::filesystem::exists(evidence / "play-resources.csv")))))
    {
        return FailureExitCode;
    }
    std::ofstream samples = {};
    if (!author)
    {
        samples.open(evidence / "play-cycles.csv");
    }
    if (!author && !samples)
    {
        return FailureExitCode;
    }
    ZEngine::Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZGiga(8ULL), ZEngine::Core::Memory::MemoryBudgetConfig::Editor());
#if ZENGINE_PROFILING
    ZEngine::Profiling::MemoryProfiler::Initialize(&memory.BootstrapArena);
#endif
    ZEngine::Helpers::ThreadPoolHelper::Initialize();
    ZEngine::Core::Memory::ArenaAllocator logging = {};
    memory.CreateBudgetedArena(memory.Budget.Logging, &logging);
    ZEngine::Logging::LoggerConfiguration configuration = {};
    configuration.OutputDirectory                       = evidence.string();
    ZEngine::Logging::Logger::Initialize(&logging, configuration);
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
    MovementFixture::AuthoringManifestPath = ZEngine::Core::VFS::VFSPath::Parse(ZEngine::Gameplay::DefaultLuaManifestPath).Value();
    if (author)
    {
        auto* editor                = ZPushStructCtor<LuaAuthoringEditor>(&memory.BootstrapArena);
        editor->ConfigFile          = project;
        editor->EnableRenderOverlay = true;
        const bool configured       = editor->ConfigureLuaAuthoring(MovementFixture::AuthoringManifestPath) && MovementFixture::ConfigurePlayable(*editor);
        if (configured)
        {
            editor->Initialize(&memory);
            editor->Run();
            editor->Shutdown();
            editor->OnClosed();
        }
        editor->~LuaAuthoringEditor();
        ZEngine::Logging::Logger::Dispose();
        memory.Shutdown();
        return configured ? 0 : FailureExitCode;
    }
#endif
    auto* app                               = ZPushStructCtor<LifecycleEditor>(&memory.BootstrapArena);
    app->ConfigFile                         = project;
    app->WindowCfg.WaitForVisibleTestWindow = trace_visible || resources_visible;
    app->FixedWindow                        = trace_visible || resources_visible;
    app->EnableRenderOverlay                = true;
    app->Cycles                             = cycles;
#if defined(ZENGINE_LUA_MOVEMENT_FIXTURE)
    app->FaultLastLuaStep = lua_fault;
    if (!app->ConfigureLuaAuthoring(MovementFixture::AuthoringManifestPath))
    {
        return FailureExitCode;
    }
#endif
    app->Warmup             = warmup;
    app->ExpectedDraws      = expected_draws;
    app->ExpectedMaterials  = expected_materials;
    app->Trace              = trace;
    app->ResourceEvidence   = resources;
    app->ZeroRetention      = zero_retention;
    app->Immediate          = immediate;
    app->ShutdownPreparing  = shutdown_preparing;
    app->ShutdownPlaying    = shutdown_playing;
    app->Visual             = visual;
    app->SettingsPanelSmoke = std::getenv("ZENGINE_SETTINGS_PANEL_SMOKE") != nullptr;
    app->SceneViewMode      = unlit_visual ? ZEngine::Rendering::SceneViewMode::Unlit : ZEngine::Rendering::SceneViewMode::Lit;
    app->EvidenceDirectory  = evidence;
    app->Samples            = std::move(samples);
    app->Samples << "cycle,phase,operation,elapsed_ms,generation_before,generation_after,start_ns,end_ns,cancel_worker_ready,first_submission_ns,first_gpu_completion_observed_ns\n";
    if (!MovementFixture::Configure(*app))
    {
        std::fprintf(stderr, "could not configure trusted runtime system\n");
        return FailureExitCode;
    }
#if ZENGINE_PROFILING && !ZENGINE_TRACY
    // Start while writers are quiescent. SceneLoad includes Play scopes and
    // frame timings, and excludes profiling names backed by temporary buffers.
    if (trace && !ZEngine::Profiling::ProfilerBuffer::StartTimedCapture(trace_visible ? 45000 : 30000, "SceneLoad."))
    {
        std::fprintf(stderr, "could not start diagnostic capture\n");
        return FailureExitCode;
    }
#endif
    app->Initialize(&memory);
    if (zero_retention)
    {
        ZEngine::Managers::AssetManager::Instance()->CpuRetention.store(ZEngine::Managers::AssetManager::CpuCacheRetention::ZeroRetention);
    }
    app->Run();
#if ZENGINE_PROFILING && !ZENGINE_TRACY
    if (trace)
    {
        ZEngine::Profiling::ProfilerBuffer::StopCapture();
        const auto dropped  = ZEngine::Profiling::ProfilerBuffer::CaptureDropped();
        const bool expired  = ZEngine::Profiling::ProfilerBuffer::CaptureDeadlinePassed();
        const bool exported = ZEngine::Profiling::ProfilerBuffer::WriteCaptureCsv((evidence / "play-trace.csv").string().c_str());
        std::fprintf(stderr, "play trace: records=%u dropped=%u expired=%u exported=%u\n", ZEngine::Profiling::ProfilerBuffer::CaptureCount(), dropped, static_cast<unsigned>(expired), static_cast<unsigned>(exported));
        if (dropped || expired || !exported)
        {
            app->Failed = true;
        }
    }
#endif
    app->Shutdown();
    const bool passed = app->Finished && !app->Failed;
    app->OnClosed();
    app->~LifecycleEditor();
    ZEngine::Logging::Logger::Dispose();
    memory.Shutdown();
    return passed ? 0 : 1;
}
