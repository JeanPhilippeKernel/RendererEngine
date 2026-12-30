#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/VFS/IVFSBackend.h>
#include <ZEngine/ZEngineDef.h>
#include <shared_mutex>
#include <span>

namespace ZEngine::Core::VFS
{
    struct MountPoint
    {
        IVFSBackend*                   Backend      = nullptr;
        VFSPath                        LogicalRoot  = {};
        int                            Priority     = 0;
        Helpers::Ref<IVFSRootProvider> RootProvider = {};
    };

    struct ResolveResult
    {
        IVFSBackend* Backend      = nullptr;
        VFSPath      RelativePath = {};
    };

    struct VFSMountTable
    {
        static constexpr uint32_t kMaxMountPoints = 256;

        VFSMountTable();
        ~VFSMountTable();
        VFSMountTable(const VFSMountTable&)                                    = delete;
        VFSMountTable&                         operator=(const VFSMountTable&) = delete;

        void                                   Initialize(Memory::ArenaAllocator* arena, size_t initial_capacity = 16);

        // Active publication pins block mounts at overlapping ancestors and
        // descendants with Busy; AlreadyExists denotes an existing mount.
        [[nodiscard]] VFSResult<void>          Mount(IVFSBackend* const backend, const VFSPath& logical_root, int priority);
        [[nodiscard]] VFSResult<void>          Unmount(const VFSPath& logical_root);
        [[nodiscard]] VFSResult<ResolveResult> Resolve(const VFSPath& path) const;
        [[nodiscard]] VFSResult<void>          ResolveAll(const VFSPath& dir_path, Containers::Array<ResolveResult>& out_results) const;
        [[nodiscard]] VFSResult<void>          AcquirePublicationRoot(const VFSPath&, VFSPublicationRootLease*, IVFSWorkingMemoryBudget* = nullptr);
        [[nodiscard]] VFSResult<void>          PreparePublicationDirectory(const VFSPath&, Helpers::Ref<VFSPublicationDirectory>*);
        [[nodiscard]] VFSResult<void>          AcquireScratchRoot(const VFSPath&, VFSScratchRootLease*, IVFSWorkingMemoryBudget* = nullptr);
        [[nodiscard]] VFSResult<void>          AcquireReadRoot(const VFSPath&, VFSReadRootLease*, IVFSWorkingMemoryBudget* = nullptr);
        // Worker-side physical project inventory. The backend must be the
        // backend mounted at logical root; shadow storage remains owned by the
        // caller until the returned anchor is reset.
        [[nodiscard]] VFSResult<void>          AcquireProjectInventoryRoot(IVFSBackend* expected_project, VFSProjectInventoryRoot*, std::span<VFSRelativePath> shadow_storage, IVFSWorkingMemoryBudget* = nullptr);

        void                                   Clear();

        size_t                                 Count() const;

    private:
        static bool                             IsPrefixOf(const VFSPath& prefix, const VFSPath& path);
        [[nodiscard]] static VFSResult<VFSPath> StripPrefix(const VFSPath& prefix, const VFSPath& path);

        struct InventoryCapture
        {
            IVFSBackend*               ExpectedProject = nullptr;
            std::span<VFSRelativePath> ShadowStorage   = {};
            uint32_t                   Count           = 0;
        };
        [[nodiscard]] VFSResult<void> AcquireRoot(const VFSPath&, VFSRootLease*, VFSRootAccess access, IVFSWorkingMemoryBudget*, InventoryCapture* = nullptr);
        [[nodiscard]] size_t          FindMount(const VFSPath&) const;

        // Initialize out of line, where the intrusive pointee is complete.
        Helpers::Ref<VFSMountState>   m_state;
        mutable std::shared_mutex     m_mutex = {};
    };

} // namespace ZEngine::Core::VFS
