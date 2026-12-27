#include <ZEngine/Gameplay/LuaFixedBehavior.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <gtest/gtest.h>
#include <limits>
#include <string_view>

using ZEngine::Gameplay::LuaActorInput;
using ZEngine::Gameplay::LuaBehaviorHeap;
using ZEngine::Gameplay::LuaBehaviorLimits;
using ZEngine::Gameplay::LuaFixedBehavior;

struct LuaTestLog
{
    char   Last[128] = {};
    size_t Count     = 0;
};

static bool CaptureLuaLog(void* opaque, uint32_t, const char* text, size_t size) noexcept
{
    auto& capture = *static_cast<LuaTestLog*>(opaque);
    if (size >= sizeof(capture.Last) || ZEngine::Helpers::secure_memcpy(capture.Last, sizeof(capture.Last), text, size) != ZEngine::Helpers::MEMORY_OP_SUCCESS)
    {
        return false;
    }
    capture.Last[size] = '\0';
    ++capture.Count;
    return true;
}

TEST(GameplayLuaFixture, RejectsLegacyAndInvalidActorDescriptors)
{
    for (const auto source : {
         "return function() end",
         "return {function() end}",
         "return {on_update = 1}",
         "return {on_updte = function() end}",
         "return 7",
         })
    {
        LuaFixedBehavior script{};
        ASSERT_TRUE(script.Prepare(source));
        EXPECT_FALSE(script.Start()) << source;
    }
    LuaFixedBehavior empty{};
    ASSERT_TRUE(empty.Prepare("return {}"));
    EXPECT_TRUE(empty.Start());
}

TEST(GameplayLuaFixture, ActorLifecycleSharesStateAndStopsOnce)
{
    LuaTestLog       log = {};
    LuaFixedBehavior script{};
    script.SetLogSink(CaptureLuaLog, &log);
    ASSERT_TRUE(script.Prepare(R"lua(return {
        on_create = function(self) self.state.value = 1; log.info("create") end,
        on_update = function(self, dt)
            if self.state.value ~= 1 then local invalid = nil + 1 end
            self.state.value = self.state.value + 1
            log.info("frame")
        end,
        on_fixed_update = function(self, dt)
            if self.state.value ~= 2 then local invalid = nil + 1 end
            log.info("fixed")
        end,
        on_destroy = function(self) log.info("destroy") end,
    })lua"));
    ASSERT_TRUE(script.Start());
    EXPECT_EQ(log.Count, 0u);
    ASSERT_TRUE(script.EvaluateActorFrame(0.1f, 0, {}));
    EXPECT_EQ(log.Count, 2u);
    EXPECT_STREQ(log.Last, "frame");
    ASSERT_TRUE(script.FixedUpdate(0.02f, 0, {}));
    EXPECT_STREQ(log.Last, "fixed");
    ASSERT_TRUE(script.StopActor(0, {}));
    EXPECT_STREQ(log.Last, "destroy");
    const auto count = log.Count;
    ASSERT_TRUE(script.StopActor(0, {}));
    EXPECT_EQ(log.Count, count);
}

TEST(GameplayLuaFixture, SeparateInstancesKeepIndependentState)
{
    static constexpr std::string_view source    = R"lua(return {
        on_create = function(self) self.state.count = 0 end,
        on_fixed_update = function(self, dt)
            self.state.count = self.state.count + 1
            if self.state.count > 2 then local invalid = nil + 1 end
        end,
    })lua";
    const std::string_view sources[] = {source, source};
    LuaFixedBehavior script{};
    ASSERT_TRUE(script.PrepareAll(sources));
    ASSERT_TRUE(script.Start());
    ASSERT_TRUE(script.FixedUpdate(0.1f, 0, {}));
    ASSERT_TRUE(script.FixedUpdate(0.1f, 0, {}));
    ASSERT_TRUE(script.FixedUpdate(0.1f, 1, {}));
    ASSERT_TRUE(script.FixedUpdate(0.1f, 1, {}));
}

TEST(GameplayLuaFixture, SharedHeapKeepsLiveVmUsableAfterCandidateFailure)
{
    LuaBehaviorHeap heap = {};
    ASSERT_TRUE(heap.Initialize(LuaBehaviorLimits{}.HeapBytes));
    LuaFixedBehavior live{{}, &heap};
    ASSERT_TRUE(live.Prepare("return {on_fixed_update = function(self) end}"));
    ASSERT_TRUE(live.Start());
    ASSERT_TRUE(live.FixedUpdate(0.f, 0, {}));
    const auto before = live.MemoryUsage().SlabAllocatedBytes;
    {
        LuaFixedBehavior candidate{{}, &heap};
        EXPECT_FALSE(candidate.Prepare("not valid lua !!!"));
    }
    EXPECT_EQ(live.MemoryUsage().SlabAllocatedBytes, before);
    EXPECT_TRUE(live.FixedUpdate(0.f, 0, {}));
}

TEST(GameplayLuaFixture, BoundsInitializationAndCallbacks)
{
    LuaFixedBehavior initialization{
        {64 * 1024, 1000}
    };
    ASSERT_TRUE(initialization.Prepare("while true do end"));
    EXPECT_FALSE(initialization.Start());

    LuaFixedBehavior update{
        {64 * 1024, 1000}
    };
    ASSERT_TRUE(update.Prepare("return {on_fixed_update = function(self) while true do end end}"));
    ASSERT_TRUE(update.Start());
    EXPECT_FALSE(update.FixedUpdate(0.1f, 0, {}));
    EXPECT_FALSE(update.FixedUpdate(0.1f, 0, {}));
}

TEST(GameplayLuaFixture, BoundsHeapAndOmitsStandardLibraries)
{
    LuaFixedBehavior invalid{
        {(std::numeric_limits<size_t>::max)(), 1000}
    };
    EXPECT_FALSE(invalid.Prepare("return {}"));
    LuaFixedBehavior script{
        {32 * 1024, 1000000}
    };
    ASSERT_TRUE(script.Prepare(R"lua(return {
        on_fixed_update = function(self)
            if os ~= nil or io ~= nil or package ~= nil then while true do end end
            local text = "x"
            while true do text = text .. text end
        end,
    })lua"));
    ASSERT_TRUE(script.Start());
    EXPECT_FALSE(script.FixedUpdate(0.1f, 0, {}));
}

TEST(GameplayLuaFixture, ReusesBoundedHeapAcrossUpdates)
{
    LuaFixedBehavior script{
        {64 * 1024, 100000}
    };
    ASSERT_TRUE(script.Prepare("return {on_fixed_update = function(self) self.state.count = (self.state.count or 0) + 1 end}"));
    ASSERT_TRUE(script.Start());
    for (size_t i = 0; i < 1000; ++i)
    {
        ASSERT_TRUE(script.FixedUpdate(0.1f, 0, {}));
    }
    EXPECT_LE(script.MemoryUsage().LiveLuaBytes, 64u * 1024u);
}
