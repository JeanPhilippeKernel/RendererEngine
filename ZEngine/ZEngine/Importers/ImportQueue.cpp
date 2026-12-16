#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Importers/ImportQueue.h>
#include <algorithm>
#include <cstring>

namespace ZEngine::Importers
{
    namespace
    {
        bool SameText(const char* a, const char* b, size_t capacity)
        {
            const auto* end_a = static_cast<const char*>(std::memchr(a, '\0', capacity));
            const auto* end_b = static_cast<const char*>(std::memchr(b, '\0', capacity));
            if (!end_a || !end_b || end_a - a != end_b - b)
            {
                return false;
            }
            return Helpers::secure_memcmp(a, capacity, b, capacity, static_cast<size_t>(end_a - a)) == 0;
        }

        bool SameImportMetadata(const Core::VFS::MetaFileData& a, const Core::VFS::MetaFileData& b)
        {
            if (a.AssetUUID != b.AssetUUID || a.SourceHash != b.SourceHash || a.SettingsCount != b.SettingsCount || a.SettingsCount > Core::VFS::META_MAX_SETTINGS || !SameText(a.ImporterName, b.ImporterName, sizeof(a.ImporterName)) || !SameText(a.SourcePath, b.SourcePath, sizeof(a.SourcePath)) || !SameText(a.ArtifactPath, b.ArtifactPath, sizeof(a.ArtifactPath)))
            {
                return false;
            }
            for (uint32_t i = 0; i < a.SettingsCount; ++i)
            {
                if (!SameText(a.Settings[i].Key, b.Settings[i].Key, sizeof(a.Settings[i].Key)) || !SameText(a.Settings[i].Value, b.Settings[i].Value, sizeof(a.Settings[i].Value)))
                {
                    return false;
                }
            }
            return true;
        }
    } // namespace

    void ImportQueue::Initialize(Core::Memory::ArenaAllocator* arena)
    {
        m_heap.init(arena, 256);
        m_index.init(arena, 256);
    }

    void ImportQueue::SwapAt(uint32_t a, uint32_t b)
    {
        ImportJob tmp = m_heap[a];
        m_heap[a]     = m_heap[b];
        m_heap[b]     = tmp;
        auto* index_a = m_index.find(m_heap[a].Path.Hash());
        auto* index_b = m_index.find(m_heap[b].Path.Hash());
        ZENGINE_VALIDATE_ASSERT(index_a && index_b, "ImportQueue: heap index is inconsistent")
        *index_a = a;
        *index_b = b;
    }

    void ImportQueue::SiftUp(uint32_t pos)
    {
        while (pos > 0)
        {
            uint32_t parent = (pos - 1) / 2;
            if (static_cast<uint8_t>(m_heap[pos].Priority) <= static_cast<uint8_t>(m_heap[parent].Priority))
            {
                break;
            }
            SwapAt(pos, parent);
            pos = parent;
        }
    }

    void ImportQueue::SiftDown(uint32_t pos)
    {
        uint32_t n = static_cast<uint32_t>(m_heap.size());
        while (true)
        {
            uint32_t largest = pos;
            uint32_t left    = 2 * pos + 1;
            uint32_t right   = 2 * pos + 2;
            if (left<n&& static_cast<uint8_t>(m_heap[left].Priority)> static_cast<uint8_t>(m_heap[largest].Priority))
            {
                largest = left;
            }
            if (right<n&& static_cast<uint8_t>(m_heap[right].Priority)> static_cast<uint8_t>(m_heap[largest].Priority))
            {
                largest = right;
            }
            if (largest == pos)
            {
                break;
            }
            SwapAt(pos, largest);
            pos = largest;
        }
    }

    ImportQueue::EnqueueResult ImportQueue::Enqueue(const ImportJob& job)
    {
        std::lock_guard lock(m_mutex);

        if (!job.Path.IsValid() || job.Path.IsRoot() || job.Meta.AssetUUID.is_nil() || job.Meta.SettingsCount > Core::VFS::META_MAX_SETTINGS || job.Priority > ImportPriority::Immediate || !job.HasValidCallbacks())
        {
            return EnqueueResult::Rejected;
        }

        uint64_t  hash     = job.Path.Hash();
        uint32_t* existing = m_index.find(hash);

        if (existing)
        {
            ImportJob& queued = m_heap[*existing];
            if (queued.Path != job.Path || !SameImportMetadata(queued.Meta, job.Meta) || !queued.TryMergeCallbacks(job))
            {
                return EnqueueResult::Rejected;
            }
            queued.RequeueCount = std::max(queued.RequeueCount, job.RequeueCount);
            if (static_cast<uint8_t>(job.Priority) > static_cast<uint8_t>(m_heap[*existing].Priority))
            {
                m_heap[*existing].Priority = job.Priority;
                SiftUp(*existing);
            }
            return EnqueueResult::Merged;
        }

        if ((m_index.size() + 1) * 4 > m_index.capacity() * 3 || !m_heap.try_push(job))
        {
            return EnqueueResult::Rejected;
        }
        uint32_t pos = static_cast<uint32_t>(m_heap.size());
        --pos;
        m_index.insert(hash, pos);
        SiftUp(pos);
        return EnqueueResult::Inserted;
    }

    bool ImportQueue::TryPop(ImportJob& out_job)
    {
        std::lock_guard lock(m_mutex);
        if (m_heap.empty())
        {
            return false;
        }

        out_job = m_heap[0];
        m_index.remove(out_job.Path.Hash());

        uint32_t n = static_cast<uint32_t>(m_heap.size());
        if (n > 1)
        {
            m_heap[0] = m_heap[n - 1];
            m_heap.pop();
            auto* index = m_index.find(m_heap[0].Path.Hash());
            ZENGINE_VALIDATE_ASSERT(index, "ImportQueue: heap index is inconsistent")
            *index = 0;
            SiftDown(0);
        }
        else
        {
            m_heap.pop();
        }
        return true;
    }

    bool ImportQueue::IsEmpty() const
    {
        std::lock_guard lock(m_mutex);
        return m_heap.empty();
    }

    uint32_t ImportQueue::Size() const
    {
        std::lock_guard lock(m_mutex);
        return static_cast<uint32_t>(m_heap.size());
    }

    bool ImportQueue::Contains(const Core::VFS::VFSPath& path) const
    {
        std::lock_guard lock(m_mutex);
        const auto*     index = m_index.find(path.Hash());
        return index && m_heap[*index].Path == path;
    }
} // namespace ZEngine::Importers
