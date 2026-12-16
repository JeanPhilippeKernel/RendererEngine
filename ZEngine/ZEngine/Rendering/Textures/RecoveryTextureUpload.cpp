#include <ZEngine/Rendering/Textures/RecoveryTextureUpload.h>
#include <limits>
#include <mutex>
#include <utility>

namespace ZEngine::Rendering::Textures
{
    Core::VFS::VFSResult<void> RecoveryTextureUpload::Capture(Managers::AssetManager& assets, Core::VFS::IVFSContext& vfs, const Core::VFS::AssetRecordSnapshot& expected, uint64_t source_hash, Core::Memory::ArenaAllocator& scratch, Core::Memory::IAllocationRoute& route, const Importers::ImageCodec::EncodedImageLimits& limits)
    {
        if (m_phase != Phase::Empty || &assets != Managers::AssetManager::Instance() || !assets.Registry)
        {
            return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::InvalidPath);
        }
        auto*                               registry   = assets.Registry;
        const auto                          generation = registry->WatchRecoveryGeneration();
        Importers::ImageCodec::DecodedImage image      = {};
        const auto                          result     = assets.DecodeRecoveryTexture(vfs, expected, source_hash, scratch, route, limits, &image);
        if (result.Failed())
        {
            return result;
        }
        if (assets.Registry != registry || registry->WatchRecoveryGeneration() != generation)
        {
            return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::Cancelled);
        }
        const auto&  description = image.Description();
        const size_t width       = description.Width;
        const size_t height      = description.Height;
        if (!width || !height || width > std::numeric_limits<size_t>::max() / height || width * height > std::numeric_limits<size_t>::max() / 4 || image.Pixels().size() != width * height * 4)
        {
            return Core::VFS::VFSResult<void>::Fail(Core::VFS::VFSError::Corrupted);
        }
        m_description         = description;
        m_image               = std::move(image);
        m_expected            = expected;
        m_registry            = registry;
        m_recovery_generation = generation;
        m_source_hash         = source_hash;
        m_phase               = Phase::SourceReady;
        return Core::VFS::VFSResult<void>::Ok();
    }

    bool RecoveryTextureUpload::Prepare(RenderResourceManager& manager, VkResult* status)
    {
        if (m_phase != Phase::SourceReady)
        {
            if (status)
            {
                *status = VK_ERROR_INITIALIZATION_FAILED;
            }
            return false;
        }
        if (!manager.PrepareUploadStaging(m_image.Pixels().size(), &m_staging, status))
        {
            return false;
        }
        m_manager = &manager;
        m_phase   = Phase::Staging;
        return true;
    }

    bool RecoveryTextureUpload::StageOne(VkResult* status)
    {
        if (m_phase != Phase::Staging)
        {
            if (status)
            {
                *status = VK_ERROR_INITIALIZATION_FAILED;
            }
            return false;
        }
        const auto pixels = m_image.Pixels();
        const auto offset = static_cast<size_t>(m_staging.Written());
        if (offset >= pixels.size())
        {
            return false;
        }
        size_t consumed = 0;
        if (!m_staging.Append({pixels.data() + offset, pixels.size() - offset}, &consumed, status))
        {
            return false;
        }
        if (m_staging.Ready())
        {
            m_phase = Phase::Staged;
        }
        return true;
    }

    bool RecoveryTextureUpload::Submit(uint8_t frame_index, uint8_t thread_index, TextureHandle target)
    {
        if (m_phase != Phase::Staged || !m_manager || !target.Valid() || target.Index >= INVALID_MAP_HANDLE)
        {
            return false;
        }
        const auto* texture = m_manager->GetTexture(target);
        if (!texture || texture->Width != m_description.Width || texture->Height != m_description.Height || texture->BytePerPixel != 4 || texture->Specification.Format != Specifications::ImageFormat::R8G8B8A8_SRGB || texture->Specification.Depth != 1 || texture->Specification.LayerCount != 1 || texture->Specification.MipLevelCount != 1 || texture->Specification.Is3D || texture->Specification.IsCubemap || texture->Specification.IsAliasable || !texture->Specification.IsUsageSampled || !texture->Specification.IsUsageTransfert)
        {
            return false;
        }
        if (!m_manager->UploadPreparedTextureBuffer(frame_index, thread_index, target, m_staging).Valid())
        {
            return false;
        }
        m_target = target;
        m_image.Reset();
        m_phase = Phase::Submitted;
        return true;
    }

    RecoveryTextureUpload::Readiness RecoveryTextureUpload::Poll()
    {
        m_consumer_ready = false;
        if (m_phase == Phase::Empty || m_phase == Phase::Failed || m_phase == Phase::Published)
        {
            return Readiness::Failed;
        }
        if (m_phase != Phase::Submitted)
        {
            return Readiness::Pending;
        }
        const auto state = m_manager->PrepareSubmittedTextureVersion(m_target, &m_pin, &m_descriptor_publication);
        if (state == SceneTextureDescriptorState::Failed)
        {
            m_phase = Phase::Failed;
            return Readiness::Failed;
        }
        if (state == SceneTextureDescriptorState::Pending)
        {
            return Readiness::Pending;
        }
        const auto acquire = m_manager->PollSubmittedTextureAcquire(m_pin);
        if (acquire == SceneTextureDescriptorState::Failed)
        {
            m_phase = Phase::Failed;
            return Readiness::Failed;
        }
        if (acquire == SceneTextureDescriptorState::Pending)
        {
            return Readiness::AwaitingConsumer;
        }
        m_consumer_ready = true;
        return Readiness::Ready;
    }

    RecoveryTextureUpload::Publication RecoveryTextureUpload::Publish(Managers::AssetManager& assets, TextureHandle expected_previous)
    {
        if (m_phase != Phase::Submitted || !m_consumer_ready || !m_manager || &assets != Managers::AssetManager::Instance() || assets.Registry != m_registry || !m_registry || m_registry->WatchRecoveryGeneration() != m_recovery_generation || !m_manager->IsSubmittedTextureDescriptorCurrent(m_pin, m_descriptor_publication) || m_manager->PollSubmittedTextureAcquire(m_pin) != SceneTextureDescriptorState::Ready)
        {
            return Publication::NotPublished;
        }
        std::lock_guard                lock(assets.IngestMutex);
        Core::VFS::AssetRecordSnapshot current = {};
        if (assets.Registry != m_registry || m_registry->WatchRecoveryGeneration() != m_recovery_generation || !m_registry->TryReadRecord(m_expected.Record.UUID, &current) || !Core::VFS::MatchesAssetRecordSnapshot(&current.Handle, &current.Record, m_expected))
        {
            return Publication::NotPublished;
        }
        bool retire_previous = false;
        if (!Managers::AssetManager::TryReplaceTexture(m_expected.Record.UUID, expected_previous, m_target, &retire_previous))
        {
            return Publication::NotPublished;
        }
        if (retire_previous)
        {
            m_manager->ReleaseTexture(expected_previous);
        }
        m_phase = Phase::Published;
        if (m_registry->WatchRecoveryGeneration() != m_recovery_generation || !m_registry->TryReadRecord(m_expected.Record.UUID, &current) || !Core::VFS::MatchesAssetRecordSnapshot(&current.Handle, &current.Record, m_expected))
        {
            m_registry->MarkWatchRecoveryRequired();
            return Publication::PublishedRecoveryRequired;
        }
        return Publication::Published;
    }

    void RecoveryTextureUpload::Reset() noexcept
    {
        m_pin.Reset();
        m_staging.Reset();
        m_image.Reset();
        m_description            = {};
        m_expected               = {};
        m_registry               = nullptr;
        m_manager                = nullptr;
        m_target                 = {};
        m_source_hash            = 0;
        m_recovery_generation    = 0;
        m_descriptor_publication = 0;
        m_consumer_ready         = false;
        m_phase                  = Phase::Empty;
    }
} // namespace ZEngine::Rendering::Textures
