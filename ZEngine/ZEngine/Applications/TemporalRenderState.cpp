#include <ZEngine/Applications/TemporalRenderState.h>
#include <ZEngine/Rendering/Meshes/Mesh.h>
#include <ZEngine/Rendering/Scenes/RenderScene.h>
#include <ZEngine/Rendering/Scenes/SceneFrameData.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

namespace ZEngine::Applications
{
    namespace
    {
        constexpr uint32_t MatrixDimension        = 4;
        constexpr uint32_t ForwardRow             = 2;
        constexpr uint32_t DepthRow               = 2;
        constexpr uint32_t SpatialDimension       = 3;
        constexpr float    FallbackNearPlane      = 0.1f;
        constexpr float    MinimumProjectionValue = 1.e-6f;
        constexpr float    DegreesToRadians       = 0.017453292519943295f;
        constexpr size_t   MotionScratchArrays    = 2;

        bool               IsCameraCut(const Rendering::Cameras::CameraFrameData& previous, const Rendering::Cameras::CameraFrameData& current, const Rendering::TaaSettings& settings) noexcept
        {
            if (previous.TemporalCameraId != current.TemporalCameraId || previous.ProjectionType != current.ProjectionType || previous.UsesReverseZ != current.UsesReverseZ)
            {
                return true;
            }
            // Screen-space projection changes (FOV, zoom and lens shift) are
            // reprojected by the previous view-projection matrix. Depth
            // encoding changes still invalidate history.
            for (uint32_t row = DepthRow; row < MatrixDimension; ++row)
            {
                for (uint32_t column = 0; column < MatrixDimension; ++column)
                {
                    if (previous.Projection(row, column) != current.Projection(row, column))
                    {
                        return true;
                    }
                }
            }
            const auto   delta            = current.Position - previous.Position;
            const float  distance_squared = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
            const float  near_ndc         = current.UsesReverseZ ? 1.f : 0.f;
            const float  denominator      = current.Projection(DepthRow, DepthRow) - near_ndc * current.Projection(3, DepthRow);
            const float  near_value       = std::abs(denominator) > MinimumProjectionValue ? std::abs((near_ndc * current.Projection(3, 3) - current.Projection(DepthRow, 3)) / denominator) : 0.f;
            const float  near_plane       = std::isfinite(near_value) && near_value > MinimumProjectionValue ? near_value : FallbackNearPlane;
            const double cut_distance     = static_cast<double>(near_plane) * settings.CutDistanceNearMultiplier;
            if (!std::isfinite(distance_squared) || static_cast<double>(distance_squared) > cut_distance * cut_distance)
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
            const float cut_cosine = std::cos(settings.CutRotationDegrees * DegreesToRadians);
            return !std::isfinite(dot) || !std::isfinite(old_length) || !std::isfinite(new_length) || old_length <= 0.f || new_length <= 0.f || dot < cut_cosine * std::sqrt(old_length * new_length);
        }
    } // namespace

    void AppendTemporalLightDiscontinuities(uint64_t& key, const Rendering::Scenes::LightArrayUBO& lights) noexcept
    {
        AppendTemporalContent(key, &lights.DirectionalCount, sizeof(lights.DirectionalCount));
        AppendTemporalContent(key, &lights.PointCount, sizeof(lights.PointCount));
        for (uint32_t i = 0; i < std::min<size_t>(lights.DirectionalCount, std::size(lights.DirectionalLights)); ++i)
        {
            const bool active = std::isfinite(lights.DirectionalLights[i].Intensity) && lights.DirectionalLights[i].Intensity > 0.f;
            AppendTemporalContent(key, &active, sizeof(active));
        }
        for (uint32_t i = 0; i < std::min<size_t>(lights.PointCount, std::size(lights.PointLights)); ++i)
        {
            const bool active = std::isfinite(lights.PointLights[i].Intensity) && lights.PointLights[i].Intensity > 0.f;
            AppendTemporalContent(key, &active, sizeof(active));
        }
    }

    void AppendTemporalMaterialDiscontinuities(uint64_t& key, const Rendering::Meshes::MeshMaterial& material) noexcept
    {
        AppendTemporalContent(key, &material.EmissiveMap, sizeof(material.EmissiveMap));
        AppendTemporalContent(key, &material.AlbedoMap, sizeof(material.AlbedoMap));
        AppendTemporalContent(key, &material.SpecularMap, sizeof(material.SpecularMap));
        AppendTemporalContent(key, &material.NormalMap, sizeof(material.NormalMap));
        AppendTemporalContent(key, &material.OpacityMap, sizeof(material.OpacityMap));
        AppendTemporalContent(key, &material.AlphaMode, sizeof(material.AlphaMode));
        AppendTemporalContent(key, &material.Shading, sizeof(material.Shading));
    }

    void AppendTemporalShadowDiscontinuities(uint64_t& key, const Rendering::ShadowSettings& settings) noexcept
    {
        AppendTemporalContent(key, &settings.Distance, sizeof(settings.Distance));
        AppendTemporalContent(key, &settings.CasterExtension, sizeof(settings.CasterExtension));
    }

    bool TemporalRenderState::Initialize(Core::Memory::ArenaAllocator& parent, uint32_t capacity, uint32_t initial_capacity)
    {
        if (m_reserved_capacity || !capacity || initial_capacity > capacity || capacity > Rendering::Scenes::SceneFrameData::MaxInstances)
        {
            return false;
        }
        constexpr size_t Padding      = 64 * 1024;
        const size_t     per_instance = 2 * sizeof(Rendering::TemporalMotionInstance) + sizeof(Core::Maths::Mat4f) + 3 * sizeof(uint32_t);
        if (per_instance > (std::numeric_limits<size_t>::max() - Padding) / capacity || !parent.TryCreateSubArena(capacity * per_instance + Padding, &m_arena, "Temporal render history"))
        {
            return false;
        }
        m_reserved_capacity = capacity;
        if (!EnsureCapacity(initial_capacity ? initial_capacity : capacity))
        {
            m_arena.Shutdown();
            m_reserved_capacity = 0;
            return false;
        }
        return true;
    }

    bool TemporalRenderState::EnsureCapacity(uint32_t capacity)
    {
        if (!capacity || capacity > m_reserved_capacity || m_pending_ticket)
        {
            return false;
        }
        if (capacity <= m_capacity)
        {
            return true;
        }
        // Reuse the reserved address range. Only the pages needed by the
        // current high-water mark are committed; growth resets history once.
        Invalidate();
        m_capacity            = 0;
        m_previous_transforms = nullptr;
        m_previous_validity   = nullptr;
        m_arena.Clear();
        auto* first    = static_cast<Rendering::TemporalMotionInstance*>(m_arena.TryResize(nullptr, 0, capacity * sizeof(Rendering::TemporalMotionInstance), alignof(Rendering::TemporalMotionInstance)));
        auto* second   = static_cast<Rendering::TemporalMotionInstance*>(m_arena.TryResize(nullptr, 0, capacity * sizeof(Rendering::TemporalMotionInstance), alignof(Rendering::TemporalMotionInstance)));
        auto* scratch  = static_cast<uint32_t*>(m_arena.TryResize(nullptr, 0, MotionScratchArrays * size_t(capacity) * sizeof(uint32_t), alignof(uint32_t)));
        auto* previous = static_cast<Core::Maths::Mat4f*>(m_arena.TryResize(nullptr, 0, capacity * sizeof(Core::Maths::Mat4f), alignof(Core::Maths::Mat4f)));
        auto* validity = static_cast<uint32_t*>(m_arena.TryResize(nullptr, 0, capacity * sizeof(uint32_t), alignof(uint32_t)));
        if (!first || !second || !scratch || !previous || !validity)
        {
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
        if (m_reserved_capacity)
        {
            m_arena.Shutdown();
        }
        m_previous_transforms  = nullptr;
        m_previous_validity    = nullptr;
        m_capacity             = 0;
        m_reserved_capacity    = 0;
        m_pending_count        = 0;
        m_pending_ticket       = 0;
        m_has_committed_camera = false;
    }

    bool TemporalRenderState::Prepare(uint64_t scene_generation, uint64_t content_epoch, uint32_t width, uint32_t height, const Rendering::Cameras::CameraFrameData& camera, Core::Containers::ArrayView<const Rendering::TemporalMotionInstance> instances, Rendering::TemporalViewFrame* output, const Rendering::TaaSettings& settings) noexcept
    {
        if (!m_capacity || !output || m_pending_ticket || instances.size() > m_capacity || !(settings.CutDistanceNearMultiplier >= 1.f && settings.CutDistanceNearMultiplier <= Rendering::TaaSettings::MaximumCutDistanceNearMultiplier) || !(settings.CutRotationDegrees >= 0.f && settings.CutRotationDegrees <= 180.f))
        {
            return false;
        }
        uint64_t epoch = m_committed_camera_epoch;
        if (m_has_committed_camera && IsCameraCut(m_committed_camera, camera, settings))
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
        const Rendering::TemporalViewKey key   = {.ViewId = camera.TemporalCameraId ? camera.TemporalCameraId : 1, .SceneGeneration = scene_generation, .CameraEpoch = epoch, .ContentEpoch = content_epoch, .RenderWidth = width, .RenderHeight = height, .OutputWidth = width, .OutputHeight = height, .JitterSamples = settings.JitterSamples, .Method = Rendering::TemporalMethod::Taa, .JitterScale = settings.JitterScale};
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
