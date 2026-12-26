#include <ZEngine/Rendering/TemporalHistory.h>
#include <gtest/gtest.h>

using namespace ZEngine::Rendering;

namespace
{
    enum class Discontinuity : uint32_t
    {
        View,
        Scene,
        Camera,
        Content,
        RenderExtent,
        OutputExtent,
        Method,
        SampleCount,
        Count
    };

    TemporalViewKey Key()
    {
        constexpr uint32_t Width   = 1280;
        constexpr uint32_t Height  = 720;
        constexpr uint32_t Samples = 8;
        return {.ViewId = 1, .SceneGeneration = 1, .CameraEpoch = 1, .ContentEpoch = 1, .RenderWidth = Width, .RenderHeight = Height, .OutputWidth = Width, .OutputHeight = Height, .JitterSamples = Samples, .Method = TemporalMethod::Taa};
    }
} // namespace

TEST(TemporalHistoryTest, OnlyAcceptedSubmissionsAdvanceTheSequence)
{
    TemporalHistory history = {};
    TemporalFrame   first   = {};
    ASSERT_TRUE(history.Prepare(Key(), &first));
    EXPECT_FALSE(first.HistoryValid);
    TemporalFrame rejected = {};
    EXPECT_FALSE(history.Prepare(Key(), &rejected));
    EXPECT_FALSE(history.Commit(first.Ticket + 1));
    ASSERT_TRUE(history.Cancel(first.Ticket));
    ASSERT_TRUE(history.Prepare(Key(), &first));
    EXPECT_FALSE(first.HistoryValid);
    ASSERT_TRUE(history.Commit(first.Ticket));

    TemporalFrame next = {};
    ASSERT_TRUE(history.Prepare(Key(), &next));
    EXPECT_TRUE(next.HistoryValid);
    EXPECT_FLOAT_EQ(next.PreviousJitter.X, first.Jitter.X);
    EXPECT_FLOAT_EQ(next.PreviousJitter.Y, first.Jitter.Y);
    EXPECT_NE(next.Jitter.X, first.Jitter.X);
    ASSERT_TRUE(history.Cancel(next.Ticket));
    TemporalFrame retry = {};
    ASSERT_TRUE(history.Prepare(Key(), &retry));
    EXPECT_TRUE(retry.HistoryValid);
    EXPECT_FLOAT_EQ(retry.Jitter.X, next.Jitter.X);
    EXPECT_FLOAT_EQ(retry.Jitter.Y, next.Jitter.Y);
    EXPECT_FALSE(history.Commit(next.Ticket));
    EXPECT_TRUE(history.Commit(retry.Ticket));
}

TEST(TemporalHistoryTest, DiscontinuitiesRejectHistoryWithoutPoisoningCancelledFrames)
{
    TemporalHistory history = {};
    TemporalFrame   frame   = {};
    auto            key     = Key();
    ASSERT_TRUE(history.Prepare(key, &frame));
    ASSERT_TRUE(history.Commit(frame.Ticket));

    auto changed = key;
    ++changed.CameraEpoch;
    ASSERT_TRUE(history.Prepare(changed, &frame));
    EXPECT_FALSE(frame.HistoryValid);
    ASSERT_TRUE(history.Cancel(frame.Ticket));
    ASSERT_TRUE(history.Prepare(key, &frame));
    EXPECT_TRUE(frame.HistoryValid);
    ASSERT_TRUE(history.Commit(frame.Ticket));

    for (uint32_t field = 0; field < static_cast<uint32_t>(Discontinuity::Count); ++field)
    {
        changed = key;
        switch (static_cast<Discontinuity>(field))
        {
            case Discontinuity::View:
                ++changed.ViewId;
                break;
            case Discontinuity::Scene:
                ++changed.SceneGeneration;
                break;
            case Discontinuity::Camera:
                ++changed.CameraEpoch;
                break;
            case Discontinuity::Content:
                ++changed.ContentEpoch;
                break;
            case Discontinuity::RenderExtent:
                --changed.RenderWidth;
                --changed.OutputWidth;
                break;
            case Discontinuity::OutputExtent:
                ++changed.OutputWidth;
                changed.Method = TemporalMethod::Taau;
                break;
            case Discontinuity::Method:
                changed.Method = TemporalMethod::Taau;
                break;
            case Discontinuity::SampleCount:
                ++changed.JitterSamples;
                break;
            case Discontinuity::Count:
                break;
        }
        ASSERT_TRUE(history.Prepare(changed, &frame));
        EXPECT_FALSE(frame.HistoryValid);
        ASSERT_TRUE(history.Cancel(frame.Ticket));
    }
    ASSERT_TRUE(history.Prepare(key, &frame));
    history.Invalidate();
    EXPECT_FALSE(history.Commit(frame.Ticket));
    ASSERT_TRUE(history.Prepare(key, &frame));
    EXPECT_FALSE(frame.HistoryValid);
}

TEST(TemporalHistoryTest, InvalidKeysAndIndependentViewsCannotShareHistory)
{
    TemporalHistory first = {}, second = {};
    TemporalFrame   frame = {};
    auto            key   = Key();
    key.JitterSamples     = 0;
    EXPECT_FALSE(first.Prepare(key, &frame));
    key = Key();
    ++key.OutputWidth;
    EXPECT_FALSE(first.Prepare(key, &frame));
    key = Key();
    ASSERT_TRUE(first.Prepare(key, &frame));
    ASSERT_TRUE(first.Commit(frame.Ticket));
    ASSERT_TRUE(second.Prepare(key, &frame));
    EXPECT_FALSE(frame.HistoryValid);
}
