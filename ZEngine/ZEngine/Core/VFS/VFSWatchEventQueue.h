#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/VFS/IVFSPlatformWatcher.h>
#include <mutex>

namespace ZEngine::Core::VFS
{
    /// Bounded producer/owner handoff. A saturated queue reports one loss
    /// instead of allocating from the VFS arena on the watcher thread.
    class VFSWatchEventQueue final
    {
    public:
        static constexpr size_t MaxEvents = 4096;
        [[nodiscard]] bool      Initialize(Memory::ArenaAllocator* arena, size_t capacity)
        {
            if (!arena)
            {
                return false;
            }
            capacity = capacity ? capacity : 1;
            capacity = capacity > MaxEvents ? MaxEvents : capacity;
            m_pending.init(arena, 0);
            m_draining.init(arena, 0);
            return m_pending.try_reserve(capacity) && m_draining.try_reserve(capacity + 1);
        }

        void Push(const VFSWatchEvent& event)
        {
            std::lock_guard lock(m_mutex);
            PushLocked(event);
        }

        template <typename Range, typename Project>
        void PushBatch(const Range& events, Project project, bool lost)
        {
            std::lock_guard lock(m_mutex);
            for (const auto& event : events)
            {
                PushLocked(project(event));
            }
            if (lost)
            {
                VFSWatchEvent overflow = {};
                overflow.Kind          = WatchEventKind::Overflow;
                PushLocked(overflow);
            }
        }

        /// Called by a single polling owner. Producers may continue while the
        /// callbacks run; their events belong to the next drain.
        void Drain(RawEventCallback callback, void* context)
        {
            m_draining.clear();
            {
                std::lock_guard lock(m_mutex);
                for (const auto& event : m_pending)
                {
                    m_draining.push(event);
                }
                if (m_lost)
                {
                    VFSWatchEvent overflow         = {};
                    overflow.Kind                  = WatchEventKind::Overflow;
                    overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
                    m_draining.push(overflow);
                    m_lost = false;
                }
                m_pending.clear();
            }
            for (const auto& event : m_draining)
            {
                if (callback)
                {
                    callback(context, event);
                }
            }
        }

        template <typename Predicate>
        void Prune(Predicate keep, bool retain_loss)
        {
            std::lock_guard lock(m_mutex);
            size_t          kept = 0;
            for (size_t index = 0; index < m_pending.size(); ++index)
            {
                if (keep(m_pending[index]))
                {
                    m_pending[kept++] = m_pending[index];
                }
            }
            while (m_pending.size() > kept)
            {
                m_pending.erase(m_pending.size() - 1);
            }
            m_lost &= retain_loss;
        }

    private:
        void PushLocked(const VFSWatchEvent& event)
        {
            if (event.Kind == WatchEventKind::Overflow || m_pending.size() == m_pending.capacity())
            {
                m_lost = true;
                return;
            }
            m_pending.push(event);
        }

        std::mutex                       m_mutex    = {};
        Containers::Array<VFSWatchEvent> m_pending  = {};
        Containers::Array<VFSWatchEvent> m_draining = {};
        bool                             m_lost     = false;
    };
} // namespace ZEngine::Core::VFS
