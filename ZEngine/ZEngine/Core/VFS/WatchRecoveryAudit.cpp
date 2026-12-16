#include <ZEngine/Core/Hash/SourceContentHash.h>
#include <ZEngine/Core/VFS/Meta/AssetMetaFingerprint.h>
#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/VFSScanner.h>
#include <ZEngine/Core/VFS/WatchRecoveryAudit.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <algorithm>
#include <cstring>

namespace ZEngine::Core::VFS
{
    namespace
    {
        VFSResult<uint64_t> ReadSourceHash(IVFSContext& vfs, const VFSPath& path, uint64_t maximum, bool* unstable)
        {
            const auto opened = vfs.Open(path, VFSOpenFlags::Read);
            if (opened.Failed())
            {
                return VFSResult<uint64_t>::Fail(opened.Error());
            }
            IVFSFile*                     file                                             = opened.Value();
            const auto                    before                                           = file->Stat();
            const auto                    original_identity                                = file->Identity();
            VFSError                      error                                            = before.Failed() ? before.Error() : before.Value().IsDirectory ? VFSError::NotAFile : before.Value().SizeBytes > maximum ? VFSError::SizeLimitExceeded : VFSError::OK;
            Core::Hash::SourceContentHash hash                                             = {};
            uint8_t                       bytes[Core::Hash::SourceContentHash::ChunkBytes] = {};
            uint64_t                      offset                                           = 0;
            while (error == VFSError::OK && offset < before.Value().SizeBytes)
            {
                const size_t length = static_cast<size_t>(std::min<uint64_t>(sizeof(bytes), before.Value().SizeBytes - offset));
                size_t       filled = 0;
                while (filled < length)
                {
                    const auto read = file->Read({bytes + filled, length - filled}, offset + filled);
                    if (read.Failed() || !read.Value() || read.Value() > length - filled)
                    {
                        error = read.Failed() ? read.Error() : VFSError::IOError;
                        break;
                    }
                    filled += read.Value();
                }
                if (error == VFSError::OK)
                {
                    const auto updated = hash.Update({bytes, length});
                    if (updated.Failed())
                    {
                        error = updated.Error();
                    }
                    offset += length;
                }
            }
            const auto after  = file->Stat();
            const auto closed = vfs.CloseChecked(file);
            if (error == VFSError::OK && closed.Failed())
            {
                error = closed.Error();
            }
            const auto named        = vfs.Stat(path);
            const auto current_file = vfs.Open(path, VFSOpenFlags::Read);
            if (current_file.Succeeded())
            {
                const auto identity  = current_file.Value()->Identity();
                *unstable           |= original_identity.Failed() || identity.Failed() || !original_identity.Value().IsValid() || !identity.Value().IsValid() || original_identity.Value() != identity.Value();
                *unstable           |= vfs.CloseChecked(current_file.Value()).Failed();
            }
            else
            {
                *unstable = true;
            }
            if (before.Succeeded() && (after.Failed() || named.Failed() || after.Value().IsDirectory || named.Value().IsDirectory || before.Value().SizeBytes != after.Value().SizeBytes || before.Value().SizeBytes != named.Value().SizeBytes || before.Value().MTimeNs != after.Value().MTimeNs || before.Value().MTimeNs != named.Value().MTimeNs))
            {
                *unstable = true;
            }
            if (error != VFSError::OK)
            {
                return VFSResult<uint64_t>::Fail(error);
            }
            uint64_t   result = 0;
            const auto final  = hash.Finalize(&result);
            return final.Failed() ? VFSResult<uint64_t>::Fail(final.Error()) : VFSResult<uint64_t>::Ok(result);
        }
    } // namespace

    VFSResult<void> WatchRecoveryTree::Begin(VFSReadRootLease& root, std::span<VFSRootEntry> entries, Containers::ArrayView<uint8_t> scratch, const VFSRelativePath* excluded)
    {
        if (m_state != State::Empty || !root.IsValid() || (entries.size() && !entries.data()) || !scratch.data() || scratch.size() < ZKilo(4) || scratch.size() > ZKilo(64) || (excluded && (!excluded->IsValid() || entries.size() == UINT64_MAX)))
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        const auto identity = root.RootIdentity();
        if (identity.Failed() || !identity.Value().IsValid())
        {
            return VFSResult<void>::Fail(identity.Failed() ? identity.Error() : VFSError::Corrupted);
        }
        m_root          = &root;
        m_entries       = entries;
        m_scratch       = scratch;
        m_excluded      = excluded ? *excluded : VFSRelativePath{};
        m_root_identity = identity.Value();
        m_count         = 0;
        m_cursor        = 0;
        m_root_pending  = true;
        m_state         = State::Running;
        return VFSResult<void>::Ok();
    }

    VFSResult<void> WatchRecoveryTree::Begin(VFSProjectInventoryRoot& project, std::span<VFSRootEntry> entries, Containers::ArrayView<uint8_t> scratch, const VFSRelativePath* excluded)
    {
        const uint64_t extra = excluded ? 1 : 0;
        if (!project.IsValid() || entries.size() > UINT64_MAX - extra || project.m_shadowed.size() > UINT64_MAX - extra - entries.size())
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        const auto result = Begin(project.m_root, entries, scratch, excluded);
        if (result.Succeeded())
        {
            m_project_root     = &project;
            m_project_revision = project.m_revision;
        }
        return result;
    }

    VFSResult<void> WatchRecoveryTree::ValidateAnchor() const
    {
        if (m_state != State::Complete || !m_root || !m_root->IsValid() || (m_project_root && (!m_project_root->IsValid() || m_project_root->m_revision != m_project_revision)))
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        const auto identity = m_root->RootIdentity();
        if (identity.Failed())
        {
            return VFSResult<void>::Fail(identity.Error());
        }
        return identity.Value() == m_root_identity ? VFSResult<void>::Ok() : VFSResult<void>::Fail(VFSError::Corrupted);
    }

    bool WatchRecoveryTree::Excludes(const VFSRelativePath& path) const noexcept
    {
        if (!path.IsValid())
        {
            return true;
        }
        if (m_project_root && m_project_root->IsShadowed(path))
        {
            return true;
        }
        return m_excluded.IsValid() && m_excluded.Length() <= path.Length() && std::memcmp(m_excluded.CStr(), path.CStr(), m_excluded.Length()) == 0 && (m_excluded.Length() == path.Length() || path.CStr()[m_excluded.Length()] == '/');
    }

    VFSResult<void> WatchRecoveryTree::Collect(void* context, const VFSRootEntry& entry)
    {
        auto& tree = *static_cast<WatchRecoveryTree*>(context);
        if (!entry.Path.IsValid() || !entry.Identity.IsValid())
        {
            return VFSResult<void>::Fail(VFSError::Corrupted);
        }
        if (tree.Excludes(entry.Path))
        {
            return VFSResult<void>::Ok();
        }
        if (tree.m_count == tree.m_entries.size())
        {
            return VFSResult<void>::Fail(VFSError::SizeLimitExceeded);
        }
        tree.m_entries[tree.m_count++] = entry;
        return VFSResult<void>::Ok();
    }

    VFSResult<void> WatchRecoveryTree::Step(uint32_t max_directories)
    {
        if (m_state != State::Running || !max_directories)
        {
            return VFSResult<void>::Fail(VFSError::InvalidPath);
        }
        const auto fail = [this](VFSError error) {
            m_state = State::Failed;
            return VFSResult<void>::Fail(error);
        };
        for (uint32_t visited = 0; visited < max_directories; ++visited)
        {
            while (!m_root_pending && m_cursor < m_count && !m_entries[m_cursor].Stat.IsDirectory)
            {
                ++m_cursor;
            }
            if (!m_root_pending && m_cursor == m_count)
            {
                m_state = State::Complete;
                return VFSResult<void>::Ok();
            }
            const bool root     = m_root_pending;
            const auto identity = root ? m_root->RootIdentity() : m_root->Identity(m_entries[m_cursor].Path);
            const auto expected = root ? m_root_identity : m_entries[m_cursor].Identity;
            if (identity.Failed() || identity.Value() != expected)
            {
                return fail(identity.Failed() ? identity.Error() : VFSError::Corrupted);
            }
            if (!root)
            {
                const auto stat = m_root->Stat(m_entries[m_cursor].Path);
                if (stat.Failed() || !stat.Value().IsDirectory || stat.Value().MTimeNs != m_entries[m_cursor].Stat.MTimeNs)
                {
                    return fail(stat.Failed() ? stat.Error() : VFSError::Corrupted);
                }
            }
            const uint64_t maximum = m_entries.size() + (m_excluded.IsValid() ? 1 : 0) + (m_project_root ? m_project_root->m_shadowed.size() : 0);
            const auto     result  = root ? m_root->VisitRoot(maximum, m_scratch, Collect, this) : m_root->VisitDirectory(m_entries[m_cursor].Path, maximum, m_scratch, Collect, this);
            if (result.Failed())
            {
                return fail(result.Error());
            }
            const auto after = root ? m_root->RootIdentity() : m_root->Identity(m_entries[m_cursor].Path);
            if (after.Failed() || after.Value() != expected)
            {
                return fail(after.Failed() ? after.Error() : VFSError::Corrupted);
            }
            if (!root)
            {
                const auto stat = m_root->Stat(m_entries[m_cursor].Path);
                if (stat.Failed() || !stat.Value().IsDirectory || stat.Value().MTimeNs != m_entries[m_cursor].Stat.MTimeNs)
                {
                    return fail(stat.Failed() ? stat.Error() : VFSError::Corrupted);
                }
            }
            if (root)
            {
                m_root_pending = false;
            }
            else
            {
                ++m_cursor;
            }
        }
        while (!m_root_pending && m_cursor < m_count && !m_entries[m_cursor].Stat.IsDirectory)
        {
            ++m_cursor;
        }
        if (!m_root_pending && m_cursor == m_count)
        {
            m_state = State::Complete;
        }
        return VFSResult<void>::Ok();
    }

    void WatchRecoveryTree::Reset() noexcept
    {
        m_root             = nullptr;
        m_project_root     = nullptr;
        m_project_revision = 0;
        m_entries          = {};
        m_scratch          = {};
        m_excluded         = {};
        m_root_identity    = {};
        m_count            = 0;
        m_cursor           = 0;
        m_root_pending     = false;
        m_state            = State::Empty;
    }

    bool WatchRecoveryAudit::Capture(AssetRegistry& registry, IVFSContext& vfs, std::span<AssetRecordSnapshot> snapshots, std::span<Observation> observations, uint64_t maximum) noexcept
    {
        if (m_state != State::Empty || !maximum || observations.size() < snapshots.size())
        {
            return false;
        }
        uint32_t count = 0;
        if (!registry.TryCopySnapshots(snapshots, &count))
        {
            return false;
        }
        m_registry         = &registry;
        m_vfs              = &vfs;
        m_snapshots        = snapshots.first(count);
        m_observations     = observations.first(count);
        m_max_source_bytes = maximum;
        m_count            = count;
        m_cursor           = 0;
        m_state            = count ? State::Running : State::Complete;
        return true;
    }

    bool WatchRecoveryAudit::Step(uint32_t max_records)
    {
        if (m_state != State::Running || !max_records)
        {
            return false;
        }
        for (uint32_t processed = 0; processed < max_records && m_cursor < m_count; ++processed, ++m_cursor)
        {
            const auto&         expected = m_snapshots[m_cursor];
            Observation         result   = {};
            AssetRecordSnapshot current  = {};
            if (!m_registry->TryReadRecord(expected.Record.UUID, &current) || !MatchesAssetRecordSnapshot(&current.Handle, &current.Record, expected))
            {
                result.Flags |= RegistryChanged;
            }
            else if (!expected.Record.Path.IsValid())
            {
                result.Flags |= NoSourcePath;
            }
            else
            {
                bool       unstable = false;
                const auto source   = ReadSourceHash(*m_vfs, expected.Record.Path, m_max_source_bytes, &unstable);
                if (unstable)
                {
                    result.Flags |= SourceUnstable;
                }
                if (source.Failed())
                {
                    result.SourceError  = source.Error();
                    result.Flags       |= source.Error() == VFSError::NotFound ? SourceMissing : SourceUnreadable;
                }
                else
                {
                    result.SourceHash = source.Value();
                    if (result.SourceHash != expected.Record.Meta.SourceHash)
                    {
                        result.Flags |= SourceChanged;
                    }
                    const auto metadata = MetaFileIO::Read(*m_vfs, expected.Record.Path);
                    if (metadata.Failed())
                    {
                        result.MetadataError  = metadata.Error();
                        result.Flags         |= metadata.Error() == VFSError::NotFound ? MetadataMissing : MetadataUnreadable;
                    }
                    else if (metadata.Value().AssetUUID != expected.Record.UUID)
                    {
                        result.Flags |= MetadataChanged | MetadataIdentityChanged;
                    }
                    else if (metadata.Value().SourceHash != expected.Record.Meta.SourceHash || std::strcmp(metadata.Value().ImporterName, expected.Record.Meta.ImporterName) != 0 || std::strcmp(metadata.Value().ArtifactPath, expected.Record.Meta.ArtifactPath) != 0)
                    {
                        result.Flags |= MetadataChanged;
                    }
                    else
                    {
                        std::array<uint8_t, 32> settings_hash = {};
                        if (!expected.Record.Meta.HasImportSettingsHash || !FingerprintAssetImportSettings(metadata.Value(), &settings_hash))
                        {
                            result.Flags         |= MetadataUnreadable;
                            result.MetadataError  = VFSError::Corrupted;
                        }
                        else if (settings_hash != expected.Record.Meta.ImportSettingsHash)
                        {
                            result.Flags |= MetadataChanged;
                        }
                    }
                }
                if (!m_registry->TryReadRecord(expected.Record.UUID, &current) || !MatchesAssetRecordSnapshot(&current.Handle, &current.Record, expected))
                {
                    result.Flags |= RegistryChanged;
                }
            }
            m_observations[m_cursor] = result;
        }
        if (m_cursor == m_count)
        {
            m_state = State::Complete;
        }
        return true;
    }

    void WatchRecoveryAudit::Reset() noexcept
    {
        m_registry         = nullptr;
        m_vfs              = nullptr;
        m_snapshots        = {};
        m_observations     = {};
        m_max_source_bytes = 0;
        m_count            = 0;
        m_cursor           = 0;
        m_state            = State::Empty;
    }

    VFSResult<WatchRecoverySidecar> InspectWatchRecoverySidecar(VFSReadRootLease& root, const VFSRootEntry& source, Containers::ArrayView<uint8_t> scratch)
    {
        using Result = VFSResult<WatchRecoverySidecar>;
        if (!root.IsValid() || !source.Path.IsValid() || source.Stat.IsDirectory || !source.Identity.IsValid() || !scratch.data() || !scratch.size())
        {
            return Result::Fail(VFSError::InvalidPath);
        }
        constexpr char suffix[] = ".meta";
        if (source.Path.Length() + sizeof(suffix) > VFS_MAX_PATH)
        {
            return Result::Fail(VFSError::InvalidPath);
        }
        char name[VFS_MAX_PATH] = {};
        Helpers::secure_memcpy(name, sizeof(name), source.Path.CStr(), source.Path.Length());
        Helpers::secure_memcpy(name + source.Path.Length(), sizeof(name) - source.Path.Length(), suffix, sizeof(suffix));
        const auto sidecar = VFSRelativePath::Parse(name);
        if (sidecar.Failed())
        {
            return Result::Fail(sidecar.Error());
        }
        const auto source_matches = [&]() {
            const auto identity = root.Identity(source.Path);
            const auto stat     = root.Stat(source.Path);
            return identity.Succeeded() && identity.Value() == source.Identity && stat.Succeeded() && !stat.Value().IsDirectory && stat.Value().SizeBytes == source.Stat.SizeBytes && stat.Value().MTimeNs == source.Stat.MTimeNs;
        };
        if (!source_matches())
        {
            return Result::Fail(VFSError::Corrupted);
        }
        const auto opened = root.Open(sidecar.Value());
        if (opened.Failed())
        {
            return Result::Fail(opened.Error());
        }
        IVFSFile*  file     = opened.Value();
        const auto before   = file->Stat();
        const auto identity = file->Identity();
        VFSError   error    = before.Failed() ? before.Error() : identity.Failed() ? identity.Error() : !identity.Value().IsValid() || before.Value().IsDirectory ? VFSError::Corrupted : before.Value().SizeBytes > scratch.size() || before.Value().SizeBytes > MetaFileIO::MaxFileSize ? VFSError::SizeLimitExceeded : VFSError::OK;
        size_t     filled   = 0;
        while (error == VFSError::OK && filled < before.Value().SizeBytes)
        {
            const auto read = file->Read({scratch.data() + filled, static_cast<size_t>(before.Value().SizeBytes) - filled}, filled);
            if (read.Failed() || !read.Value() || read.Value() > before.Value().SizeBytes - filled)
            {
                error = read.Failed() ? read.Error() : VFSError::IOError;
                break;
            }
            filled += read.Value();
        }
        const auto after          = file->Stat();
        const auto closed         = root.CloseChecked(file);
        const auto named_identity = root.Identity(sidecar.Value());
        const auto named_stat     = root.Stat(sidecar.Value());
        if (error == VFSError::OK && (after.Failed() || named_identity.Failed() || named_stat.Failed() || after.Value().IsDirectory || named_stat.Value().IsDirectory || named_identity.Value() != identity.Value() || after.Value().SizeBytes != before.Value().SizeBytes || named_stat.Value().SizeBytes != before.Value().SizeBytes || after.Value().MTimeNs != before.Value().MTimeNs || named_stat.Value().MTimeNs != before.Value().MTimeNs || !source_matches()))
        {
            error = VFSError::Corrupted;
        }
        if (error == VFSError::OK && closed.Failed())
        {
            error = closed.Error();
        }
        if (error != VFSError::OK)
        {
            return Result::Fail(error);
        }
        StrictMetaFileData metadata = {};
        const auto         parsed   = MetaFileIO::ParseStrict({scratch.data(), filled}, &metadata);
        if (parsed.Failed())
        {
            return Result::Fail(parsed.Error());
        }
        WatchRecoverySidecar result = {.UUID = metadata.Data.AssetUUID, .SourceHash = metadata.Data.SourceHash, .Identity = identity.Value(), .HasSourceHash = metadata.Has(MetaFileField::SourceHash)};
        if (!FingerprintAssetImportSettings(metadata.Data, &result.ImportSettingsHash))
        {
            return Result::Fail(VFSError::Corrupted);
        }
        if (Helpers::secure_strcpy(result.ImporterName, sizeof(result.ImporterName), metadata.Data.ImporterName) != Helpers::MEMORY_OP_SUCCESS || Helpers::secure_strcpy(result.ArtifactPath, sizeof(result.ArtifactPath), metadata.Data.ArtifactPath) != Helpers::MEMORY_OP_SUCCESS)
        {
            return Result::Fail(VFSError::Corrupted);
        }
        return Result::Ok(result);
    }

    VFSResult<WatchRecoverySidecar> InspectWatchRecoverySidecar(VFSProjectInventoryRoot& project, const VFSRootEntry& source, Containers::ArrayView<uint8_t> scratch)
    {
        if (!project.IsValid() || project.IsShadowed(source.Path))
        {
            return VFSResult<WatchRecoverySidecar>::Fail(VFSError::PermissionDenied);
        }
        return InspectWatchRecoverySidecar(project.m_root, source, scratch);
    }

    VFSResult<uint64_t> HashWatchRecoverySource(VFSProjectInventoryRoot& project, const VFSRootEntry& source, uint64_t max_bytes, Containers::ArrayView<uint8_t> scratch)
    {
        using Result = VFSResult<uint64_t>;
        if (!project.IsValid() || project.IsShadowed(source.Path) || source.Stat.IsDirectory || !source.Identity.IsValid() || !scratch.data() || scratch.size() < ZKilo(4) || scratch.size() > ZKilo(64))
        {
            return Result::Fail(VFSError::InvalidPath);
        }
        if (source.Stat.SizeBytes > max_bytes)
        {
            return Result::Fail(VFSError::SizeLimitExceeded);
        }
        auto&      root           = project.m_root;
        const auto matches        = [&](const VFSFileStat& stat, const VFSFileIdentity& identity) { return !stat.IsDirectory && identity == source.Identity && stat.SizeBytes == source.Stat.SizeBytes && stat.MTimeNs == source.Stat.MTimeNs; };
        const auto named_stat     = root.Stat(source.Path);
        const auto named_identity = root.Identity(source.Path);
        if (named_stat.Failed() || named_identity.Failed() || !matches(named_stat.Value(), named_identity.Value()))
        {
            return Result::Fail(VFSError::Corrupted);
        }
        const auto opened = root.Open(source.Path);
        if (opened.Failed())
        {
            return Result::Fail(opened.Error());
        }
        IVFSFile*                     file     = opened.Value();
        const auto                    before   = file->Stat();
        const auto                    identity = file->Identity();
        VFSError                      error    = before.Failed() ? before.Error() : identity.Failed() ? identity.Error() : matches(before.Value(), identity.Value()) ? VFSError::OK : VFSError::Corrupted;
        Core::Hash::SourceContentHash hash     = {};
        uint64_t                      offset   = 0;
        while (error == VFSError::OK && offset < source.Stat.SizeBytes)
        {
            const size_t length = static_cast<size_t>(std::min<uint64_t>(scratch.size(), source.Stat.SizeBytes - offset));
            size_t       filled = 0;
            while (filled < length)
            {
                const auto read = file->Read({scratch.data() + filled, length - filled}, offset + filled);
                if (read.Failed() || !read.Value() || read.Value() > length - filled)
                {
                    error = read.Failed() ? read.Error() : VFSError::IOError;
                    break;
                }
                filled += read.Value();
            }
            if (error == VFSError::OK)
            {
                const auto updated = hash.Update({scratch.data(), length});
                if (updated.Failed())
                {
                    error = updated.Error();
                }
                offset += length;
            }
        }
        const auto after          = file->Stat();
        const auto after_identity = file->Identity();
        const auto closed         = root.CloseChecked(file);
        const auto final_stat     = root.Stat(source.Path);
        const auto final_identity = root.Identity(source.Path);
        if (error == VFSError::OK && (after.Failed() || after_identity.Failed() || final_stat.Failed() || final_identity.Failed() || !matches(after.Value(), after_identity.Value()) || !matches(final_stat.Value(), final_identity.Value())))
        {
            error = VFSError::Corrupted;
        }
        if (error == VFSError::OK && closed.Failed())
        {
            error = closed.Error();
        }
        if (error != VFSError::OK)
        {
            return Result::Fail(error);
        }
        uint64_t   value     = 0;
        const auto finalized = hash.Finalize(&value);
        return finalized.Failed() ? Result::Fail(finalized.Error()) : Result::Ok(value);
    }

    VFSResult<uint32_t> CompareWatchRecovery(const WatchRecoveryTree& tree, const WatchRecoveryAudit& audit, std::span<const AssetRecordSnapshot> records, std::span<const WatchRecoveryAudit::Observation> observations, std::span<uint32_t> tree_order, std::span<uint32_t> record_order, std::span<WatchRecoveryDifference> output)
    {
        using Result = VFSResult<uint32_t>;
        if (!audit.Matches(records, observations))
        {
            return Result::Fail(VFSError::InvalidPath);
        }
        const auto anchor = tree.ValidateAnchor();
        if (anchor.Failed())
        {
            return Result::Fail(anchor.Error());
        }
        const auto entries = tree.Entries();
        if (entries.size() >= UINT32_MAX || records.size() >= UINT32_MAX || entries.size() > UINT32_MAX - records.size() || tree_order.size() < entries.size() || record_order.size() < records.size() || records.size() > output.size() || entries.size() > output.size() - records.size())
        {
            return Result::Fail(VFSError::SizeLimitExceeded);
        }
        uint32_t record_count = 0;
        for (uint32_t i = 0; i < records.size(); ++i)
        {
            if (records[i].Record.Path.IsValid())
            {
                if (records[i].Record.Path.IsRoot())
                {
                    return Result::Fail(VFSError::Corrupted);
                }
                const auto relative = VFSRelativePath::Parse(records[i].Record.Path.CStr() + 1);
                if (relative.Failed())
                {
                    return Result::Fail(relative.Error());
                }
                if (tree.Excludes(relative.Value()))
                {
                    continue;
                }
                record_order[record_count++] = i;
            }
        }
        for (uint32_t i = 0; i < entries.size(); ++i)
        {
            tree_order[i] = i;
        }
        const auto tree_path   = [&](uint32_t index) { return entries[index].Path.CStr(); };
        const auto record_path = [&](uint32_t index) { return records[index].Record.Path.CStr() + 1; };
        if (entries.size() > 1)
        {
            std::sort(tree_order.begin(), tree_order.begin() + entries.size(), [&](uint32_t a, uint32_t b) { return std::strcmp(tree_path(a), tree_path(b)) < 0; });
        }
        if (record_count > 1)
        {
            std::sort(record_order.begin(), record_order.begin() + record_count, [&](uint32_t a, uint32_t b) { return std::strcmp(record_path(a), record_path(b)) < 0; });
        }
        for (size_t i = 1; i < entries.size(); ++i)
        {
            if (std::strcmp(tree_path(tree_order[i - 1]), tree_path(tree_order[i])) == 0)
            {
                return Result::Fail(VFSError::Corrupted);
            }
        }
        for (uint32_t i = 1; i < record_count; ++i)
        {
            if (std::strcmp(record_path(record_order[i - 1]), record_path(record_order[i])) == 0)
            {
                return Result::Fail(VFSError::Corrupted);
            }
        }
        uint32_t written = 0;
        for (uint32_t i = 0; i < record_count; ++i)
        {
            const uint32_t record = record_order[i];
            const char*    path   = record_path(record);
            auto           found  = tree_order.begin();
            if (!entries.empty())
            {
                found = std::lower_bound(tree_order.begin(), tree_order.begin() + entries.size(), path, [&](uint32_t entry, const char* value) { return std::strcmp(tree_path(entry), value) < 0; });
            }
            const bool     present = !entries.empty() && found != tree_order.begin() + entries.size() && std::strcmp(tree_path(*found), path) == 0 && !entries[*found].Stat.IsDirectory;
            const uint32_t flags   = WatchRecoveryDifference::MetadataUnverified | (present ? 0 : WatchRecoveryDifference::MissingFromTree) | ((observations[record].Flags & WatchRecoveryAudit::MetadataIdentityChanged) ? WatchRecoveryDifference::IdentityConflict : 0);
            output[written++]      = {.RecordIndex = record, .TreeIndex = present ? *found : UINT32_MAX, .Flags = flags, .AuditFlags = observations[record].Flags};
        }
        for (uint32_t i = 0; i < entries.size(); ++i)
        {
            const uint32_t entry = tree_order[i];
            if (entries[entry].Stat.IsDirectory)
            {
                continue;
            }
            const auto path = VFSPath::Parse(tree_path(entry));
            if (path.Failed())
            {
                return Result::Fail(path.Error());
            }
            if (!VFSScanner::IsAssetExtension(path.Value()))
            {
                continue;
            }
            auto found = record_order.begin();
            if (record_count)
            {
                found = std::lower_bound(record_order.begin(), record_order.begin() + record_count, tree_path(entry), [&](uint32_t record, const char* value) { return std::strcmp(record_path(record), value) < 0; });
            }
            if (!record_count || found == record_order.begin() + record_count || std::strcmp(record_path(*found), tree_path(entry)) != 0)
            {
                output[written++] = {.TreeIndex = entry, .Flags = WatchRecoveryDifference::Unregistered};
            }
        }
        const auto still_anchored = tree.ValidateAnchor();
        return still_anchored.Failed() ? Result::Fail(still_anchored.Error()) : Result::Ok(written);
    }

    VFSResult<WatchRecoveryPlanResult> BuildWatchRecoveryPlan(VFSProjectInventoryRoot& project, const WatchRecoveryTree& tree, const WatchRecoveryAudit& audit, std::span<const AssetRecordSnapshot> records, std::span<const WatchRecoveryAudit::Observation> observations, uint64_t max_source_bytes, WatchRecoveryPlanWorkspace workspace)
    {
        using Result = VFSResult<WatchRecoveryPlanResult>;
        if (!tree.MatchesProject(project) || !max_source_bytes || !workspace.Scratch.data() || workspace.Scratch.size() != MetaFileIO::MaxFileSize)
        {
            return Result::Fail(VFSError::InvalidPath);
        }
        const auto entries = tree.Entries();
        if (workspace.UUIDOrder.size() < records.size() || workspace.RecordDifferences.size() < records.size() || workspace.CandidateOrder.size() < entries.size() || workspace.Candidates.size() < entries.size())
        {
            return Result::Fail(VFSError::SizeLimitExceeded);
        }
        const auto compared = CompareWatchRecovery(tree, audit, records, observations, workspace.TreeOrder, workspace.PathOrder, workspace.Differences);
        if (compared.Failed())
        {
            return Result::Fail(compared.Error());
        }
        for (uint32_t i = 0; i < records.size(); ++i)
        {
            if (records[i].Record.UUID.is_nil())
            {
                return Result::Fail(VFSError::Corrupted);
            }
            workspace.UUIDOrder[i]         = i;
            workspace.RecordDifferences[i] = UINT32_MAX;
        }
        if (records.size() > 1)
        {
            std::sort(workspace.UUIDOrder.begin(), workspace.UUIDOrder.begin() + records.size(), [&](uint32_t a, uint32_t b) { return records[a].Record.UUID < records[b].Record.UUID; });
        }
        for (size_t i = 1; i < records.size(); ++i)
        {
            if (records[workspace.UUIDOrder[i - 1]].Record.UUID == records[workspace.UUIDOrder[i]].Record.UUID)
            {
                return Result::Fail(VFSError::Corrupted);
            }
        }
        for (uint32_t i = 0; i < compared.Value(); ++i)
        {
            const auto record = workspace.Differences[i].RecordIndex;
            if (record != UINT32_MAX)
            {
                workspace.RecordDifferences[record] = i;
            }
        }
        uint32_t count = 0;
        for (uint32_t i = 0; i < compared.Value(); ++i)
        {
            const auto& difference = workspace.Differences[i];
            if (!(difference.Flags & WatchRecoveryDifference::Unregistered))
            {
                continue;
            }
            const auto&            source    = entries[difference.TreeIndex];
            WatchRecoveryCandidate candidate = {.TreeIndex = difference.TreeIndex, .Flags = WatchRecoveryCandidate::NeedsImport};
            const auto             sidecar   = InspectWatchRecoverySidecar(project, source, workspace.Scratch);
            if (sidecar.Failed())
            {
                candidate.Error                = sidecar.Error();
                candidate.Flags               |= sidecar.Error() == VFSError::NotFound ? WatchRecoveryCandidate::NewSource | WatchRecoveryCandidate::SidecarMissing : WatchRecoveryCandidate::SidecarUnreadable;
                workspace.Candidates[count++]  = candidate;
                continue;
            }
            candidate.UUID = sidecar.Value().UUID;
            if (records.empty())
            {
                candidate.Flags               |= WatchRecoveryCandidate::NewSource;
                workspace.Candidates[count++]  = candidate;
                continue;
            }
            const auto position = std::lower_bound(workspace.UUIDOrder.begin(), workspace.UUIDOrder.begin() + records.size(), candidate.UUID, [&](uint32_t index, const uuids::uuid& id) { return records[index].Record.UUID < id; });
            if (position == workspace.UUIDOrder.begin() + records.size() || records[*position].Record.UUID != candidate.UUID)
            {
                candidate.Flags               |= WatchRecoveryCandidate::NewSource;
                workspace.Candidates[count++]  = candidate;
                continue;
            }
            candidate.RecordIndex   = *position;
            const uint32_t previous = workspace.RecordDifferences[candidate.RecordIndex];
            if (previous == UINT32_MAX || !(workspace.Differences[previous].Flags & WatchRecoveryDifference::MissingFromTree) || !(observations[candidate.RecordIndex].Flags & WatchRecoveryAudit::SourceMissing) || (observations[candidate.RecordIndex].Flags & WatchRecoveryAudit::RegistryChanged))
            {
                candidate.Flags               |= WatchRecoveryCandidate::IdentityConflict;
                workspace.Candidates[count++]  = candidate;
                continue;
            }
            candidate.Flags        |= WatchRecoveryCandidate::RenameCandidate;
            const auto source_hash  = HashWatchRecoverySource(project, source, max_source_bytes, workspace.Scratch);
            if (source_hash.Failed())
            {
                candidate.Error                = source_hash.Error();
                candidate.Flags               |= WatchRecoveryCandidate::SourceUnreadable;
                workspace.Candidates[count++]  = candidate;
                continue;
            }
            candidate.SourceHash = source_hash.Value();
            const auto rechecked = InspectWatchRecoverySidecar(project, source, workspace.Scratch);
            if (rechecked.Failed() || rechecked.Value().Identity != sidecar.Value().Identity || rechecked.Value().UUID != sidecar.Value().UUID || rechecked.Value().HasSourceHash != sidecar.Value().HasSourceHash || rechecked.Value().SourceHash != sidecar.Value().SourceHash || rechecked.Value().ImportSettingsHash != sidecar.Value().ImportSettingsHash || std::strcmp(rechecked.Value().ImporterName, sidecar.Value().ImporterName) != 0 || std::strcmp(rechecked.Value().ArtifactPath, sidecar.Value().ArtifactPath) != 0)
            {
                candidate.Error                = rechecked.Failed() ? rechecked.Error() : VFSError::Corrupted;
                candidate.Flags               |= WatchRecoveryCandidate::SidecarUnreadable;
                workspace.Candidates[count++]  = candidate;
                continue;
            }
            const auto& expected = records[candidate.RecordIndex].Record.Meta;
            if (candidate.SourceHash != expected.SourceHash)
            {
                candidate.Flags |= WatchRecoveryCandidate::SourceChanged;
            }
            if (!sidecar.Value().HasSourceHash || sidecar.Value().SourceHash != candidate.SourceHash)
            {
                candidate.Flags |= WatchRecoveryCandidate::ReceiptMismatch;
            }
            if (!expected.HasImportSettingsHash || expected.ImportSettingsHash != sidecar.Value().ImportSettingsHash || std::strcmp(expected.ImporterName, sidecar.Value().ImporterName) != 0 || std::strcmp(expected.ArtifactPath, sidecar.Value().ArtifactPath) != 0)
            {
                candidate.Flags |= WatchRecoveryCandidate::MetadataChanged;
            }
            workspace.Candidates[count++] = candidate;
        }
        uint32_t identified = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (!workspace.Candidates[i].UUID.is_nil())
            {
                workspace.CandidateOrder[identified++] = i;
            }
        }
        if (identified > 1)
        {
            std::sort(workspace.CandidateOrder.begin(), workspace.CandidateOrder.begin() + identified, [&](uint32_t a, uint32_t b) { return workspace.Candidates[a].UUID < workspace.Candidates[b].UUID; });
        }
        for (uint32_t i = 1; i < identified; ++i)
        {
            auto& previous = workspace.Candidates[workspace.CandidateOrder[i - 1]];
            auto& current  = workspace.Candidates[workspace.CandidateOrder[i]];
            if (previous.UUID == current.UUID)
            {
                previous.Flags |= WatchRecoveryCandidate::IdentityConflict;
                current.Flags  |= WatchRecoveryCandidate::IdentityConflict;
            }
        }
        const auto still_anchored = tree.ValidateAnchor();
        return still_anchored.Failed() ? Result::Fail(still_anchored.Error()) : Result::Ok({.DifferenceCount = compared.Value(), .CandidateCount = count});
    }

    VFSResult<WatchRecoveryWorkResult> BuildWatchRecoveryWork(VFSProjectInventoryRoot& project, const WatchRecoveryTree& tree, const WatchRecoveryAudit& audit, std::span<const AssetRecordSnapshot> records, std::span<const WatchRecoveryAudit::Observation> observations, uint64_t max_source_bytes, WatchRecoveryPlanWorkspace workspace, std::span<AssetRegistry::Recovery::Change> changes, std::span<WatchRecoveryNewSource> new_sources)
    {
        using Result       = VFSResult<WatchRecoveryWorkResult>;
        using Recovery     = AssetRegistry::Recovery;
        const auto planned = BuildWatchRecoveryPlan(project, tree, audit, records, observations, max_source_bytes, workspace);
        if (planned.Failed())
        {
            return Result::Fail(planned.Error());
        }
        if (changes.size() < records.size() || new_sources.size() < planned.Value().CandidateCount)
        {
            return Result::Fail(VFSError::SizeLimitExceeded);
        }
        for (size_t i = 0; i < records.size(); ++i)
        {
            workspace.RecordDifferences[i] = UINT32_MAX;
        }
        WatchRecoveryWorkResult result   = {};
        constexpr uint32_t      rejected = WatchRecoveryAudit::NoSourcePath | WatchRecoveryAudit::SourceUnreadable | WatchRecoveryAudit::SourceUnstable | WatchRecoveryAudit::MetadataMissing | WatchRecoveryAudit::MetadataUnreadable | WatchRecoveryAudit::RegistryChanged | WatchRecoveryAudit::MetadataIdentityChanged;
        for (uint32_t i = 0; i < planned.Value().DifferenceCount; ++i)
        {
            const auto& difference = workspace.Differences[i];
            if (difference.RecordIndex == UINT32_MAX)
            {
                continue;
            }
            const bool missing        = (difference.Flags & WatchRecoveryDifference::MissingFromTree) != 0;
            const bool source_missing = (difference.AuditFlags & WatchRecoveryAudit::SourceMissing) != 0;
            if ((difference.Flags & WatchRecoveryDifference::IdentityConflict) || (difference.AuditFlags & rejected) || missing != source_missing)
            {
                return Result::Fail(VFSError::Corrupted);
            }
            workspace.RecordDifferences[difference.RecordIndex] = result.ChangeCount;
            changes[result.ChangeCount++]                       = {.RecordIndex = difference.RecordIndex, .Kind = missing ? Recovery::ChangeKind::Remove : Recovery::ChangeKind::Refresh};
        }
        const auto         entries           = tree.Entries();
        constexpr uint32_t invalid_candidate = WatchRecoveryCandidate::IdentityConflict | WatchRecoveryCandidate::SidecarUnreadable | WatchRecoveryCandidate::SourceUnreadable;
        for (uint32_t i = 0; i < planned.Value().CandidateCount; ++i)
        {
            const auto& candidate = workspace.Candidates[i];
            if ((candidate.Flags & invalid_candidate) || !(candidate.Flags & WatchRecoveryCandidate::NeedsImport) || candidate.TreeIndex >= entries.size())
            {
                return Result::Fail(VFSError::Corrupted);
            }
            const auto path = VFSPath::Parse(entries[candidate.TreeIndex].Path.CStr());
            if (path.Failed())
            {
                return Result::Fail(path.Error());
            }
            if (candidate.Flags & WatchRecoveryCandidate::RenameCandidate)
            {
                if (candidate.RecordIndex >= records.size() || workspace.RecordDifferences[candidate.RecordIndex] == UINT32_MAX || changes[workspace.RecordDifferences[candidate.RecordIndex]].Kind != Recovery::ChangeKind::Remove)
                {
                    return Result::Fail(VFSError::Corrupted);
                }
                auto& change   = changes[workspace.RecordDifferences[candidate.RecordIndex]];
                change.Kind    = Recovery::ChangeKind::Rename;
                change.NewPath = path.Value();
            }
            else if (candidate.Flags & WatchRecoveryCandidate::NewSource)
            {
                new_sources[result.NewSourceCount++] = {.Path = path.Value(), .UUID = candidate.UUID};
            }
            else
            {
                return Result::Fail(VFSError::Corrupted);
            }
        }
        const auto anchored = tree.ValidateAnchor();
        return anchored.Failed() ? Result::Fail(anchored.Error()) : Result::Ok(result);
    }
} // namespace ZEngine::Core::VFS
