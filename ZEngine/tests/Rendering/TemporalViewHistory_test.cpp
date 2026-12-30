#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/TemporalViewHistory.h>
#include <gtest/gtest.h>
#include <limits>

using namespace ZEngine::Rendering;
using namespace ZEngine::Core::Maths;
using ZEngine::Core::Containers::FixedArray;

namespace
{
    constexpr uint32_t TranslationColumn = 3;
    constexpr uint32_t RenderWidth       = 1280;
    constexpr uint32_t RenderHeight      = 720;
    constexpr uint32_t JitterSamples     = 8;

    TemporalViewKey    ViewKey()
    {
        return {.ViewId = 1, .SceneGeneration = 1, .CameraEpoch = 1, .ContentEpoch = 1, .RenderWidth = RenderWidth, .RenderHeight = RenderHeight, .OutputWidth = RenderWidth, .OutputHeight = RenderHeight, .JitterSamples = JitterSamples, .Method = TemporalMethod::Taa};
    }

    void ExpectMatrixEqual(const Mat4f& actual, const Mat4f& expected)
    {
        constexpr uint32_t Dimension = 4;
        for (uint32_t row = 0; row < Dimension; ++row)
        {
            for (uint32_t column = 0; column < Dimension; ++column)
            {
                EXPECT_FLOAT_EQ(actual(row, column), expected(row, column));
            }
        }
    }
} // namespace

TEST(TemporalViewHistoryTest, CameraAndObjectHistoryAdvanceTogetherOnlyOnAcceptedSubmission)
{
    constexpr size_t                             Capacity             = 2;
    constexpr size_t                             ScratchCount         = 4;
    constexpr float                              CameraTranslation    = 2.f;
    constexpr float                              CancelledTranslation = 3.f;
    constexpr float                              AcceptedTranslation  = 4.f;
    const auto                                   mesh                 = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
    FixedArray<TemporalMotionInstance, Capacity> first = {}, second = {};
    FixedArray<uint32_t, ScratchCount>           scratch  = {};
    FixedArray<TemporalMotionInstance, 1>        current  = {{{.Transform = Identity<Mat4f>(), .Mesh = mesh, .GeometryVersion = 1, .Entity = {1, 1}}}};
    FixedArray<Mat4f, 1>                         previous = {};
    FixedArray<uint32_t, 1>                      valid    = {};
    TemporalViewHistory                          history  = {};
    ASSERT_TRUE(history.Initialize(first, second, scratch));
    const auto        projection  = Identity<Mat4f>();
    auto              first_view  = Identity<Mat4f>();
    TemporalViewFrame first_frame = {};
    ASSERT_TRUE(history.Prepare(ViewKey(), first_view, projection, current, previous, valid, &first_frame));
    EXPECT_FALSE(first_frame.Temporal.HistoryValid);
    ExpectMatrixEqual(first_frame.PreviousViewProjection, first_frame.Projection * first_view);
    ASSERT_TRUE(history.Commit(first_frame.Temporal.Ticket));

    auto second_view                           = first_view;
    second_view(0, TranslationColumn)          = CameraTranslation;
    current[0].Transform(0, TranslationColumn) = CancelledTranslation;
    TemporalViewFrame cancelled                = {};
    ASSERT_TRUE(history.Prepare(ViewKey(), second_view, projection, current, previous, valid, &cancelled));
    EXPECT_TRUE(cancelled.Temporal.HistoryValid);
    EXPECT_EQ(valid[0], 1u);
    EXPECT_FLOAT_EQ(previous[0](0, TranslationColumn), 0.f);
    ExpectMatrixEqual(cancelled.PreviousViewProjection, first_frame.Projection * first_view);
    ASSERT_TRUE(history.Cancel(cancelled.Temporal.Ticket));

    current[0].Transform(0, TranslationColumn) = AcceptedTranslation;
    TemporalViewFrame accepted                 = {};
    ASSERT_TRUE(history.Prepare(ViewKey(), second_view, projection, current, previous, valid, &accepted));
    EXPECT_FLOAT_EQ(accepted.Temporal.Jitter.X, cancelled.Temporal.Jitter.X);
    EXPECT_FLOAT_EQ(accepted.Temporal.Jitter.Y, cancelled.Temporal.Jitter.Y);
    EXPECT_FLOAT_EQ(previous[0](0, TranslationColumn), 0.f);
    ExpectMatrixEqual(accepted.PreviousViewProjection, first_frame.Projection * first_view);
    ASSERT_TRUE(history.Commit(accepted.Temporal.Ticket));

    auto cut = ViewKey();
    ++cut.CameraEpoch;
    TemporalViewFrame reset = {};
    ASSERT_TRUE(history.Prepare(cut, second_view, projection, current, previous, valid, &reset));
    EXPECT_FALSE(reset.Temporal.HistoryValid);
    EXPECT_EQ(valid[0], 0u);
    ExpectMatrixEqual(reset.PreviousViewProjection, reset.Projection * second_view);
    ASSERT_TRUE(history.Cancel(reset.Temporal.Ticket));
}

TEST(TemporalViewHistoryTest, InvalidCameraDoesNotConsumeTheNextFrame)
{
    constexpr size_t                             Capacity       = 1;
    constexpr size_t                             ScratchCount   = 2;
    constexpr uint64_t                           ExistingTicket = 17;
    FixedArray<TemporalMotionInstance, Capacity> first = {}, second = {};
    FixedArray<uint32_t, ScratchCount>           scratch = {};
    TemporalViewHistory                          history = {};
    ASSERT_TRUE(history.Initialize(first, second, scratch));
    auto invalid             = Identity<Mat4f>();
    invalid(0, 0)            = std::numeric_limits<float>::quiet_NaN();
    TemporalViewFrame result = {};
    result.Temporal.Ticket   = ExistingTicket;
    EXPECT_FALSE(history.Prepare(ViewKey(), invalid, Identity<Mat4f>(), {}, {}, {}, &result));
    EXPECT_EQ(result.Temporal.Ticket, ExistingTicket);
    ASSERT_TRUE(history.Prepare(ViewKey(), Identity<Mat4f>(), Identity<Mat4f>(), {}, {}, {}, &result));
    EXPECT_FALSE(result.Temporal.HistoryValid);
    EXPECT_TRUE(history.Cancel(result.Temporal.Ticket));
}
