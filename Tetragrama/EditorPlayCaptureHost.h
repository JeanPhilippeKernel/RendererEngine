#pragma once
#include <Tetragrama/EditorPlayAdmission.h>
#include <Tetragrama/EditorPlayPreparation.h>
#include <Tetragrama/EditorPlayReturnResources.h>
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/Importers/ImportCoordinator.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/Rendering/Scenes/SceneResourcePreparation.h>

namespace Tetragrama
{
    inline constexpr char PLAY_WATCH_LOSS_MESSAGE[] = "Project changes were lost. Return to Edit, save your work, restart the editor, and review or reimport project assets before retrying.";

    /// Owns the retained-authoring Play lifecycle and its prepared resources.
    /// Publication requires admitted services and reserved return capacity.
    class EditorPlayCaptureHost final
    {
    public:
        enum class State : uint8_t
        {
            Idle,
            PreparingResources,
            Capturing,
            WaitingResources,
            Ready,
            Playing,
            Returning,
            ReturnError,
            Retiring,
            Failed,
            Cancelling,
            Recovery
        };
        enum class EntryResult : uint8_t
        {
            Waiting,
            Ready,
            Rejected
        };
        [[nodiscard]] bool                        Begin(EditorSession&, EditorScene&, ZEngine::EngineContext&, const ZEngine::ECS::SceneComponentSchemaRegistry&, size_t working_bytes, const ZEngine::Managers::AssetCacheLease*, const ZEngine::Managers::AssetCacheLease*, ZEngine::Managers::AssetManager&, ZEngine::ECS::SceneDiagnostics*);
        void                                      Pump(const ZEngine::Rendering::Scenes::SceneInitialView&, ZEngine::ECS::SceneDiagnostics*, const ZEngine::Applications::RenderFrameState* current_view = nullptr);
        void                                      TagAuthoringFrame(ZEngine::Applications::RenderFrameState&) const;
        [[nodiscard]] bool                        Cancel();
        [[nodiscard]] bool                        RetryRecovery();
        /// Reserves only a CPU mailbox slot for the eventual authoring frame.
        /// GPU return resources, service capacity and retirement remain separate.
        [[nodiscard]] bool                        ReserveReturnFrameSlot(const ZEngine::Applications::RenderFrameState&);
        /// Reserves one preparation slot, but not its eventual GPU allocations.
        [[nodiscard]] bool                        ReserveReturnResourceSlot();
        /// Prepares the retained authoring frame's GPU resources in the reserved slot.
        [[nodiscard]] bool                        BeginReturnResources(const ZEngine::Rendering::Scenes::SceneInitialView&);
        /// Reserves a bounded service for explicitly supplied trusted systems.
        [[nodiscard]] bool                        PrepareRuntimeServices(std::span<const ZEngine::ECS::SystemFn>, uint32_t max_commands);
        [[nodiscard]] bool                        PrepareRegisteredRuntimeServices();
        [[nodiscard]] bool                        ReserveRuntimeFrameSlot(const ZEngine::Applications::RenderFrameState&);
        /// Point-in-time assessment; never yields permission to switch worlds.
        [[nodiscard]] bool                        InspectAdmission(EditorPlayAdmissionReport*, ZEngine::ECS::SceneDiagnostics*, const ZEngine::Applications::RenderFrameState* current_view);
        /// Progress the remaining reservations for a public Enter request.
        [[nodiscard]] EntryResult                 PrepareEntry(const ZEngine::Applications::RenderFrameState&, EditorPlayAdmissionReport*, ZEngine::ECS::SceneDiagnostics*);
        [[nodiscard]] bool                        Enter(const ZEngine::Applications::RenderFrameState&, EditorPlayAdmissionReport*, ZEngine::ECS::SceneDiagnostics*);
        [[nodiscard]] bool                        PauseRuntime();
        [[nodiscard]] bool                        ResumeRuntime();
        [[nodiscard]] bool                        StepRuntime();
        /// True means Stop was accepted, including an asynchronous return.
        [[nodiscard]] bool                        StopRuntime(const ZEngine::Applications::RenderFrameState&);
        void                                      RouteRuntimeInput(const ZEngine::Input::InputFrame&, bool granted) noexcept;
        [[nodiscard]] EditorPlayCoordinator::Mode Mode() const noexcept;
        [[nodiscard]] bool                        ShouldSimulate() const noexcept;
        [[nodiscard]] bool                        ShouldStepSimulation() const noexcept;
        [[nodiscard]] bool                        RuntimeActive() const noexcept;
        /// Run active behavior maintenance at a safe owner-thread boundary.
        [[nodiscard]] bool                        MaintainBehavior(void* request) noexcept;
        /// Clean retained authoring can close directly; shutdown joins readers
        /// before detaching the runtime world and releasing its owners.
        [[nodiscard]] bool                        CanCloseCleanAuthoring() const;
        [[nodiscard]] bool                        RuntimeHealthy() const noexcept;
        [[nodiscard]] EditorScene*                RetainedAuthoring() const noexcept
        {
            return m_authoring;
        }
        [[nodiscard]] bool SnapshotReadingAuthoring() const noexcept
        {
            return m_cpu_work.Stage == CpuStage::Snapshot;
        }
        [[nodiscard]] bool ExternalChangesPending() const noexcept
        {
            return (static_cast<bool>(m_watch_deferral) && m_watch_deferral.Changed()) || m_source_freeze.Changed();
        }
        [[nodiscard]] bool ExternalChangesLost() const noexcept
        {
            return static_cast<bool>(m_watch_deferral) && m_watch_deferral.Overflowed();
        }
        /// Observe the retained Play watch revision without draining deferred events.
        [[nodiscard]] bool ExternalChangesRevision(uint64_t* revision) const noexcept
        {
            return m_state == State::Playing && m_watch_deferral.Revision(revision);
        }
        /// Check that Play still has a frozen source and reliable watcher coverage.
        [[nodiscard]] bool ExternalWatchHasCoverage() const noexcept
        {
            return m_state == State::Playing && m_assets && m_source_freeze.StillHeldFor(*m_assets) && !m_source_freeze.Changed() && m_watch_deferral.HasCoverage();
        }
        void                                                                                OnSingleSimulationStepCompleted();
        [[nodiscard]] ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId ActiveSceneResources() const noexcept;
        /// Render and background workers and submission callbacks have joined; RRM still lives.
        void                                                                                ShutdownAfterReadersJoined();
        [[nodiscard]] State                                                                 Status() const noexcept
        {
            return m_state;
        }
        /// Failed preparation has completed cleanup; its diagnostic remains available.
        [[nodiscard]] bool BlocksSceneReplacement() const noexcept
        {
            return m_state != State::Idle && m_state != State::Failed;
        }
        [[nodiscard]] const EditorSceneCandidate* Candidate() const noexcept
        {
            return m_preparation.Candidate();
        }

    private:
        friend struct EditorPlayTransitionTestAccess;
        enum class CpuStage : uint8_t
        {
            None,
            Snapshot,
            Candidate,
            Validate
        };
        struct CpuWork
        {
            CpuStage                                             Stage               = CpuStage::None;
            ZEngine::ECS::SceneStorageLease                      Storage             = {};
            std::unique_ptr<ZEngine::ECS::SceneInstance>         Snapshot            = {};
            ZEngine::Helpers::Scope<EditorSceneCandidate>        Candidate           = {};
            const ZEngine::ECS::Scene*                           Source              = nullptr;
            const ZEngine::ECS::SceneComponentSchemaRegistry*    Schemas             = nullptr;
            ZEngine::ECS::SceneDocumentSettingsView              Settings            = {};
            ZEngine::Core::VFS::VFSPath                          SourcePath          = {};
            ZEngine::Managers::AssetManager*                     Assets              = nullptr;
            EditorSceneCandidate*                                ValidationCandidate = nullptr;
            const ZEngine::Managers::AssetManager::SourceFreeze* Freeze              = nullptr;
            const ZEngine::Managers::AssetCacheLease*            First               = nullptr;
            const ZEngine::Managers::AssetCacheLease*            Second              = nullptr;
            size_t                                               WorkingBytes        = 0;
            ZEngine::ECS::SceneDiagnostics                       Diagnostics         = {};
            PlaySceneCapabilities                                Capabilities        = {};
            PaddedAtomic<bool>                                   Ready               = {};
            PaddedAtomic<bool>                                   Cancelled           = {};
            bool                                                 Submitted           = false;
            bool                                                 Succeeded           = false;
        };
        static void                                                                InspectCpuOverlap(const ZEngine::EngineContext&, const EditorScene&, const ZEngine::Managers::AssetManager&, const EditorSceneCandidate*, EditorPlayAdmissionReport&);
        static void                                                                RunCpuWork(void*);
        void                                                                       PumpCpuWork(ZEngine::ECS::SceneDiagnostics*);
        void                                                                       ResetCpuWork();
        [[nodiscard]] bool                                                         BeginReturnResourcesImpl(const ZEngine::Rendering::Scenes::SceneInitialView&, bool validate_assets);
        [[nodiscard]] bool                                                         InspectAdmissionImpl(EditorPlayAdmissionReport*, ZEngine::ECS::SceneDiagnostics*, const ZEngine::Applications::RenderFrameState*, bool validate_assets);
        [[nodiscard]] bool                                                         PublishPreparedRuntime(const ZEngine::Applications::RenderFrameState&, bool assets_validated = false);
        [[nodiscard]] bool                                                         PublishPreparedReturn(const ZEngine::Applications::RenderFrameState&);
        [[nodiscard]] bool                                                         AdvanceReturn(const ZEngine::Applications::RenderFrameState*, ZEngine::ECS::SceneDiagnostics*);
        void                                                                       FailReturn(ZEngine::ECS::SceneDiagnostics*);
        void                                                                       PumpRetirement();
        void                                                                       Fail();
        void                                                                       FinishCancellation();
        EditorPlayPreparation                                                      m_preparation                = {};
        CpuWork                                                                    m_cpu_work                   = {};
        ZEngine::ECS::RuntimeWorldServices                                         m_services                   = {};
        EditorPlayReturnResources                                                  m_return_resources           = {};
        ZEngine::Applications::AppRenderPipeline::PreparedFrameState               m_return_frame               = {};
        ZEngine::Applications::AppRenderPipeline::PreparedFrameState               m_runtime_frame              = {};
        ZEngine::Rendering::RenderResourceManager::ScenePreparationSlotReservation m_return_resource_slot       = {};
        ZEngine::Importers::ImportCoordinator::DispatchPause                       m_import_pause               = {};
        ZEngine::Managers::AssetManager::SourceLoadPause                           m_source_load_pause          = {};
        ZEngine::Managers::AssetManager::SourceFreeze                              m_source_freeze              = {};
        ZEngine::Core::VFS::VFSWatchDeferral                                       m_watch_deferral             = {};
        ZEngine::Helpers::Scope<EditorSceneCandidate>                              m_candidate                  = {};
        ZEngine::EngineContext*                                                    m_engine                     = nullptr;
        EditorSession*                                                             m_session                    = nullptr;
        EditorScene*                                                               m_authoring                  = nullptr;
        ZEngine::Managers::AssetManager*                                           m_assets                     = nullptr;
        ZEngine::Applications::AppRenderPipeline*                                  m_pipeline                   = nullptr;
        ZEngine::ECS::SceneRequestId                                               m_request                    = {};
        PlaySceneCapabilities                                                      m_capabilities               = {};
        uint64_t                                                                   m_generation                 = 0;
        uint64_t                                                                   m_capture_ticket             = 0;
        State                                                                      m_state                      = State::Idle;
        bool                                                                       m_failure_after_cleanup      = false;
        bool                                                                       m_capabilities_ready         = false;
        const EditorSceneCandidate*                                                m_validated_candidate        = nullptr;
        bool                                                                       m_services_prepared          = false;
        bool                                                                       m_return_frame_has_resources = false;
        bool                                                                       m_runtime_retired            = false;
        bool                                                                       m_return_release_started     = false;
    };
} // namespace Tetragrama
