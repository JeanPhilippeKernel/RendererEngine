#include <ZEngine/Applications/TemporalRenderState.h>
#include <ZEngine/Rendering/Scenes/SceneFrameData.h>
#include <cmath>
#include <limits>
#include <memory>

namespace ZEngine::Applications
{
    namespace
    {
        constexpr uint32_t MatrixDimension          = 4;
        constexpr uint32_t ForwardRow               = 2;
        constexpr uint32_t SpatialDimension         = 3;
        constexpr float    CameraCutDistanceSquared = 100.f;
        constexpr float    CameraCutDirectionCosine = 0.70710678f;
        constexpr uint32_t TemporalJitterSamples    = 8;
        constexpr size_t   MotionScratchArrays      = 2;

        bool               IsCameraCut(const Rendering::Cameras::CameraFrameData& previous, const Rendering::Cameras::CameraFrameData& current) noexcept
        {
            if (previous.TemporalCameraId != current.TemporalCameraId || previous.ProjectionType != current.ProjectionType || previous.UsesReverseZ != current.UsesReverseZ)
            {
                return true;
            }
            for (uint32_t row = 0; row < MatrixDimension; ++row)
            {
                for (uint32_t column = 0; column < MatrixDimension; ++column)
                {
                    if (previous.Projection(row, column) != current.Projection(row, column))
                    {
                        return true;
                    }
                }
            }
            const auto  delta            = current.Position - previous.Position;
            const float distance_squared = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
            if (!std::isfinite(distance_squared) || distance_squared > CameraCutDistanceSquared)
            {
                return true;
            }
            float dot = 0.f, old_length = 0.f, new_length = 0.f;
            for (uint32_t column = 0; column < SpatialDimension; ++column)
            {
                const float old_value  = previous.View(ForwardRow, column);
                const float new_value  = current.View(ForwardRow, column);
                dot                   += old_value * new_value;
                old_length            += old_value * old_value;
                new_length            += new_value * new_value;
            }
            return !std::isfinite(dot) || !std::isfinite(old_length) || !std::isfinite(new_length) || old_length <= 0.f || new_length <= 0.f || dot < CameraCutDirectionCosine * std::sqrt(old_length * new_length);
        }
    } // namespace

    bool TemporalRenderState::Initialize(Core::Memory::ArenaAllocator& parent, uint32_t capacity)
    {
        if (m_capacity || !capacity || capacity > Rendering::Scenes::SceneFrameData::MaxInstances)
        {
            return false;
        }
        constexpr size_t Padding      = 64 * 1024;
        const size_t     per_instance = 2 * sizeof(Rendering::TemporalMotionInstance) + sizeof(Core::Maths::Mat4f) + 3 * sizeof(uint32_t);
        if (per_instance > (std::numeric_limits<size_t>::max() - Padding) / capacity || !parent.TryCreateSubArena(capacity * per_instance + Padding, &m_arena, "Temporal render history"))
        {
            return false;
        }
        auto* first    = static_cast<Rendering::TemporalMotionInstance*>(m_arena.TryResize(nullptr, 0, capacity * sizeof(Rendering::TemporalMotionInstance), alignof(Rendering::TemporalMotionInstance)));
        auto* second   = static_cast<Rendering::TemporalMotionInstance*>(m_arena.TryResize(nullptr, 0, capacity * sizeof(Rendering::TemporalMotionInstance), alignof(Rendering::TemporalMotionInstance)));
        auto* scratch  = static_cast<uint32_t*>(m_arena.TryResize(nullptr, 0, MotionScratchArrays * size_t(capacity) * sizeof(uint32_t), alignof(uint32_t)));
        auto* previous = static_cast<Core::Maths::Mat4f*>(m_arena.TryResize(nullptr, 0, capacity * sizeof(Core::Maths::Mat4f), alignof(Core::Maths::Mat4f)));
        auto* validity = static_cast<uint32_t*>(m_arena.TryResize(nullptr, 0, capacity * sizeof(uint32_t), alignof(uint32_t)));
        if (!first || !second || !scratch || !previous || !validity)
        {
            m_arena.Shutdown();
            return false;
        }
        for (size_t index = 0; index < capacity; ++index)
        {
            std::construct_at(first + index);
            std::construct_at(second + index);
            std::construct_at(previous + index);
            std::construct_at(validity + index, 0u);
            std::construct_at(scratch + index, 0u);
            std::construct_at(scratch + size_t(capacity) + index, 0u);
        }
        if (!m_history.Initialize({first, capacity}, {second, capacity}, {scratch, MotionScratchArrays * size_t(capacity)}))
        {
            m_arena.Shutdown();
            return false;
        }
        m_previous_transforms = previous;
        m_previous_validity   = validity;
        m_capacity            = capacity;
        return true;
    }

    void TemporalRenderState::Shutdown() noexcept
    {
        m_history.Invalidate();
        if (m_capacity)
        {
            m_arena.Shutdown();
        }
        m_previous_transforms  = nullptr;
        m_previous_validity    = nullptr;
        m_capacity             = 0;
        m_pending_count        = 0;
        m_pending_ticket       = 0;
        m_has_committed_camera = false;
    }

    bool TemporalRenderState::Prepare(uint64_t scene_generation, uint64_t content_epoch, uint32_t width, uint32_t height, const Rendering::Cameras::CameraFrameData& camera, Core::Containers::ArrayView<const Rendering::TemporalMotionInstance> instances, Rendering::TemporalViewFrame* output) noexcept
    {
        if (!m_capacity || !output || m_pending_ticket || instances.size() > m_capacity)
        {
            return false;
        }
        uint64_t epoch = m_committed_camera_epoch;
        if (m_has_committed_camera && IsCameraCut(m_committed_camera, camera))
        {
            if (epoch == std::numeric_limits<uint64_t>::max())
            {
                m_history.Invalidate();
                epoch = 1;
            }
            else
            {
                ++epoch;
            }
        }
        const Rendering::TemporalViewKey key   = {.ViewId = camera.TemporalCameraId ? camera.TemporalCameraId : 1, .SceneGeneration = scene_generation, .CameraEpoch = epoch, .ContentEpoch = content_epoch, .RenderWidth = width, .RenderHeight = height, .OutputWidth = width, .OutputHeight = height, .JitterSamples = TemporalJitterSamples, .Method = Rendering::TemporalMethod::Taa};
        Rendering::TemporalViewFrame     frame = {};
        if (!m_history.Prepare(key, camera.View, camera.Projection, instances, {m_previous_transforms, instances.size()}, {m_previous_validity, instances.size()}, &frame))
        {
            return false;
        }
        m_pending_camera       = camera;
        m_pending_camera_epoch = epoch;
        m_pending_count        = instances.size();
        m_pending_ticket       = frame.Temporal.Ticket;
        *output                = frame;
        return true;
    }

    bool TemporalRenderState::Commit(uint64_t ticket) noexcept
    {
        if (!ticket || ticket != m_pending_ticket || !m_history.Commit(ticket))
        {
            return false;
        }
        m_committed_camera       = m_pending_camera;
        m_committed_camera_epoch = m_pending_camera_epoch;
        m_has_committed_camera   = true;
        m_pending_ticket         = 0;
        m_pending_count          = 0;
        return true;
    }

    bool TemporalRenderState::Cancel(uint64_t ticket) noexcept
    {
        if (!ticket || ticket != m_pending_ticket || !m_history.Cancel(ticket))
        {
            return false;
        }
        m_pending_ticket = 0;
        m_pending_count  = 0;
        return true;
    }

    void TemporalRenderState::Invalidate() noexcept
    {
        m_history.Invalidate();
        m_pending_ticket         = 0;
        m_pending_count          = 0;
        m_has_committed_camera   = false;
        m_committed_camera_epoch = 1;
    }

    Core::Containers::ArrayView<const Core::Maths::Mat4f> TemporalRenderState::PreviousTransforms() const noexcept
    {
        return {m_previous_transforms, m_pending_count};
    }

    Core::Containers::ArrayView<const uint32_t> TemporalRenderState::PreviousValidity() const noexcept
    {
        return {m_previous_validity, m_pending_count};
    }
} // namespace ZEngine::Applications
