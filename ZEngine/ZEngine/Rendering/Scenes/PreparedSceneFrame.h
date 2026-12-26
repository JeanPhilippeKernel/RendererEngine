#pragma once
#include <ZEngine/Core/Memory/GpuAllocator.h>
#include <ZEngine/Rendering/Cameras/Camera.h>
#include <ZEngine/Rendering/Renderers/GridLabelData.h>
#include <ZEngine/Rendering/Scenes/SceneFrameData.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

namespace ZEngine::Rendering::Scenes
{
    /// Immutable presentation identity for candidate target preparation. Headless
    /// requests leave Captured false and do not establish viewport readiness.
    struct SceneInitialView
    {
        Cameras::CameraFrameData         Camera         = {};
        uint32_t                         Width          = 0;
        uint32_t                         Height         = 0;
        uint64_t                         ResizeSequence = 0;
        bool                             ShowGrid       = true;
        bool                             Captured       = false;
        Renderers::GridLabelFontSnapshot GridLabelFont  = {};
    };

    /// The initial camera buffer is immutable, so a later mailbox snapshot
    /// must describe the same camera and drawable as the prepared bundle.
    inline bool MatchesPreparedView(const SceneInitialView& prepared, const Cameras::CameraFrameData& camera, uint32_t width, uint32_t height, uint64_t resize_sequence) noexcept
    {
        if (!prepared.Captured || prepared.Width != width || prepared.Height != height || prepared.ResizeSequence != resize_sequence || prepared.Camera.TemporalCameraId != camera.TemporalCameraId || prepared.Camera.ProjectionType != camera.ProjectionType || prepared.Camera.UsesReverseZ != camera.UsesReverseZ || !(prepared.Camera.Position == camera.Position))
        {
            return false;
        }
        for (size_t row = 0; row < 4; ++row)
        {
            for (size_t column = 0; column < 4; ++column)
            {
                if (prepared.Camera.View(row, column) != camera.View(row, column) || prepared.Camera.Projection(row, column) != camera.Projection(row, column))
                {
                    return false;
                }
            }
        }
        return true;
    }

    inline bool MatchesPreparedPresentation(const SceneInitialView& prepared, const SceneInitialView& current) noexcept
    {
        if (!current.Captured || !MatchesPreparedView(prepared, current.Camera, current.Width, current.Height, current.ResizeSequence) || prepared.ShowGrid != current.ShowGrid)
        {
            return false;
        }
        if (!current.ShowGrid)
        {
            return true;
        }
        const auto& first  = prepared.GridLabelFont;
        const auto& second = current.GridLabelFont;
        if (first.Atlas != second.Atlas || first.LogicalViewportHeight != second.LogicalViewportHeight)
        {
            return false;
        }
        for (size_t i = 0; i < first.Glyphs.size(); ++i)
        {
            if (!(first.Glyphs[i].UV == second.Glyphs[i].UV) || !(first.Glyphs[i].Size == second.Glyphs[i].Size))
            {
                return false;
            }
        }
        return true;
    }

    /// Camera-independent draw expansion from exact retained resource versions.
    /// Pick-request association and transparent ordering remain presentation data.
    struct PreparedSceneDraw
    {
        Meshes::SubMeshAllocation Allocation  = {};
        Core::Maths::Vec4f        WorldBounds = {};
        ECS::EntityID             Entity      = ECS::INVALID_ENTITY;
        bool                      Transparent = false;
    };

    /// Borrowed only while the corresponding scene resource lease is retained.
    /// No pointers to ECS, mutable asset caches or producer-owned scene arrays.
    struct PreparedSceneFrame
    {
        std::span<const Core::Maths::Mat4f>       Transforms            = {};
        std::span<const PreparedSceneDraw>        Draws                 = {};
        LightArrayUBO                             Lights                = {};
        SceneGridRenderSnapshot                   Grid                  = {};
        const Core::Memory::BufferView*           TransformBuffer       = nullptr;
        const Core::Memory::BufferView*           LightBuffer           = nullptr;
        const Core::Memory::BufferView*           MaterialBuffer        = nullptr;
        const Core::Memory::BufferView*           DrawBuffer            = nullptr;
        std::span<const Core::Memory::BufferView> CullingInputBuffers   = {};
        std::span<const Core::Memory::BufferView> CulledIndirectBuffers = {};
        SceneInitialView                          View                  = {};
        std::span<const Core::Memory::BufferView> SelectionTokenBuffers = {};
        uint32_t                                  OpaqueDrawCount       = 0;
        bool                                      PresentationPrepared  = false;
        const Core::Memory::BufferView*           CameraBuffer          = nullptr;
    };

    inline Core::Maths::Vec4f MakeDrawWorldBounds(const Core::Maths::Mat4f& transform, const Core::Maths::Vec3f& center, float radius)
    {
        auto world = transform * Core::Maths::Vec4f(center, 1.f);
        if (radius <= 0.f)
        {
            world.w = -1.f;
            return world;
        }
        // Nested rotation and nonuniform scale can shear the world transform.
        // The largest column length then underestimates the sphere's radius.
        // Bound the largest eigenvalue of A^T A by its absolute row-sum norm;
        // for orthogonal scaled columns this retains the ordinary max scale.
        // Double intermediates avoid overflow when squaring finite float scales.
        double scale_squared = 0.0;
        for (uint32_t column = 0; column < 3; ++column)
        {
            double row_sum = 0.0;
            for (uint32_t other = 0; other < 3; ++other)
            {
                double dot = 0.0;
                for (uint32_t row = 0; row < 3; ++row)
                {
                    dot += double(transform(row, column)) * double(transform(row, other));
                }
                row_sum += std::abs(dot);
            }
            scale_squared = std::max(scale_squared, row_sum);
        }
        const double world_radius = double(radius) * std::sqrt(scale_squared);
        world.w                   = static_cast<float>(world_radius);
        if (world_radius > 0.0 && std::isfinite(world.w))
        {
            // Round outward rather than accidentally excluding a surface point.
            world.w = std::nextafter(world.w, std::numeric_limits<float>::infinity());
        }
        return world;
    }
} // namespace ZEngine::Rendering::Scenes
