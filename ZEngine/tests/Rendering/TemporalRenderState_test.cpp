#include <ZEngine/Applications/TemporalRenderState.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <gtest/gtest.h>

using namespace ZEngine;
using namespace ZEngine::Applications;
using namespace ZEngine::Core::Maths;
using ZEngine::Core::Containers::FixedArray;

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
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));

    camera.Position.x                 = SmallTranslation;
    camera.View(0, TranslationColumn) = -camera.Position.x;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame));
    EXPECT_TRUE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));

    auto cut                       = camera;
    cut.Position.x                 = TeleportDistance;
    cut.View(0, TranslationColumn) = -cut.Position.x;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, cut, instances, &frame));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Cancel(frame.Temporal.Ticket));
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame));
    EXPECT_TRUE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));

    camera.TemporalCameraId = LargeCameraId;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame));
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
        ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, instances, &frame));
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
                changed.Projection(0, 0) = ChangedProjection;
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
        ASSERT_TRUE(state.Prepare(scene_generation, content_epoch, width, Height, changed, instances, &frame));
        EXPECT_FALSE(frame.Temporal.HistoryValid);
        ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
        ASSERT_TRUE(state.Prepare(scene_generation, content_epoch, width, Height, changed, instances, &frame));
        EXPECT_TRUE(frame.Temporal.HistoryValid);
        ASSERT_TRUE(state.Commit(frame.Temporal.Ticket));
    }
    state.Shutdown();
    memory.Shutdown();
}
