#include <ZEngine/Applications/ZUIOverlayMailbox.h>
#include <gtest/gtest.h>
#include <atomic>
#include <thread>

using ZEngine::Applications::OverlayPayloadPtr;
using ZEngine::Applications::ZUIOverlayMailbox;

TEST(ZUIOverlayMailboxTest, WindowsHaveIndependentPacingAndPayloads)
{
    ZUIOverlayMailbox first      = {};
    ZUIOverlayMailbox second     = {};
    OverlayPayloadPtr written    = nullptr;
    uint32_t          write_slot = 0;
    ASSERT_TRUE(first.BeginWrite(written, write_slot));
    written->ZUIOverlay.VtxCount = 17;
    ASSERT_TRUE(first.Publish(write_slot));
    OverlayPayloadPtr retained      = nullptr;
    uint32_t          retained_slot = 0;
    ASSERT_TRUE(first.BeginRead(retained, retained_slot));
    ASSERT_EQ(retained->ZUIOverlay.VtxCount, 17u);
    EXPECT_FALSE(first.Reset());
    ASSERT_TRUE(second.BeginWrite(written, write_slot));
    written->ZUIOverlay.VtxCount = 23;
    ASSERT_TRUE(second.Publish(write_slot));
    OverlayPayloadPtr other      = nullptr;
    uint32_t          other_slot = 0;
    ASSERT_TRUE(second.BeginRead(other, other_slot));
    EXPECT_EQ(other->ZUIOverlay.VtxCount, 23u);
    EXPECT_EQ(retained->ZUIOverlay.VtxCount, 17u);
    EXPECT_EQ(retained->Sequence, 1u);
    EXPECT_EQ(other->Sequence, 1u);
    EXPECT_TRUE(first.EndRead(retained_slot));
    EXPECT_TRUE(second.EndRead(other_slot));
    EXPECT_TRUE(first.Reset());
    EXPECT_TRUE(second.Reset());
}

TEST(ZUIOverlayMailboxTest, FullMailboxBackpressuresWithoutLosingTheBuildToken)
{
    ZUIOverlayMailbox mailbox                                = {};
    uint32_t          retained[ZUIOverlayMailbox::SlotCount] = {};
    for (uint32_t index = 0; index < ZUIOverlayMailbox::SlotCount; ++index)
    {
        OverlayPayloadPtr payload = nullptr;
        uint32_t          slot    = 0;
        ASSERT_TRUE(mailbox.BeginWrite(payload, slot));
        payload->ZUIOverlay.VtxCount = index + 1;
        ASSERT_TRUE(mailbox.Publish(slot));
        ASSERT_TRUE(mailbox.BeginRead(payload, retained[index]));
        mailbox.NotifyFrameComplete();
    }
    OverlayPayloadPtr payload = nullptr;
    uint32_t          slot    = 0;
    EXPECT_FALSE(mailbox.BeginWrite(payload, slot));
    EXPECT_TRUE(mailbox.EndRead(retained[0]));
    ASSERT_TRUE(mailbox.BeginWrite(payload, slot));
    EXPECT_FALSE(mailbox.Reset());
    EXPECT_TRUE(mailbox.CancelWrite(slot));
    EXPECT_FALSE(mailbox.CancelWrite(slot));
    for (uint32_t index = 1; index < ZUIOverlayMailbox::SlotCount; ++index)
    {
        EXPECT_TRUE(mailbox.EndRead(retained[index]));
    }
    EXPECT_TRUE(mailbox.Reset());
}

TEST(ZUIOverlayMailboxTest, ConsumerCoalescesOnlyOlderUnreadFrames)
{
    ZUIOverlayMailbox mailbox = {};
    OverlayPayloadPtr payload = nullptr;
    uint32_t          slot    = 0;
    for (uint32_t index = 0; index < ZUIOverlayMailbox::SlotCount; ++index)
    {
        ASSERT_TRUE(mailbox.BeginWrite(payload, slot));
        payload->ZUIOverlay.VtxCount = index + 1;
        ASSERT_TRUE(mailbox.Publish(slot));
        mailbox.NotifyFrameComplete();
    }
    ASSERT_TRUE(mailbox.BeginRead(payload, slot));
    EXPECT_EQ(payload->Sequence, 3u);
    EXPECT_EQ(payload->ZUIOverlay.VtxCount, 3u);
    OverlayPayloadPtr next      = nullptr;
    uint32_t          next_slot = 0;
    EXPECT_FALSE(mailbox.BeginRead(next, next_slot));
    ASSERT_TRUE(mailbox.BeginWrite(next, next_slot));
    ASSERT_TRUE(mailbox.CancelWrite(next_slot));
    EXPECT_TRUE(mailbox.EndRead(slot));
    EXPECT_TRUE(mailbox.Reset());
}

TEST(ZUIOverlayMailboxTest, ProducerAndConsumerTransferPublishedFramesWithoutReusingRetainedSlots)
{
    ZUIOverlayMailbox mailbox       = {};
    std::atomic<bool> producer_done = false;
    std::atomic<bool> failed        = false;
    std::thread       producer([&]() {
        for (uint32_t value = 1; value <= 10000; ++value)
        {
            OverlayPayloadPtr payload = nullptr;
            uint32_t          slot    = 0;
            while (!mailbox.BeginWrite(payload, slot))
            {
                std::this_thread::yield();
            }
            payload->ZUIOverlay.VtxCount = value;
            if (!mailbox.Publish(slot))
            {
                failed.store(true);
                break;
            }
            // Exercise coalescing while another frame is being selected.
            mailbox.NotifyFrameComplete();
        }
        producer_done.store(true, std::memory_order_release);
    });
    uint64_t          last_sequence = 0;
    for (;;)
    {
        OverlayPayloadPtr payload     = nullptr;
        uint32_t          slot        = 0;
        bool              has_payload = mailbox.BeginRead(payload, slot);
        if (!has_payload && producer_done.load(std::memory_order_acquire))
        {
            // Recheck after observing the producer's final publication.
            has_payload = mailbox.BeginRead(payload, slot);
            if (!has_payload)
            {
                break;
            }
        }
        if (has_payload)
        {
            const uint64_t sequence = payload->Sequence;
            const uint32_t value    = payload->ZUIOverlay.VtxCount;
            std::this_thread::yield();
            const bool unchanged = payload->Sequence == sequence && payload->ZUIOverlay.VtxCount == value;
            const bool released  = mailbox.EndRead(slot);
            if (sequence <= last_sequence || value != sequence || !unchanged || !released)
            {
                failed.store(true);
            }
            last_sequence = sequence;
        }
        else
        {
            std::this_thread::yield();
        }
    }
    producer.join();
    EXPECT_FALSE(failed.load());
    EXPECT_EQ(last_sequence, 10000u);
    EXPECT_TRUE(mailbox.Reset());
}
