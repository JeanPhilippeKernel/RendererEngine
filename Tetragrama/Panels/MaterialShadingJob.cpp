#include <Tetragrama/Panels/MaterialShadingJob.h>
#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/VFSFileIO.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Importers/MaterialAssetDocument.h>
#include <ZEngine/Importers/MaterialShadingEdit.h>
#include <ZEngine/Managers/AssetManager.h>
#include <utility>

namespace Tetragrama::Panels
{
    using namespace ZEngine;
    using namespace Core::VFS;

    namespace
    {
        constexpr size_t ScratchArenaMegabytes = 4;
    }

    bool MaterialShadingJob::Submit(void*, void* work, void (*run)(void*))
    {
        return Helpers::ThreadPoolHelper::Submit(work, run);
    }

    void MaterialShadingJob::SetSubmitter(Submitter submit, void* context)
    {
        ZENGINE_VALIDATE_ASSERT(!m_pending, "Cannot change material shading executor while work is pending")
        m_submit         = submit ? submit : &Submit;
        m_submit_context = context;
    }

    bool MaterialShadingJob::Request(IVFSContext& vfs, const VFSPath& path, Rendering::Materials::ShadingModel mode)
    {
        if (m_pending || m_closed || !path.IsValid() || !path.Extension().Equals(".zematerial"))
        {
            return false;
        }
        m_vfs    = &vfs;
        m_path   = path;
        m_mode   = mode;
        m_result = Result::Pending;
        m_cancelled.value.store(false, std::memory_order_relaxed);
        m_done.value.store(false, std::memory_order_relaxed);
        m_pending     = true;
        m_reloading   = false;
        m_publication = vfs.BeginImportPublication();
        vfs.RecordImportPublicationArtifact(m_publication, path);
        if (!m_submit(m_submit_context, this, &Run))
        {
            m_pending = false;
            m_result  = Result::Failed;
            FinishPublication();
            return false;
        }
        return true;
    }

    MaterialShadingJob::Result MaterialShadingJob::Poll()
    {
        if (m_pending && m_done.value.load(std::memory_order_acquire))
        {
            m_pending = false;
            if (m_reloading && m_result == Result::Updated)
            {
                auto* assets = Managers::AssetManager::Instance();
                if (!assets || !assets->Registry || !assets->Registry->TryFinishImport(m_expected, m_meta))
                {
                    m_result = Result::SavedReloadRequired;
                    if (assets && assets->Registry)
                    {
                        assets->Registry->MarkWatchRecoveryRequired();
                    }
                }
            }
            else if (m_reloading && m_result == Result::SavedReloadRequired)
            {
                RollbackStale();
            }
            if (!m_reloading && m_result == Result::Updated)
            {
                auto*               assets     = Managers::AssetManager::Instance();
                AssetRecordSnapshot current    = {};
                const bool          registered = assets && assets->Registry && assets->Registry->TryReadRecord(m_meta.AssetUUID, &current) && current.Record.Path == m_path;
                if (registered && current.Record.State == AssetState::Loaded && !m_cancelled.value.load(std::memory_order_acquire))
                {
                    m_expected              = current;
                    m_expected.Record.State = AssetState::Stale;
                    if (assets->Registry->TrySetStateIfUnchanged(current, AssetState::Stale))
                    {
                        m_reloading = true;
                        m_pending   = true;
                        m_done.value.store(false, std::memory_order_relaxed);
                        if (m_submit(m_submit_context, this, &Reload))
                        {
                            return Result::Pending;
                        }
                        m_pending = false;
                        RollbackStale();
                    }
                }
                m_result = registered && (current.Record.State == AssetState::Loaded || current.Record.State == AssetState::Stale || current.Record.State == AssetState::Importing) ? Result::SavedReloadRequired : Result::Saved;
            }
            FinishPublication();
        }
        return m_pending ? Result::Pending : std::exchange(m_result, Result::Idle);
    }

    void MaterialShadingJob::RollbackStale()
    {
        auto* assets = Managers::AssetManager::Instance();
        if (assets && assets->Registry && !assets->Registry->WatchRecoveryRequired() && !assets->Registry->TrySetStateIfUnchanged(m_expected, AssetState::Loaded))
        {
            // Another publication won the race; do not overwrite it. Request a
            // registry recovery if the saved source still needs reconciliation.
            assets->Registry->MarkWatchRecoveryRequired();
        }
    }

    void MaterialShadingJob::Close()
    {
        m_closed = true;
        m_cancelled.value.store(true, std::memory_order_release);
    }

    void MaterialShadingJob::ShutdownAfterWorkersJoined()
    {
        Close();
        m_pending = false;
        FinishPublication();
        m_scratch.Shutdown();
        m_vfs = nullptr;
    }

    void MaterialShadingJob::FinishPublication()
    {
        if (m_vfs && m_publication.IsValid())
        {
            m_vfs->EndImportPublication(m_publication);
        }
        m_publication = {};
    }

    void MaterialShadingJob::Reload(void* context)
    {
        auto& job = *static_cast<MaterialShadingJob*>(context);
        job.m_scratch.Clear();
        auto* assets = Managers::AssetManager::Instance();
        job.m_result = !job.m_cancelled.value.load(std::memory_order_acquire) && assets && assets->ReloadMaterialAsset(*job.m_vfs, job.m_expected, job.m_hash, &job.m_scratch).Succeeded() ? Result::Updated : Result::SavedReloadRequired;
        job.m_done.value.store(true, std::memory_order_release);
    }

    void MaterialShadingJob::Run(void* context)
    {
        auto& job          = *static_cast<MaterialShadingJob*>(context);
        job.m_result       = Result::Failed;
        const auto perform = [&]() -> Result {
            if (job.m_cancelled.value.load(std::memory_order_acquire))
            {
                return Result::Failed;
            }
            if (!job.m_scratch.m_memory)
            {
                job.m_scratch.Initialize(ZMega(ScratchArenaMegabytes), 0, "Editor/MaterialShading");
            }
            if (!job.m_scratch.m_memory)
            {
                return Result::Failed;
            }
            job.m_scratch.Clear();
            auto opened = job.m_vfs->Open(job.m_path, VFSOpenFlags::Read);
            if (opened.Failed())
            {
                return Result::Failed;
            }
            auto*      file   = opened.Value();
            const auto size   = file->Size();
            const auto before = file->Stat();
            if (size.Failed() || before.Failed() || !size.Value() || size.Value() > ZMega(1))
            {
                job.m_vfs->Close(file);
                return Result::Failed;
            }
            auto* bytes = static_cast<uint8_t*>(job.m_scratch.TryResize(nullptr, 0, static_cast<size_t>(size.Value()), 1));
            if (!bytes)
            {
                job.m_vfs->Close(file);
                return Result::Failed;
            }
            const auto read   = file->ReadAll({bytes, static_cast<size_t>(size.Value())});
            const auto closed = job.m_vfs->CloseChecked(file);
            if (read.Failed() || read.Value() != size.Value() || closed.Failed())
            {
                return Result::Failed;
            }
            Importers::AssetCodec::MaterialAssetReader reader   = {};
            const auto                                 material = reader.Read({bytes, static_cast<size_t>(size.Value())}, {}, ZMega(1), Importers::AssetCodec::MaterialReadPolicy::SourceCompatible);
            if (material.Failed() || material.Value()->UUID.is_nil())
            {
                return Result::Failed;
            }
            const auto                 uuid = material.Value()->UUID;
            VFSContextAtomicFileWriter writer;
            if (writer.Open(*job.m_vfs, job.m_path).Failed())
            {
                return Result::Failed;
            }
            const auto write = [](void* context, Core::Containers::ArrayView<const uint8_t> chunk) { return static_cast<VFSContextAtomicFileWriter*>(context)->Write(chunk); };
            if (Importers::AssetCodec::WriteMaterialShadingEdit({bytes, static_cast<size_t>(size.Value())}, job.m_mode, write, &writer).Failed() || writer.Seal().Failed())
            {
                return Result::Failed;
            }
            const auto current = job.m_vfs->Stat(job.m_path);
            if (job.m_cancelled.value.load(std::memory_order_acquire) || current.Failed() || current.Value().SizeBytes != before.Value().SizeBytes || current.Value().MTimeNs != before.Value().MTimeNs)
            {
                return Result::Failed;
            }
            if (writer.Commit(job.m_path).Failed())
            {
                return Result::Failed;
            }

            const auto hash = MetaFileIO::ComputeHash(*job.m_vfs, job.m_path);
            if (hash.Failed())
            {
                return Result::SavedReloadRequired;
            }
            const auto meta = MetaFileIO::GetOrCreate(*job.m_vfs, job.m_path, "Material", hash.Value(), true, &uuid);
            if (meta.Failed())
            {
                return Result::SavedReloadRequired;
            }
            job.m_hash = hash.Value();
            job.m_meta = meta.Value();
            return Result::Updated;
        };
        job.m_result = perform();
        job.m_done.value.store(true, std::memory_order_release);
    }
} // namespace Tetragrama::Panels
