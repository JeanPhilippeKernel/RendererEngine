#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/IVFSContext.h>
#include <ZEngine/Core/VFS/VFSDirectoryCache.h>
#include <ZEngine/ZEngineDef.h>
#include <atomic>
#include <chrono>
#include <semaphore>

namespace ZEngine
{
    namespace Core
    {
        namespace VFS
        {
            class AssetRegistry;
        }
    } // namespace Core
} // namespace ZEngine

namespace ZEngine::Core::VFS
{
    struct ScanStats
    {
        uint64_t FilesFound    = 0;
        uint64_t DirsFound     = 0;
        uint64_t DurationMs    = 0;
        uint64_t MetasCreated  = 0; // .meta generated for the first time
        uint64_t MetasUpdated  = 0; // existing metadata has a different source hash
        uint64_t MetasUpToDate = 0; // existing metadata has the current source hash
        uint64_t Errors        = 0; // failed directory/asset operations; affected sidecars are preserved
    };

    struct VFSScanner
    {
        static constexpr int      MaxConcurrentDirLists = 4;
        static constexpr size_t   SlotArenaReserve      = ZMega(128);
        static constexpr uint32_t MaxScanTasks          = 1024;

        /// Source formats indexed by the project scanner and recovery audit.
        [[nodiscard]] static bool IsAssetExtension(const VFSPath& path);

        VFSScanner();
        ~VFSScanner();

        void               Initialize(Core::Memory::ArenaAllocator* page_source);
        // False means background admission is saturated/unavailable. Retry later;
        // the root is never enumerated inline on the caller.
        bool               Scan(IVFSContext* context, VFSPath root, VFSDirectoryCache* cache);

        void               Cancel();

        bool               IsScanning() const;

        /// Also covers the completion callback, which can run after scanning
        /// is reported finished. Direct new Scan calls still need coordination.
        [[nodiscard]] bool IsQuiescent() const;

        void               SetOnScanComplete(void* context, void (*callback)(void*, ScanStats));
        void               SetAssetRegistry(ZEngine::Core::VFS::AssetRegistry* registry)
        {
            m_registry = registry;
        }

    private:
        struct ScanContext
        {
            IVFSContext*       Context = nullptr;
            VFSPath            Root    = {};
            VFSDirectoryCache* Cache   = nullptr;
        };

        struct ScanTask
        {
            VFSScanner* Scanner   = nullptr;
            ScanContext Context   = {};
            VFSPath     Directory = {};
            uint32_t    Slot      = 0;
        };

        void        ScanDirectory(ScanContext ctx, VFSPath dir);
        bool        TrySubmitDirectory(ScanContext ctx, VFSPath dir);
        bool        TryAcquireTask(uint32_t& out_slot);
        void        ReleaseTask(uint32_t slot);
        void        OnTaskComplete(bool cancelled);
        void        ReportError(const VFSPath& path, const char* operation, VFSError error);
        static void RunScanTask(void* context);

        int         AcquireSlot();
        void        ReleaseSlot(int slot);

        void*       m_complete_callback_ctx           = nullptr;
        void (*m_complete_callback)(void*, ScanStats) = nullptr;

        PaddedAtomic<bool>                             m_is_scanning{};
        PaddedAtomic<uint32_t>                         m_completion_callbacks{};
        PaddedAtomic<bool>                             m_cancel_requested{};
        PaddedAtomic<int32_t>                          m_pending_tasks{};
        PaddedAtomic<uint64_t>                         m_files_found{};
        PaddedAtomic<uint64_t>                         m_dirs_found{};
        PaddedAtomic<uint64_t>                         m_metas_created{};
        PaddedAtomic<uint64_t>                         m_metas_updated{};
        PaddedAtomic<uint64_t>                         m_metas_up_to_date{};
        PaddedAtomic<uint64_t>                         m_errors{};
        std::chrono::steady_clock::time_point          m_scan_start{};

        std::counting_semaphore<MaxConcurrentDirLists> m_dir_semaphore{MaxConcurrentDirLists};

        Core::Memory::ArenaAllocator                   m_slot_arenas[MaxConcurrentDirLists];
        PaddedAtomic<bool>                             m_slot_in_use[MaxConcurrentDirLists];
        ScanTask                                       m_tasks[MaxScanTasks]       = {};
        PaddedAtomic<bool>                             m_task_in_use[MaxScanTasks] = {};
        bool                                           m_arenas_ready              = false;
        ZEngine::Core::VFS::AssetRegistry*             m_registry                  = nullptr;
    };

} // namespace ZEngine::Core::VFS
