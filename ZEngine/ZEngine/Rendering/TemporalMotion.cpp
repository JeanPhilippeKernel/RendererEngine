#include <ZEngine/Core/Containers/HeapSort.h>
#include <ZEngine/Rendering/TemporalMotion.h>
#include <cmath>
#include <limits>

namespace ZEngine::Rendering
{
    namespace
    {
        constexpr uint32_t EntityGenerationShift = 32;
        constexpr uint32_t MatrixDimension       = 4;

        uint64_t           EntityKey(const ECS::EntityID& entity) noexcept
        {
            return entity.IsValid() ? (static_cast<uint64_t>(entity.Generation) << EntityGenerationShift) | entity.Index : 0;
        }

        bool UsableIdentity(const TemporalMotionInstance& instance) noexcept
        {
            return instance.Entity.IsValid() && !instance.Mesh.is_nil();
        }

        bool Before(const TemporalMotionInstance& left, const TemporalMotionInstance& right) noexcept
        {
            const auto a = EntityKey(left.Entity);
            const auto b = EntityKey(right.Entity);
            return a == b ? left.Mesh < right.Mesh : a < b;
        }

        bool SameIdentity(const TemporalMotionInstance& left, const TemporalMotionInstance& right) noexcept
        {
            return UsableIdentity(left) && UsableIdentity(right) && left.Entity == right.Entity && left.Mesh == right.Mesh;
        }

        bool Finite(const Core::Maths::Mat4f& transform) noexcept
        {
            for (uint32_t row = 0; row < MatrixDimension; ++row)
            {
                for (uint32_t column = 0; column < MatrixDimension; ++column)
                {
                    if (!std::isfinite(transform(row, column)))
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        template <typename A, typename B>
        bool Disjoint(Core::Containers::ArrayView<A> first, Core::Containers::ArrayView<B> second) noexcept
        {
            constexpr auto Limit = std::numeric_limits<uintptr_t>::max();
            if (first.size() > Limit / sizeof(A) || second.size() > Limit / sizeof(B))
            {
                return false;
            }
            const auto first_begin  = reinterpret_cast<uintptr_t>(first.data());
            const auto second_begin = reinterpret_cast<uintptr_t>(second.data());
            const auto first_bytes  = first.size() * sizeof(A);
            const auto second_bytes = second.size() * sizeof(B);
            if (first_begin > Limit - first_bytes || second_begin > Limit - second_bytes)
            {
                return false;
            }
            return first_begin + first_bytes <= second_begin || second_begin + second_bytes <= first_begin;
        }

        bool PrepareOrder(Core::Containers::ArrayView<const TemporalMotionInstance> instances, Core::Containers::ArrayView<uint32_t> order) noexcept
        {
            for (size_t index = 0; index < instances.size(); ++index)
            {
                if (!Finite(instances[index].Transform))
                {
                    return false;
                }
                order[index] = static_cast<uint32_t>(index);
            }
            if (instances.size() > 1)
            {
                Core::Containers::HeapSortState<uint32_t> state = {};
                Core::Containers::HeapSort(order, state, [&](uint32_t left, uint32_t right) { return Before(instances[left], instances[right]); });
            }
            return true;
        }
    } // namespace

    bool BuildTemporalPreviousTransforms(Core::Containers::ArrayView<const TemporalMotionInstance> current, Core::Containers::ArrayView<const TemporalMotionInstance> previous, bool history_valid, Core::Containers::ArrayView<uint32_t> scratch, Core::Containers::ArrayView<Core::Maths::Mat4f> previous_transforms, Core::Containers::ArrayView<uint32_t> valid) noexcept
    {
        const size_t old_count = history_valid ? previous.size() : 0;
        if ((current.size() && !current.data()) || (previous.size() && !previous.data()) || (scratch.size() && !scratch.data()) || (previous_transforms.size() && !previous_transforms.data()) || (valid.size() && !valid.data()) || current.size() > std::numeric_limits<uint32_t>::max() || old_count > std::numeric_limits<uint32_t>::max() || previous_transforms.size() < current.size() || valid.size() < current.size() || scratch.size() < current.size() || old_count > scratch.size() - current.size())
        {
            return false;
        }
        const Core::Containers::ArrayView<uint32_t> current_order  = {scratch.data(), current.size()};
        const Core::Containers::ArrayView<uint32_t> previous_order = {scratch.data() ? scratch.data() + current.size() : nullptr, old_count};
        if (!PrepareOrder(current, current_order) || (history_valid && !PrepareOrder(previous, previous_order)))
        {
            return false;
        }
        size_t old_index = 0;
        for (size_t position = 0; position < current_order.size(); ++position)
        {
            const uint32_t index             = current_order[position];
            const auto&    instance          = current[index];
            const bool     ambiguous_current = (position > 0 && SameIdentity(instance, current[current_order[position - 1]])) || (position + 1 < current_order.size() && SameIdentity(instance, current[current_order[position + 1]]));
            while (old_index < old_count && Before(previous[previous_order[old_index]], instance))
            {
                ++old_index;
            }
            const auto* match              = old_index < old_count ? &previous[previous_order[old_index]] : nullptr;
            const bool  ambiguous_previous = match && old_index + 1 < old_count && SameIdentity(*match, previous[previous_order[old_index + 1]]);
            const bool  reusable           = !ambiguous_current && !ambiguous_previous && match && SameIdentity(instance, *match) && instance.GeometryVersion && instance.GeometryVersion == match->GeometryVersion;
            previous_transforms[index]     = reusable ? match->Transform : instance.Transform;
            valid[index]                   = reusable ? 1u : 0u;
        }
        return true;
    }

    bool TemporalMotionHistory::Initialize(Core::Containers::ArrayView<TemporalMotionInstance> first, Core::Containers::ArrayView<TemporalMotionInstance> second, Core::Containers::ArrayView<uint32_t> scratch) noexcept
    {
        const size_t capacity = first.size() < second.size() ? first.size() : second.size();
        if (m_pending_ticket || !capacity || !first.data() || !second.data() || !scratch.data() || capacity > std::numeric_limits<uint32_t>::max() || capacity > scratch.size() / m_buffers.size() || !Disjoint(first, second) || !Disjoint(first, scratch) || !Disjoint(second, scratch))
        {
            return false;
        }
        m_buffers[0]      = first;
        m_buffers[1]      = second;
        m_scratch         = scratch;
        m_capacity        = capacity;
        m_committed_count = 0;
        m_pending_count   = 0;
        m_committed_slot  = 0;
        m_history.Invalidate();
        return true;
    }

    bool TemporalMotionHistory::Prepare(const TemporalViewKey& key, Core::Containers::ArrayView<const TemporalMotionInstance> current, Core::Containers::ArrayView<Core::Maths::Mat4f> previous_transforms, Core::Containers::ArrayView<uint32_t> valid, TemporalFrame* output) noexcept
    {
        if (!output || !m_capacity || m_pending_ticket || current.size() > m_capacity)
        {
            return false;
        }
        TemporalFrame frame = {};
        if (!m_history.Prepare(key, &frame))
        {
            return false;
        }
        const auto&                                                     committed = m_buffers[m_committed_slot];
        const Core::Containers::ArrayView<const TemporalMotionInstance> previous  = {committed.data(), m_committed_count};
        if (!BuildTemporalPreviousTransforms(current, previous, frame.HistoryValid, m_scratch, previous_transforms, valid))
        {
            (void) m_history.Cancel(frame.Ticket);
            return false;
        }
        auto& pending = m_buffers[1u - m_committed_slot];
        for (size_t index = 0; index < current.size(); ++index)
        {
            pending[index] = current[index];
        }
        m_pending_count  = current.size();
        m_pending_ticket = frame.Ticket;
        *output          = frame;
        return true;
    }

    bool TemporalMotionHistory::Commit(uint64_t ticket) noexcept
    {
        if (!ticket || ticket != m_pending_ticket || !m_history.Commit(ticket))
        {
            return false;
        }
        m_committed_slot  = 1u - m_committed_slot;
        m_committed_count = m_pending_count;
        m_pending_count   = 0;
        m_pending_ticket  = 0;
        return true;
    }

    bool TemporalMotionHistory::Cancel(uint64_t ticket) noexcept
    {
        if (!ticket || ticket != m_pending_ticket || !m_history.Cancel(ticket))
        {
            return false;
        }
        m_pending_count  = 0;
        m_pending_ticket = 0;
        return true;
    }

    void TemporalMotionHistory::Invalidate() noexcept
    {
        m_history.Invalidate();
        m_committed_count = 0;
        m_pending_count   = 0;
        m_pending_ticket  = 0;
    }
} // namespace ZEngine::Rendering
