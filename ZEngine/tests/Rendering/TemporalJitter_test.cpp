#include <ZEngine/Rendering/TemporalJitter.h>
#include <gtest/gtest.h>
#include <limits>

using namespace ZEngine::Rendering;
using namespace ZEngine::Core::Maths;

TEST(TemporalJitterTest, SequenceIsBoundedDeterministicAndRestartsOnlyAtItsPeriod)
{
    constexpr uint32_t SampleCount   = 8;
    constexpr float    InitialOffset = 0.25f;
    TemporalJitter     first         = {};
    ASSERT_TRUE(TemporalJitterSample(0, SampleCount, &first));
    EXPECT_FLOAT_EQ(first.X, 0.f);
    EXPECT_NEAR(first.Y, -1.f / 6.f, 1.e-6f);
    for (uint64_t index = 0; index < SampleCount; ++index)
    {
        TemporalJitter sample = {}, repeated = {};
        ASSERT_TRUE(TemporalJitterSample(index, SampleCount, &sample));
        ASSERT_TRUE(TemporalJitterSample(index + SampleCount, SampleCount, &repeated));
        EXPECT_GE(sample.X, -0.5f);
        EXPECT_LT(sample.X, 0.5f);
        EXPECT_GE(sample.Y, -0.5f);
        EXPECT_LT(sample.Y, 0.5f);
        EXPECT_FLOAT_EQ(sample.X, repeated.X);
        EXPECT_FLOAT_EQ(sample.Y, repeated.Y);
    }
    TemporalJitter unchanged = {InitialOffset, InitialOffset};
    EXPECT_FALSE(TemporalJitterSample(0, 0, &unchanged));
    EXPECT_FLOAT_EQ(unchanged.X, InitialOffset);
    EXPECT_FLOAT_EQ(unchanged.Y, InitialOffset);
}

TEST(TemporalJitterTest, ProjectionShiftsByPixelsWithoutChangingDepthOrHomogeneousW)
{
    constexpr uint32_t       Width              = 1280;
    constexpr uint32_t       Height             = 720;
    constexpr TemporalJitter Sample             = {0.25f, -0.375f};
    constexpr uint32_t       HomogeneousRow     = 3;
    constexpr uint32_t       DepthColumn        = 2;
    constexpr float          PointY             = 2.f;
    constexpr float          PointZ             = -4.f;
    const Vec4f              Point              = {1.f, PointY, PointZ, 1.f};
    auto                     perspective        = Identity<Mat4f>();
    perspective(HomogeneousRow, DepthColumn)    = -1.f;
    perspective(HomogeneousRow, HomogeneousRow) = 0.f;
    for (const auto& projection : {Identity<Mat4f>(), perspective})
    {
        Mat4f shifted = {};
        ASSERT_TRUE(ApplyTemporalJitter(projection, Width, Height, Sample, &shifted));
        const auto original = projection * Point;
        const auto result   = shifted * Point;
        ASSERT_NE(original.w, 0.f);
        EXPECT_NEAR(result.x / result.w - original.x / original.w, 2.f * Sample.X / Width, 1.e-6f);
        EXPECT_NEAR(result.y / result.w - original.y / original.w, 2.f * Sample.Y / Height, 1.e-6f);
        EXPECT_FLOAT_EQ(result.z, original.z);
        EXPECT_FLOAT_EQ(result.w, original.w);
    }
}

TEST(TemporalJitterTest, StationaryProjectionMotionMatchesTheDifferenceOfSubmittedJitters)
{
    constexpr uint32_t Width       = 1280;
    constexpr uint32_t Height      = 720;
    constexpr uint32_t Samples     = 8;
    constexpr uint32_t WRow        = 3;
    constexpr uint32_t ZColumn     = 2;
    const Vec4f        point       = {1.f, 2.f, -4.f, 1.f};
    auto               perspective = Identity<Mat4f>();
    perspective(WRow, ZColumn)     = -1.f;
    perspective(WRow, WRow)        = 0.f;
    for (const auto& projection : {Identity<Mat4f>(), perspective})
    {
        for (uint32_t index = 0; index < Samples; ++index)
        {
            TemporalJitter current = {}, previous = {};
            ASSERT_TRUE(TemporalJitterSample(index, Samples, &current));
            ASSERT_TRUE(TemporalJitterSample((index + Samples - 1) % Samples, Samples, &previous));
            Mat4f current_projection = {}, previous_projection = {};
            ASSERT_TRUE(ApplyTemporalJitter(projection, Width, Height, current, &current_projection));
            ASSERT_TRUE(ApplyTemporalJitter(projection, Width, Height, previous, &previous_projection));
            const auto  current_clip  = current_projection * point;
            const auto  previous_clip = previous_projection * point;
            const float x             = (current_clip.x / current_clip.w - previous_clip.x / previous_clip.w) * 0.5f * Width;
            const float y             = (current_clip.y / current_clip.w - previous_clip.y / previous_clip.w) * 0.5f * Height;
            EXPECT_NEAR(x, current.X - previous.X, 1.e-4f);
            EXPECT_NEAR(y, current.Y - previous.Y, 1.e-4f);
        }
    }
}

TEST(TemporalJitterTest, InvalidInputsPreserveTheDestination)
{
    auto       destination = Identity<Mat4f>();
    const auto projection  = Identity<Mat4f>();
    EXPECT_FALSE(ApplyTemporalJitter(projection, 0, 1, {}, &destination));
    EXPECT_FALSE(ApplyTemporalJitter(projection, 1, 1, {std::numeric_limits<float>::quiet_NaN(), 0.f}, &destination));
    EXPECT_FLOAT_EQ(destination(0, 0), 1.f);
    EXPECT_FLOAT_EQ(destination(0, 3), 0.f);
}
