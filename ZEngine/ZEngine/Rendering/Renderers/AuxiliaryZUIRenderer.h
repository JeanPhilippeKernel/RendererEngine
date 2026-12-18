#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Memory/GpuAllocator.h>
#include <ZEngine/Hardwares/AuxiliaryPresenter.h>
#include <ZEngine/Rendering/RenderResourceManager.h>
#include <ZEngine/Rendering/Renderers/ZUIPass.h>
#include <span>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Rendering::Renderers
{
    /// Render-owner lease of exact texture versions referenced by a payload.
    /// This retains images, not descriptor sets, upload readiness, or graph
    /// barriers. The owner must establish those independently before submission.
    struct AuxiliaryZUITextureLease
    {
        using Pin                  = RenderResourceManager::TextureVersionPin;

        AuxiliaryZUITextureLease() = default;
        ~AuxiliaryZUITextureLease();
        AuxiliaryZUITextureLease(const AuxiliaryZUITextureLease&)                                                     = delete;
        AuxiliaryZUITextureLease&                                          operator=(const AuxiliaryZUITextureLease&) = delete;

        /// Both storage spans belong to the caller; pins must outlive this
        /// lease. The scratch map only needs to survive this call. Unknown,
        /// stale or conflicting identities fail transactionally.
        [[nodiscard]] bool                                                 Acquire(RenderResourceManager& manager, const ZUIRenderPayload& payload, std::span<Pin> pins, std::span<uint32_t> scratch_slots);
        void                                                               Reset();
        /// Adapter for AuxiliaryZUIBindings::Release. The lease and its pin
        /// storage must remain alive until the presenter calls this function.
        static void                                                        Release(void* context);
        [[nodiscard]] uint32_t                                             Count() const;
        [[nodiscard]] const RenderResourceManager::TextureVersionSnapshot* Get(uint32_t index) const;

    private:
        std::span<Pin> m_pins     = {};
        uint32_t       m_count    = 0;
        bool           m_acquired = false;
    };

    /// The owner must hold the pipeline, descriptor sets and every texture used
    /// by the payload through Release. The descriptor array is copied into the
    /// command buffer during recording; it need only remain readable for that call.
    struct AuxiliaryZUIBindings
    {
        VkPipeline                         Pipeline           = VK_NULL_HANDLE;
        VkPipelineLayout                   Layout             = VK_NULL_HANDLE;
        const VkDescriptorSet*             DescriptorSets     = nullptr;
        uint32_t                           DescriptorSetCount = 0;
        uint32_t                           TextureCapacity    = 0;
        Hardwares::AuxiliaryFrameReleaseFn Release            = nullptr;
        void*                              ReleaseContext     = nullptr;
    };

    /// Records ZUI into the render target selected by the caller. The caller
    /// owns the descriptor and pipeline leases and retires each slot before reuse.
    struct AuxiliaryZUIDrawCommands
    {
        AuxiliaryZUIDrawCommands() = default;
        ~AuxiliaryZUIDrawCommands();
        AuxiliaryZUIDrawCommands(const AuxiliaryZUIDrawCommands&)            = delete;
        AuxiliaryZUIDrawCommands& operator=(const AuxiliaryZUIDrawCommands&) = delete;

        [[nodiscard]] VkResult    Initialize(Core::Memory::GpuAllocator* allocator, VkDevice device);
        [[nodiscard]] VkResult    Prepare(uint32_t slot_index, const ZUIRenderPayload& payload, const AuxiliaryZUIBindings& bindings);
        void                      Record(uint32_t slot_index, Hardwares::CommandBuffer& commands, VkExtent2D extent, const ZUIRenderPayload& payload, const AuxiliaryZUIBindings& bindings) const;
        void                      Shutdown();

    private:
        struct Slot
        {
            Core::Memory::BufferView Vertices = {};
            Core::Memory::BufferView Indices  = {};
        };

        FixedArray<Slot, Hardwares::AuxiliaryPresenter::FrameCount> m_slots               = {};
        Core::Memory::GpuAllocator*                                 m_allocator           = nullptr;
        uint32_t                                                    m_max_descriptor_sets = 0;
    };

    /// One render-owner object per auxiliary window. Acquired frame slots own
    /// independent mapped vertex/index buffers; the presenter's fences prevent
    /// a slot from being overwritten before its previous GPU work completes.
    struct AuxiliaryZUIRenderer
    {
        AuxiliaryZUIRenderer() = default;
        ~AuxiliaryZUIRenderer();
        AuxiliaryZUIRenderer(const AuxiliaryZUIRenderer&)             = delete;
        AuxiliaryZUIRenderer&  operator=(const AuxiliaryZUIRenderer&) = delete;

        /// The device, allocator, queue and swapchain must outlive this object.
        /// Queue calls are externally synchronized by their render owner.
        [[nodiscard]] VkResult Initialize(Core::Memory::GpuAllocator* allocator, VkDevice device, VkQueue queue, Hardwares::AuxiliarySwapchain* swapchain, bool maintenance_enabled);
        [[nodiscard]] VkResult TryAcquire(Hardwares::AuxiliaryFrame* out);
        /// Call within an active compatible render pass. On success, transfers
        /// the bindings' lease to this frame; on failure, the caller retains it.
        /// The payload arrays need only survive this call.
        [[nodiscard]] VkResult Record(Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, const ZUIRenderPayload& payload, const AuxiliaryZUIBindings& bindings);
        [[nodiscard]] VkResult SubmitAndPresent(Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, bool* submitted);
        [[nodiscard]] VkResult Cancel(Hardwares::AuxiliaryFrame frame);
        [[nodiscard]] VkResult PollFrame(Hardwares::AuxiliaryFrame frame);
        /// Nonblocking. Frees buffers only after all accepted frames retire.
        [[nodiscard]] VkResult TryShutdown(bool device_lost_and_drained = false);

    private:
        struct Slot
        {
            uint64_t        RecordedGeneration = 0;
            VkCommandBuffer RecordedCommands   = VK_NULL_HANDLE;
        };
        Hardwares::AuxiliarySwapchain*                              m_swapchain = nullptr;
        Hardwares::AuxiliaryPresenter                               m_presenter = {};
        AuxiliaryZUIDrawCommands                                    m_draw      = {};
        FixedArray<Slot, Hardwares::AuxiliaryPresenter::FrameCount> m_slots     = {};
    };

    struct AuxiliaryZUITextureDescriptor
    {
        uint32_t              Index = 0;
        VkDescriptorImageInfo Image = {};
    };

    /// Optional render-owner override for images with explicitly synchronized
    /// graph dependencies. Without it, the resource manager resolves tracked
    /// asset uploads and rejects images lacking a completion proof.
    using AuxiliaryZUIResolveTextureFn = VkResult (*)(const RenderResourceManager::TextureVersionSnapshot& texture, VkDescriptorImageInfo* image, void* context);

    struct AuxiliaryZUIOverlayRead
    {
        const ZUIRenderPayload* Payload           = nullptr;
        uint32_t                FramebufferWidth  = 0;
        uint32_t                FramebufferHeight = 0;
        uint32_t                Slot              = 0;
    };

    /// Producer/consumer handoff. A successful begin must be paired with end.
    struct AuxiliaryZUIOverlaySource
    {
        void* Context                                  = nullptr;
        bool (*Begin)(void*, AuxiliaryZUIOverlayRead*) = nullptr;
        bool (*End)(void*, uint32_t)                   = nullptr;
    };

    struct AuxiliaryZUIFramePreparation
    {
        RenderResourceManager*                   Resources          = nullptr;
        std::span<AuxiliaryZUITextureLease::Pin> Pins               = {};
        std::span<uint32_t>                      ScratchSlots       = {};
        std::span<AuxiliaryZUITextureDescriptor> ScratchDescriptors = {};
        AuxiliaryZUIResolveTextureFn             Resolve            = nullptr;
        void*                                    ResolveContext     = nullptr;
        VkSampler                                MutableSampler     = VK_NULL_HANDLE;
        VkPipeline                               Pipeline           = VK_NULL_HANDLE;
        VkPipelineLayout                         Layout             = VK_NULL_HANDLE;
        VkDescriptorSet                          EmptySet           = VK_NULL_HANDLE;
        Hardwares::AuxiliaryFrameReleaseFn       Release            = nullptr;
        void*                                    ReleaseContext     = nullptr;
    };

    /// One independently writable set for one in-flight auxiliary frame.
    /// The layout must have the ZUI sampled-image array at binding 0 and its
    /// clamp sampler at binding 2. Referenced images, pipeline and immutable
    /// samplers must be retained until the release callback runs.
    struct AuxiliaryZUIDescriptorSnapshot
    {
        AuxiliaryZUIDescriptorSnapshot() = default;
        ~AuxiliaryZUIDescriptorSnapshot();
        AuxiliaryZUIDescriptorSnapshot(const AuxiliaryZUIDescriptorSnapshot&)            = delete;
        AuxiliaryZUIDescriptorSnapshot& operator=(const AuxiliaryZUIDescriptorSnapshot&) = delete;

        /// sampler_descriptors is the sampler count in the supplied layout.
        /// Partially-bound arrays require the corresponding enabled feature.
        [[nodiscard]] VkResult          Initialize(VkDevice device, VkDescriptorSetLayout layout, uint32_t capacity, uint32_t sampler_descriptors, bool update_after_bind, bool partially_bound);
        /// mutable_sampler is only needed when binding 2 is not immutable.
        [[nodiscard]] VkResult          Prepare(std::span<const AuxiliaryZUITextureDescriptor> textures, VkSampler mutable_sampler = VK_NULL_HANDLE);
        /// Acquires texture pins, resolves the matching images, and takes the
        /// pins on success. Pin storage must survive until retirement. Scratch
        /// spans are used only during this call. Any failure releases all pins.
        [[nodiscard]] VkResult          PrepareRetained(RenderResourceManager& manager, const ZUIRenderPayload& payload, std::span<AuxiliaryZUITextureLease::Pin> pins, std::span<uint32_t> scratch_slots, std::span<AuxiliaryZUITextureDescriptor> scratch_descriptors, AuxiliaryZUIResolveTextureFn resolve, void* resolve_context, VkSampler mutable_sampler = VK_NULL_HANDLE);
        [[nodiscard]] bool              BuildBindings(const ZUIRenderPayload& payload, VkPipeline pipeline, VkPipelineLayout layout, VkDescriptorSet empty_set, FixedArray<VkDescriptorSet, 2>& sets, AuxiliaryZUIBindings& bindings);
        void                            Transfer(Hardwares::AuxiliaryFrameReleaseFn release, void* context);
        /// Takes the resources callback only on successful recording. A failed
        /// record leaves the snapshot prepared and resources with the caller.
        [[nodiscard]] VkResult          Record(AuxiliaryZUIRenderer& renderer, Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, const ZUIRenderPayload& payload, VkPipeline pipeline, VkPipelineLayout layout, VkDescriptorSet empty_set, Hardwares::AuxiliaryFrameReleaseFn release, void* release_context);
        /// Reads one host frame, retains its resources and records it. The
        /// source slot is always released after a successful read. On failure
        /// the acquired surface frame remains the caller's responsibility.
        /// recorded distinguishes an accepted GPU lease even if source release
        /// reports an error; the release callback transfers only in that case.
        [[nodiscard]] VkResult          RecordNext(const AuxiliaryZUIOverlaySource& source, AuxiliaryZUIRenderer& renderer, Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, VkExtent2D extent, const AuxiliaryZUIFramePreparation& preparation, bool* recorded);
        /// Record an already acquired source read. The caller releases the read
        /// after this returns; resource ownership transfers only if recorded.
        [[nodiscard]] VkResult          RecordRead(const AuxiliaryZUIOverlayRead& read, AuxiliaryZUIRenderer& renderer, Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, VkExtent2D extent, const AuxiliaryZUIFramePreparation& preparation, bool* recorded);
        /// Discards an unsubmitted preparation. A transferred frame must retire.
        [[nodiscard]] VkResult          Discard();
        [[nodiscard]] VkResult          TryShutdown();
        [[nodiscard]] VkDescriptorSet   DescriptorSet() const;

    private:
        enum class State : uint8_t
        {
            Idle,
            Prepared,
            Transferred
        };
        static void                            OnRetired(void* context);
        static constexpr uint32_t              MaxTextures       = RenderResourceManager::TextureVersionCapacity;
        FixedArray<uint64_t, MaxTextures / 64> m_written         = {};
        FixedArray<uint16_t, MaxTextures>      m_retained_slots  = {};
        AuxiliaryZUITextureLease               m_textures        = {};
        VkDevice                               m_device          = VK_NULL_HANDLE;
        VkDescriptorPool                       m_pool            = VK_NULL_HANDLE;
        VkDescriptorSet                        m_set             = VK_NULL_HANDLE;
        Hardwares::AuxiliaryFrameReleaseFn     m_release         = nullptr;
        void*                                  m_release_context = nullptr;
        uint32_t                               m_capacity        = 0;
        State                                  m_state           = State::Idle;
        bool                                   m_partially_bound = false;
        bool                                   m_retained        = false;
    };
} // namespace ZEngine::Rendering::Renderers
