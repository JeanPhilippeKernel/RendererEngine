#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/UnorderedHashMap.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Importers/ImportJob.h>
#include <mutex>

namespace ZEngine::Importers
{
    // Thread-safe bounded max-heap with path-hash lookup. Matching requests
    // preserve callbacks and may upgrade priority; conflicting requests fail.
    class ImportQueue
    {
    public:
        enum class EnqueueResult : uint8_t
        {
            Inserted,
            Merged,
            Rejected,
        };
        void                        Initialize(Core::Memory::ArenaAllocator* arena);

        // Identical queued imports share one job and preserve all callbacks.
        // Conflicting metadata, hash collisions and exhausted capacity fail.
        [[nodiscard]] EnqueueResult Enqueue(const ImportJob& job);

        // Remove and return the highest-priority job. Returns false if empty.
        bool                        TryPop(ImportJob& out_job);

        bool                        IsEmpty() const;
        uint32_t                    Size() const;
        bool                        Contains(const Core::VFS::VFSPath& path) const;

    private:
        mutable std::mutex                                     m_mutex;
        Core::Containers::Array<ImportJob>                     m_heap;  // max-heap by Priority
        Core::Containers::UnorderedHashMap<uint64_t, uint32_t> m_index; // path hash → heap pos

        void                                                   SiftUp(uint32_t pos);
        void                                                   SiftDown(uint32_t pos);
        void                                                   SwapAt(uint32_t a, uint32_t b);
    };
} // namespace ZEngine::Importers
