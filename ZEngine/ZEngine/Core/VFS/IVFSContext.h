#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/IVFSBackend.h>
#include <ZEngine/Core/VFS/IVFSFile.h>
#include <ZEngine/Core/VFS/VFSPath.h>
#include <cstdint>
#include <utility>

namespace ZEngine::Core::VFS
{

    struct VFSImportPublication
    {
        uint64_t           Id = 0;

        [[nodiscard]] bool IsValid() const
        {
            return Id != 0;
        }
    };

    // Pure native caller-facade storage description, not an operational root or
    // pin. The complete fixed object and native arena family contain all retained
    // facade state; independently retained root/provider/mapping domains are
    // reported by their existing working-memory contracts. No external mutable
    // service graph is implied by an arena pointer. Stable until the cook ends.
    struct VFSContextStorage
    {
        const void*                   Object      = nullptr;
        size_t                        ObjectBytes = 0;
        const Memory::ArenaAllocator* Arena       = nullptr;
    };

    struct IVFSContext
    {
        virtual ~IVFSContext() = default;

        // Unknown custom facades fail closed. No allocation, root acquisition,
        // watcher changes or provider callbacks are permitted in this query.
        [[nodiscard]] virtual VFSResult<VFSContextStorage> NativeStorage() const noexcept
        {
            return VFSResult<VFSContextStorage>::Fail(VFSError::Unsupported);
        }

        [[nodiscard]] virtual VFSResult<void> AcquirePublicationRoot(const VFSPath&, VFSPublicationRootLease*, IVFSWorkingMemoryBudget* = nullptr)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }
        // Capture a parent anchor during project setup. Directory creation and
        // acquisition are deferred until WithRoot runs on the caller's worker.
        [[nodiscard]] virtual VFSResult<void> PreparePublicationDirectory(const VFSPath&, Helpers::Ref<VFSPublicationDirectory>*)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }
        [[nodiscard]] virtual VFSResult<void> AcquireScratchRoot(const VFSPath&, VFSScratchRootLease*, IVFSWorkingMemoryBudget* = nullptr)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }
        [[nodiscard]] virtual VFSResult<void> AcquireReadRoot(const VFSPath&, VFSReadRootLease*, IVFSWorkingMemoryBudget* = nullptr)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }

        [[nodiscard]] virtual VFSResult<IVFSFile*>                      Open(const VFSPath& absolute_path, VFSOpenFlags flags)                 = 0;
        [[nodiscard]] virtual VFSResult<Containers::Array<VFSDirEntry>> List(const VFSPath& absolute_dir, Memory::ArenaAllocator* out_arena)   = 0;

        [[nodiscard]] virtual VFSResult<VFSFileStat>                    Stat(const VFSPath& absolute_path)                                     = 0;

        [[nodiscard]] virtual VFSResult<bool>                           Exists(const VFSPath& absolute_path)                                   = 0;

        [[nodiscard]] virtual VFSResult<void>                           Mount(IVFSBackend* backend, const VFSPath& logical_root, int priority) = 0;

        [[nodiscard]] virtual VFSResult<void>                           Unmount(const VFSPath& logical_root)                                   = 0;

        [[nodiscard]] virtual VFSResult<void>                           CreateDir(const VFSPath& absolute_path)                                = 0;

        // Unlike recursive CreateDir, fail if the directory name already exists.
        [[nodiscard]] virtual VFSResult<void>                           CreateDirExclusive(const VFSPath&)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }

        [[nodiscard]] virtual VFSResult<void> Remove(const VFSPath& absolute_path)           = 0;

        // Recursively remove a directory and all its contents.
        [[nodiscard]] virtual VFSResult<void> RemoveAll(const VFSPath& absolute_path)        = 0;

        [[nodiscard]] virtual VFSResult<void> Rename(const VFSPath& src, const VFSPath& dst) = 0;

        /// Atomically rename without replacing a destination. Unsupported backends fail closed.
        [[nodiscard]] virtual VFSResult<void> RenameNoReplace(const VFSPath&, const VFSPath&)
        {
            return VFSResult<void>::Fail(VFSError::Unsupported);
        }

        virtual void                          Close(IVFSFile* const file) = 0;

        // Always release the wrapper, but preserve the checked close outcome. Native
        // Close must invalidate once, including on failure; teardown cannot retry it.
        [[nodiscard]] virtual VFSResult<void> CloseChecked(IVFSFile* file)
        {
            if (!file)
            {
                return VFSResult<void>::Ok();
            }
            const auto result = file->Close();
            Close(file);
            return result;
        }

        // Editor importers use this scope to publish a group of generated files without
        // letting watcher callbacks index the group while it is incomplete. Default
        // no-ops preserve the lightweight VFS contexts used by tools and tests.
        [[nodiscard]] virtual VFSImportPublication BeginImportPublication()
        {
            return {};
        }
        virtual void               RecordImportPublicationArtifact(VFSImportPublication, const VFSPath&) {}
        virtual void               EndImportPublication(VFSImportPublication) {}

        // Owner-thread watcher deferral. Unknown facades fail closed. Events
        // observed during a lease remain pending until the owner releases it.
        [[nodiscard]] virtual bool TryBeginWatchDeferral(uint64_t*) noexcept
        {
            return false;
        }
        [[nodiscard]] virtual bool WatchDeferralChanged(uint64_t) const noexcept
        {
            return true;
        }
        [[nodiscard]] virtual bool WatchDeferralOverflowed(uint64_t) const noexcept
        {
            return true;
        }
        /// A read-only revision of deferred delivery; false means the lease or
        /// its event history is no longer reliable. This does not drain events.
        [[nodiscard]] virtual bool WatchDeferralRevision(uint64_t, uint64_t*) const noexcept
        {
            return false;
        }
        /// True only while the lease has reliable native watcher coverage.
        [[nodiscard]] virtual bool WatchDeferralHasCoverage(uint64_t) const noexcept
        {
            return false;
        }
        // Recovery observation defers delivered events while a known loss is
        // being reconciled. It does not fence native or debounced event queues.
        [[nodiscard]] virtual bool TryBeginWatchRecoveryObservation(uint64_t*) noexcept
        {
            return false;
        }
        [[nodiscard]] virtual bool WatchRecoveryObservationChanged(uint64_t) const noexcept
        {
            return true;
        }
        [[nodiscard]] virtual bool WatchRecoveryObservationOverflowed(uint64_t) const noexcept
        {
            return true;
        }
        /// True when lost watcher events require a verified registry recovery.
        /// A normal scan alone is not such proof.
        [[nodiscard]] virtual bool WatchRecoveryRequired() const noexcept
        {
            return false;
        }
        virtual void EndWatchDeferral(uint64_t) noexcept {}

        virtual void Shutdown() = 0;
    };

    /// Exclusive owner-thread watcher lease. The context outlives the lease.
    class VFSWatchDeferral final
    {
    public:
        VFSWatchDeferral() = default;
        ~VFSWatchDeferral()
        {
            Reset();
        }
        VFSWatchDeferral(const VFSWatchDeferral&)            = delete;
        VFSWatchDeferral& operator=(const VFSWatchDeferral&) = delete;
        VFSWatchDeferral(VFSWatchDeferral&& other) noexcept : m_context(std::exchange(other.m_context, nullptr)), m_id(std::exchange(other.m_id, 0)), m_recovery(std::exchange(other.m_recovery, false)) {}
        VFSWatchDeferral& operator=(VFSWatchDeferral&& other) noexcept
        {
            if (this != &other)
            {
                Reset();
                m_context  = std::exchange(other.m_context, nullptr);
                m_id       = std::exchange(other.m_id, 0);
                m_recovery = std::exchange(other.m_recovery, false);
            }
            return *this;
        }
        [[nodiscard]] bool TryAcquire(IVFSContext* context) noexcept
        {
            uint64_t id = 0;
            if (m_context || !context || !context->TryBeginWatchDeferral(&id) || !id)
            {
                return false;
            }
            m_context = context;
            m_id      = id;
            return true;
        }
        [[nodiscard]] bool Changed() const noexcept
        {
            return !m_context || (m_recovery ? m_context->WatchRecoveryObservationChanged(m_id) : m_context->WatchDeferralChanged(m_id));
        }
        [[nodiscard]] bool Overflowed() const noexcept
        {
            return !m_context || (m_recovery ? m_context->WatchRecoveryObservationOverflowed(m_id) : m_context->WatchDeferralOverflowed(m_id));
        }
        /// Read the deferred event revision without consuming queued events.
        [[nodiscard]] bool Revision(uint64_t* revision) const noexcept
        {
            return m_context && !m_recovery && m_context->WatchDeferralRevision(m_id, revision);
        }
        /// Check whether this deferral still has reliable watcher coverage.
        [[nodiscard]] bool HasCoverage() const noexcept
        {
            return m_context && !m_recovery && m_context->WatchDeferralHasCoverage(m_id);
        }
        [[nodiscard]] bool TryAcquireRecovery(IVFSContext* context) noexcept
        {
            uint64_t id = 0;
            if (m_context || !context || !context->TryBeginWatchRecoveryObservation(&id) || !id)
            {
                return false;
            }
            m_context  = context;
            m_id       = id;
            m_recovery = true;
            return true;
        }
        explicit operator bool() const noexcept
        {
            return m_context != nullptr;
        }
        void Reset() noexcept
        {
            if (m_context)
            {
                m_context->EndWatchDeferral(m_id);
                m_context  = nullptr;
                m_id       = 0;
                m_recovery = false;
            }
        }

    private:
        IVFSContext* m_context  = nullptr;
        uint64_t     m_id       = 0;
        bool         m_recovery = false;
    };

} // namespace ZEngine::Core::VFS
