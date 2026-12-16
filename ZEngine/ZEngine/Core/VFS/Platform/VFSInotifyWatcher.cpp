#include <ZEngine/Core/VFS/Platform/VFSInotifyWatcher.h>
#if defined(__linux__)
#include <ZEngine/Helpers/MemoryOperations.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>
#include <cerrno>
#include <filesystem>

namespace ZEngine::Core::VFS
{
    static constexpr uint32_t WATCH_MASK = IN_CREATE | IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;

    size_t                    VFSInotifyWatcher::ClampedLength(const char* text)
    {
        const size_t length = Helpers::secure_strlen(text);
        return length < MAX_FILE_PATH_COUNT ? length : MAX_FILE_PATH_COUNT - 1;
    }

    bool VFSInotifyWatcher::JoinPath(char* out, size_t out_size, const char* directory, const char* name)
    {
        if (!out || !out_size || !directory)
        {
            return false;
        }
        const size_t directory_length = Helpers::secure_strlen(directory);
        const size_t name_length      = name ? Helpers::secure_strlen(name) : 0;
        const size_t separator        = name_length && directory_length && directory[directory_length - 1] != '/' ? 1 : 0;
        if (directory_length >= out_size || separator > out_size - directory_length - 1 || name_length > out_size - directory_length - separator - 1)
        {
            return false;
        }
        out[0] = '\0';
        if (directory_length)
        {
            Helpers::secure_strncpy(out, out_size, directory, directory_length);
        }
        size_t length = directory_length;
        if (separator)
        {
            out[length++] = '/';
            out[length]   = '\0';
        }
        if (name_length)
        {
            Helpers::secure_strncpy(out + length, out_size - length, name, name_length);
        }
        return true;
    }

    VFSWatchEvent VFSInotifyWatcher::MakeEvent(const char* path, WatchEventKind kind, bool is_directory)
    {
        VFSWatchEvent ev{};
        Helpers::secure_strncpy(ev.Path, sizeof(ev.Path), path, ClampedLength(path));
        ev.Kind                  = kind;
        ev.IsDirectory           = is_directory;
        ev.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
        return ev;
    }

    VFSInotifyWatcher::VFSInotifyWatcher()
    {
        m_inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);

        if (pipe2(m_wake_pipe, O_NONBLOCK | O_CLOEXEC) != 0)
        {
            m_wake_pipe[0] = -1;
            m_wake_pipe[1] = -1;
        }
    }

    VFSInotifyWatcher::~VFSInotifyWatcher()
    {
        StopThread();

        if (m_inotify_fd >= 0)
        {
            close(m_inotify_fd);
            m_inotify_fd = -1;
        }
        for (int& fd : m_wake_pipe)
        {
            if (fd >= 0)
            {
                close(fd);
                fd = -1;
            }
        }
    }

    void VFSInotifyWatcher::Initialize(Memory::ArenaAllocator* arena, size_t capacity, size_t event_capacity)
    {
        std::lock_guard<std::mutex> lock(m_watch_mutex);

        if (!arena)
        {
            m_arena = nullptr;
            return;
        }
        event_capacity       = event_capacity ? event_capacity : 1;
        event_capacity       = event_capacity > VFSWatchEventQueue::MaxEvents ? VFSWatchEventQueue::MaxEvents : event_capacity;
        m_directory_capacity = event_capacity * 2;
        m_wd_to_entry.init(arena, m_directory_capacity);
        m_roots.init(arena, capacity);
        m_batch.init(arena, 0);
        m_pending_moves.init(arena, 0);
        if (!m_queue.Initialize(arena, event_capacity) || !m_batch.try_reserve(event_capacity) || !m_pending_moves.try_reserve(event_capacity))
        {
            m_arena = nullptr;
            return;
        }
        m_arena = arena;
    }

    int VFSInotifyWatcher::AddDirectory(WatchHandle handle, const char* directory)
    {
        auto* root = m_roots.find(handle);
        if (!root || !directory || Helpers::secure_strlen(directory) >= MAX_FILE_PATH_COUNT || (m_wd_to_entry.size() + 1) * 4 > m_wd_to_entry.capacity() * 3 || root->Descriptors.size() == root->Descriptors.capacity())
        {
            VFSWatchEvent overflow         = {};
            overflow.Kind                  = WatchEventKind::Overflow;
            overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
            PushEvent(overflow);
            return -1;
        }
        const int wd = inotify_add_watch(m_inotify_fd, directory, WATCH_MASK);
        if (wd < 0)
        {
            VFSWatchEvent overflow{};
            overflow.Kind                  = WatchEventKind::Overflow;
            overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
            PushEvent(overflow);
            return -1;
        }

        if (const auto* existing = m_wd_to_entry.find(wd))
        {
            if (existing->Owner == handle && Helpers::secure_strcmp(existing->Path, directory) == 0)
            {
                return wd;
            }
            VFSWatchEvent overflow = {};
            overflow.Kind          = WatchEventKind::Overflow;
            PushEvent(overflow);
            return -1;
        }

        WatchDescriptor descriptor;
        Helpers::secure_strncpy(descriptor.Path, sizeof(descriptor.Path), directory, ClampedLength(directory));
        descriptor.Owner  = handle;
        m_wd_to_entry[wd] = descriptor;

        root->Descriptors.push(wd);
        return wd;
    }

    void VFSInotifyWatcher::AddSubtree(WatchHandle handle, const char* directory)
    {
        const auto report_loss = [this]() {
            VFSWatchEvent overflow         = {};
            overflow.Kind                  = WatchEventKind::Overflow;
            overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
            PushEvent(overflow);
        };
        std::error_code ec  = {};
        auto            it  = std::filesystem::recursive_directory_iterator(directory, std::filesystem::directory_options::none, ec);
        const auto      end = std::filesystem::recursive_directory_iterator();
        if (ec)
        {
            report_loss();
            return;
        }
        for (; it != end; it.increment(ec))
        {
            if (ec)
            {
                report_loss();
                return;
            }
            const bool is_directory = it->is_directory(ec);
            if (ec)
            {
                report_loss();
                return;
            }
            if (is_directory)
            {
                AddDirectory(handle, it->path().c_str());
            }
        }
        if (ec)
        {
            report_loss();
        }
    }

    WatchHandle VFSInotifyWatcher::AddWatch(const char* native_path, bool recursive)
    {
        if (!IsValid() || !native_path || native_path[0] == '\0' || Helpers::secure_strlen(native_path) >= MAX_FILE_PATH_COUNT)
        {
            return INVALID_WATCH_HANDLE;
        }

        std::lock_guard<std::mutex> lock(m_watch_mutex);

        if (!m_next_handle || m_next_handle == INVALID_WATCH_HANDLE || (m_roots.size() + 1) * 4 > m_roots.capacity() * 3)
        {
            return INVALID_WATCH_HANDLE;
        }

        const WatchHandle handle = m_next_handle++;
        WatchRoot         root;
        Helpers::secure_strncpy(root.Root, sizeof(root.Root), native_path, ClampedLength(native_path));
        root.Recursive = recursive;
        root.Descriptors.init(m_arena, 0);
        if (!root.Descriptors.try_reserve(m_directory_capacity))
        {
            return INVALID_WATCH_HANDLE;
        }
        m_roots[handle] = std::move(root);

        if (AddDirectory(handle, native_path) < 0)
        {
            m_roots.remove(handle);
            return INVALID_WATCH_HANDLE;
        }

        if (recursive)
        {
            AddSubtree(handle, native_path);
        }
        return handle;
    }

    void VFSInotifyWatcher::RemoveWatch(WatchHandle handle)
    {
        std::lock_guard<std::mutex> lock(m_watch_mutex);

        WatchRoot*                  root = m_roots.find(handle);
        if (!root)
        {
            return;
        }

        for (size_t i = 0; i < root->Descriptors.size(); ++i)
        {
            const int wd = root->Descriptors[i];
            inotify_rm_watch(m_inotify_fd, wd);
            m_wd_to_entry.remove(wd);
        }
        m_roots.remove(handle);
    }

    void VFSInotifyWatcher::DropDescriptor(int wd)
    {
        WatchDescriptor* entry = m_wd_to_entry.find(wd);
        if (!entry)
        {
            return;
        }

        if (WatchRoot* root = m_roots.find(entry->Owner))
        {
            for (size_t i = 0; i < root->Descriptors.size(); ++i)
            {
                if (root->Descriptors[i] == wd)
                {
                    root->Descriptors.erase(i);
                    break;
                }
            }
        }
        m_wd_to_entry.remove(wd);
    }

    void VFSInotifyWatcher::PushEvent(const VFSWatchEvent& ev)
    {
        m_queue.Push(ev);
    }

    void VFSInotifyWatcher::AppendBatchEvent(const VFSWatchEvent& ev)
    {
        if (m_batch_lost)
        {
            return;
        }
        if (ev.Kind == WatchEventKind::Overflow || m_batch.size() == m_batch.capacity())
        {
            m_batch_lost = true;
            return;
        }
        m_batch.push(ev);
    }

    void VFSInotifyWatcher::TranslateBuffer(const char* buffer, size_t length)
    {
        m_batch.clear();
        m_batch_lost  = false;

        size_t offset = 0;
        while (offset + sizeof(inotify_event) <= length)
        {
            const inotify_event* raw  = reinterpret_cast<const inotify_event*>(buffer + offset);
            offset                   += sizeof(inotify_event) + raw->len;

            if (raw->mask & IN_Q_OVERFLOW)
            {
                VFSWatchEvent overflow{};
                overflow.Kind                  = WatchEventKind::Overflow;
                overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
                AppendBatchEvent(overflow);
                continue;
            }

            if (raw->mask & IN_IGNORED)
            {
                bool lost_root = false;
                {
                    std::lock_guard<std::mutex> lock(m_watch_mutex);
                    const WatchDescriptor*      descriptor = m_wd_to_entry.find(raw->wd);
                    const WatchRoot*            root       = descriptor ? m_roots.find(descriptor->Owner) : nullptr;
                    lost_root                              = root && Helpers::secure_strcmp(descriptor->Path, root->Root) == 0;
                    DropDescriptor(raw->wd);
                }
                if (lost_root)
                {
                    VFSWatchEvent overflow         = {};
                    overflow.Kind                  = WatchEventKind::Overflow;
                    overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
                    AppendBatchEvent(overflow);
                }
                continue;
            }

            char        path[MAX_FILE_PATH_COUNT] = {};
            WatchHandle owner                     = INVALID_WATCH_HANDLE;
            bool        recursive                 = false;
            bool        is_root                   = false;
            bool        path_valid                = false;
            {
                std::lock_guard<std::mutex> lock(m_watch_mutex);

                WatchDescriptor*            descriptor = m_wd_to_entry.find(raw->wd);
                if (!descriptor)
                {
                    continue;
                }

                owner                 = descriptor->Owner;
                const WatchRoot* root = m_roots.find(owner);
                recursive             = root && root->Recursive;
                is_root               = root && Helpers::secure_strcmp(descriptor->Path, root->Root) == 0;

                path_valid            = JoinPath(path, sizeof(path), descriptor->Path, raw->len ? raw->name : "");
            }
            if (!path_valid)
            {
                VFSWatchEvent overflow         = {};
                overflow.Kind                  = WatchEventKind::Overflow;
                overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
                AppendBatchEvent(overflow);
                continue;
            }

            const bool is_directory = (raw->mask & IN_ISDIR) != 0;

            if ((raw->mask & IN_UNMOUNT) || (is_root && (raw->mask & (IN_DELETE_SELF | IN_MOVE_SELF))))
            {
                VFSWatchEvent overflow         = {};
                overflow.Kind                  = WatchEventKind::Overflow;
                overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
                AppendBatchEvent(overflow);
            }
            if (raw->mask & (IN_DELETE_SELF | IN_MOVE_SELF))
            {
                AppendBatchEvent(MakeEvent(path, WatchEventKind::Deleted, true));
                continue;
            }

            if (raw->mask & IN_CREATE)
            {
                if (is_directory && recursive)
                {
                    std::lock_guard<std::mutex> lock(m_watch_mutex);
                    AddDirectory(owner, path);
                    AddSubtree(owner, path);
                }
                AppendBatchEvent(MakeEvent(path, WatchEventKind::Created, is_directory));
            }
            else if (raw->mask & (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB))
            {
                AppendBatchEvent(MakeEvent(path, WatchEventKind::Modified, is_directory));
            }
            else if (raw->mask & IN_DELETE)
            {
                AppendBatchEvent(MakeEvent(path, WatchEventKind::Deleted, is_directory));
            }
            else if (raw->mask & IN_MOVED_FROM)
            {
                PendingMove move;
                move.Cookie = raw->cookie;
                move.Event  = MakeEvent(path, WatchEventKind::Deleted, is_directory);
                if (m_pending_moves.size() == m_pending_moves.capacity())
                {
                    m_pending_moves.clear();
                    VFSWatchEvent overflow = {};
                    overflow.Kind          = WatchEventKind::Overflow;
                    AppendBatchEvent(overflow);
                }
                else
                {
                    m_pending_moves.push(move);
                }
            }
            else if (raw->mask & IN_MOVED_TO)
            {
                bool paired = false;
                for (size_t i = 0; i < m_pending_moves.size(); ++i)
                {
                    if (m_pending_moves[i].Cookie != raw->cookie)
                    {
                        continue;
                    }

                    VFSWatchEvent renamed = MakeEvent(path, WatchEventKind::Renamed, is_directory);
                    Helpers::secure_strcpy(renamed.OldPath, sizeof(renamed.OldPath), m_pending_moves[i].Event.Path);
                    AppendBatchEvent(renamed);
                    m_pending_moves.erase(i);
                    paired = true;
                    break;
                }

                if (!paired)
                {
                    AppendBatchEvent(MakeEvent(path, WatchEventKind::Created, is_directory));
                }

                if (is_directory && recursive)
                {
                    std::lock_guard<std::mutex> lock(m_watch_mutex);
                    AddDirectory(owner, path);
                    AddSubtree(owner, path);
                }
            }
        }

        m_queue.PushBatch(m_batch, [](const VFSWatchEvent& event) -> const VFSWatchEvent& { return event; }, m_batch_lost);
        m_batch.clear();
    }

    void VFSInotifyWatcher::FinishPendingEvents(bool read_failed)
    {
        if (m_pending_moves.empty() && !read_failed)
        {
            return;
        }
        // A move can be split even across nonblocking reads. Once a drain
        // reaches an empty queue, an unmatched old name could be a move out
        // or the first half of an in-root rename. Neither is proof of identity.
        m_queue.PushBatch(m_pending_moves, [](const PendingMove& move) -> const VFSWatchEvent& { return move.Event; }, true);
        m_pending_moves.clear();
    }

    void VFSInotifyWatcher::ReadPendingEvents()
    {
        if (m_inotify_fd < 0)
        {
            return;
        }

        alignas(inotify_event) char buffer[ZKilo(64)] = {};
        bool                        read_failed       = false;
        for (;;)
        {
            const ssize_t bytes = read(m_inotify_fd, buffer, sizeof(buffer));
            if (bytes < 0 && errno == EINTR)
            {
                continue;
            }
            if (bytes <= 0)
            {
                read_failed = bytes == 0 || (errno != EAGAIN && errno != EWOULDBLOCK);
                break;
            }
            TranslateBuffer(buffer, static_cast<size_t>(bytes));
        }
        FinishPendingEvents(read_failed);
    }

    void VFSInotifyWatcher::Poll(RawEventCallback cb, void* ctx)
    {
        if (!m_arena)
        {
            return;
        }

        if (!m_running.value.load(std::memory_order_acquire))
        {
            ReadPendingEvents();
        }

        m_queue.Drain(cb, ctx);
    }

    void VFSInotifyWatcher::ThreadMain()
    {
        pollfd fds[2];
        fds[0].fd     = m_inotify_fd;
        fds[0].events = POLLIN;
        fds[1].fd     = m_wake_pipe[0];
        fds[1].events = POLLIN;

        while (m_running.value.load(std::memory_order_acquire))
        {
            const int ready = ::poll(fds, 2, -1);
            if (ready < 0)
            {
                continue;
            }

            if (fds[1].revents & POLLIN)
            {
                char discard[64];
                while (read(m_wake_pipe[0], discard, sizeof(discard)) > 0)
                {
                }
                break;
            }

            if (fds[0].revents & POLLIN)
            {
                ReadPendingEvents();
            }
        }
    }

    void VFSInotifyWatcher::StartThread()
    {
        if (!IsValid() || m_running.value.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        m_thread = std::thread([this] { ThreadMain(); });
    }

    void VFSInotifyWatcher::StopThread()
    {
        if (!m_running.value.exchange(false, std::memory_order_acq_rel))
        {
            return;
        }

        if (m_wake_pipe[1] >= 0)
        {
            const char            wake    = 1;
            [[maybe_unused]] auto ignored = write(m_wake_pipe[1], &wake, 1);
        }
        if (m_thread.joinable())
        {
            m_thread.join();
        }
    }

    size_t VFSInotifyWatcher::DescriptorCount() const
    {
        std::lock_guard<std::mutex> lock(m_watch_mutex);
        return m_wd_to_entry.size();
    }

} // namespace ZEngine::Core::VFS
#endif // __linux__
