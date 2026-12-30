#pragma once
#include <Tetragrama/EditorCookedSceneRequest.h>
#include <Tetragrama/EditorCookedStartup.h>
#include <Tetragrama/EditorDockLayout.h>
#include <Tetragrama/EditorMeshDrop.h>
#include <Tetragrama/EditorPlayCaptureHost.h>
#include <Tetragrama/EditorScene.h>
#include <Tetragrama/EditorSceneCandidate.h>
#include <Tetragrama/EditorSceneChange.h>
#include <Tetragrama/EditorSession.h>
#include <Tetragrama/Gizmo/GizmoViewport.h>
#include <Tetragrama/Layers/ZUILayer.h>
#include <ZEngine/Applications/GameApplication.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/VFSDiskBackend.h>
#include <ZEngine/ECS/SceneDiagnostics.h>
#include <ZEngine/ECS/SceneLoadCoordinator.h>
#include <ZEngine/Gameplay/LuaKeyboardActions.h>
#include <ZEngine/Gameplay/LuaProjectSources.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/Rendering/SceneViewMode.h>
#include <ZEngine/UI/ZUIDockWorkspace.h>
#include <ZEngine/UI/ZUIKey.h>
#include <array>
#include <chrono>
#include <cstddef>
#include <future>
#include <vector>

using ZEngine::Core::Containers::FixedArray;

namespace Tetragrama::Serializers
{
    struct EditorSceneSerializer;
} // namespace Tetragrama::Serializers

namespace Tetragrama::Thumbnails
{
    struct ThumbnailService;
}

namespace Tetragrama::Panels
{
    struct AssetImporterPanel;
    struct ProjectViewPanel;
    struct InspectorPanel;
    struct HierarchyPanel;
    struct ZUIPanelManagerComponent;
    struct SettingsPanelTestAccess;
} // namespace Tetragrama::Panels

namespace Tetragrama
{
    struct LuaAuthoringEdit;
    struct EditorFloatingDockHost;

    struct EditorConfiguration
    {
        ZEngine::Core::Containers::String     WorkingSpacePath         = {};
        ZEngine::Core::Containers::String     ScenePath                = {};
        // Asset import directories (all under Assets/)
        ZEngine::Core::Containers::String     TexturePath              = {};
        ZEngine::Core::Containers::String     SoundPath                = {};
        ZEngine::Core::Containers::String     MeshPath                 = {};
        ZEngine::Core::Containers::String     MaterialPath             = {};
        ZEngine::Core::Containers::String     SpritePath               = {};
        ZEngine::Core::Containers::String     EnvironmentMapImportPath = {};
        // New scenes begin with this template, then own and serialize their copy.
        ZEngine::Rendering::Scenes::SkyConfig DefaultSky               = {};
        ZEngine::Core::Containers::String     ProjectName              = {};
        ZEngine::Core::Containers::String     DefaultSceneName          = {};
        bool                                  DarkTheme                = true;
        bool                                  EnableLuaGameplay        = false;
        int                                   GizmoOperation           = -1;
        bool                                  ShowContentBrowser       = true;
        bool                                  FocusContentBrowser      = false;
        bool                                  ShowConsole              = false;
        bool                                  FocusConsole             = false;
        bool                                  ShowImporter             = false;
        bool                                  FocusImporter            = false;
        char                                  PendingImportPath[1024]  = {};
        char                                  PendingImportName[256]   = {};
        uint64_t                              PendingImportEpoch       = 0;

        void                                  ReadConfig(ZEngine::Core::Memory::ArenaAllocator* arena, const char* file);
    };
    ZDEFINE_PTR(EditorConfiguration);

    struct Editor : public ZEngine::Applications::GameApplication
    {

        friend struct EditorPickTestAccess;
        friend struct EditorPlayTransitionTestAccess;
        friend struct Panels::SettingsPanelTestAccess;

        EditorConfigurationPtr Configuration = nullptr;

        Editor();
        ~Editor() override;
        /// Register the complete trusted game-system list before Initialize.
        /// Callback code and its dependencies must outlive the editor.
        [[nodiscard]] bool                        ConfigurePlaySystems(std::span<const ZEngine::ECS::SystemFn>, uint32_t max_commands = ZEngine::ECS::WorldCommands::DEFAULT_COMMAND_CAPACITY) noexcept;
        /// Prepare the isolated Play snapshot and its exact rendered resources.
        /// This does not activate Play or admit gameplay services.
        [[nodiscard]] bool                        BeginPlayCapture(ZEngine::EngineContext&, ZEngine::ECS::SceneDiagnostics* diagnostics = nullptr);
        void                                      PumpPlayCapture(const ZEngine::Rendering::Scenes::SceneInitialView&, ZEngine::ECS::SceneDiagnostics* diagnostics = nullptr);
        [[nodiscard]] bool                        CancelPlayCapture();
        /// A CPU frame slot is one part of return capacity, not Play admission.
        [[nodiscard]] bool                        ReservePlayReturnFrameSlot();
        [[nodiscard]] bool                        ReservePlayReturnResourceSlot();
        [[nodiscard]] bool                        BeginPlayReturnResources(const ZEngine::Rendering::Scenes::SceneInitialView&);
        [[nodiscard]] bool                        PreparePlayRuntimeServices(std::span<const ZEngine::ECS::SystemFn>, uint32_t max_commands);
        [[nodiscard]] bool                        PrepareRegisteredPlayRuntimeServices();
        [[nodiscard]] bool                        ReservePlayRuntimeFrameSlot();
        [[nodiscard]] bool                        InspectPlayAdmission(EditorPlayAdmissionReport*, ZEngine::ECS::SceneDiagnostics* diagnostics = nullptr);
        /// Publish only after the complete admission report permits activation.
        [[nodiscard]] bool                        TryEnterPlay(EditorPlayAdmissionReport*, ZEngine::ECS::SceneDiagnostics* diagnostics = nullptr);
        [[nodiscard]] bool                        RequestPlay();
        [[nodiscard]] bool                        RequestPause();
        [[nodiscard]] bool                        RequestStep();
        [[nodiscard]] bool                        RequestStop();
        [[nodiscard]] EditorPlayCoordinator::Mode PlayMode() const noexcept
        {
            return m_play_capture.Mode();
        }
        [[nodiscard]] const char* PlayError() const noexcept
        {
            return m_play_error.data();
        }
        [[nodiscard]] EditorPlayCaptureHost::State PlayCaptureState() const noexcept
        {
            return m_play_capture.Status();
        }
        [[nodiscard]] bool UsingEditorPlayCamera() const noexcept
        {
            return m_play_capture.RuntimeActive() && m_play_uses_editor_camera;
        }
        /// Opt-in authoring host configuration; set before Initialize with the Lua gameplay backend.
        [[nodiscard]] bool                                        ConfigureLuaAuthoring(const ZEngine::Core::VFS::VFSPath& manifest);
        [[nodiscard]] const ZEngine::Gameplay::LuaProjectCatalog* LuaAuthoringCatalog() const noexcept;
        void                                                      RefreshLuaAuthoringCatalog();
        [[nodiscard]] cstring                                     ScriptAuthoringError() const noexcept
        {
            return m_script_sync_error;
        }
        [[nodiscard]] cstring      EditLuaGameplay(const LuaAuthoringEdit& edit);
        /// The document owner remains stable while the active scene is Play.
        [[nodiscard]] EditorScene* AuthoringScene() const noexcept;
        /// Name of the scene being edited; falls back to the configured default scene before one is published.
        [[nodiscard]] cstring      ActiveSceneDisplayName() const noexcept;
        [[nodiscard]] bool         SourceMutationsAllowed() const noexcept
        {
            return Session.OnOwnerThread() && !m_closing && !m_play_capture.BlocksSceneReplacement() && !Session.AuthoringSuspended();
        }
        /// Configure before Initialize. A cooked launch uses no project source mount.
        void ConfigureCookedStartup(std::string package_directory, const uuids::uuid& scene, bool exit_after_first_frame = false, uint32_t expected_draws = 0, std::string capture_path = {}, uint32_t reloads = 0, const uuids::uuid& alternate_scene = {}, bool cancel_reload_after_mesh = false, bool fail_reload_staging = false, bool cancel_reload_cpu = false);
        /// Test-only source capture uses the same render-graph readback as cooked startup.
        void ConfigureSourceCapture(std::string capture_path, uint32_t expected_draws, std::string import_path = {});
        /// The cooked authored-camera view uses a nil UUID to require exactly
        /// one main camera in each candidate scene.
        void ConfigureCookedRuntimeView(const uuids::uuid& camera) noexcept
        {
            m_cooked_runtime_view   = true;
            m_cooked_runtime_camera = camera;
        }
        void EnableCookedRetryProbe() noexcept
        {
            m_cooked_retry_after_failure = true;
        }
        void EnableCookedSupersedeProbe() noexcept
        {
            m_cooked_supersede_reload = true;
        }
        void EnableCookedCpuSupersedeProbe() noexcept
        {
            m_cooked_supersede_cpu = true;
        }
        void EnableCookedGpuSupersedeProbe() noexcept
        {
            m_cooked_supersede_gpu = true;
        }
        void EnableCookedSubmitRejectionProbe() noexcept
        {
            m_cooked_reject_reload_submit = true;
        }
        [[nodiscard]] bool CookedStartupFrameRecorded() const noexcept
        {
            return m_cooked_startup_frame_recorded;
        }
        [[nodiscard]] bool CookedStartupFailurePreserved() const noexcept
        {
            return m_cooked_failure_preserved;
        }
        [[nodiscard]] bool CookedReloadCancelledDuringUpload() const noexcept
        {
            return m_cooked_cancel_observed;
        }
        [[nodiscard]] bool CookedReloadCancelledDuringCpu() const noexcept
        {
            return m_cooked_startup && m_cooked_startup->CpuCancellationObserved();
        }
        [[nodiscard]] bool CookedReloadStagingRefused() const noexcept
        {
            return m_cooked_staging_refusal_observed;
        }

        Layers::ZUILayer*                                         ZUIUILayer                        = nullptr;
        Panels::AssetImporterPanel*                               AssetImporter                     = nullptr;
        Panels::ProjectViewPanel*                                 ContentBrowser                    = nullptr;
        Panels::InspectorPanel*                                   Inspector                         = nullptr;
        Panels::HierarchyPanel*                                   Hierarchy                         = nullptr;
        Thumbnails::ThumbnailService*                             AssetThumbnails                   = nullptr;

        /// @brief Editor-only navigation aid; it never changes game-camera behavior.
        bool                                                      ConstrainCameraToAtmosphereGround = false;
        // Explicit WP2 fixture. Production authored dragging stays gated by M0.
        bool                                                      EnableGizmoDebug                  = false;
        ZEngine::Rendering::SceneViewMode                         SceneViewMode                     = ZEngine::Rendering::SceneViewMode::Lit;
        float                                                     GizmoLogicalViewportHeight        = 0.f;

        [[nodiscard]] const ZEngine::Rendering::RendererSettings& ProjectRendererSettings() const
        {
            return m_renderer_settings;
        }
        [[nodiscard]] bool CanEditProjectRendererSettings() const
        {
            return m_renderer_settings_project != nullptr && m_renderer_settings_directory && !RendererSettingsFromCookedScene();
        }
        [[nodiscard]] bool RendererSettingsFromCookedScene() const;
        [[nodiscard]] bool SetProjectRendererSettings(const ZEngine::Rendering::RendererSettings& settings);
        enum class RendererSettingsOperation : uint8_t
        {
            Idle,
            Saving,
            Reverting,
            Saved,
            Reverted,
            Failed
        };
        [[nodiscard]] bool                      PreviewRendererSettings(const ZEngine::Rendering::RendererSettings& settings);
        void                                    DiscardRendererSettingsPreview();
        [[nodiscard]] bool                      RevertRendererSettings();
        void                                    PollRendererSettingsOperation();
        [[nodiscard]] RendererSettingsOperation RendererSettingsOperationState() const
        {
            return m_renderer_operation;
        }
        void                                                      ClearRendererSettingsOperation();
        [[nodiscard]] const ZEngine::Rendering::RendererSettings& EffectiveRendererSettings() const;

        ZEngine::Core::VFS::VFSDiskBackend                        WorkingSpaceBackend = {};
        // All editor-owned persistent CPU state is bounded by the Editor budget.
        ZEngine::Core::Memory::ArenaAllocator                     EditorArena         = {};
        EditorSession                                             Session             = {};
        EditorMeshDrop                                            MeshDrop            = {};
        Gizmo::Viewport                                           GizmoViewport       = {};

        /// @brief Drains synthetic/UI history flags without stealing widget undo/redo.
        /// Native shortcuts are queued at event time to preserve their order/count.
        /// Both routes are independent from the presentation mailbox.
        void                                                      ProcessHistoryShortcuts(ZEngine::UI::ZUIContext* ctx);
        [[nodiscard]] bool                                        ProcessGizmoShortcut(const ZEngine::UI::ZUIContext* ctx, ZEngine::UI::ZUIKey key);
        /// @brief Process queued edits and interaction termination independently from UI publishing.
        void                                                      UpdateSessionInput(ZEngine::UI::ZUIContext* ctx, bool focused, ZEngine::EngineContext* engine = nullptr);
        void                                                      UpdateGizmoInput(ZEngine::UI::ZUIContext* ctx, bool focused);
        void                                                      RefreshGizmoHitFrame(const ZEngine::UI::ZUIContext* ctx);
        [[nodiscard]] SceneChangePrompt                           SceneChangePromptState() const
        {
            return m_scene_change.Prompt();
        }
        [[nodiscard]] bool                                  ChooseSceneChange(SceneChangeChoice choice, uint64_t prompt_serial);
        void                                                BuildSceneChangePrompt(ZEngine::UI::ZUIContext* ctx);
        /// Synchronize modal capture even when an overlay cannot be rebuilt.
        void                                                SyncSceneChangeCapture(ZEngine::UI::ZUIContext* ctx);
        /// Copied settings views include accepted pending UI changes, never authored writes.
        [[nodiscard]] ZEngine::Rendering::Scenes::SkyConfig SceneSkyForUI() const;
        [[nodiscard]] ZEngine::ECS::SceneGridSettings       SceneGridForUI() const;
        [[nodiscard]] bool                                  RequestSceneSkySettings(const ZEngine::Rendering::Scenes::SkyConfig& value);
        [[nodiscard]] bool                                  RequestSceneGridSettings(const ZEngine::ECS::SceneGridSettings& value);
        /// Explicit scene-local selection intent; Settings builds never apply it directly.
        /// Read-only scenes remain selectable, but cannot begin an authored interaction.
        [[nodiscard]] bool                                  RequestSceneGridSelection();
        [[nodiscard]] bool                                  ProcessSceneSettings(ZEngine::EngineContext& engine, ZEngine::ECS::SceneDiagnostics* diagnostics = nullptr);
        void                                                DiscardSceneSettings();

        virtual void                                        OnInitializing() override;
        virtual void                                        OverrideWindowConfiguration() override;
        void                                                RefreshWindowTitle();
        virtual void                                        OnInitialized() override;

        virtual void                                        OnUpdate(float dt) override;
        virtual void                                        OnEvent(ZEngine::Core::CoreEvent&) override;
        void                                                OnSimulationInput(ZEngine::EngineContext&) override;
        [[nodiscard]] bool                                  ShouldSynchronizeScene() const override
        {
            return !m_play_capture.SnapshotReadingAuthoring();
        }

        void                                                      ProcessEvent(ZEngine::Core::CoreEvent&) override;

        virtual void                                              OnPreRender() override;
        virtual void                                              OnPostRender() override;
        virtual void                                              OnRenderUI() override;
        [[nodiscard]] ZEngine::Windows::CoreWindow*               FrameInputWindow() const override;
        /// Resolve the native owner of a UI action, including floating docks.
        [[nodiscard]] ZEngine::Windows::CoreWindow*               WindowForUIContext(const ZEngine::UI::ZUIContext* context) const;
        [[nodiscard]] bool                                        IsDetachedViewportContext(const ZEngine::UI::ZUIContext* context) const;
        [[nodiscard]] bool                                        IsDetachedViewportLiveResize(const ZEngine::UI::ZUIContext* context) const;
        void                                                      PrepareScene(ZEngine::Applications::RenderFrameState& state) override;
        void                                                      PrepareScenePublication(ZEngine::Applications::RenderFrameState& state) override;

        virtual void                                              OnClosing() override;
        virtual void                                              OnClosed() override;
        void                                                      OnWorldShutdown(ZEngine::EngineContext& engine) override;
        [[nodiscard]] bool                                        HasVisibleDetachedViewport() const override;
        void                                                      RenderAuxiliaryWindows() override;
        [[nodiscard]] bool                                        ShutdownAuxiliaryWindows() override;
        void                                                      RequestDetachPanel(uint64_t view_key);
        [[nodiscard]] std::span<ZEngine::UI::ZUIPanelView* const> RegisteredPanels() const;
        [[nodiscard]] bool                                        CanDetachPanel(uint64_t view_key) const;
        [[nodiscard]] bool                                        IsPanelDetached(uint64_t view_key) const;
        void                                                      RequestDockPanelToMain(uint64_t view_key);
        [[nodiscard]] bool                                        CanMovePanelToWindow(uint64_t source_key, uint64_t destination_key) const;
        void                                                      MovePanelToWindow(uint64_t source_key, uint64_t destination_key);
        [[nodiscard]] bool                                        RevealAssetImporter(bool focus);
        void                                                      OpenEngineSettings();
        void                                                      CloseEngineSettings();
        void                                                      SetReducedMotion(bool enabled);
        bool                                                      HandleViewportDrop(cstring path, ZEngine::UI::ZUIDragPayloadKind kind);
        void                                                      ResetDockWorkspace(ZEngine::UI::ZUIPanelManager& manager);
        void                                                      RequestResetDockWorkspace(ZEngine::UI::ZUIPanelManager& manager);
        void                                                      FinishFloatingDockHosts();
        bool                                                      OnCloseRequested() override;
        /// Only the isolated runtime world may simulate.
        [[nodiscard]] bool                                        ShouldSimulate() const final
        {
            return m_play_capture.ShouldSimulate();
        }
        [[nodiscard]] bool ShouldStepSimulation() const final
        {
            return m_play_capture.ShouldStepSimulation();
        }
        void OnSingleSimulationStepCompleted() final
        {
            m_play_capture.OnSingleSimulationStepCompleted();
        }
        [[nodiscard]] bool                               ProcessCloseRequest(ZEngine::EngineContext& engine);

        /// @brief Enqueue an atomic source save; unnamed scenes open the native Save As picker.
        void                                             SaveScene();

        /// @brief Opens the native save picker on the main thread, outside UI construction.
        void                                             SaveSceneAs();
        [[nodiscard]] bool                               RequestSceneSave(const ZEngine::Core::VFS::VFSPath& path, uint64_t expected_epoch);
        /// @brief Called only within the session mutation phase, after queued edits.
        [[nodiscard]] bool                               ProcessSceneSave(ZEngine::EngineContext& engine);
        /// @brief Owner-thread polling; picker results retain the original scene/project binding.
        void                                             PollSceneSaveDialog();
        /// @brief Queued whole-scene reset. Dirty scenes are preserved, never silently discarded.
        [[nodiscard]] bool                               RequestNewScene();
        [[nodiscard]] bool                               ProcessNewScene(ZEngine::EngineContext& engine);

        /// Native dialog invocation is scheduled outside UI construction; completion
        /// is polled on the owner thread and retains the requesting scene/project binding.
        void                                             OpenSceneDialog();
        void                                             PollSceneOpenDialog();
        /// Queue a project-native source path on the session owner thread; never
        /// replaces the world inline. Dispatch captures project/service identities;
        /// stale work retires before preview cancellation or candidate publication.
        void                                             OpenScene(const char* path);
        /// Optional output retains a pollable engine result until the caller
        /// acknowledges it. Without output, the editor releases it after cleanup.
        [[nodiscard]] bool                               RequestSceneOpen(const ZEngine::Core::VFS::VFSPath& path, uint64_t expected_epoch, ZEngine::ECS::SceneRequestId* request = nullptr);
        /// Request another scene from the mounted cooked package. Optional
        /// result identity remains pollable through SceneLoads until acknowledged.
        [[nodiscard]] EditorCookedStartup::RestartResult RequestCookedScene(const uuids::uuid& scene, uint64_t expected_epoch, ZEngine::ECS::SceneRequestId* request = nullptr);
        /// Transfers a reconstructed candidate and ready closure only on admission.
        /// The cache, routes and slab must outlive the committed scene and its
        /// retired GPU resources, including after this request completes.
        [[nodiscard]] bool                               RequestCookedSceneOpen(ZEngine::Helpers::Scope<EditorSceneCandidate>& candidate, ZEngine::Managers::CookedCpuClosureCache::Lease&& assets, uint64_t expected_epoch, ZEngine::Core::Memory::IAllocationRoute& route, ZEngine::Core::Memory::TLSFSlab& metadata, uint32_t max_textures, ZEngine::ECS::SceneRequestId* request = nullptr, ZEngine::ECS::SceneRequestId admitted_request = {});
        [[nodiscard]] bool                               ProcessSceneOpen(ZEngine::EngineContext& engine);
        [[nodiscard]] bool                               SceneOpenPending() const;
        /// Active editor handoff work, excluding the cooked CPU/waiting owner.
        [[nodiscard]] bool                               SceneOpenWorkPending() const;
        /// Copies a drop intent with its original scene epoch; no I/O or authored write.
        [[nodiscard]] bool                               RequestMeshDrop(const ZEngine::Core::VFS::VFSPath& path, uint64_t expected_epoch);
        /// Import completion queues placement; only the shared mutation-point loader creates entities.
        [[nodiscard]] bool                               RequestImportedMesh(const ZEngine::EngineContext& engine, const ZEngine::Core::VFS::VFSPath& path, std::string_view name, const uuids::uuid& scene, uint64_t expected_epoch);
        /// Complete, unpublished candidate only. Must run in the mutation phase;
        /// rejection preserves both the candidate and current committed content.
        /// Async callers supply the captured activation generation. Zero is only
        /// a synchronous caller's request to use the current generation.
        [[nodiscard]] bool                               PublishSceneCandidate(ZEngine::EngineContext& engine, ZEngine::Helpers::Scope<EditorSceneCandidate>& candidate, uint64_t expected_epoch, uint64_t expected_generation = 0, ZEngine::ECS::SceneRequestId request = {});

    private:
        ZEngine::Rendering::RendererSettings                                               m_renderer_settings           = {};
        ZEngine::Rendering::RendererSettings                                               m_renderer_preview            = {};
        ZEngine::Rendering::RendererSettings                                               m_renderer_operation_value    = {};
        std::future<ZEngine::Core::VFS::VFSError>                                          m_renderer_operation_future   = {};
        RendererSettingsOperation                                                          m_renderer_operation          = RendererSettingsOperation::Idle;
        bool                                                                               m_renderer_preview_active     = false;
        ZEngine::Core::VFS::IVFSContext*                                                   m_renderer_settings_project   = nullptr;
        ZEngine::Helpers::Ref<ZEngine::Core::VFS::VFSPublicationDirectory>                 m_renderer_settings_directory = {};
        [[nodiscard]] bool                                                                 BindRendererSettingsProject(ZEngine::Core::VFS::IVFSContext* project);
        [[nodiscard]] bool                                                                 ValidateLuaAuthoringForPlay(ZEngine::ECS::Scene&, ZEngine::ECS::SceneDiagnostics*);
        ZEngine::Core::VFS::VFSPath                                                        m_lua_authoring_manifest = {};
        ZEngine::Gameplay::LuaProjectCatalog                                               m_lua_authoring_catalog  = {};
        cstring                                                                            m_script_sync_error      = nullptr;
        bool                                                                               m_script_refresh_pending = false;
        ZEngine::Gameplay::LuaKeyboardActions                                              m_lua_keyboard           = {};
        bool                                                                               m_project_lua_installed  = false;
        bool                                                                               m_lua_authoring_enabled  = false;

        void                                                                               PumpFloatingDockHost(EditorFloatingDockHost& window);
        void                                                                               RefreshDockMonitorWorkAreas();
        void                                                                               RefreshViewportOwner();
        static void                                                                        OnFloatingDockHostEvent(ZEngine::Core::CoreEvent& event, void* context);
        void                                                                               ProcessEditorKeyEvent(const ZEngine::Core::CoreEvent& event, ZEngine::UI::ZUIContext* context);
        [[nodiscard]] ZEngine::UI::ZUIContext*                                             ViewportContext() const;
        [[nodiscard]] bool                                                                 CreateFloatingDockHost(EditorFloatingDockHost& window, cstring title, DockWindowGeometry geometry, bool set_position);
        [[nodiscard]] bool                                                                 DestroyFloatingDockHost(EditorFloatingDockHost& window);
        void                                                                               RestoreDockWorkspace();
        void                                                                               SaveDockWorkspace(float dt, bool force = false);
        void                                                                               ProcessDockWindowDrag();
        void                                                                               ProcessCrossWindowViewportDrop();
        void                                                                               ProcessNativeViewportDrop(const ZEngine::Core::CoreEvent& event, ZEngine::UI::ZUIContext* context);
        void                                                                               ProcessWindowDockDrag(ZEngine::UI::ZUIWorkspaceHostId host, ZEngine::UI::ZUIContext& context, GLFWwindow* native);
        [[nodiscard]] bool                                                                 MoveDockSelection(const ZEngine::UI::ZUIWorkspacePanelId& source, uint32_t tab, const ZEngine::UI::ZUIWorkspaceTarget& target);
        [[nodiscard]] bool                                                                 FindPanelWindowMove(uint64_t source_key, uint64_t destination_key, ZEngine::UI::ZUIWorkspaceViewLocation& source, ZEngine::UI::ZUIWorkspaceViewLocation& target) const;
        [[nodiscard]] bool                                                                 ReturnFloatingDockPanel(EditorFloatingDockHost& window, uint64_t view_key = 0);
        void                                                                               RetireEmptyFloatingDockHosts();
        [[nodiscard]] EditorFloatingDockHost*                                              FindFreeFloatingDockHost() const;
        [[nodiscard]] bool                                                                 QueuePanelDetach(const ZEngine::UI::ZUIWorkspacePanelId& source, uint32_t tab, cstring title, const int* position = nullptr);
        void                                                                               RefreshLayoutSaveState();
        static constexpr size_t                                                            MaxFloatingDockHosts     = EditorFloatingDockHostLimit;
        FixedArray<EditorFloatingDockHost*, MaxFloatingDockHosts>                          m_floating_dock_hosts    = {};
        EditorFloatingDockHost*                                                            m_viewport_window        = nullptr;
        FixedArray<DockReturnPlacement, ZEngine::UI::kMaxPanels>                           m_dock_return_placements = {};
        std::chrono::steady_clock::time_point                                              m_next_work_area_check   = {};
        std::vector<DockWindowGeometry>                                                    m_dock_work_areas{};
        std::vector<DockWindowGeometry>                                                    m_dock_work_area_scratch{};
        uint64_t                                                                           m_monitor_connection_revision = 0;
        uint64_t                                                                           m_dock_work_area_revision     = 0;
        float                                                                              m_workspace_save_delay        = 0.f;
        bool                                                                               m_persist_workspace           = false;
        Panels::ZUIPanelManagerComponent*                                                  m_panel_manager               = nullptr;

        [[nodiscard]] bool                                                                 CapturePlayReturnFrame(ZEngine::Applications::RenderFrameState*) const;
        EditorPlayCaptureHost                                                              m_play_capture                       = {};
        std::array<ZEngine::ECS::SystemFn, ZEngine::ECS::RuntimeWorldServices::MaxSystems> m_configured_play_systems            = {};
        uint32_t                                                                           m_configured_play_system_count       = 0;
        uint32_t                                                                           m_configured_play_commands           = ZEngine::ECS::WorldCommands::DEFAULT_COMMAND_CAPACITY;
        bool                                                                               m_play_catalog_sealed                = false;
        bool                                                                               m_play_catalog_finalized             = false;
        bool                                                                               m_play_system_configuration_provided = false;
        bool                                                                               m_play_requested                     = false;
        bool                                                                               m_close_after_play                   = false;
        bool                                                                               m_play_external_conflict_reported    = false;
        bool                                                                               m_play_watch_overflow_reported       = false;
        bool                                                                               m_play_service_failure_reported      = false;
        std::array<char, ZEngine::ECS::SceneDiagnostics::MAX_MESSAGE_LEN>                  m_play_error                         = {};
        void                                                                               SetPlayError(const ZEngine::ECS::SceneDiagnostics&, const char* fallback);
        [[nodiscard]] bool                                                                 ApplyCookedRuntimeCamera(const ZEngine::ECS::Scene&, ZEngine::Applications::RenderFrameState&) const;
        ZEngine::Rendering::Renderers::GridLabelFontSnapshot                               CaptureGridLabelFont() const;

        enum class ObjectPickPhase : uint32_t
        {
            Free      = 0,
            Queued    = 1,
            Recording = 2,
            Submitted = 3,
            Complete  = 4,
            Resolving = 5,
        };

        /// Main-thread-owned persistent pick table. The renderer sees it only
        /// through opaque callbacks in RenderObjectPickRequest and never holds
        /// an ECS Scene pointer. One fixed table bounds memory and avoids a
        /// second submission while a timeline-gated result is outstanding.
        struct ObjectPickFrame
        {
            PaddedAtomic<uint32_t> Phase                                                                  = {.value = static_cast<uint32_t>(ObjectPickPhase::Free)};
            PaddedAtomic<uint32_t> Cancelled                                                              = {};
            uint64_t               SceneEpoch                                                             = 0;
            uint64_t               ViewportRevision                                                       = 0;
            uint64_t               CameraRevision                                                         = 0;
            uint64_t               RenderTargetRevision                                                   = 0;
            float                  Pointer[2]                                                             = {};
            SelectionMode          Mode                                                                   = SelectionMode::Replace;
            uint32_t               Token                                                                  = 0;
            ZEngine::ECS::EntityID Entities[ZEngine::Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS + 1] = {};
        };
        static_assert(sizeof(ObjectPickFrame) <= 80 * 1024);

        static bool        BeginObjectPick(void* context);
        static void        RecordObjectPickToken(void* context, uint32_t token, ZEngine::ECS::EntityID entity);
        static void        SubmitObjectPick(void* context);
        static void        CompleteObjectPick(const void* data, size_t size, void* context);
        static void        CancelSubmittedObjectPick(void* context);
        void               UpdateCameraRevision(const ZEngine::Rendering::Cameras::CameraFrameData& camera);
        void               QueueViewportObjectPick(ZEngine::UI::ZUIContext* ctx, bool focused);
        void               QueueViewportHoverPick(ZEngine::UI::ZUIContext* ctx, bool focused);
        [[nodiscard]] bool CanQueueViewportPick(const ZEngine::UI::ZUIContext* ctx, bool focused) const;
        void               CancelObjectPick();
        void               CancelHoverPick();
        void               ResolveObjectPick();
        void               ResolveHoverPick();
        void               PrepareObjectPick(ZEngine::Applications::RenderFrameState& state);
        void               PrepareHoverPick(ZEngine::Applications::RenderFrameState& state);
        void               PrepareSelectionOutline(ZEngine::Applications::RenderFrameState& state);

        enum class SceneFileDrag : uint8_t
        {
            None,
            Control,
            Viewport,
        };
        void                        ProcessHistoryShortcut(ZEngine::UI::ZUIContext* ctx, bool redo);
        [[nodiscard]] SceneFileDrag SceneFileDragOwner(const ZEngine::UI::ZUIContext* ctx) const;
        [[nodiscard]] bool          CanUseSceneFileShortcut(const ZEngine::UI::ZUIContext* ctx, SceneFileDrag drag) const;
        void                        QueueSceneFileShortcut(const ZEngine::UI::ZUIContext* ctx, int keycode);
        void                        ProcessSceneFileInput(ZEngine::UI::ZUIContext* ctx, bool focused, bool before_requests = false);

        enum class SceneFileCommand : uint8_t
        {
            None,
            New,
            Open,
            Save,
            SaveAs,
        };
        // First accepted edge wins; never grow a queue of native picker callbacks.
        struct SceneFileInput
        {
            uint64_t         Epoch      = 0;
            uint64_t         PointerKey = 0, PointerSerial = 0;
            SceneFileCommand Command = SceneFileCommand::None;
            SceneFileDrag    Drag    = SceneFileDrag::None;
        } m_scene_file_input = {};
        static_assert(sizeof(SceneFileInput) <= 32);

        struct SceneSettingsRequest
        {
            ZEngine::Rendering::Scenes::SkyConfig SkyBefore = {}, SkyAfter = {};
            ZEngine::ECS::SceneGridSettings       GridBefore = {}, GridAfter = {};
            EntityTarget                          PrimaryTarget = {};
            uuids::uuid                           Scene         = {};
            uint64_t                              Epoch         = 0;
            bool                                  Sky = false, Grid = false;
        } m_scene_settings = {};
        static_assert(sizeof(SceneSettingsRequest) <= 1280);
        [[nodiscard]] bool SceneSettingsMatch() const;
        void               PrepareSceneSettingsRequest();
        // Capture once per picker/request, never per update. Borrowed owner tokens
        // are compared before dereferencing current owners; no old owner is followed.
        struct SceneFileOwner
        {
            EditorScene*                                                                  SceneOwner      = nullptr;
            ZEngine::ECS::Scene*                                                          World           = nullptr;
            ZEngine::Windows::CoreWindow*                                                 Window          = nullptr;
            EditorConfiguration*                                                          Config          = nullptr;
            uuids::uuid                                                                   SceneUUID       = {};
            uint64_t                                                                      Epoch           = 0;
            ZEngine::Core::Containers::FixedArray<char, ZEngine::Core::VFS::VFS_MAX_PATH> Workspace       = {};
            size_t                                                                        WorkspaceLength = 0;
            bool                                                                          HasWorkspace    = false;

            [[nodiscard]] bool                                                            Capture(const Editor& editor);
            [[nodiscard]] bool                                                            Matches(const Editor& editor) const;
            [[nodiscard]] bool                                                            MatchesWorkspace(cstring current) const;
            void                                                                          Reset()
            {
                Epoch           = 0;
                WorkspaceLength = 0; // unused path bytes are never copied, scanned or cleared
            }
        };
        static_assert(sizeof(SceneFileOwner) <= ZEngine::Core::VFS::VFS_MAX_PATH + 80);
        struct SceneFileRequest
        {
            ZEngine::Core::VFS::VFSPath Path    = {};
            SceneFileOwner              Owner   = {};
            bool                        Pending = false;
        };
        SceneFileRequest                    m_scene_save              = {};
        SceneFileOwner                      m_scene_file_input_owner  = {};
        ZEngine::Windows::FileDialogRequest m_scene_save_picker       = {};
        SceneFileOwner                      m_scene_save_picker_owner = {};
        SceneFileOwner                      m_new_scene_owner         = {};
        bool                                m_new_scene_pending       = false;
        SceneFileOwner                      m_editor_close_owner      = {};
        bool                                m_editor_close_pending    = false;
        struct SceneOpenWork;
        struct CookedOpenWork;
        SceneFileRequest                              m_scene_open               = {};
        ZEngine::ECS::SceneRequestId                  m_scene_open_request       = {};
        ZEngine::EngineContext*                       m_scene_load_engine        = nullptr;
        bool                                          m_scene_open_retain_result = false;
        ZEngine::Windows::FileDialogRequest           m_scene_open_picker        = {};
        SceneFileOwner                                m_scene_open_picker_owner  = {};
        ZEngine::Helpers::Scope<SceneOpenWork>        m_scene_open_work;
        ZEngine::Helpers::Scope<CookedOpenWork>       m_cooked_open_work;
        ZEngine::Helpers::Scope<EditorCookedStartup>  m_cooked_startup;
        std::string                                   m_cooked_package_directory        = {};
        uuids::uuid                                   m_cooked_startup_scene            = {};
        uuids::uuid                                   m_cooked_alternate_scene          = {};
        uuids::uuid                                   m_cooked_current_scene            = {};
        uuids::uuid                                   m_cooked_runtime_camera           = {};
        bool                                          m_cooked_runtime_view             = false;
        bool                                          m_play_uses_editor_camera         = false;
        uint32_t                                      m_cooked_runtime_width            = 0;
        uint32_t                                      m_cooked_runtime_height           = 0;
        uint32_t                                      m_cooked_reloads_remaining        = 0;
        uint64_t                                      m_cooked_reload_generation        = 0;
        ZEngine::ECS::SceneRequestId                  m_cooked_reload_request           = {};
        bool                                          m_cooked_cancel_after_mesh        = false;
        bool                                          m_cooked_cancel_cpu               = false;
        bool                                          m_cooked_retry_after_failure      = false;
        bool                                          m_cooked_supersede_reload         = false;
        bool                                          m_cooked_supersede_cpu            = false;
        bool                                          m_cooked_supersede_cpu_armed      = false;
        bool                                          m_cooked_supersede_gpu            = false;
        bool                                          m_cooked_supersede_gpu_reached    = false;
        bool                                          m_cooked_cancel_armed             = false;
        bool                                          m_cooked_cancel_observed          = false;
        bool                                          m_cooked_fail_reload_staging      = false;
        bool                                          m_cooked_reject_reload_submit     = false;
        bool                                          m_cooked_staging_limit_active     = false;
        bool                                          m_cooked_staging_refusal_observed = false;
        bool                                          m_cooked_staging_gpu_started      = false;
        bool                                          m_cooked_staging_request_failed   = false;
        uint64_t                                      m_cooked_staging_refusal_baseline = 0;
        ZEngine::Core::Memory::GpuAllocationLimits    m_cooked_saved_gpu_limits         = {};
        uint64_t                                      m_cooked_memory_sample_generation = 0;
        bool                                          m_cooked_startup_initialized      = false;
        bool                                          m_cooked_startup_exit_after_frame = false;
        bool                                          m_source_capture                  = false;
        std::string                                   m_source_capture_import_path      = {};
        ZEngine::Core::VFS::VFSPath                   m_source_capture_scene            = {};
        uuids::uuid                                   m_source_capture_import           = {};
        bool                                          m_source_capture_scene_queued     = false;
        bool                                          m_cooked_startup_frame_recorded   = false;
        bool                                          m_cooked_startup_failed           = false;
        bool                                          m_cooked_failure_observed         = false;
        bool                                          m_cooked_failure_preserved        = false;
        // One bounded asynchronous viewport capture; callbacks run on render owner.
        std::string                                   m_cooked_capture_path             = {};
        std::unique_ptr<uint8_t[]>                    m_cooked_capture_pixels           = {};
        std::atomic<uint32_t>                         m_cooked_capture_state            = 0; // 0 idle, 1 requested, 2 in flight, 3 complete, 4 failed
        size_t                                        m_cooked_capture_bytes            = 0;
        // The main window keeps the pointer it is given, so the title text lives here.
        char                                          m_window_title[256]               = {};
        uint32_t                                      m_cooked_capture_width            = 0;
        uint32_t                                      m_cooked_capture_height           = 0;
        uint64_t                                      m_cooked_capture_generation       = 0;
        uint64_t                                      m_cooked_failure_baseline         = 0;
        uint64_t                                      m_cooked_initial_generation       = 0;
        ZEngine::ECS::Scene*                          m_cooked_initial_world            = nullptr;
        ZEngine::Rendering::Scenes::RenderScene*      m_cooked_initial_render           = nullptr;
        uint32_t                                      m_cooked_expected_draws           = 0;
        ZEngine::Helpers::Scope<EditorSceneCandidate> m_loaded_scene                    = {};
        ZEngine::ECS::Scene*                          m_original_world                  = nullptr;
        ZEngine::ECS::ActorManager*                   m_original_actors                 = nullptr;
        ZEngine::ECS::WorldCommands*                  m_original_commands               = nullptr;
        ZEngine::ECS::WorldTick*                      m_original_tick                   = nullptr;
        bool                                          m_publishing_scene                = false;
        bool                                          m_processing_scene_open           = false;
        bool                                          m_closing                         = false;
        bool                                          m_reset_workspace_pending         = false;
        // A rapid native loss/regain still cancels at the next safe mutation point.
        bool                                          m_focus_lost_pending              = false;
        bool                                          m_gizmo_focused                   = true;
        EditorSceneChange                             m_scene_change                    = {};
        uint64_t                                      m_scene_prompt_focus              = 0;
        ObjectPickFrame                               m_object_pick                     = {};
        ObjectPickFrame                               m_hover_pick                      = {};
        static_assert(sizeof(ObjectPickFrame) * 2 <= 160 * 1024);
        ZEngine::Rendering::Cameras::CameraFrameData m_last_pick_camera       = {};
        uint64_t                                     m_camera_revision        = 1;
        uint64_t                                     m_render_target_revision = 0;
        uint64_t                                     m_last_pick_release      = 0;
        bool                                         m_pick_camera_valid      = false;
        [[nodiscard]] SceneChangeGate                GateSceneChange(SceneChangeKind kind);
        void                                         ProcessSceneChangeInput(ZEngine::UI::ZUIContext* ctx, bool focused);
        void                                         CancelSceneOpen();
        void                                         ReleaseSceneOpenWaiting();
        void                                         ReleaseSceneOpenWork(); // Only after Ready or worker join.
        [[nodiscard]] bool                           ProcessCookedSceneOpen(ZEngine::EngineContext& engine);
        void                                         ReleaseCookedSceneOpen();
        static bool                                  BeginCookedCapture(void*, uint32_t, uint32_t, uint64_t);
        static void                                  CompleteCookedCapture(const void*, size_t, void*);
        static void                                  CancelCookedCapture(void*);
    };
    ZDEFINE_PTR(Editor);

} // namespace Tetragrama
