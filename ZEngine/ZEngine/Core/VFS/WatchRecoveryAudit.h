#pragma once
#include <ZEngine/Core/VFS/Registry/AssetRegistry.h>
#include <array>
#include <span>

namespace ZEngine::Core::VFS
{
    /// Bounded worker-side enumeration of a single retained physical project
    /// root. Callers own the root and non-overlapping entry/scratch buffers for
    /// the lifetime of this object. A successful traversal is an observation,
    /// not proof of a stable project or permission to clear recovery.
    class WatchRecoveryTree final
    {
    public:
        enum class State : uint8_t
        {
            Empty,
            Running,
            Complete,
            Failed
        };
        WatchRecoveryTree()                                               = default;
        WatchRecoveryTree(const WatchRecoveryTree&)                       = delete;
        WatchRecoveryTree&            operator=(const WatchRecoveryTree&) = delete;

        /// The optional excluded subtree is an exact root-relative path, for
        /// example the generated .zodiacengine cache. Scratch must be 4–64 KiB.
        [[nodiscard]] VFSResult<void> Begin(VFSReadRootLease&, std::span<VFSRootEntry>, Containers::ArrayView<uint8_t>, const VFSRelativePath* excluded = nullptr);
        [[nodiscard]] VFSResult<void> Begin(VFSProjectInventoryRoot&, std::span<VFSRootEntry>, Containers::ArrayView<uint8_t>, const VFSRelativePath* excluded = nullptr);
        /// Enumerates at most max_directories; individual listings may block.
        [[nodiscard]] VFSResult<void> Step(uint32_t max_directories);
        void                          Reset() noexcept;
        [[nodiscard]] State           GetState() const noexcept
        {
            return m_state;
        }
        /// Entries are valid only while Complete. An error invalidates them all.
        [[nodiscard]] std::span<const VFSRootEntry> Entries() const noexcept
        {
            return m_state == State::Complete && m_root && m_root->IsValid() && (!m_project_root || (m_project_root->IsValid() && m_project_root->m_revision == m_project_revision)) ? m_entries.first(m_count) : std::span<const VFSRootEntry>{};
        }
        [[nodiscard]] bool            Excludes(const VFSRelativePath&) const noexcept;
        [[nodiscard]] VFSResult<void> ValidateAnchor() const;
        [[nodiscard]] bool            MatchesProject(const VFSProjectInventoryRoot& project) const noexcept
        {
            return m_project_root == &project && project.IsValid() && project.m_revision == m_project_revision;
        }

    private:
        static VFSResult<void>         Collect(void*, const VFSRootEntry&);
        VFSReadRootLease*              m_root             = nullptr;
        VFSProjectInventoryRoot*       m_project_root     = nullptr;
        uint64_t                       m_project_revision = 0;
        std::span<VFSRootEntry>        m_entries          = {};
        Containers::ArrayView<uint8_t> m_scratch          = {};
        VFSRelativePath                m_excluded         = {};
        VFSFileIdentity                m_root_identity    = {};
        size_t                         m_count            = 0;
        size_t                         m_cursor           = 0;
        bool                           m_root_pending     = false;
        State                          m_state            = State::Empty;
    };

    /// A bounded, read-only inventory of registry records after watcher loss.
    /// It reports observations only: it does not enumerate new paths, prove a
    /// stable filesystem snapshot, apply changes, or clear the recovery flag.
    /// The caller keeps the VFS, registry and both buffers alive and exclusive
    /// until Reset. Capture and Step must run off the frame-critical thread.
    class WatchRecoveryAudit final
    {
    public:
        WatchRecoveryAudit()                                     = default;
        WatchRecoveryAudit(const WatchRecoveryAudit&)            = delete;
        WatchRecoveryAudit& operator=(const WatchRecoveryAudit&) = delete;
        enum Flag : uint32_t
        {
            None                    = 0,
            NoSourcePath            = 1u << 0,
            SourceMissing           = 1u << 1,
            SourceUnreadable        = 1u << 2,
            SourceChanged           = 1u << 3,
            SourceUnstable          = 1u << 4,
            MetadataMissing         = 1u << 5,
            MetadataUnreadable      = 1u << 6,
            MetadataChanged         = 1u << 7,
            RegistryChanged         = 1u << 8,
            MetadataIdentityChanged = 1u << 9,
        };
        struct Observation
        {
            uint32_t Flags         = None;
            VFSError SourceError   = VFSError::OK;
            VFSError MetadataError = VFSError::OK;
            uint64_t SourceHash    = 0;
        };
        enum class State : uint8_t
        {
            Empty,
            Running,
            Complete
        };

        /// Copies registry records atomically into caller-owned storage. False
        /// leaves buffers unchanged when input/capacity is invalid. Buffers must
        /// not overlap and observations must cover the snapshot capacity. The byte
        /// limit bounds each source read; it is not a frame-time guarantee.
        [[nodiscard]] bool  Capture(AssetRegistry&, IVFSContext&, std::span<AssetRecordSnapshot>, std::span<Observation>, uint64_t max_source_bytes) noexcept;
        /// Processes at most max_records. Individual reads may take time. A
        /// Only observations before Processed() are valid. A completed
        /// inventory must be discarded if its owners later change.
        [[nodiscard]] bool  Step(uint32_t max_records);
        void                Reset() noexcept;
        [[nodiscard]] State GetState() const noexcept
        {
            return m_state;
        }
        [[nodiscard]] uint32_t Count() const noexcept
        {
            return m_count;
        }
        [[nodiscard]] uint32_t Processed() const noexcept
        {
            return m_cursor;
        }
        /// Verifies that a consumer uses the buffers belonging to this capture.
        [[nodiscard]] bool Matches(std::span<const AssetRecordSnapshot> snapshots, std::span<const Observation> observations) const noexcept
        {
            return m_state == State::Complete && snapshots.size() == m_count && observations.size() == m_count && (!m_count || (snapshots.data() == m_snapshots.data() && observations.data() == m_observations.data()));
        }

    private:
        AssetRegistry*                 m_registry         = nullptr;
        IVFSContext*                   m_vfs              = nullptr;
        std::span<AssetRecordSnapshot> m_snapshots        = {};
        std::span<Observation>         m_observations     = {};
        uint64_t                       m_max_source_bytes = 0;
        uint32_t                       m_count            = 0;
        uint32_t                       m_cursor           = 0;
        State                          m_state            = State::Empty;
    };

    /// Candidate differences between completed tree and registry inventories.
    /// Rename candidates appear as a missing source and an unregistered source;
    /// sidecar identity and watcher continuity must be resolved before applying.
    struct WatchRecoveryDifference
    {
        enum Flag : uint32_t
        {
            MissingFromTree    = 1u << 0,
            Unregistered       = 1u << 1,
            // The registry retains only a subset of sidecar fields. An equal
            // source hash does not prove importer settings remained unchanged.
            MetadataUnverified = 1u << 2,
            IdentityConflict   = 1u << 3,
        };
        uint32_t RecordIndex = UINT32_MAX;
        uint32_t TreeIndex   = UINT32_MAX;
        uint32_t Flags       = 0;
        uint32_t AuditFlags  = 0;
    };

    struct WatchRecoverySidecar
    {
        uuids::uuid             UUID                              = {};
        uint64_t                SourceHash                        = 0;
        VFSFileIdentity         Identity                          = {};
        std::array<uint8_t, 32> ImportSettingsHash                = {};
        char                    ImporterName[64]                  = {};
        char                    ArtifactPath[MAX_FILE_PATH_COUNT] = {};
        bool                    HasSourceHash                     = false;
    };

    /// Read and strictly parse a candidate's sidecar through the same retained
    /// physical root as the tree. The source and sidecar identities and stats
    /// must agree across the read. The caller supplies exclusive bounded scratch.
    /// This observation alone cannot establish watcher continuity.
    [[nodiscard]] VFSResult<WatchRecoverySidecar> InspectWatchRecoverySidecar(VFSReadRootLease&, const VFSRootEntry&, Containers::ArrayView<uint8_t> scratch);
    [[nodiscard]] VFSResult<WatchRecoverySidecar> InspectWatchRecoverySidecar(VFSProjectInventoryRoot&, const VFSRootEntry&, Containers::ArrayView<uint8_t> scratch);
    [[nodiscard]] VFSResult<uint64_t>             HashWatchRecoverySource(VFSProjectInventoryRoot&, const VFSRootEntry&, uint64_t max_bytes, Containers::ArrayView<uint8_t> scratch);

    struct WatchRecoveryCandidate
    {
        enum Flag : uint32_t
        {
            NewSource         = 1u << 0,
            RenameCandidate   = 1u << 1,
            IdentityConflict  = 1u << 2,
            SidecarMissing    = 1u << 3,
            SidecarUnreadable = 1u << 4,
            SourceUnreadable  = 1u << 5,
            SourceChanged     = 1u << 6,
            MetadataChanged   = 1u << 7,
            ReceiptMismatch   = 1u << 8,
            NeedsImport       = 1u << 9,
        };
        uint32_t    TreeIndex   = UINT32_MAX;
        uint32_t    RecordIndex = UINT32_MAX;
        uuids::uuid UUID        = {};
        uint64_t    SourceHash  = 0;
        VFSError    Error       = VFSError::OK;
        uint32_t    Flags       = 0;
    };

    struct WatchRecoveryPlanWorkspace
    {
        std::span<uint32_t>                TreeOrder         = {};
        std::span<uint32_t>                PathOrder         = {};
        std::span<uint32_t>                UUIDOrder         = {};
        std::span<uint32_t>                RecordDifferences = {};
        std::span<uint32_t>                CandidateOrder    = {};
        std::span<WatchRecoveryDifference> Differences       = {};
        std::span<WatchRecoveryCandidate>  Candidates        = {};
        Containers::ArrayView<uint8_t>     Scratch           = {};
    };

    struct WatchRecoveryPlanResult
    {
        uint32_t DifferenceCount = 0;
        uint32_t CandidateCount  = 0;
    };

    /// Worker-only read-only plan. The completed audit/tree and all workspace
    /// ranges must remain exclusive and non-overlapping. A rename candidate is
    /// still unverified until native watcher continuity, registry and cache
    /// publication are established. Identity conflicts and read errors must
    /// block application; every candidate requires import. This function
    /// performs no mutations and failure invalidates all workspace output.
    [[nodiscard]] VFSResult<WatchRecoveryPlanResult> BuildWatchRecoveryPlan(VFSProjectInventoryRoot&, const WatchRecoveryTree&, const WatchRecoveryAudit&, std::span<const AssetRecordSnapshot>, std::span<const WatchRecoveryAudit::Observation>, uint64_t max_source_bytes, WatchRecoveryPlanWorkspace);

    struct WatchRecoveryNewSource
    {
        VFSPath     Path = {};
        uuids::uuid UUID = {};
    };
    struct WatchRecoveryWorkResult
    {
        uint32_t ChangeCount    = 0;
        uint32_t NewSourceCount = 0;
    };
    /// Builds registry actions and new-source work from a fresh plan. Buffers
    /// and plan workspace must remain exclusive and non-overlapping. A failed
    /// call invalidates all output. Filesystem and watcher continuity must
    /// still be established before applying changes; new sources and affected
    /// records must subsequently be rebuilt and published.
    [[nodiscard]] VFSResult<WatchRecoveryWorkResult> BuildWatchRecoveryWork(VFSProjectInventoryRoot&, const WatchRecoveryTree&, const WatchRecoveryAudit&, std::span<const AssetRecordSnapshot>, std::span<const WatchRecoveryAudit::Observation>, uint64_t max_source_bytes, WatchRecoveryPlanWorkspace, std::span<AssetRegistry::Recovery::Change>, std::span<WatchRecoveryNewSource>);

    /// Worker-only bounded comparison. The caller supplies the matching
    /// snapshots and observations captured by a completed audit, a completed
    /// tree, and non-overlapping scratch/output buffers. The output is only an
    /// observation: it does not update assets or clear the recovery flag.
    /// On failure output/count are invalid; duplicate paths fail closed.
    [[nodiscard]] VFSResult<uint32_t>                CompareWatchRecovery(const WatchRecoveryTree&, const WatchRecoveryAudit&, std::span<const AssetRecordSnapshot>, std::span<const WatchRecoveryAudit::Observation>, std::span<uint32_t> tree_order, std::span<uint32_t> record_order, std::span<WatchRecoveryDifference> output);
} // namespace ZEngine::Core::VFS
