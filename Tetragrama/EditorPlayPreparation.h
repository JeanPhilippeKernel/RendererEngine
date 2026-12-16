#pragma once
#include <Tetragrama/EditorPlayCoordinator.h>
#include <Tetragrama/EditorSceneCandidate.h>
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/ECS/RuntimeWorldServices.h>
#include <ZEngine/ECS/SceneDocument.h>
#include <ZEngine/ECS/SceneInstance.h>
#include <ZEngine/Rendering/Scenes/AuthoringFrameMaterialCapture.h>
#include <array>
#include <memory>

namespace ZEngine
{
    struct EngineContext;
}
namespace ZEngine::Managers
{
    struct AssetManager;
}
namespace ZEngine::Importers
{
    class ImportCoordinator;
}
namespace ZEngine::Applications
{
    struct AppRenderPipeline;
    struct RenderFrameState;
    struct GameApplication;
} // namespace ZEngine::Applications

namespace Tetragrama
{
    class EditorSession;
    struct EditorScene;

    /// Owner-thread preparation of an isolated, unpublished Play snapshot.
    /// The session, scene owner and engine must outlive this object. They must
    /// remain quiescent until cancellation or a future host transfers ownership.
    /// This is not dual-world admission, service activation or publication.
    class EditorPlayPreparation final
    {
    public:
        EditorPlayPreparation() = default;
        ~EditorPlayPreparation();
        EditorPlayPreparation(const EditorPlayPreparation&)                                      = delete;
        EditorPlayPreparation&                           operator=(const EditorPlayPreparation&) = delete;

        /// Capture after cancelling the current interaction. If admitted, request
        /// is returned even on failure so its terminal result can be inspected.
        /// Preconditions rejected before admission leave request unchanged.
        [[nodiscard]] bool                               Begin(EditorSession& session, EditorScene& owner, ZEngine::EngineContext& engine, const ZEngine::ECS::SceneComponentSchemaRegistry& schemas, size_t working_bytes, ZEngine::ECS::SceneRequestId* request, ZEngine::ECS::SceneDiagnostics* diagnostics, bool defer_snapshot = false);
        /// Retain exact CPU versions from quiescent authoring owners. This does
        /// not validate that they cover the scene or establish GPU versions.
        [[nodiscard]] bool                               RetainCpuVersions(const ZEngine::Managers::AssetCacheLease* first, const ZEngine::Managers::AssetCacheLease* second, ZEngine::ECS::SceneDiagnostics* diagnostics);
        /// Prepare CPU render bindings with an arbitrary resolver. This does not
        /// prove version identity and is not sufficient for Play activation.
        [[nodiscard]] bool                               PrepareCandidate(const EditorSceneAssetResolver& assets, ZEngine::ECS::SceneDiagnostics* diagnostics, const EditorSceneCandidateLimits& limits = {});
        /// Resolve only CPU asset versions retained by the snapshot.
        [[nodiscard]] bool                               PrepareRetainedCandidate(ZEngine::Managers::AssetManager& assets, ZEngine::ECS::SceneDiagnostics* diagnostics, const EditorSceneCandidateLimits& limits = {});
        /// Point-in-time check; it does not seal future reimports or admit Play.
        [[nodiscard]] bool                               ValidateRetainedCandidate(ZEngine::Managers::AssetManager& assets, ZEngine::ECS::SceneDiagnostics* diagnostics);
        /// Check the suspended owner's bindings even while the candidate is external.
        /// The owner thread must call this before using captured service pointers.
        [[nodiscard]] bool                               AuthoringIntact() const;
        /// Prepare only against the still-owned unpublished candidate.
        [[nodiscard]] bool                               PrepareRuntimeServices(ZEngine::ECS::RuntimeWorldServices&, std::span<const ZEngine::ECS::SystemFn>, uint32_t max_commands);
        /// Capture B's initial frame under its exact future publication generation.
        [[nodiscard]] bool                               PrepareRuntimeFrame(const ZEngine::Applications::RenderFrameState&, ZEngine::Applications::AppRenderPipeline::PreparedFrameState*);
        /// Transfer the isolated snapshot to exclusive candidate preparation.
        [[nodiscard]] bool                               TakeSnapshot(ZEngine::ECS::SceneRequestId request, std::unique_ptr<ZEngine::ECS::SceneInstance>* output);
        /// Return the same snapshot after all external users have joined.
        [[nodiscard]] bool                               ReturnSnapshot(ZEngine::ECS::SceneRequestId request, std::unique_ptr<ZEngine::ECS::SceneInstance>& snapshot);
        /// Transfer the candidate to exclusive preparation work. The caller must
        /// keep this owner alive and report cleanup after every external user drains.
        [[nodiscard]] bool                               TakeCandidate(ZEngine::ECS::SceneRequestId request, ZEngine::Helpers::Scope<EditorSceneCandidate>* output);
        /// Queue capture only after the external candidate's instance input is
        /// complete. Its owner must keep it alive until the result is terminal.
        [[nodiscard]] bool                               BeginExternalFrameCapture(ZEngine::ECS::SceneRequestId, EditorSceneCandidate&, ZEngine::Applications::AppRenderPipeline&, ZEngine::Managers::AssetManager&, uint64_t* ticket, ZEngine::ECS::SceneDiagnostics*);
        /// Tag a main-thread authoring snapshot after suspension; stale or
        /// different-generation frame payloads cannot consume the capture.
        [[nodiscard]] bool                               TagAuthoringFrame(ZEngine::Applications::RenderFrameState&) const;
        [[nodiscard]] bool                               PollExternalFrameCapture(ZEngine::Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome*) const noexcept;
        /// Reclaim the same candidate after exclusive preparation has joined.
        [[nodiscard]] bool                               ReturnCandidate(ZEngine::ECS::SceneRequestId request, ZEngine::Helpers::Scope<EditorSceneCandidate>& candidate);
        /// Only after cancelled/failed external work and all its users have drained.
        [[nodiscard]] bool                               FinishExternalCleanup(ZEngine::ECS::SceneRequestId request);
        [[nodiscard]] bool                               Cancel();
        /// Retry only after the external conflict has been resolved.
        [[nodiscard]] bool                               RetryRecovery();
        /// After Stop commits, retain B until its GPU preparation and readers
        /// drain. Returns true only after its world and request are retired.
        [[nodiscard]] bool                               RetireReturnedCandidate();
        /// Shutdown only, after external owners and render callbacks have joined.
        /// The authoring session is being destroyed, so it need not be resumed.
        [[nodiscard]] bool                               AbandonAfterReadersJoined();
        [[nodiscard]] bool                               Poll(ZEngine::ECS::SceneRequestId request, ZEngine::ECS::SceneLoadResult* out) const noexcept;
        [[nodiscard]] bool                               Acknowledge(ZEngine::ECS::SceneRequestId request) noexcept;
        [[nodiscard]] EditorPlayCoordinator::Mode        Mode() const noexcept;
        [[nodiscard]] const ZEngine::ECS::SceneInstance* Snapshot() const noexcept;
        [[nodiscard]] const EditorSceneCandidate*        Candidate() const noexcept;

    private:
        friend class EditorPlayCaptureHost;
        friend struct EditorPlayTransitionTestAccess;
        /// Host-only capture defers the CPU closure check until sources freeze.
        /// The capture and resource preparation still verify their GPU identities.
        [[nodiscard]] bool                                              BeginExternalFrameCaptureForHost(ZEngine::ECS::SceneRequestId, EditorSceneCandidate&, ZEngine::Applications::AppRenderPipeline&, uint64_t* ticket);
        [[nodiscard]] bool                                              BeginExternalFrameCaptureImpl(ZEngine::ECS::SceneRequestId, EditorSceneCandidate&, ZEngine::Applications::AppRenderPipeline&, uint64_t* ticket, ZEngine::Managers::AssetManager*, ZEngine::ECS::SceneDiagnostics*);
        [[nodiscard]] bool                                              CommitRuntime(ZEngine::ECS::RuntimeWorldServices&, ZEngine::Applications::AppRenderPipeline::PreparedFrameState&, const ZEngine::Applications::AppRenderPipeline::PreparedFrameState&, ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId, const ZEngine::Applications::RenderFrameState& current_view);
        [[nodiscard]] bool                                              CommitReturn(ZEngine::ECS::RuntimeWorldServices&, ZEngine::Applications::AppRenderPipeline::PreparedFrameState&, ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId, const ZEngine::Applications::RenderFrameState& current_view);
        [[nodiscard]] bool                                              DetachRuntimeAfterReadersJoined(ZEngine::ECS::RuntimeWorldServices&);
        [[nodiscard]] bool                                              PauseRuntime();
        [[nodiscard]] bool                                              ResumeRuntime();
        [[nodiscard]] bool                                              BeginRuntimeStep();
        [[nodiscard]] bool                                              FinishRuntimeStep();
        [[nodiscard]] bool                                              RecordReturnFailure();
        [[nodiscard]] bool                                              RetainedOwnerIntact() const;
        [[nodiscard]] bool                                              OwnerIntact() const;
        [[nodiscard]] bool                                              RestoreAuthoring();
        void                                                            Fail(ZEngine::ECS::SceneLoadStage stage, ZEngine::ECS::SceneLoadError error);

        EditorPlayCoordinator                                           m_coordinator            = {};
        const std::thread::id                                           m_owner_thread           = std::this_thread::get_id();
        EditorSession*                                                  m_session                = nullptr;
        EditorScene*                                                    m_owner                  = nullptr;
        ZEngine::EngineContext*                                         m_engine                 = nullptr;
        ZEngine::ECS::Scene*                                            m_world                  = nullptr;
        ZEngine::ECS::ActorManager*                                     m_actors                 = nullptr;
        ZEngine::ECS::WorldCommands*                                    m_commands               = nullptr;
        ZEngine::ECS::WorldTick*                                        m_tick                   = nullptr;
        const ZEngine::ECS::SceneComponentSchemaRegistry*               m_engine_schemas         = nullptr;
        ZEngine::Applications::GameApplication*                         m_application            = nullptr;
        ZEngine::Applications::AppRenderPipeline*                       m_original_pipeline      = nullptr;
        ZEngine::Rendering::RenderResourceManager*                      m_resources              = nullptr;
        ZEngine::Hardwares::VulkanDevice*                               m_device                 = nullptr;
        ZEngine::Hardwares::VulkanDevice*                               m_pipeline_device        = nullptr;
        ZEngine::Importers::ImportCoordinator*                          m_import_coordinator     = nullptr;
        ZEngine::Core::VFS::IVFSContext*                                m_vfs                    = nullptr;
        ZEngine::ECS::SceneRequestId                                    m_request                = {};
        uint64_t                                                        m_external_revision      = 0;
        uint64_t                                                        m_publication_generation = 0;
        bool                                                            m_settings_valid         = false;
        std::array<char, ZEngine::ECS::SceneDocument::MaxNameBytes + 1> m_name                   = {};
        ZEngine::ECS::SceneDocumentSettingsView                         m_settings               = {};
        ZEngine::Core::VFS::VFSPath                                     m_source                 = {};
        std::unique_ptr<ZEngine::ECS::SceneInstance>                    m_snapshot               = {};
        ZEngine::ECS::SceneStorageLease                                 m_reserved_storage       = {};
        ZEngine::Helpers::Scope<EditorSceneCandidate>                   m_candidate              = {};
        EditorSceneCandidate*                                           m_external_candidate     = nullptr;
        ZEngine::ECS::SceneInstance*                                    m_external_snapshot      = nullptr;
        bool                                                            m_external_pending       = false;
        ZEngine::Applications::AppRenderPipeline*                       m_capture_pipeline       = nullptr;
        uint64_t                                                        m_capture_ticket         = 0;
    };
} // namespace Tetragrama
