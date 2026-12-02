#pragma once
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/Rendering/RenderResourceManager.h>

namespace ZEngine::Rendering::Textures
{
    /// Exclusive recovery transaction for an already registered texture.
    /// The VFS, asset manager, allocation route, renderer and caller-owned target
    /// outlive their use. Transfer between worker and render threads only after
    /// the preceding owner has joined. The caller owns and retires the target
    /// until Publish reports that ownership transferred, including if recovery is
    /// invalidated immediately afterward. Watcher continuity is a separate gate.
    class RecoveryTextureUpload final
    {
    public:
        enum class Phase : uint8_t
        {
            Empty,
            SourceReady,
            Staging,
            Staged,
            Submitted,
            Published,
            Failed
        };
        enum class Readiness : uint8_t
        {
            Pending,
            AwaitingConsumer,
            Ready,
            Failed
        };
        enum class Publication : uint8_t
        {
            NotPublished,
            Published,
            PublishedRecoveryRequired
        };

        RecoveryTextureUpload()                                                          = default;
        ~RecoveryTextureUpload()                                                         = default;
        RecoveryTextureUpload(const RecoveryTextureUpload&)                              = delete;
        RecoveryTextureUpload&                   operator=(const RecoveryTextureUpload&) = delete;

        /// Worker-only. Scratch and route storage must be disjoint. Decode and
        /// hash use the same captured bytes; failure preserves an empty owner.
        [[nodiscard]] Core::VFS::VFSResult<void> Capture(Managers::AssetManager&, Core::VFS::IVFSContext&, const Core::VFS::AssetRecordSnapshot&, uint64_t source_hash, Core::Memory::ArenaAllocator&, Core::Memory::IAllocationRoute&, const Importers::ImageCodec::EncodedImageLimits&);
        [[nodiscard]] bool                       Prepare(RenderResourceManager&, VkResult* status = nullptr);
        [[nodiscard]] bool                       StageOne(VkResult* status = nullptr);
        /// The caller reserves a compatible unpublished image and retains it.
        [[nodiscard]] bool                       Submit(uint8_t frame_index, uint8_t thread_index, TextureHandle target);
        [[nodiscard]] Readiness                  Poll();
        /// Requires a current registry observation and a completed GPU acquire.
        /// A concurrent invalidation can follow the cache switch. Both published
        /// outcomes transfer target ownership; the latter requires a new recovery.
        [[nodiscard]] Publication                Publish(Managers::AssetManager&, TextureHandle expected_previous);
        void                                     Reset() noexcept;

        [[nodiscard]] Phase                      State() const noexcept
        {
            return m_phase;
        }
        [[nodiscard]] const Importers::ImageCodec::EncodedImageDescription& Description() const noexcept
        {
            return m_description;
        }
        [[nodiscard]] TextureHandle Target() const noexcept
        {
            return m_target;
        }
        [[nodiscard]] uint64_t SourceHash() const noexcept
        {
            return m_source_hash;
        }

    private:
        Importers::ImageCodec::DecodedImage            m_image                  = {};
        Importers::ImageCodec::EncodedImageDescription m_description            = {};
        RenderResourceManager::UploadStaging           m_staging                = {};
        RenderResourceManager::TextureVersionPin       m_pin                    = {};
        Core::VFS::AssetRecordSnapshot                 m_expected               = {};
        Core::VFS::AssetRegistry*                      m_registry               = nullptr;
        RenderResourceManager*                         m_manager                = nullptr;
        TextureHandle                                  m_target                 = {};
        uint64_t                                       m_source_hash            = 0;
        uint64_t                                       m_recovery_generation    = 0;
        uint64_t                                       m_descriptor_publication = 0;
        bool                                           m_consumer_ready         = false;
        Phase                                          m_phase                  = Phase::Empty;
    };
} // namespace ZEngine::Rendering::Textures
