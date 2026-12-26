#pragma once
#include <ZEngine/Rendering/TemporalMotion.h>

namespace ZEngine::Rendering
{
    struct TemporalViewFrame
    {
        Core::Maths::Mat4f Projection             = {};
        Core::Maths::Mat4f PreviousViewProjection = {};
        TemporalFrame      Temporal               = {};
    };

    // One render-owned view. The caller supplies bounded storage exactly as
    // for TemporalMotionHistory; only an accepted submission commits either
    // the instance transforms or the jittered camera matrix.
    class TemporalViewHistory
    {
    public:
        [[nodiscard]] bool Initialize(Core::Containers::ArrayView<TemporalMotionInstance> first, Core::Containers::ArrayView<TemporalMotionInstance> second, Core::Containers::ArrayView<uint32_t> scratch) noexcept;
        // Failure preserves output and cancels the pending ticket. The output
        // transform/validity buffers are scratch and may already be modified.
        [[nodiscard]] bool Prepare(const TemporalViewKey& key, const Core::Maths::Mat4f& view, const Core::Maths::Mat4f& projection, Core::Containers::ArrayView<const TemporalMotionInstance> instances, Core::Containers::ArrayView<Core::Maths::Mat4f> previous_transforms, Core::Containers::ArrayView<uint32_t> valid, TemporalViewFrame* output) noexcept;
        [[nodiscard]] bool Commit(uint64_t ticket) noexcept;
        [[nodiscard]] bool Cancel(uint64_t ticket) noexcept;
        void               Invalidate() noexcept;

    private:
        TemporalMotionHistory m_motion                    = {};
        Core::Maths::Mat4f    m_committed_view_projection = {};
        Core::Maths::Mat4f    m_pending_view_projection   = {};
        uint64_t              m_pending_ticket            = 0;
    };
} // namespace ZEngine::Rendering
