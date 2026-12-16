#include <ZEngine/Core/VFS/Platform/VFSRDCWatcher.h>
#if defined(_WIN32)
#include <ZEngine/Helpers/MemoryOperations.h>

namespace ZEngine::Core::VFS
{
    static constexpr DWORD     NOTIFY_FILTER       = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
    static constexpr ULONG_PTR COMPLETION_KEY_STOP = 1;

    size_t                     VFSRDCWatcher::ClampedLength(const char* text)
    {
        const size_t length = Helpers::secure_strlen(text);
        return length < MAX_FILE_PATH_COUNT ? length : MAX_FILE_PATH_COUNT - 1;
    }

    bool VFSRDCWatcher::AppendWideName(char* out, size_t out_size, const char* root, const wchar_t* name, DWORD name_bytes)
    {
        if (!out || !out_size || !root || !name || !name_bytes || name_bytes % sizeof(wchar_t) != 0)
        {
            return false;
        }
        char      narrow[MAX_FILE_PATH_COUNT] = {};
        const int wide_length                 = static_cast<int>(name_bytes / sizeof(wchar_t));
        const int written                     = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, wide_length, narrow, sizeof(narrow) - 1, nullptr, nullptr);
        if (written <= 0)
        {
            return false;
        }
        narrow[written] = '\0';

        for (char* c = narrow; *c != '\0'; ++c)
        {
            if (*c == '/')
            {
                *c = '\\';
            }
        }

        const size_t root_length   = Helpers::secure_strlen(root);
        const bool   has_separator = (root_length > 0 && (root[root_length - 1] == '/' || root[root_length - 1] == '\\'));
        const size_t separator     = has_separator ? 0 : 1;
        const size_t name_length   = static_cast<size_t>(written);
        if (root_length >= out_size || separator > out_size - root_length - 1 || name_length > out_size - root_length - separator - 1)
        {
            return false;
        }

        out[0] = '\0';
        Helpers::secure_strncpy(out, out_size, root, root_length);

        size_t pos = root_length;
        if (separator)
        {
            out[pos++] = '\\';
            out[pos]   = '\0';
        }

        Helpers::secure_strncpy(out + pos, out_size - pos, narrow, name_length);
        return true;
    }

    VFSWatchEvent VFSRDCWatcher::MakeEvent(const char* path, WatchEventKind kind)
    {
        VFSWatchEvent ev{};
        Helpers::secure_strncpy(ev.Path, sizeof(ev.Path), path, ClampedLength(path));
        ev.Kind                  = kind;
        ev.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
        return ev;
    }

    VFSRDCWatcher::VFSRDCWatcher()
    {
        m_iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
    }

    VFSRDCWatcher::~VFSRDCWatcher()
    {
        StopThread();

        std::lock_guard<std::mutex> lock(m_watch_mutex);
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it)
        {
            WatchEntry* entry = (*it).second;
            if (entry && entry->DirHandle != INVALID_HANDLE_VALUE)
            {
                CancelIoEx(entry->DirHandle, &entry->Overlapped);
                CloseHandle(entry->DirHandle);
                entry->DirHandle = INVALID_HANDLE_VALUE;
            }
        }
        m_entries.clear();

        if (m_iocp)
        {
            CloseHandle(m_iocp);
            m_iocp = nullptr;
        }
    }

    void VFSRDCWatcher::Initialize(Memory::ArenaAllocator* arena, size_t capacity, size_t event_capacity)
    {
        std::lock_guard<std::mutex> lock(m_watch_mutex);

        if (!arena)
        {
            m_arena = nullptr;
            return;
        }
        m_entries.init(arena, capacity);
        event_capacity = event_capacity ? event_capacity : 1;
        event_capacity = event_capacity > VFSWatchEventQueue::MaxEvents ? VFSWatchEventQueue::MaxEvents : event_capacity;
        m_batch.init(arena, 0);
        if (!m_queue.Initialize(arena, event_capacity) || !m_batch.try_reserve(event_capacity))
        {
            m_arena = nullptr;
            return;
        }
        m_arena = arena;
    }

    bool VFSRDCWatcher::ReissueRead(WatchEntry* entry)
    {
        Helpers::secure_memset(&entry->Overlapped, 0, sizeof(entry->Overlapped), sizeof(entry->Overlapped));
        return ReadDirectoryChangesW(entry->DirHandle, entry->Buffer, sizeof(entry->Buffer), entry->Recursive ? TRUE : FALSE, NOTIFY_FILTER, nullptr, &entry->Overlapped, nullptr) != FALSE;
    }

    WatchHandle VFSRDCWatcher::AddWatch(const char* native_path, bool recursive)
    {
        if (!IsValid() || !native_path || native_path[0] == '\0' || Helpers::secure_strlen(native_path) >= MAX_FILE_PATH_COUNT)
        {
            return INVALID_WATCH_HANDLE;
        }

        wchar_t wide_path[MAX_FILE_PATH_COUNT] = {};
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, native_path, -1, wide_path, MAX_FILE_PATH_COUNT))
        {
            return INVALID_WATCH_HANDLE;
        }
        const HANDLE dir = CreateFileW(wide_path, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (dir == INVALID_HANDLE_VALUE)
        {
            return INVALID_WATCH_HANDLE;
        }

        std::lock_guard<std::mutex> lock(m_watch_mutex);

        if (!m_next_handle || m_next_handle == INVALID_WATCH_HANDLE || (m_entries.size() + 1) * 4 > m_entries.capacity() * 3)
        {
            CloseHandle(dir);
            return INVALID_WATCH_HANDLE;
        }

        void* storage = ZAlloc(m_arena, sizeof(WatchEntry), ZAlignof<WatchEntry>());
        if (!storage)
        {
            CloseHandle(dir);
            return INVALID_WATCH_HANDLE;
        }

        WatchEntry*       entry  = new (storage) WatchEntry();
        const WatchHandle handle = m_next_handle++;
        entry->DirHandle         = dir;
        entry->Handle            = handle;
        entry->Recursive         = recursive;
        Helpers::secure_strncpy(entry->Root, sizeof(entry->Root), native_path, ClampedLength(native_path));
        for (char* c = entry->Root; *c != '\0'; ++c)
        {
            if (*c == '/')
            {
                *c = '\\';
            }
        }

        if (!CreateIoCompletionPort(dir, m_iocp, reinterpret_cast<ULONG_PTR>(entry), 0) || !ReissueRead(entry))
        {
            CloseHandle(dir);
            entry->DirHandle = INVALID_HANDLE_VALUE;
            return INVALID_WATCH_HANDLE;
        }

        m_entries[handle] = entry;
        return handle;
    }

    void VFSRDCWatcher::RemoveWatch(WatchHandle handle)
    {
        std::lock_guard<std::mutex> lock(m_watch_mutex);

        WatchEntry**                slot = m_entries.find(handle);
        if (!slot || !*slot)
        {
            return;
        }

        WatchEntry* entry = *slot;
        CancelIoEx(entry->DirHandle, &entry->Overlapped);
        CloseHandle(entry->DirHandle);
        entry->DirHandle = INVALID_HANDLE_VALUE;

        m_entries.remove(handle);
    }

    void VFSRDCWatcher::ProcessNotifications(WatchEntry* entry, DWORD bytes)
    {
        if (bytes == 0)
        {
            VFSWatchEvent overflow{};
            overflow.Kind                  = WatchEventKind::Overflow;
            overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
            PushEvent(overflow);
            return;
        }

        m_batch.clear();
        m_batch_lost                              = false;

        char  pending_rename[MAX_FILE_PATH_COUNT] = {};
        bool  has_pending_rename                  = false;
        bool  lost_rename                         = false;

        DWORD offset                              = 0;
        for (;;)
        {
            const FILE_NOTIFY_INFORMATION* info                      = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(entry->Buffer + offset);

            char                           path[MAX_FILE_PATH_COUNT] = {};
            if (!AppendWideName(path, sizeof(path), entry->Root, info->FileName, info->FileNameLength))
            {
                lost_rename        = true;
                has_pending_rename = false;
                if (info->NextEntryOffset == 0)
                {
                    break;
                }
                offset += info->NextEntryOffset;
                continue;
            }

            // An old name can only be paired with the immediately following
            // new name. A missing or split pair cannot safely update the
            // registry because it would lose the asset's identity.
            if (has_pending_rename && info->Action != FILE_ACTION_RENAMED_NEW_NAME)
            {
                lost_rename        = true;
                has_pending_rename = false;
            }

            switch (info->Action)
            {
                case FILE_ACTION_ADDED:
                    AppendBatchEvent(MakeEvent(path, WatchEventKind::Created));
                    break;
                case FILE_ACTION_REMOVED:
                    AppendBatchEvent(MakeEvent(path, WatchEventKind::Deleted));
                    break;
                case FILE_ACTION_MODIFIED:
                    AppendBatchEvent(MakeEvent(path, WatchEventKind::Modified));
                    break;
                case FILE_ACTION_RENAMED_OLD_NAME:
                    Helpers::secure_strcpy(pending_rename, sizeof(pending_rename), path);
                    has_pending_rename = true;
                    break;
                case FILE_ACTION_RENAMED_NEW_NAME:
                {
                    VFSWatchEvent renamed = MakeEvent(path, has_pending_rename ? WatchEventKind::Renamed : WatchEventKind::Created);
                    if (has_pending_rename)
                    {
                        Helpers::secure_strcpy(renamed.OldPath, sizeof(renamed.OldPath), pending_rename);
                        has_pending_rename = false;
                    }
                    AppendBatchEvent(renamed);
                    break;
                }
                default:
                    break;
            }

            if (info->NextEntryOffset == 0)
            {
                break;
            }
            offset += info->NextEntryOffset;
        }

        if (lost_rename || has_pending_rename)
        {
            VFSWatchEvent overflow         = {};
            overflow.Kind                  = WatchEventKind::Overflow;
            overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
            AppendBatchEvent(overflow);
        }

        m_queue.PushBatch(m_batch, [](const VFSWatchEvent& event) -> const VFSWatchEvent& { return event; }, m_batch_lost);
        m_batch.clear();
    }

    void VFSRDCWatcher::PushEvent(const VFSWatchEvent& ev)
    {
        m_queue.Push(ev);
    }

    void VFSRDCWatcher::AppendBatchEvent(const VFSWatchEvent& ev)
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

    void VFSRDCWatcher::DrainCompletions(DWORD timeout_ms)
    {
        for (;;)
        {
            DWORD       bytes      = 0;
            ULONG_PTR   key        = 0;
            OVERLAPPED* overlapped = nullptr;

            const bool  completed  = GetQueuedCompletionStatus(m_iocp, &bytes, &key, &overlapped, timeout_ms) != FALSE;
            if (!completed && !overlapped)
            {
                return;
            }
            if (key == COMPLETION_KEY_STOP)
            {
                return;
            }

            WatchEntry* entry = reinterpret_cast<WatchEntry*>(key);
            if (!entry)
            {
                continue;
            }

            {
                // Removal closes the handle and cancels the operation. Keep
                // the watch lock through processing and reissue so it cannot
                // race either operation after the entry has been validated.
                std::lock_guard<std::mutex> lock(m_watch_mutex);
                WatchEntry**                slot = m_entries.find(entry->Handle);
                if (!slot || *slot != entry)
                {
                    continue;
                }

                if (completed)
                {
                    ProcessNotifications(entry, bytes);
                }
                const bool reissued = ReissueRead(entry);
                if (!completed || !reissued)
                {
                    VFSWatchEvent overflow         = {};
                    overflow.Kind                  = WatchEventKind::Overflow;
                    overflow.ObservedAtNanoseconds = VFSWatchTimestampNowNanoseconds();
                    PushEvent(overflow);
                }
            }

            timeout_ms = 0;
        }
    }

    void VFSRDCWatcher::Poll(RawEventCallback cb, void* ctx)
    {
        if (!m_arena)
        {
            return;
        }

        if (!m_running.value.load(std::memory_order_acquire))
        {
            DrainCompletions(0);
        }
        m_queue.Drain(cb, ctx);
    }

    void VFSRDCWatcher::ThreadMain()
    {
        while (m_running.value.load(std::memory_order_acquire))
        {
            DrainCompletions(INFINITE);
        }
    }

    void VFSRDCWatcher::StartThread()
    {
        if (!IsValid() || m_running.value.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        m_thread = std::thread([this] { ThreadMain(); });
    }

    void VFSRDCWatcher::StopThread()
    {
        if (!m_running.value.exchange(false, std::memory_order_acq_rel))
        {
            return;
        }

        PostQueuedCompletionStatus(m_iocp, 0, COMPLETION_KEY_STOP, nullptr);
        if (m_thread.joinable())
        {
            m_thread.join();
        }
    }

    size_t VFSRDCWatcher::WatchCount() const
    {
        std::lock_guard<std::mutex> lock(m_watch_mutex);
        return m_entries.size();
    }

} // namespace ZEngine::Core::VFS
#endif // _WIN32
