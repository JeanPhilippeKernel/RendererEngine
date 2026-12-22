#include <ZEngine/Gameplay/LuaFixedBehavior.h>
#include <ZEngine/Gameplay/LuaKeyboardActions.h>
#include <gtest/gtest.h>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>

using ZEngine::Gameplay::LuaActionValue;
using ZEngine::Gameplay::LuaEntityInput;
using ZEngine::Gameplay::LuaFixedBehavior;
using ZEngine::Gameplay::LuaGoalStatus;
using ZEngine::Gameplay::LuaMovementInput;
using ZEngine::Gameplay::LuaPosition;

TEST(GameplayLuaFixture, SharedHeapKeepsLiveVmUsableAfterCandidateFailure)
{
    ZEngine::Gameplay::LuaBehaviorHeap heap = {};
    ASSERT_TRUE(heap.Initialize(ZEngine::Gameplay::LuaBehaviorLimits{}.HeapBytes));
    LuaFixedBehavior live{{}, &heap};
    ASSERT_TRUE(live.Prepare("local count = 0 return function() count = count + 1 return count end"));
    ASSERT_TRUE(live.Start());
    ASSERT_TRUE(live.Evaluate(0.f));
    const auto before = live.MemoryUsage().SlabAllocatedBytes;
    {
        LuaFixedBehavior candidate{{}, &heap};
        EXPECT_FALSE(candidate.Prepare("not valid lua !!!"));
    }
    EXPECT_EQ(live.MemoryUsage().SlabAllocatedBytes, before);
    const auto result = live.Evaluate(0.f);
    ASSERT_TRUE(result);
    EXPECT_FLOAT_EQ(result->Displacement, 2.f);
}

TEST(GameplayLuaFixture, RejectsInvalidEntityDescriptorsAndResults)
{
    LuaFixedBehavior bad_descriptor{};
    ASSERT_TRUE(bad_descriptor.Prepare("return {function() end, 'not-a-uuid'}"));
    EXPECT_FALSE(bad_descriptor.Start());

    for (const auto source : {
         "return {function() return 1, nil, 2 end}",
         "return {function() return 1e100, 0, 0 end}",
         "return {function() return 0/0, 0, 0 end}",
         "return {function() return nil, nil, nil, true end}",
         "return {function() return nil, nil, nil, 'embedded\\0null' end}",
         "return {function() return nil, nil, nil, '0123456789012345012345678901234501234567890123450123456789012345' end}",
         })
    {
        LuaFixedBehavior script{};
        ASSERT_TRUE(script.Prepare(source));
        ASSERT_TRUE(script.Start());
        EXPECT_FALSE(script.EvaluateEntity(1.f, 0, {}));
        EXPECT_FALSE(script.EvaluateEntity(1.f, 0, {}));
    }
}

TEST(GameplayLuaFixture, EntityCallbacksReceiveCopiedPositionsAndPublishCoordinatesAndText)
{
    LuaFixedBehavior script{};
    ASSERT_TRUE(script.Prepare(R"(
        local previous
        return {function(dt, self, actions, tracked)
            if previous then
                return nil, nil, nil, "still " .. previous.x
            end
            self.x = self.x + actions["horizontal"] * dt
            previous = tracked[1]
            return self.x, previous.y, self.z - 1, "ready"
        end, "6646f5d6-5213-4fd8-9abb-c2015ab01a01"}
    )"));
    ASSERT_TRUE(script.Start());
    ASSERT_TRUE(script.UsesEntityAPI(0));
    EXPECT_EQ(script.TrackedEntityUUIDs(0)[0], uuids::uuid::from_string("6646f5d6-5213-4fd8-9abb-c2015ab01a01").value());
    LuaPosition          tracked{7.f, 8.f, 9.f};
    const LuaActionValue actions[] = {
        {.Name = "horizontal", .Axis = 1.f}
    };
    LuaEntityInput input{
        .Actions = actions, .Tracked = {&tracked, 1},
             .Self = {1.f, 2.f, 3.f}
    };
    const auto first = script.EvaluateEntity(0.5f, 0, input);
    ASSERT_TRUE(first && first->Position);
    EXPECT_EQ(first->Position->X, 1.5f);
    EXPECT_EQ(first->Position->Y, 8.f);
    EXPECT_EQ(first->Position->Z, 2.f);
    EXPECT_STREQ(first->Status.data(), "ready");
    EXPECT_EQ(input.Self.X, 1.f);
    tracked.X         = 99.f;
    const auto second = script.EvaluateEntity(0.5f, 0, input);
    ASSERT_TRUE(second);
    EXPECT_FALSE(second->Position);
    EXPECT_STREQ(second->Status.data(), "still 7.0");
}

TEST(GameplayLuaFixture, AuthoredPickupGameCollectsOnlyOnceAndRestoresAllOnRetry)
{
    std::ifstream player_file(ZENGINE_LUA_COLLECT_PATH);
    std::ifstream pickup_file(ZENGINE_LUA_PICKUP_PATH);
    ASSERT_TRUE(player_file && pickup_file);
    const std::string                         player(std::istreambuf_iterator<char>(player_file), {});
    const std::string                         pickup(std::istreambuf_iterator<char>(pickup_file), {});
    const ZEngine::Gameplay::LuaReferenceName pickup_names[] = {{{"pickup_left"}}, {{"pickup_near"}}, {{"pickup_far"}}};
    const ZEngine::Gameplay::LuaReferenceName player_name[]  = {{{"player"}}};
    const ZEngine::Gameplay::LuaNumberValue   settings[]     = {
        {.Name = {{"pickup_radius"}}, .Value = 0.13f}
    };
    const std::string_view sources[] = {player, pickup, pickup, pickup};
    LuaFixedBehavior       script{};
    ASSERT_TRUE(script.PrepareAll(sources));
    ASSERT_TRUE(script.Start());

    LuaPosition player_position = {};
    LuaPosition markers[]       = {
        {-1.3f, 1.9f, 0.f},
        { 0.8f, 1.9f, 0.f},
        { 1.9f, 1.9f, 0.f}
    };
    const auto tick = [&](float axis, bool retry) -> std::optional<ZEngine::Gameplay::LuaEntityResult> {
        const LuaActionValue actions[] = {
            {.Name = "collect.move", .Axis = axis},
            {.Name = "collect.retry", .JustPressed = retry, .IsButton = true}
        };
        const auto result = script.EvaluateEntity(1.f / 60.f, 0, {.Actions = actions, .Tracked = markers, .Self = player_position, .TrackedNames = pickup_names});
        for (size_t i = 0; i < 3; ++i)
        {
            const auto marker = script.EvaluateEntity(
                1.f / 60.f,
                i + 1,
                {
                .Actions = actions, .Tracked = {&player_position, 1},
                     .Self = markers[i], .TrackedNames = player_name, .Numbers = settings
            });
            if (!marker)
            {
                return std::nullopt;
            }
            markers[i] = marker->Position.value_or(markers[i]);
        }
        if (result && result->Position)
        {
            player_position = *result->Position;
        }
        return result;
    };
    for (size_t i = 0; i < 60; ++i)
    {
        ASSERT_TRUE(tick(1.f, false));
    }
    const auto two = tick(0.f, false);
    ASSERT_TRUE(two);
    EXPECT_STREQ(two->Status.data(), "Pickups 2 / 3 - move A / D");
    EXPECT_GT(markers[0].Y, 0.f);
    EXPECT_LT(markers[1].Y, 0.f);
    EXPECT_LT(markers[2].Y, 0.f);
    for (size_t i = 0; i < 100; ++i)
    {
        ASSERT_TRUE(tick(-1.f, false));
    }
    const auto won = tick(0.f, false);
    ASSERT_TRUE(won);
    EXPECT_FALSE(won->Position);
    EXPECT_STREQ(won->Status.data(), "All pickups collected - Space to retry");
    EXPECT_LT(markers[0].Y, 0.f);
    const auto reset = tick(0.f, true);
    ASSERT_TRUE(reset);
    EXPECT_STREQ(reset->Status.data(), "Pickups 0 / 3 - move A / D");
    EXPECT_EQ(player_position.X, 0.f);
    for (const auto& marker : markers)
    {
        EXPECT_EQ(marker.Y, 1.9f);
    }
}

TEST(GameplayLuaFixture, SamePickupScriptUsesIndependentNumericSettings)
{
    std::ifstream pickup_file(ZENGINE_LUA_PICKUP_PATH);
    ASSERT_TRUE(pickup_file);
    const std::string      pickup(std::istreambuf_iterator<char>(pickup_file), {});
    const std::string_view sources[] = {pickup, pickup};
    LuaFixedBehavior       script{};
    ASSERT_TRUE(script.PrepareAll(sources));
    ASSERT_TRUE(script.Start());
    const LuaPosition player[] = {
        {0.5f, 0.f, 0.f}
    };
    const ZEngine::Gameplay::LuaReferenceName player_name[] = {{{"player"}}};
    ZEngine::Gameplay::LuaNumberValue         radius        = {.Name = {{"pickup_radius"}}, .Value = 0.13f};
    const LuaEntityInput                      input         = {
        .Tracked = player, .TrackedNames = player_name, .Numbers = {&radius, 1}
    };
    const auto small = script.EvaluateEntity(1.f / 60.f, 0, input);
    ASSERT_TRUE(small);
    EXPECT_FALSE(small->Position);
    radius.Value     = 1.f;
    const auto large = script.EvaluateEntity(1.f / 60.f, 1, input);
    ASSERT_TRUE(large && large->Position);
    EXPECT_LT(large->Position->Y, 0.f);
}

static std::optional<float> Displacement(LuaFixedBehavior& script, float dt, size_t instance = 0, LuaMovementInput input = {})
{
    const auto result = script.Evaluate(dt, instance, input);
    return result ? std::optional{result->Displacement} : std::nullopt;
}

TEST(GameplayLuaFixture, ComputesDisplacementFromTimestep)
{
    LuaFixedBehavior script{};
    ASSERT_TRUE(script.Prepare("return function(dt) return dt * 2 end"));
    EXPECT_FALSE(script.Evaluate(0.25f));
    ASSERT_TRUE(script.Start());
    const auto result = script.Evaluate(0.25f);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->Displacement, 0.5f);
    EXPECT_EQ(result->Goal, LuaGoalStatus::Hidden);
    EXPECT_EQ(Displacement(script, 0.125f), 0.25f);
}

TEST(GameplayLuaFixture, SampleMovesInBothDirectionsClampsToTravelAndResets)
{
    std::ifstream source_file(ZENGINE_LUA_SAMPLE_PATH, std::ios::binary);
    ASSERT_TRUE(source_file);
    const std::string      source{std::istreambuf_iterator<char>(source_file), std::istreambuf_iterator<char>()};
    LuaFixedBehavior       script{};
    const std::string_view sources[] = {source, source};
    ASSERT_TRUE(script.PrepareAll(sources));
    ASSERT_TRUE(script.Start());

    EXPECT_EQ(Displacement(script, 0.25f, 0, {.LocalX = 10.f}), 0.f);
    EXPECT_EQ(Displacement(script, 0.25f, 0, {.LocalX = 10.f, .MoveX = 1.f}), 0.75f);
    EXPECT_EQ(Displacement(script, 0.25f, 0, {.LocalX = 11.25f, .MoveX = 1.f}), 0.25f);
    EXPECT_EQ(Displacement(script, 0.25f, 0, {.LocalX = 11.5f, .MoveX = 1.f}), 0.f);
    EXPECT_EQ(Displacement(script, 0.25f, 0, {.LocalX = 10.f, .MoveX = -1.f}), -0.75f);
    EXPECT_EQ(Displacement(script, 0.25f, 0, {.LocalX = 8.5f, .MoveX = -1.f}), 0.f);
    EXPECT_EQ(Displacement(script, 0.25f, 0, {.LocalX = 11.5f, .MoveX = 1.f, .ResetPressed = true}), -1.5f);
    EXPECT_EQ(Displacement(script, 0.25f, 1, {.LocalX = -4.f, .MoveX = 1.f}), 0.75f);
    EXPECT_EQ(Displacement(script, 0.25f, 1, {.LocalX = -3.25f, .ResetPressed = true}), -0.75f);
}

TEST(GameplayLuaFixture, SampleWinsLatchesAndCanWinAgainAfterRetry)
{
    std::ifstream source_file(ZENGINE_LUA_SAMPLE_PATH, std::ios::binary);
    ASSERT_TRUE(source_file);
    const std::string      source{std::istreambuf_iterator<char>(source_file), std::istreambuf_iterator<char>()};
    const std::string_view sources[] = {source, source};
    LuaFixedBehavior       script{};
    ASSERT_TRUE(script.PrepareAll(sources));
    ASSERT_TRUE(script.Start());

    auto expect = [&](size_t instance, LuaMovementInput input, float displacement, LuaGoalStatus status) {
        const auto result = script.Evaluate(0.25f, instance, input);
        ASSERT_TRUE(result);
        EXPECT_FLOAT_EQ(result->Displacement, displacement);
        EXPECT_EQ(result->Goal, status);
    };
    constexpr float GoalX = 11.25f;
    expect(0, {.LocalX = 10.f, .GoalX = GoalX}, 0.f, LuaGoalStatus::InProgress);
    expect(0, {.LocalX = 10.f, .MoveX = 1.f, .GoalX = GoalX}, 0.75f, LuaGoalStatus::InProgress);
    expect(0, {.LocalX = 10.75f, .MoveX = 1.f, .GoalX = GoalX}, 0.5f, LuaGoalStatus::Reached);
    expect(0, {.LocalX = GoalX, .MoveX = -1.f, .GoalX = GoalX}, 0.f, LuaGoalStatus::Reached);
    expect(1, {.LocalX = -4.f, .GoalX = -3.f}, 0.f, LuaGoalStatus::InProgress);
    expect(0, {.LocalX = GoalX, .MoveX = 1.f, .ResetPressed = true, .GoalX = GoalX}, -1.25f, LuaGoalStatus::InProgress);
    expect(0, {.LocalX = 10.f, .MoveX = 1.f, .GoalX = GoalX}, 0.75f, LuaGoalStatus::InProgress);
    expect(0, {.LocalX = 10.75f, .MoveX = 1.f, .GoalX = GoalX}, 0.5f, LuaGoalStatus::Reached);
}

TEST(GameplayLuaFixture, RejectsNonBooleanGoalStatus)
{
    LuaFixedBehavior script{};
    ASSERT_TRUE(script.Prepare("return function() return 0, 'win' end"));
    ASSERT_TRUE(script.Start());
    EXPECT_FALSE(script.Evaluate(0.25f));
}

TEST(GameplayLuaFixture, PassesProjectNamedActionsAsPrivateValueSnapshots)
{
    using ZEngine::Gameplay::LuaActionMap;
    using ZEngine::Gameplay::LuaKey;
    using ZEngine::Gameplay::LuaKeyboardActions;
    using ZEngine::Input::InputButtonState;

    LuaActionMap map{};
    map.Entries[0] = {{"paddle.steer"}, LuaKey::Z, LuaKey::A};
    map.Entries[1] = {{"paddle.serve"}, LuaKey::Space};
    map.Count      = 2;

    LuaFixedBehavior           script{};
    constexpr std::string_view source    = R"(
        return function(dt, x, _, _, goal, actions)
            local dx = actions['paddle.steer']
            local served = actions['paddle.serve']
            actions['paddle.steer'] = 99
            return dx, served
        end
    )";
    constexpr std::string_view sources[] = {source, source};
    ASSERT_TRUE(script.PrepareAll(sources));
    ASSERT_TRUE(script.Start());

    LuaKeyboardActions::Values values{};
    LuaKeyboardActions::Sample(map, [](LuaKey key) { return InputButtonState{.Held = key == LuaKey::A || key == LuaKey::Space, .JustDown = key == LuaKey::Space}; }, values);
    for (size_t instance = 0; instance < 2; ++instance)
    {
        const auto result = script.Evaluate(
            0.25f,
            instance,
            {
            .Actions = {values.data(), map.Count}
        });
        ASSERT_TRUE(result);
        EXPECT_EQ(result->Displacement, -1.f);
        EXPECT_EQ(result->Goal, LuaGoalStatus::Reached);
    }
    LuaKeyboardActions::Sample(map, [](LuaKey) { return InputButtonState{.Held = true}; }, values);
    const auto result = script.Evaluate(
        0.25f,
        0,
        {
        .Actions = {values.data(), map.Count}
    });
    ASSERT_TRUE(result);
    EXPECT_EQ(result->Displacement, 0.f); // Opposing keys cancel; held Space is not another press.
    EXPECT_EQ(result->Goal, LuaGoalStatus::InProgress);
}

TEST(GameplayLuaFixture, RejectsInvalidChunks)
{
    LuaFixedBehavior malformed{};
    EXPECT_FALSE(malformed.Prepare("return function("));
    EXPECT_FALSE(malformed.Start());
    for (const auto* source : {"return missing()", "return 1"})
    {
        LuaFixedBehavior script{};
        ASSERT_TRUE(script.Prepare(source));
        EXPECT_FALSE(script.Start());
        EXPECT_FALSE(script.Evaluate(0.25f));
    }
}

TEST(GameplayLuaFixture, TrapsUpdateErrorAndDisablesTheBehavior)
{
    LuaFixedBehavior script{};
    ASSERT_TRUE(script.Prepare("return function(dt) if dt < 0 then return missing() end return dt end"));
    ASSERT_TRUE(script.Start());
    EXPECT_FALSE(script.Evaluate(-1.f));
    EXPECT_FALSE(script.Evaluate(0.25f));
}

TEST(GameplayLuaFixture, RejectsNonnumericAndOutOfRangeResults)
{
    for (const auto* body : {"return function() return '1' end", "return function() return 0/0 end", "return function() return 1/0 end", "return function() return 1e60 end"})
    {
        LuaFixedBehavior script{};
        ASSERT_TRUE(script.Prepare(body));
        ASSERT_TRUE(script.Start());
        EXPECT_FALSE(script.Evaluate(0.25f));
    }
}

TEST(GameplayLuaFixture, DoesNotOpenStandardLibraries)
{
    LuaFixedBehavior script{};
    ASSERT_TRUE(script.Prepare("return function() return (io or os or package or debug or require or pcall or coroutine) and -1 or 1 end"));
    ASSERT_TRUE(script.Start());
    EXPECT_EQ(Displacement(script, 0.25f), 1.f);
}

TEST(GameplayLuaFixture, BoundsStartAndUpdateInstructions)
{
    LuaFixedBehavior start{};
    ASSERT_TRUE(start.Prepare("while true do end"));
    EXPECT_FALSE(start.Start());

    LuaFixedBehavior update{};
    ASSERT_TRUE(update.Prepare("return function() while true do end end"));
    ASSERT_TRUE(update.Start());
    EXPECT_FALSE(update.Evaluate(0.25f));
}

TEST(GameplayLuaFixture, BoundsVmCreationAndUpdateHeap)
{
    LuaFixedBehavior too_small({1, 1000});
    EXPECT_FALSE(too_small.Prepare("return function() return 1 end"));

    LuaFixedBehavior script({32 * 1024, 1'000'000});
    ASSERT_TRUE(script.Prepare("return function() local t = {}; for i = 1, 4096 do t[i] = i end; return 1 end"));
    ASSERT_TRUE(script.Start());
    EXPECT_FALSE(script.Evaluate(0.25f));
}

TEST(GameplayLuaFixture, ReusesBoundedSlabAcrossRepeatedUpdates)
{
    LuaFixedBehavior invalid({(std::numeric_limits<size_t>::max)(), 10000});
    EXPECT_FALSE(invalid.Prepare("return function() return 1 end"));

    LuaFixedBehavior script({64 * 1024, 100000});
    ASSERT_TRUE(script.Prepare("return function() local t = {}; for i = 1, 500 do t[i] = i end; return t[1] end"));
    ASSERT_TRUE(script.Start());
    for (int i = 0; i < 100; ++i)
    {
        const auto result = script.Evaluate(1.f);
        ASSERT_TRUE(result);
        EXPECT_FLOAT_EQ(result->Displacement, 1.f);
    }
    const auto usage = script.MemoryUsage();
    EXPECT_LE(usage.LiveLuaBytes, 64u * 1024u);
    EXPECT_EQ(usage.SlabCapacityBytes, 4u * 64u * 1024u + 64u * 1024u);
    EXPECT_LE(usage.SlabAllocatedBytes, usage.SlabPeakBytes);
    EXPECT_LE(usage.SlabPeakBytes, usage.SlabCapacityBytes);
    EXPECT_GE(usage.CommittedBytes, usage.SlabCapacityBytes);
}

TEST(GameplayLuaFixture, KeepsLuaInstanceStateSeparate)
{
    constexpr std::string_view sources[] = {
        "n = 0; return function() n = n + 1; return n end",
        "n = 10; return function() n = n + 2; return n end",
    };
    LuaFixedBehavior script{};
    ASSERT_TRUE(script.PrepareAll(sources));
    ASSERT_TRUE(script.Start());
    EXPECT_EQ(Displacement(script, 0.25f, 0), 1.f);
    EXPECT_EQ(Displacement(script, 0.25f, 0), 2.f);
    EXPECT_EQ(Displacement(script, 0.25f, 1), 12.f);
    EXPECT_EQ(Displacement(script, 0.25f, 0), 3.f);
}
