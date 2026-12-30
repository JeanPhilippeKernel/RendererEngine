#include <ZEngine/Rendering/TemporalViewHistory.h>
#include <cmath>

namespace ZEngine::Rendering
{
    namespace
    {
        bool FiniteMatrix(const Core::Maths::Mat4f& matrix) noexcept
        {
            constexpr uint32_t MatrixDimension = 4;
            for (uint32_t row = 0; row < MatrixDimension; ++row)
            {
                for (uint32_t column = 0; column < MatrixDimension; ++column)
                {
                    if (!std::isfinite(matrix(row, column)))
                    {
                        return false;
                    }
                }
            }
            return true;
        }
    } // namespace

    bool TemporalViewHistory::Initialize(Core::Containers::ArrayView<TemporalMotionInstance> first, Core::Containers::ArrayView<TemporalMotionInstance> second, Core::Containers::ArrayView<uint32_t> scratch) noexcept
    {
        if (m_pending_ticket || !m_motion.Initialize(first, second, scratch))
        {
            return false;
        }
        m_committed_view_projection = {};
        m_pending_view_projection   = {};
        return true;
    }

    bool TemporalViewHistory::Prepare(const TemporalViewKey& key, const Core::Maths::Mat4f& view, const Core::Maths::Mat4f& projection, Core::Containers::ArrayView<const TemporalMotionInstance> instances, Core::Containers::ArrayView<Core::Maths::Mat4f> previous_transforms, Core::Containers::ArrayView<uint32_t> valid, TemporalViewFrame* output) noexcept
    {
        if (!output || m_pending_ticket || !FiniteMatrix(view) || !FiniteMatrix(projection))
        {
            return false;
        }
        TemporalFrame temporal = {};
        if (!m_motion.Prepare(key, instances, previous_transforms, valid, &temporal))
        {
            return false;
        }
        Core::Maths::Mat4f jittered_projection = {};
        if (!ApplyTemporalJitter(projection, key.RenderWidth, key.RenderHeight, temporal.Jitter, &jittered_projection))
        {
            (void) m_motion.Cancel(temporal.Ticket);
            return false;
        }
        const auto view_projection = jittered_projection * view;
        if (!FiniteMatrix(view_projection))
        {
            (void) m_motion.Cancel(temporal.Ticket);
            return false;
        }
        const TemporalViewFrame frame = {
            .Projection             = jittered_projection,
            .PreviousViewProjection = temporal.HistoryValid ? m_committed_view_projection : view_projection,
            .Temporal               = temporal,
        };
        m_pending_view_projection = view_projection;
        m_pending_ticket          = temporal.Ticket;
        *output                   = frame;
        return true;
    }

    bool TemporalViewHistory::Commit(uint64_t ticket) noexcept
    {
        if (!ticket || ticket != m_pending_ticket || !m_motion.Commit(ticket))
        {
            return false;
        }
        m_committed_view_projection = m_pending_view_projection;
        m_pending_ticket            = 0;
        return true;
    }

    bool TemporalViewHistory::Cancel(uint64_t ticket) noexcept
    {
        if (!ticket || ticket != m_pending_ticket || !m_motion.Cancel(ticket))
        {
            return false;
        }
        m_pending_ticket = 0;
        return true;
    }

    void TemporalViewHistory::Invalidate() noexcept
    {
        m_motion.Invalidate();
        m_pending_ticket = 0;
    }
} // namespace ZEngine::Rendering
