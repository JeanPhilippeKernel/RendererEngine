#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Maths/Matrix.h>
#include <ZEngine/ECS/EntityID.h>
#include <ZEngine/Rendering/TemporalHistory.h>
#include <uuid.h>

namespace ZEngine::Rendering
{
    struct TemporalMotionInstance
    {
        Core::Maths::Mat4f Transform       = {};
        uuids::uuid        Mesh            = {};
        uint64_t           GeometryVersion = 0;
        ECS::EntityID      Entity          = ECS::INVALID_ENTITY;
    };

    // Matches each current instance to the last successfully submitted view.
    // The caller provides disjoint output and scratch storage. Scratch needs one
    // word per current instance plus one per previous instance when history is
    // valid. Invalid IDs and unknown geometry versions deliberately produce no
    // history; duplicate valid entity/mesh pairs are treated as ambiguous and
    // receive no per-instance motion history. Other instances remain reusable.
    // No allocation occurs. Failure leaves the output arrays untouched.
    [[nodiscard]] bool BuildTemporalPreviousTransforms(Core::Containers::ArrayView<const TemporalMotionInstance> current, Core::Containers::ArrayView<const TemporalMotionInstance> previous, bool history_valid, Core::Containers::ArrayView<uint32_t> scratch, Core::Containers::ArrayView<Core::Maths::Mat4f> previous_transforms, Core::Containers::ArrayView<uint32_t> valid) noexcept;

    // Borrows two disjoint instance buffers and a disjoint sorting workspace.
    // They remain owned by the caller, but are exclusively borrowed until this
    // state is reinitialized or destroyed. Current inputs and outputs must not
    // overlap the borrowed buffers or workspace.
    // Each buffer holds the admitted maximum instance count; workspace holds
    // twice that count. Only an accepted submission replaces the prior frame.
    class TemporalMotionHistory
    {
    public:
        TemporalMotionHistory()                                        = default;
        TemporalMotionHistory(const TemporalMotionHistory&)            = delete;
        TemporalMotionHistory& operator=(const TemporalMotionHistory&) = delete;
        TemporalMotionHistory(TemporalMotionHistory&&)                 = delete;
        TemporalMotionHistory& operator=(TemporalMotionHistory&&)      = delete;
        [[nodiscard]] bool     Initialize(Core::Containers::ArrayView<TemporalMotionInstance> first, Core::Containers::ArrayView<TemporalMotionInstance> second, Core::Containers::ArrayView<uint32_t> scratch) noexcept;
        [[nodiscard]] bool     Prepare(const TemporalViewKey& key, Core::Containers::ArrayView<const TemporalMotionInstance> current, Core::Containers::ArrayView<Core::Maths::Mat4f> previous_transforms, Core::Containers::ArrayView<uint32_t> valid, TemporalFrame* output) noexcept;
        [[nodiscard]] bool     Commit(uint64_t ticket) noexcept;
        [[nodiscard]] bool     Cancel(uint64_t ticket) noexcept;
        void                   Invalidate() noexcept;

    private:
        static constexpr size_t                                                                        BufferCount       = 2;
        Core::Containers::FixedArray<Core::Containers::ArrayView<TemporalMotionInstance>, BufferCount> m_buffers         = {};
        Core::Containers::ArrayView<uint32_t>                                                          m_scratch         = {};
        TemporalHistory                                                                                m_history         = {};
        size_t                                                                                         m_capacity        = 0;
        size_t                                                                                         m_committed_count = 0;
        size_t                                                                                         m_pending_count   = 0;
        uint64_t                                                                                       m_pending_ticket  = 0;
        uint32_t                                                                                       m_committed_slot  = 0;
    };
} // namespace ZEngine::Rendering
