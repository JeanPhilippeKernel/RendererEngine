#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Helpers/HandleManager.h>
#include <gtest/gtest.h>
#include <thread>

using Handle = ZEngine::Helpers::Handle<int*>;

class HandleManagerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        manager.Initialize(ZKilo(10), {});
        auto arena = &(manager.MainArena);
        handle_manager.Initialize(arena, 10);
    }

    void TearDown() override
    {
        manager.Shutdown();
    }

    MemoryManager                         manager{};
    ZEngine::Helpers::HandleManager<int*> handle_manager;
};

TEST(HandleIdentityTest, EqualityUsesBothSlotAndGenerationRatherThanValidity)
{
    const Handle first      = {.Index = 3, .Generation = 1};
    const Handle copy       = first;
    const Handle other_slot = {.Index = 4, .Generation = 1};
    const Handle recycled   = {.Index = 3, .Generation = 2};
    const Handle invalid    = {};
    EXPECT_TRUE(first == copy);
    EXPECT_FALSE(first != copy);
    EXPECT_FALSE(first == other_slot);
    EXPECT_TRUE(first != other_slot);
    EXPECT_FALSE(first == recycled);
    EXPECT_TRUE(first != recycled);
    EXPECT_FALSE(first == invalid);
    EXPECT_TRUE(invalid == Handle{});
}

TEST_F(HandleManagerTest, CreateHandle)
{
    auto handle = handle_manager.Create();
    EXPECT_TRUE(handle.Valid());
    EXPECT_GE(handle.Index, 0);
    EXPECT_LT(handle.Index, handle_manager.Size());
}

TEST_F(HandleManagerTest, AddValue)
{
    int  value  = 42;
    auto handle = handle_manager.Add(&value);

    EXPECT_TRUE(handle.Valid());
    EXPECT_EQ(*handle_manager[handle], 42);
}

TEST_F(HandleManagerTest, UpdateValue)
{
    int  value1 = 42;
    int  value2 = 84;

    auto handle = handle_manager.Add(&value1);
    EXPECT_EQ(*handle_manager[handle], 42);

    handle_manager.Update(handle, &value2);
    EXPECT_EQ(*handle_manager[handle], 84);
}

TEST_F(HandleManagerTest, MultipleUpdates)
{
    int  value1 = 10;
    int  value2 = 20;
    int  value3 = 30;

    auto handle = handle_manager.Add(&value1);
    EXPECT_EQ(*handle_manager[handle], 10);

    handle_manager.Update(handle, &value2);
    EXPECT_EQ(*handle_manager[handle], 20);

    handle_manager.Update(handle, &value3);
    EXPECT_EQ(*handle_manager[handle], 30);
}

TEST_F(HandleManagerTest, RemoveHandle)
{
    int  value  = 42;
    auto handle = handle_manager.Add(&value);
    EXPECT_TRUE(handle.Valid());

    handle_manager.Remove(handle);
    EXPECT_FALSE(handle.Valid());
}

TEST_F(HandleManagerTest, FullCapacity)
{
    std::vector<ZEngine::Helpers::Handle<int*>> handles;
    std::vector<int>                            values(handle_manager.Capacity());

    for (size_t i = 0; i < handle_manager.Capacity(); ++i)
    {
        values[i]   = static_cast<int>(i);
        auto handle = handle_manager.Add(&values[i]);
        EXPECT_TRUE(handle.Valid());
        handles.push_back(handle);
    }

    int  extraValue    = 999;
    auto invalidHandle = handle_manager.Add(&extraValue);
    EXPECT_FALSE(invalidHandle.Valid());
}

TEST_F(HandleManagerTest, ReuseSlot)
{
    constexpr int FirstValue  = 42;
    constexpr int SecondValue = 84;
    int           value1      = FirstValue;
    int           value2      = SecondValue;

    auto          handle1     = handle_manager.Add(&value1);
    const auto    firstIndex  = handle1.Index;
    handle_manager.Remove(handle1);

    auto handle2 = handle_manager.Add(&value2);
    EXPECT_EQ(handle2.Index, firstIndex);
    EXPECT_TRUE(handle2.Valid());
    EXPECT_EQ(*handle_manager[handle2], SecondValue);
}

TEST_F(HandleManagerTest, ReusesMultipleSlotsAndRejectsStaleHandles)
{
    auto       first        = handle_manager.Create();
    auto       second       = handle_manager.Create();
    const auto stale_first  = first;
    const auto stale_second = second;

    handle_manager.Remove(first);
    handle_manager.Remove(second);
    const auto reused_second = handle_manager.Create();
    const auto reused_first  = handle_manager.Create();

    EXPECT_EQ(reused_second.Index, stale_second.Index);
    EXPECT_EQ(reused_first.Index, stale_first.Index);
    EXPECT_FALSE(handle_manager.IsLive(stale_first));
    EXPECT_FALSE(handle_manager.IsLive(stale_second));
    EXPECT_TRUE(handle_manager.IsLive(reused_first));
    EXPECT_TRUE(handle_manager.IsLive(reused_second));
}

TEST_F(HandleManagerTest, ReusesSlotsConcurrently)
{
    constexpr size_t  ThreadCount = 4;
    constexpr size_t  Iterations  = 10000;
    std::atomic<bool> collision   = false;
    std::atomic<int>  owners[10]  = {};
    std::thread       workers[ThreadCount];

    for (auto& worker : workers)
    {
        worker = std::thread([&]() {
            for (size_t i = 0; i < Iterations; ++i)
            {
                auto handle = handle_manager.Create();
                if (!handle || handle.Index >= handle_manager.Capacity())
                {
                    collision.store(true);
                    continue;
                }
                if (owners[handle.Index].fetch_add(1) != 0)
                {
                    collision.store(true);
                }
                owners[handle.Index].fetch_sub(1);
                handle_manager.Remove(handle);
            }
        });
    }
    for (auto& worker : workers)
    {
        worker.join();
    }
    EXPECT_FALSE(collision.load());
    EXPECT_EQ(handle_manager.Size(), 0);
}

TEST_F(HandleManagerTest, ConcurrentAccess)
{
    MemoryManager concurrent_manager{};
    concurrent_manager.Initialize(ZKilo(64), {});
    ZEngine::Helpers::HandleManager<int*> h_manager;
    h_manager.Initialize(&(concurrent_manager.MainArena), 40);
    const int                numThreads             = 4;
    const int                numOperationsPerThread = 10;
    std::vector<std::thread> threads;
    std::mutex               printMutex;

    for (int i = 0; i < numThreads; ++i)
    {
        threads.emplace_back([this, i, numOperationsPerThread, &printMutex, &h_manager]() {
            std::vector<ZEngine::Helpers::Handle<int*>> handles;
            for (int j = 0; j < numOperationsPerThread; ++j)
            {
                int* value  = new int(i * numOperationsPerThread + j);
                auto handle = h_manager.Add(value);

                EXPECT_EQ(*h_manager[handle], i * numOperationsPerThread + j);
                handles.push_back(handle);
            }

            for (auto& handle : handles)
            {
                h_manager.Remove(handle);
                EXPECT_FALSE(handle.Valid());
            }
        });
    }

    for (auto& thread : threads)
    {
        thread.join();
    }
    concurrent_manager.Shutdown();
}
