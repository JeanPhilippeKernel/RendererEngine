#include <ZEngine/Applications/TemporalRenderState.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Rendering/Meshes/Mesh.h>
#include <ZEngine/Rendering/Scenes/RenderScene.h>
#include <gtest/gtest.h>

using namespace ZEngine;
using namespace ZEngine::Applications;

TEST(TemporalRenderStateTest, ShadowSettingsChangesInvalidateTheContentKey)
{
    ZEngine::Rendering::ShadowSettings settings = {};
    const auto                         key      = [&] {
        uint64_t value = 14695981039346656037ULL;
        AppendTemporalShadowDiscontinuities(value, settings);
        return value;
    };
    const auto original  = key();
    settings.Distance   += 1.f;
    EXPECT_NE(key(), original);
    settings.Distance        -= 1.f;
    settings.CasterExtension += 1.f;
    EXPECT_NE(key(), original);
}
using namespace ZEngine::Core::Maths;
using ZEngine::Core::Containers::FixedArray;

TEST(TemporalRenderStateTest, DiscreteLightAndMaterialChangesResetContentKey)
{
    Rendering::Scenes::LightArrayUBO lights  = {};
    lights.DirectionalCount                  = 1;
    lights.DirectionalLights[0].Intensity    = 1.f;
    Rendering::Meshes::MeshMaterial material = {};
    const auto                      key      = [&]() {
        uint64_t value = 1;
        AppendTemporalLightDiscontinuities(value, lights);
        AppendTemporalMaterialDiscontinuities(value, material);
        return value;
    };
    const auto original                   = key();
    lights.DirectionalLights[0].Intensity = 2.f;
    material.AlbedoColor.x                = 0.5f;
    EXPECT_EQ(key(), original);
    lights.DirectionalLights[0].Intensity = 0.f;
    EXPECT_NE(key(), original);
    lights.DirectionalLights[0].Intensity = 1.f;
    material.AlbedoMap                    = 7;
    EXPECT_NE(key(), original);
    material.AlbedoMap = INVALID_MAP_HANDLE;
    material.Shading   = Rendering::Materials::ShadingModel::Unlit;
    EXPECT_NE(key(), original);
}

namespace ZEngine::Applications
{
    struct TemporalRenderStateTestAccess
    {
        static size_t CommittedBytes(const TemporalRenderState& state)
        {
            return state.m_arena.m_committed_size;
        }
    };
} // namespace ZEngine::Applications

namespace
{
    constexpr uint32_t MemoryMegabytes   = 4;
    constexpr uint32_t TranslationColumn = 3;
    constexpr uint32_t ForwardAxis       = 2;
    constexpr uint64_t LargeCameraId     = uint64_t{1} << 32;
    constexpr uint64_t ChangedGeneration = 2;
    constexpr float    SmallTranslation  = 0.1f;
    constexpr float    TeleportDistance  = 20.f;

    enum class Discontinuity
    {
        Teleport,
        Turn,
        Projection,
        ProjectionType,
        DepthConvention,
        Resize,
        Scene,
        Content
    };
} // namespace

TEST(TemporalRenderStateTest, CameraCutsAndCancelledFramesDoNotReuseTheWrongHistory)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 2));
    const auto                                       mesh      = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<Rendering::TemporalMotionInstance, 1> instances = {{{.Transform = Identity<Mat4f>(), .Mesh = mesh, .GeometryVersion = 1, .Entity = {1, 1}}}};
    Rendering::Cameras::CameraFrameData              camera    = {};
    camera.ProjectionType                                      = Rendering::Cameras::CameraType::PERSPECTIVE;
    Rendering::TemporalViewFrame frame                         = {};
    constexpr uint32_t           Width = 640, Height = 480;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame, Rendering::TaaSettings{}));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));

    camera.Position.x                 = SmallTranslation;
    camera.View(0, TranslationColumn) = -camera.Position.x;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame, Rendering::TaaSettings{}));
    EXPECT_TRUE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));

    auto cut                       = camera;
    cut.Position.x                 = TeleportDistance;
    cut.View(0, TranslationColumn) = -cut.Position.x;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, cut, instances, &frame, Rendering::TaaSettings{}));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Cancel(frame.Temporal.Ticket));
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame, Rendering::TaaSettings{}));
    EXPECT_TRUE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));

    camera.TemporalCameraId = LargeCameraId;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame, Rendering::TaaSettings{}));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Cancel(frame.Temporal.Ticket));
    state.Shutdown();
}

TEST(TemporalRenderStateTest, CameraAndViewDiscontinuitiesRejectAndThenRebuildHistory)
{
    constexpr uint32_t          Width = 640, Height = 480, ChangedWidth = 800;
    constexpr float             ChangedProjection = 2.f;
    constexpr FixedArray        cases             = {Discontinuity::Teleport, Discontinuity::Turn, Discontinuity::Projection, Discontinuity::ProjectionType, Discontinuity::DepthConvention, Discontinuity::Resize, Discontinuity::Scene, Discontinuity::Content};
    Core::Memory::MemoryManager memory            = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    const auto                                       mesh      = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<Rendering::TemporalMotionInstance, 1> instances = {{{.Transform = Identity<Mat4f>(), .Mesh = mesh, .GeometryVersion = 1, .Entity = {1, 1}}}};

    for (const auto discontinuity : cases)
    {
        SCOPED_TRACE(static_cast<int>(discontinuity));
        state.Invalidate();
        Rendering::Cameras::CameraFrameData camera = {};
        camera.ProjectionType                      = Rendering::Cameras::CameraType::PERSPECTIVE;
        Rendering::TemporalViewFrame frame         = {};
        ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame, Rendering::TaaSettings{}));
        ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));

        auto     changed          = camera;
        uint64_t scene_generation = 1;
        uint64_t content_epoch    = 1;
        uint32_t width            = Width;
        switch (discontinuity)
        {
            case Discontinuity::Teleport:
                changed.Position.x                 = TeleportDistance;
                changed.View(0, TranslationColumn) = -TeleportDistance;
                break;
            case Discontinuity::Turn:
                changed.View(ForwardAxis, ForwardAxis) = -1.f;
                break;
            case Discontinuity::Projection:
                changed.Projection(2, 2) = ChangedProjection;
                break;
            case Discontinuity::ProjectionType:
                changed.ProjectionType = Rendering::Cameras::CameraType::ORTHOGRAPHIC;
                break;
            case Discontinuity::DepthConvention:
                changed.UsesReverseZ = true;
                break;
            case Discontinuity::Resize:
                width = ChangedWidth;
                break;
            case Discontinuity::Scene:
                scene_generation = ChangedGeneration;
                break;
            case Discontinuity::Content:
                content_epoch = ChangedGeneration;
                break;
        }
        ASSERT_TRUE(state.Prepare(scene_generation, content_epoch, width, Height, changed, instances, &frame, Rendering::TaaSettings{}));
        EXPECT_FALSE(frame.Temporal.HistoryValid);
        ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
        ASSERT_TRUE(state.Prepare(scene_generation, content_epoch, width, Height, changed, instances, &frame, Rendering::TaaSettings{}));
        EXPECT_TRUE(frame.Temporal.HistoryValid);
        ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
    }
    state.Shutdown();
    memory.Shutdown();
}

TEST(TemporalRenderStateTest, CameraCutDistanceScalesWithNearPlaneAndCanBeTuned)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    constexpr uint32_t Width = 640, Height = 480;
    const auto         check = [&](float near_plane, float multiplier, float movement, bool expected_history) {
        state.Invalidate();
        Rendering::Cameras::CameraFrameData camera = {};
        camera.ProjectionType                      = Rendering::Cameras::CameraType::PERSPECTIVE;
        camera.Projection(2, 2)                    = -1.f;
        camera.Projection(2, 3)                    = -near_plane;
        camera.Projection(3, 2)                    = -1.f;
        camera.Projection(3, 3)                    = 0.f;
        Rendering::TaaSettings settings            = {};
        settings.CutDistanceNearMultiplier         = multiplier;
        Rendering::TemporalViewFrame frame         = {};
        ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, settings));
        ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
        camera.Position.x                 = movement;
        camera.View(0, TranslationColumn) = -movement;
        ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, settings));
        EXPECT_EQ(frame.Temporal.HistoryValid, expected_history);
        ASSERT_TRUE(state.Cancel(frame.Temporal.Ticket));
    };
    check(0.01f, 100.f, 2.f, false);
    check(1.f, 100.f, 50.f, true);
    check(1.f, 100.f, 101.f, false);
    check(10.f, 100.f, 2.f, true);
    check(0.01f, 1000.f, 2.f, true);
    state.Shutdown();
}

TEST(TemporalRenderStateTest, CameraCutRotationCanBeTuned)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    constexpr uint32_t Width = 640, Height = 480;
    for (const float threshold : {30.f, 90.f})
    {
        state.Invalidate();
        Rendering::Cameras::CameraFrameData camera   = {};
        Rendering::TaaSettings              settings = {};
        settings.CutRotationDegrees                  = threshold;
        Rendering::TemporalViewFrame frame           = {};
        ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, settings));
        ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
        camera.View(2, 0) = 0.8660254f;
        camera.View(2, 2) = 0.5f;
        ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, settings));
        EXPECT_EQ(frame.Temporal.HistoryValid, threshold > 60.f);
        ASSERT_TRUE(state.Cancel(frame.Temporal.Ticket));
    }
    state.Shutdown();
}

TEST(TemporalRenderStateTest, FovChangeReprojectsPreviousFrameWithoutInvalidatingHistory)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    Rendering::Cameras::CameraFrameData camera = {};
    camera.ProjectionType                      = Rendering::Cameras::CameraType::PERSPECTIVE;
    constexpr uint32_t           Width = 640, Height = 480;
    Rendering::TemporalViewFrame first = {};
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &first, Rendering::TaaSettings{}));
    ASSERT_TRUE(state.Commit(first.Temporal.Ticket));
    camera.Projection(0, 0)             *= 1.1f;
    camera.Projection(1, 1)             *= 1.1f;
    Rendering::TemporalViewFrame zoomed  = {};
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &zoomed, Rendering::TaaSettings{}));
    EXPECT_TRUE(zoomed.Temporal.HistoryValid);
    const auto expected = first.Projection * camera.View;
    for (uint32_t row = 0; row < 4; ++row)
        for (uint32_t column = 0; column < 4; ++column)
            EXPECT_FLOAT_EQ(zoomed.PreviousViewProjection(row, column), expected(row, column));
    ASSERT_TRUE(state.Commit(zoomed.Temporal.Ticket));
}

TEST(TemporalRenderStateTest, DuplicateEntityMeshInstancesKeepFrameHistoryActive)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 3));
    const auto                                       mesh      = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<Rendering::TemporalMotionInstance, 3> instances = {
        {{.Transform = Identity<Mat4f>(), .Mesh = mesh, .GeometryVersion = 1, .Entity = {1, 1}}, {.Transform = Identity<Mat4f>(), .Mesh = mesh, .GeometryVersion = 1, .Entity = {1, 1}}, {.Transform = Identity<Mat4f>(), .Mesh = mesh, .GeometryVersion = 1, .Entity = {2, 1}}}
    };
    Rendering::Cameras::CameraFrameData camera = {};
    Rendering::TemporalViewFrame        frame  = {};
    constexpr uint32_t                  Width = 640, Height = 480;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame, Rendering::TaaSettings{}));
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame, Rendering::TaaSettings{}));
    EXPECT_TRUE(frame.Temporal.HistoryValid);
    ASSERT_EQ(state.PreviousValidity().size(), 3u);
    EXPECT_EQ(state.PreviousValidity()[0], 0u);
    EXPECT_EQ(state.PreviousValidity()[1], 0u);
    EXPECT_EQ(state.PreviousValidity()[2], 1u);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
}

TEST(TemporalRenderStateTest, ConfiguredJitterReachesProjectionAndResetsHistory)
{
    constexpr float             HalfScale      = 0.5f;
    constexpr uint32_t          ChangedSamples = 16;
    constexpr uint32_t          Width = 640, Height = 480;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    const auto                                       mesh      = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<Rendering::TemporalMotionInstance, 1> instances = {{{.Transform = Identity<Mat4f>(), .Mesh = mesh, .GeometryVersion = 1, .Entity = {1, 1}}}};
    Rendering::Cameras::CameraFrameData              camera    = {};
    camera.ProjectionType                                      = Rendering::Cameras::CameraType::PERSPECTIVE;
    Rendering::TemporalViewFrame first = {}, changed = {};
    Rendering::TaaSettings       settings = {};
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &first, settings));
    ASSERT_TRUE(state.Commit(first.Temporal.Ticket));
    settings.JitterScale   = HalfScale;
    settings.JitterSamples = ChangedSamples;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &changed, settings));
    EXPECT_FALSE(changed.Temporal.HistoryValid);
    EXPECT_FLOAT_EQ(changed.Temporal.Jitter.Y, first.Temporal.Jitter.Y * HalfScale);
    EXPECT_FLOAT_EQ(changed.Projection(1, 3), first.Projection(1, 3) * HalfScale);
    ASSERT_TRUE(state.Commit(changed.Temporal.Ticket));
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &changed, settings));
    EXPECT_TRUE(changed.Temporal.HistoryValid);
    ASSERT_TRUE(state.Cancel(changed.Temporal.Ticket));
    state.Shutdown();
}

TEST(TemporalRenderStateTest, JitterScalePreviewKeepsPreviousProjectionAndInstanceHistory)
{
    constexpr float             HalfScale = 0.5f;
    constexpr uint32_t          Width = 640, Height = 480;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    const auto                                       mesh      = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<Rendering::TemporalMotionInstance, 1> instances = {{{.Transform = Identity<Mat4f>(), .Mesh = mesh, .GeometryVersion = 1, .Entity = {1, 1}}}};
    Rendering::Cameras::CameraFrameData              camera    = {};
    camera.ProjectionType                                      = Rendering::Cameras::CameraType::PERSPECTIVE;
    Rendering::TaaSettings       settings                      = {};
    Rendering::TemporalViewFrame first = {}, preview = {};
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &first, settings));
    ASSERT_TRUE(state.Commit(first.Temporal.Ticket));
    settings.JitterScale = HalfScale;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &preview, settings));
    EXPECT_TRUE(preview.Temporal.HistoryValid);
    EXPECT_FLOAT_EQ(preview.Temporal.PreviousJitter.X, first.Temporal.Jitter.X);
    EXPECT_FLOAT_EQ(preview.Temporal.PreviousJitter.Y, first.Temporal.Jitter.Y);
    EXPECT_FLOAT_EQ(preview.PreviousViewProjection(1, 3), first.Projection(1, 3));
    // Stationary motion must equal the actual jitter delta even when the two
    // submitted projections used different scales.
    constexpr float HalfViewport  = 0.5f;
    constexpr float Epsilon       = 1.e-5f;
    const Vec4f     point         = {0.f, 0.f, 0.f, 1.f};
    const auto      current_clip  = preview.Projection * point;
    const auto      previous_clip = preview.PreviousViewProjection * point;
    EXPECT_NEAR((current_clip.x / current_clip.w - previous_clip.x / previous_clip.w) * HalfViewport * Width, preview.Temporal.Jitter.X - first.Temporal.Jitter.X, Epsilon);
    EXPECT_NEAR((current_clip.y / current_clip.w - previous_clip.y / previous_clip.w) * HalfViewport * Height, preview.Temporal.Jitter.Y - first.Temporal.Jitter.Y, Epsilon);
    ASSERT_EQ(state.PreviousValidity().size(), 1u);
    EXPECT_EQ(state.PreviousValidity()[0], 1u);
    ASSERT_TRUE(state.Cancel(preview.Temporal.Ticket));
    state.Shutdown();
}

TEST(TemporalRenderStateTest, PendingFrameGuardCancelsUnlessOwnershipIsReleased)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    Rendering::Cameras::CameraFrameData camera = {};
    Rendering::TemporalViewFrame        frame  = {};
    constexpr uint32_t                  Width = 640, Height = 480;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    {
        TemporalFrameGuard guard(&state);
        guard.Arm(frame.Temporal.Ticket);
    }
    EXPECT_EQ(state.PendingTicket(), 0u);
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    {
        TemporalFrameGuard guard(&state);
        guard.Arm(frame.Temporal.Ticket);
        guard.Release();
    }
    EXPECT_EQ(state.PendingTicket(), frame.Temporal.Ticket);
    ASSERT_TRUE(state.Cancel(frame.Temporal.Ticket));
    state.Shutdown();
}

TEST(TemporalRenderStateTest, ChangingRawCameraIdAlwaysCutsEvenIfViewKeyFallbackMatches)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    Rendering::Cameras::CameraFrameData camera = {};
    Rendering::TemporalViewFrame        frame  = {};
    constexpr uint32_t                  Width = 640, Height = 480;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
    camera.TemporalCameraId = 1;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Cancel(frame.Temporal.Ticket));
    state.Shutdown();
}

TEST(TemporalRenderStateTest, HistoryCommitsStorageOnDemandAndGrowthInvalidatesOnce)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(MemoryMegabytes), {});
    TemporalRenderState state = {};
    constexpr uint32_t  Limit = 4096, Initial = 8, Grown = 1024, Width = 640, Height = 480;
    ASSERT_TRUE(state.Initialize(memory.MainArena, Limit, Initial));
    EXPECT_EQ(state.Capacity(), Initial);
    const size_t initially_committed = TemporalRenderStateTestAccess::CommittedBytes(state);
    ASSERT_LT(initially_committed, ZMega(1));
    Rendering::Cameras::CameraFrameData camera = {};
    Rendering::TemporalViewFrame        frame  = {};
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    EXPECT_FALSE(state.EnsureCapacity(Grown));
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    EXPECT_TRUE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
    ASSERT_TRUE(state.EnsureCapacity(Grown));
    EXPECT_EQ(state.Capacity(), Grown);
    EXPECT_GT(TemporalRenderStateTestAccess::CommittedBytes(state), initially_committed);
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    EXPECT_TRUE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
    EXPECT_FALSE(state.EnsureCapacity(Limit + 1));
}
