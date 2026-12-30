#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/TemporalMotion.h>
#include <gtest/gtest.h>
#include <limits>

using namespace ZEngine::Rendering;
using namespace ZEngine::Core::Maths;
using ZEngine::Core::Containers::FixedArray;

namespace
{
    constexpr uint32_t     TranslationColumn     = 3;
    constexpr uint32_t     ReusedGeneration      = 2;
    constexpr size_t       FirstNewOrReusedIndex = 3;
    constexpr uint32_t     EntityA = 1, EntityB = 2, EntityC = 3, EntityD = 5, EntityE = 6;
    constexpr uint64_t     GeometryA = 3, GeometryB = 7, ReplacedGeometry = 8;
    constexpr float        OldA = 10.f, OldB = 20.f, OldC = 30.f, OldD = 50.f;
    constexpr float        NewA = 11.f, NewB = 21.f, NewC = 31.f, NewD = 51.f, NewE = 61.f;

    TemporalMotionInstance Instance(uint32_t entity, uint32_t generation, const uuids::uuid& mesh, uint64_t geometry, float x)
    {
        auto transform                  = Identity<Mat4f>();
        transform(0, TranslationColumn) = x;
        return {
            .Transform = transform, .Mesh = mesh, .GeometryVersion = geometry, .Entity = {entity, generation}
        };
    }

    TemporalViewKey View()
    {
        constexpr uint32_t Width = 1280, Height = 720, Samples = 8;
        return {.ViewId = 1, .SceneGeneration = 1, .CameraEpoch = 1, .ContentEpoch = 1, .RenderWidth = Width, .RenderHeight = Height, .OutputWidth = Width, .OutputHeight = Height, .JitterSamples = Samples, .Method = TemporalMethod::Taa};
    }
} // namespace

TEST(TemporalMotionTest, MatchesUnorderedInstancesAndRejectsReplacedOrNewGeometry)
{
    constexpr size_t                                        PreviousCount = 4, CurrentCount = 6;
    const auto                                              mesh_a     = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    const auto                                              mesh_b     = *uuids::uuid::from_string("22222222-2222-4222-8222-222222222222");
    const FixedArray<TemporalMotionInstance, PreviousCount> previous   = {Instance(EntityA, 1, mesh_a, GeometryA, OldA), Instance(EntityB, 1, mesh_b, GeometryB, OldB), Instance(EntityC, 1, mesh_a, GeometryA, OldC), Instance(EntityD, 1, mesh_a, GeometryA, OldD)};
    const FixedArray<TemporalMotionInstance, CurrentCount>  current    = {Instance(EntityC, 1, mesh_a, GeometryA, NewC), Instance(EntityB, 1, mesh_b, ReplacedGeometry, NewB), Instance(EntityA, 1, mesh_a, GeometryA, NewA), Instance(EntityD, ReusedGeneration, mesh_a, GeometryA, NewD), Instance(EntityE, 1, mesh_a, GeometryA, NewE), Instance(EntityB, 1, mesh_a, GeometryA, NewB)};
    FixedArray<uint32_t, PreviousCount + CurrentCount>      scratch    = {};
    FixedArray<Mat4f, CurrentCount>                         transforms = {};
    FixedArray<uint32_t, CurrentCount>                      valid      = {};
    ASSERT_TRUE(BuildTemporalPreviousTransforms(current, previous, true, scratch, transforms, valid));
    EXPECT_EQ(valid[0], 1u);
    EXPECT_FLOAT_EQ(transforms[0](0, TranslationColumn), OldC);
    EXPECT_EQ(valid[1], 0u);
    EXPECT_FLOAT_EQ(transforms[1](0, TranslationColumn), NewB);
    EXPECT_EQ(valid[2], 1u);
    EXPECT_FLOAT_EQ(transforms[2](0, TranslationColumn), OldA);
    for (size_t index = FirstNewOrReusedIndex; index < CurrentCount; ++index)
    {
        EXPECT_EQ(valid[index], 0u);
        EXPECT_FLOAT_EQ(transforms[index](0, TranslationColumn), current[index].Transform(0, TranslationColumn));
    }
    ASSERT_TRUE(BuildTemporalPreviousTransforms(current, previous, false, scratch, transforms, valid));
    for (size_t index = 0; index < CurrentCount; ++index)
    {
        EXPECT_EQ(valid[index], 0u);
        EXPECT_FLOAT_EQ(transforms[index](0, TranslationColumn), current[index].Transform(0, TranslationColumn));
    }
}

TEST(TemporalMotionTest, InvalidInputPreservesAllOutputs)
{
    constexpr size_t                          Count = 2, WorkspaceCount = 4;
    constexpr uint32_t                        Sentinel   = 99;
    const auto                                mesh       = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<TemporalMotionInstance, Count> current    = {Instance(EntityA, 1, mesh, GeometryA, NewA), Instance(EntityA, 1, mesh, GeometryA, NewC)};
    FixedArray<uint32_t, WorkspaceCount>      scratch    = {};
    FixedArray<Mat4f, Count>                  transforms = {Identity<Mat4f>(), Identity<Mat4f>()};
    FixedArray<uint32_t, Count>               valid      = {Sentinel, Sentinel};
    current[1].Entity.Index                              = EntityB;
    current[1].Transform(0, 0)                           = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(BuildTemporalPreviousTransforms(current, {}, false, scratch, transforms, valid));
    EXPECT_EQ(valid[1], Sentinel);
    EXPECT_FLOAT_EQ(transforms[1](0, TranslationColumn), 0.f);
    current[1].Transform = Identity<Mat4f>();
    EXPECT_FALSE(BuildTemporalPreviousTransforms(current, {}, false, {scratch.data(), 1}, transforms, valid));
    EXPECT_EQ(valid[0], Sentinel);
}

TEST(TemporalMotionTest, DuplicateEntityMeshInstancesDoNotDisableOtherHistory)
{
    constexpr size_t                          Count = 3, WorkspaceCount = 6;
    const auto                                mesh       = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<TemporalMotionInstance, Count> previous   = {Instance(EntityA, 1, mesh, GeometryA, OldA), Instance(EntityA, 1, mesh, GeometryA, OldC), Instance(EntityB, 1, mesh, GeometryA, OldB)};
    FixedArray<TemporalMotionInstance, Count> current    = {Instance(EntityB, 1, mesh, GeometryA, NewB), Instance(EntityA, 1, mesh, GeometryA, NewA), Instance(EntityA, 1, mesh, GeometryA, NewC)};
    FixedArray<uint32_t, WorkspaceCount>      scratch    = {};
    FixedArray<Mat4f, Count>                  transforms = {};
    FixedArray<uint32_t, Count>               valid      = {};
    ASSERT_TRUE(BuildTemporalPreviousTransforms(current, previous, true, scratch, transforms, valid));
    EXPECT_EQ(valid[0], 1u);
    EXPECT_FLOAT_EQ(transforms[0](0, TranslationColumn), OldB);
    EXPECT_EQ(valid[1], 0u);
    EXPECT_EQ(valid[2], 0u);
    EXPECT_FLOAT_EQ(transforms[1](0, TranslationColumn), NewA);
    EXPECT_FLOAT_EQ(transforms[2](0, TranslationColumn), NewC);
    // A previously ambiguous identity must not match a unique current one.
    ASSERT_TRUE(BuildTemporalPreviousTransforms({current.data(), 2}, previous, true, scratch, transforms, valid));
    EXPECT_EQ(valid[0], 1u);
    EXPECT_EQ(valid[1], 0u);
}

TEST(TemporalMotionTest, UnknownIdentityOrGeometryNeverReusesPreviousMotion)
{
    constexpr size_t                          Count = 3, WorkspaceCount = 6;
    const auto                                mesh       = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<TemporalMotionInstance, Count> previous   = {Instance(EntityA, 0, mesh, GeometryA, OldA), Instance(EntityB, 1, {}, GeometryB, OldB), Instance(EntityC, 1, mesh, 0, OldC)};
    FixedArray<TemporalMotionInstance, Count> current    = {Instance(EntityA, 0, mesh, GeometryA, NewA), Instance(EntityB, 1, {}, GeometryB, NewB), Instance(EntityC, 1, mesh, 0, NewC)};
    FixedArray<uint32_t, WorkspaceCount>      scratch    = {};
    FixedArray<Mat4f, Count>                  transforms = {};
    FixedArray<uint32_t, Count>               valid      = {};
    ASSERT_TRUE(BuildTemporalPreviousTransforms(current, previous, true, scratch, transforms, valid));
    for (size_t index = 0; index < Count; ++index)
    {
        EXPECT_EQ(valid[index], 0u);
        EXPECT_FLOAT_EQ(transforms[index](0, TranslationColumn), current[index].Transform(0, TranslationColumn));
    }
}

TEST(TemporalMotionTest, MotionHistoryCommitsOnlySubmittedFrames)
{
    constexpr size_t                             Capacity = 2, ScratchCount = 4;
    const auto                                   mesh  = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<TemporalMotionInstance, Capacity> first = {}, second = {};
    FixedArray<uint32_t, ScratchCount>           scratch    = {};
    FixedArray<Mat4f, Capacity>                  transforms = {};
    FixedArray<uint32_t, Capacity>               valid      = {};
    FixedArray<TemporalMotionInstance, 1>        current    = {Instance(EntityA, 1, mesh, GeometryA, OldA)};
    TemporalMotionHistory                        history    = {};
    EXPECT_FALSE(history.Initialize(first, first, scratch));
    EXPECT_FALSE(history.Initialize(first, second, {scratch.data(), 1}));
    ASSERT_TRUE(history.Initialize(first, second, scratch));
    TemporalFrame frame = {};
    ASSERT_TRUE(history.Prepare(View(), current, transforms, valid, &frame));
    EXPECT_FALSE(frame.HistoryValid);
    EXPECT_EQ(valid[0], 0u);
    EXPECT_FALSE(history.Initialize(first, second, scratch));
    ASSERT_TRUE(history.Commit(frame.Ticket));
    FixedArray<TemporalMotionInstance, Capacity> duplicate = {current[0], current[0]};
    ASSERT_TRUE(history.Prepare(View(), duplicate, transforms, valid, &frame));
    EXPECT_TRUE(frame.HistoryValid);
    EXPECT_EQ(valid[0], 0u);
    EXPECT_EQ(valid[1], 0u);
    ASSERT_TRUE(history.Cancel(frame.Ticket));
    current[0].Transform(0, TranslationColumn) = NewA;
    ASSERT_TRUE(history.Prepare(View(), current, transforms, valid, &frame));
    EXPECT_TRUE(frame.HistoryValid);
    EXPECT_EQ(valid[0], 1u);
    EXPECT_FLOAT_EQ(transforms[0](0, TranslationColumn), OldA);
    ASSERT_TRUE(history.Cancel(frame.Ticket));
    current[0].Transform(0, TranslationColumn) = NewC;
    ASSERT_TRUE(history.Prepare(View(), current, transforms, valid, &frame));
    EXPECT_TRUE(frame.HistoryValid);
    EXPECT_FLOAT_EQ(transforms[0](0, TranslationColumn), OldA);
    ASSERT_TRUE(history.Commit(frame.Ticket));
    auto cut = View();
    ++cut.CameraEpoch;
    ASSERT_TRUE(history.Prepare(cut, current, transforms, valid, &frame));
    EXPECT_FALSE(frame.HistoryValid);
    EXPECT_EQ(valid[0], 0u);
    EXPECT_FLOAT_EQ(transforms[0](0, TranslationColumn), NewC);
    ASSERT_TRUE(history.Commit(frame.Ticket));
    history.Invalidate();
    ASSERT_TRUE(history.Prepare(cut, current, transforms, valid, &frame));
    EXPECT_FALSE(frame.HistoryValid);
    EXPECT_EQ(valid[0], 0u);
}
