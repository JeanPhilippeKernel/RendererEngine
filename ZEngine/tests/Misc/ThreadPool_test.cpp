#include <ZEngine/Helpers/ThreadPool.h>
#include <gtest/gtest.h>

using namespace ZEngine::Helpers;

namespace
{
    void SetExecuted(void* context)
    {
        static_cast<std::atomic<bool>*>(context)->store(true, std::memory_order_release);
    }

    void Increment(void* context)
    {
        static_cast<std::atomic<int>*>(context)->fetch_add(1, std::memory_order_relaxed);
    }

    void SlowIncrement(void* context)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        Increment(context);
    }

    struct BlockingTaskContext
    {
        std::atomic<bool> Started = false;
        std::atomic<bool> Release = false;
    };

    void BlockWorker(void* context)
    {
        auto* blocking = static_cast<BlockingTaskContext*>(context);
        blocking->Started.store(true, std::memory_order_release);
        while (!blocking->Release.load(std::memory_order_acquire))
            std::this_thread::yield();
    }

    struct ReleaseBlockedWorker
    {
        BlockingTaskContext* Context = nullptr;

        ~ReleaseBlockedWorker()
        {
            if (Context)
                Context->Release.store(true, std::memory_order_release);
        }
    };
} // namespace

class ThreadPoolTest : public ::testing::Test
{
protected:
    void SetUp() override {}

    void TearDown() override {}
};

TEST_F(ThreadPoolTest, Submit)
{
    std::atomic<bool> executed = false;
    ThreadPoolHelper::Submit(&executed, &SetExecuted);

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_TRUE(executed);
}

TEST_F(ThreadPoolTest, TaskExecution)
{
    std::atomic<int> counter = 0;
    for (int i = 0; i < 5; ++i)
    {
        ThreadPoolHelper::Submit(&counter, &Increment);
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    EXPECT_EQ(counter, 5);
}

TEST_F(ThreadPoolTest, MultipleTasksExecution)
{
    std::atomic<int> counter       = 0;
    const int        numberOfTasks = 10;

    for (int i = 0; i < numberOfTasks; ++i)
    {
        ThreadPoolHelper::Submit(&counter, &SlowIncrement);
    }

    std::this_thread::sleep_for(std::chrono::seconds(2));

    EXPECT_EQ(counter, numberOfTasks);
}

TEST_F(ThreadPoolTest, ConcurrentSubmitters)
{
    static constexpr int producer_count      = 4;
    static constexpr int tasks_per_producer  = 128;
    static constexpr int expected_task_count = producer_count * tasks_per_producer;

    std::atomic<int>     counter             = 0;
    std::atomic<int>     accepted            = 0;
    // Exercise bounded admission even on machines with many cores. Contexts
    // outlive pool shutdown, including when submission or completion times out.
    ThreadPool           pool(1);
    const auto           submission_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::thread          producers[producer_count];
    for (std::thread& producer : producers)
    {
        producer = std::thread([&] {
            for (int i = 0; i < tasks_per_producer; ++i)
            {
                // A full queue rejects without running inline. Retry explicitly
                // instead of silently dropping work on low-core CI runners.
                while (!pool.Submit(&counter, &Increment))
                {
                    if (std::chrono::steady_clock::now() >= submission_deadline)
                        return;
                    std::this_thread::yield();
                }
                accepted.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (std::thread& producer : producers)
        producer.join();

    EXPECT_EQ(accepted.load(std::memory_order_relaxed), expected_task_count);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (counter.load(std::memory_order_acquire) != accepted.load(std::memory_order_relaxed) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();

    EXPECT_EQ(counter.load(std::memory_order_acquire), expected_task_count);
}

TEST_F(ThreadPoolTest, ShutdownDrainsAcceptedTasksAndRejectsNewSubmissions)
{
    BlockingTaskContext  blocking  = {};
    std::atomic<int>     completed = 0;
    ThreadPool           pool(1);
    ReleaseBlockedWorker release = {&blocking};
    ASSERT_TRUE(pool.SubmitToWorker(0, &blocking, &BlockWorker));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!blocking.Started.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::yield();
    }
    ASSERT_TRUE(blocking.Started.load(std::memory_order_acquire));
    for (int i = 0; i < 16; ++i)
    {
        ASSERT_TRUE(pool.SubmitToWorker(0, &completed, &Increment));
    }
    std::thread shutdown([&] { pool.Shutdown(); });
    blocking.Release.store(true, std::memory_order_release);
    shutdown.join();
    EXPECT_EQ(completed.load(std::memory_order_acquire), 16);
    EXPECT_FALSE(pool.Submit(&completed, &Increment));
    EXPECT_FALSE(pool.SubmitToWorker(0, &completed, &Increment));
}

TEST_F(ThreadPoolTest, ConcurrentShutdownCompletesEveryAcceptedSubmission)
{
    for (int round = 0; round < 32; ++round)
    {
        std::atomic<int>  accepted = 0, completed = 0;
        std::atomic<bool> stop = false;
        ThreadPool        pool(1);
        std::thread       producer([&] {
            while (!stop.load(std::memory_order_acquire))
            {
                const bool admitted = round % 2 ? pool.SubmitToWorker(0, &completed, &Increment) : pool.Submit(&completed, &Increment);
                if (admitted)
                {
                    accepted.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
        const auto        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (accepted.load(std::memory_order_relaxed) < 10 && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }
        pool.Shutdown();
        stop.store(true, std::memory_order_release);
        producer.join();
        EXPECT_GE(accepted.load(std::memory_order_relaxed), 10);
        EXPECT_EQ(completed.load(std::memory_order_acquire), accepted.load(std::memory_order_relaxed));
    }
}

TEST_F(ThreadPoolTest, SubmitToWorker)
{
    ASSERT_NE(ThreadPoolHelper::Pool, nullptr);
    ASSERT_GT(ThreadPoolHelper::Pool->WorkerCount, 0u);

    std::atomic<int> counter = 0;
    EXPECT_FALSE(ThreadPoolHelper::SubmitToWorker(static_cast<uint32_t>(ThreadPoolHelper::Pool->WorkerCount), &counter, &Increment));
    EXPECT_TRUE(ThreadPoolHelper::SubmitToWorker(0, &counter, &Increment));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (counter.load(std::memory_order_acquire) != 1 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();

    EXPECT_EQ(counter.load(std::memory_order_acquire), 1);
}

TEST_F(ThreadPoolTest, SubmitVariantsRejectAFilledQueueWithoutRunningInline)
{
    BlockingTaskContext  blocking = {};
    std::atomic<int>     counter  = 0;
    // Contexts outlive pool shutdown. Release before waiting for the worker,
    // including when a fatal assertion exits the test early.
    ThreadPool           pool(1);
    ReleaseBlockedWorker release = {&blocking};
    ASSERT_TRUE(pool.SubmitToWorker(0, &blocking, &BlockWorker));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!blocking.Started.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    ASSERT_TRUE(blocking.Started.load(std::memory_order_acquire));

    for (uint32_t i = 0; i < ThreadPool::MAX_TASKS_PER_WORKER; ++i)
        ASSERT_TRUE(pool.SubmitToWorker(0, &counter, &Increment));
    EXPECT_FALSE(pool.SubmitToWorker(0, &counter, &Increment));
    EXPECT_FALSE(pool.Submit(&counter, &Increment));
    EXPECT_EQ(counter.load(std::memory_order_acquire), 0);

    blocking.Release.store(true, std::memory_order_release);
}

TEST_F(ThreadPoolTest, SubmitUsesAnotherWorkerWhenTheFirstQueueIsSaturated)
{
    struct Probe
    {
        std::thread::id   Thread{};
        std::atomic<bool> Done = false;
    } probe{};
    BlockingTaskContext          blocking = {};
    std::atomic<int>             counter  = 0;
    ZEngine::Helpers::ThreadPool pool(3);
    ReleaseBlockedWorker         release = {&blocking};
    ASSERT_EQ(pool.WorkerCount, 2u);
    ASSERT_TRUE(pool.SubmitToWorker(0, &blocking, &BlockWorker));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!blocking.Started.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    ASSERT_TRUE(blocking.Started.load(std::memory_order_acquire));
    for (uint32_t i = 0; i < ZEngine::Helpers::ThreadPool::MAX_TASKS_PER_WORKER; ++i)
        ASSERT_TRUE(pool.SubmitToWorker(0, &counter, &Increment));

    ASSERT_TRUE(pool.Submit(
        &probe, +[](void* context) {
            auto& output  = *static_cast<Probe*>(context);
            output.Thread = std::this_thread::get_id();
            output.Done.store(true, std::memory_order_release);
        }));
    const auto completion_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!probe.Done.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < completion_deadline)
        std::this_thread::yield();
    ASSERT_TRUE(probe.Done.load(std::memory_order_acquire));
    EXPECT_NE(probe.Thread, std::this_thread::get_id());
    EXPECT_EQ(counter.load(std::memory_order_acquire), 0);
    EXPECT_FALSE(blocking.Release.load(std::memory_order_acquire));
}
