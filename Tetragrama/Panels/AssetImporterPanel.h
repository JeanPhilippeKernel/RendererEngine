#pragma once
#include <Tetragrama/Layers/ZUILayer.h>
#include <Tetragrama/Panels/PanelHelpers.h>
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/Strings.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/Memory/TLSFSlab.h>
#include <ZEngine/Core/VFS/VFSPath.h>
#include <ZEngine/Importers/AssimpImporter.h>
#include <ZEngine/Importers/FbxImporter.h>
#include <ZEngine/Importers/GltfImporter.h>
#include <ZEngine/UI/ZUIIcons.h>
#include <ZEngine/UI/ZUIPanel.h>
#include <ZEngine/Windows/FileDialogRequest.h>
#include <uuid.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>

namespace ZEngine
{
    struct EngineContext;
}

namespace Tetragrama::Panels
{
    struct ProjectViewPanel;

    /// @brief Three-state asset importer panel (Idle → Options → Importing).
    ///        Supports glTF/GLB, FBX, and Assimp-backed formats.  Import runs
    ///        on a background thread; completion is finalized on the main thread.
    struct AssetImporterPanel : ZEngine::UI::ZUIPanelView
    {
        AssetImporterPanel()
        {
            Title       = "Asset Importer";
            LegacyTitle = "Importer";
            Key         = ZEngine::UI::ZUIHashStr("Importer", 8);
            Icon        = static_cast<int>(ZEngine::UI::ZUIIcon::Folder);
        }
        ~AssetImporterPanel() override
        {
            ZENGINE_VALIDATE_ASSERT(!m_task_pending, "Importer workers must be joined and results released before panel destruction")
        }

        /// @brief Allocates importers and arenas; must be called once before first use.
        /// @param layer Owning ZUI layer (provides arena and app pointers).
        /// @param project_view Content browser refreshed after a successful import.
        void               Initialize(Tetragrama::Layers::ZUILayer* layer, ProjectViewPanel* project_view);

        /// @brief Dispatches to BuildIdle/BuildOptions/BuildImporting based on current state.
        /// @param ctx ZUI context for the current frame.
        /// @param rect Panel bounding rect [x0, y0, x1, y1].
        void               BuildContent(ZEngine::UI::ZUIContext* ctx, float rect[4]) override;
        /// Main-thread completion polling, independent of panel visibility/overlay slots.
        void               Poll(ZEngine::EngineContext* engine = nullptr);
        /// Main-thread check; a completed worker remains outstanding until finalized.
        [[nodiscard]] bool HasOutstandingWork() const noexcept
        {
            return m_owner != std::this_thread::get_id() || m_task_pending;
        }
        /// Stop accepting UI work; running workers retain their storage until joined.
        void Close();
        /// Engine calls this after joining workers and before releasing VFS/import arenas.
        void ShutdownAfterWorkersJoined();

    private:
        friend struct AssetImporterPanelTestAccess;

        Tetragrama::Layers::ZUILayer*         m_layer                 = nullptr;
        ProjectViewPanel*                     m_project_view          = nullptr;

        // Scratch arena for ImportConfiguration strings (cleared before each import)
        ZEngine::Core::Memory::ArenaAllocator m_local_arena           = {};
        // Task results must outlive the worker callback, but must not consume the
        // 64 KiB configuration scratch arena. TLSF reuses and reclaims Array growth
        // between imports without a per-import arena leak.
        ZEngine::Core::Memory::TLSFSlab       m_import_result_slab    = {};
        // Importer-dedicated arenas carved from the engine ImportPipeline budget
        ZEngine::Core::Memory::ArenaAllocator m_gltf_importer_arena   = {};
        ZEngine::Core::Memory::ArenaAllocator m_assimp_importer_arena = {};

        // Importers (initialized in Initialize)
        ZEngine::Importers::GltfImporter*     m_gltf_importer         = nullptr;
        ZEngine::Importers::FbxImporter*      m_fbx_importer          = nullptr;
        ZEngine::Importers::AssimpImporter*   m_assimp_importer       = nullptr;

        enum class ImporterKind : uint8_t
        {
            Gltf,
            Fbx,
            Assimp,
        };

        static bool TryGetImporterKind(const ZEngine::Core::VFS::VFSPath& path, ImporterKind& kind);

        enum class ImportTaskOutcome : uint8_t
        {
            Pending,
            Completed,
            Failed,
        };

        struct ImportTask
        {
            struct PreparedArtifact
            {
                ZEngine::Importers::AssetFileType Type = ZEngine::Importers::AssetFileType::UNKNOWN;
                ZEngine::Core::VFS::VFSPath       Path{};
                uuids::uuid                       UUID{};
                uint64_t                          SourceHash{};
            };
            AssetImporterPanel*                                           Panel                           = nullptr;
            ZEngine::Importers::AssetCodec::ImportConfiguration           Configuration                   = {};
            ImporterKind                                                  Kind                            = ImporterKind::Gltf;
            char                                                          SourcePath[MAX_FILE_PATH_COUNT] = {};
            // Only registration fields cross the worker boundary. Full settings
            // stay in the persisted sidecar; borrowed importer strings do not escape.
            ZEngine::Core::Containers::Array<PreparedArtifact>            PreparedArtifacts               = {};
            ZEngine::Core::Containers::Array<ZEngine::Core::VFS::VFSPath> PublishedPaths                  = {};
            ZEngine::Core::VFS::VFSImportPublication                      Publication                     = {};
            std::string                                                   Error                           = {};
            ImportTaskOutcome                                             Outcome                         = ImportTaskOutcome::Pending;
            uuids::uuid                                                   Scene                           = {};
            uint64_t                                                      Epoch                           = 0;
            char                                                          InstanceName[256]               = {};
            bool                                                          PlaceInScene                    = false;
            std::atomic<bool>                                             Ready                           = false;
        };
        ImportTask      m_import_task        = {};
        bool            m_task_pending       = false;
        bool            m_closed             = false;
        uint64_t        m_import_scene_epoch = 0;
        std::thread::id m_owner              = std::this_thread::get_id();

        // State machine (shared across main and background threads)
        enum class ImporterState : uint8_t
        {
            Idle      = 0, ///< No import in progress.
            Options   = 1, ///< Displaying import options to the user.
            Importing = 2  ///< Import is running.
        };
        PaddedAtomic<ImporterState>         m_state              = {};
        PaddedAtomic<float>                 m_progress           = {};

        // Import settings
        char                                m_path_buf[1024]     = {};
        char                                m_error[256]         = {};
        bool                                m_browse_pending     = false;
        ZEngine::Windows::FileDialogRequest m_file_picker        = {};
        bool                                m_add_to_scene       = false; // true when triggered by viewport drag-drop
        char                                m_instance_name[256] = {};
        bool                                m_use_source_name    = true;
        float                               m_scale              = 1.f;
        int                                 m_axis_index         = 0; // 0=Y-Up, 1=Z-Up
        int                                 m_normals_mode       = 1; // 0=Off, 1=Flat, 2=Smooth
        bool                                m_merge_vertices     = true;
        bool                                m_flip_uvs           = false;
        bool                                m_import_materials   = true;
        bool                                m_import_textures    = true;
        bool                                m_same_settings      = false;
        bool                                m_mesh_open          = true;
        bool                                m_materials_open     = true;
        bool                                m_animation_open     = true;
        bool                                m_history_open       = true;

        // Import history ring buffer (Idle state, newest first)
        static constexpr int                kHistMax             = 16;
        struct HistEntry
        {
            char name[256]    = {};
            char message[256] = {};
            bool ok           = false;
        };
        HistEntry            m_history[kHistMax] = {};
        int                  m_hist_count        = 0;

        // Import log ring buffer (Importing state)
        static constexpr int kLogMax             = 64;
        struct LogEntry
        {
            char  text[256] = {};
            float color[4]  = {0.8f, 0.8f, 0.8f, 1.f};
        };
        LogEntry       m_log[kLogMax] = {};
        int            m_log_head     = 0;
        int            m_log_count    = 0;
        std::mutex     m_log_mutex    = {};
        char           m_status[256]  = {};

        // Build helpers
        /// @brief Build the idle state UI (file selection).
        void           BuildIdle(ZEngine::UI::ZUIContext* ctx);
        /// @brief Build the options state UI (import settings).
        void           BuildOptions(ZEngine::UI::ZUIContext* ctx);
        /// @brief Build the in-progress state UI (progress bar and latest worker status).
        void           BuildImporting(ZEngine::UI::ZUIContext* ctx);
        void           CancelSelection();

        /// @brief Open the file browser dialog synchronously.
        void           BrowseFile(ZEngine::UI::ZUIContext* context);
        /// @brief Open the file browser dialog asynchronously.
        void           PollFileDialog();
        void           ConsumePendingImport();
        /// @brief Validates a source selected by browsing or dropping, then shows import options.
        bool           SelectSource(const char* path);
        /// @brief Validates names/options and builds a coherent configuration in the scratch arena.
        bool           BuildImportConfiguration(ZEngine::Importers::AssetCodec::ImportConfiguration& config, ZEngine::Core::VFS::IVFSContext* vfs);
        /// @brief Begin the import process with the current settings.
        void           StartImport();
        /// @brief Append a log message to the import log.
        void           PushLog(const char* text, float r, float g, float b);
        /// @brief Record the completed import in the history list.
        void           PushHistory(const char* name, bool ok, const char* msg);

        /// @brief Runs one import on a worker through the C-style task API.
        static void    RunImportTask(void* context);
        /// @brief Consumes a completed worker task on the main thread.
        void           FinalizeImportTask(ZEngine::EngineContext* engine);

        // Worker callbacks finalize disk metadata and retain owned registration
        // fields. FinalizeImportTask publishes those records on the editor thread.
        static void    OnImportFileComplete(void* ctx, ZEngine::Core::Containers::ArrayView<ZEngine::Importers::AssetImporterOutput> outputs);
        static void    OnImportArtifactPublished(void* ctx, ZEngine::Importers::AssetFileType type, const char* path);
        static void    OnImportProgress(void* ctx, float pct);
        static void    OnImportError(void* ctx, std::string_view err);
        static void    OnImportLog(void* ctx, std::string_view msg);

        // Import-worker metadata finalization; main thread only publishes records.
        static cstring ImporterName(ImporterKind kind);
        static bool    PrepareImportMetadata(ImportTask& task, ZEngine::Core::Containers::ArrayView<ZEngine::Importers::AssetImporterOutput> outputs);
        static void    RecordPublishedPath(ImportTask& task, const char* path);
        // Main-thread-only completion handlers.
        void           CompleteImportOnMainThread(ZEngine::EngineContext* engine);
        static void    CompleteImportErrorOnMainThread(void* ctx, std::string_view err);
        static void    EndImportPublication(ImportTask& task);
    };

} // namespace Tetragrama::Panels
