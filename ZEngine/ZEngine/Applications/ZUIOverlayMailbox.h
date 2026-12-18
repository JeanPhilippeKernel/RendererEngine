#pragma once
#include <ZEngine/Rendering/Renderers/ZUIPass.h>
#include <ZEngine/ZEngineDef.h>
#include <cstdint>

namespace ZEngine::Applications
{
    /// The draw arrays are owned by the writer's frame arena, not this descriptor.
    struct OverlayPayload
    {
        Rendering::Renderers::ZUIRenderPayload ZUIOverlay        = {};
        uint64_t                               Sequence          = 0;
        uint32_t                               FramebufferWidth  = 0;
        uint32_t                               FramebufferHeight = 0;
    };

    ZDEFINE_PTR(OverlayPayload);

    /// One single-producer/single-consumer mailbox per UI host. The caller owns
    /// one independent payload arena per slot and keeps it alive until EndRead.
    /// GPU uploads and texture references require their own completion leases.
    struct ZUIOverlayMailbox
    {
        static constexpr uint32_t SlotCount                    = 3;
        ZUIOverlayMailbox()                                    = default;
        ZUIOverlayMailbox(const ZUIOverlayMailbox&)            = delete;
        ZUIOverlayMailbox& operator=(const ZUIOverlayMailbox&) = delete;

        /// Only while producer and consumer are stopped. Refuses outstanding
        /// writes/reads; unread published payloads may be discarded.
        [[nodiscard]] bool Reset();
        [[nodiscard]] bool BeginWrite(OverlayPayloadPtr& payload, uint32_t& slot);
        [[nodiscard]] bool Publish(uint32_t slot);
        [[nodiscard]] bool CancelWrite(uint32_t slot);
        [[nodiscard]] bool BeginRead(OverlayPayloadPtr& payload, uint32_t& slot);
        [[nodiscard]] bool EndRead(uint32_t slot);
        void               NotifyFrameComplete();

        /// Presentation pacing token; atomic because the render owner releases it.
        PaddedAtomic<bool> BuildAvailable = {.value = true};

    private:
        enum class State : uint32_t
        {
            Free = 0,
            Writing,
            Ready,
            Reading
        };
        OverlayPayload         m_payloads[SlotCount] = {};
        PaddedAtomic<uint32_t> m_states[SlotCount]   = {};
        uint64_t               m_next_sequence       = 1;
    };
} // namespace ZEngine::Applications
