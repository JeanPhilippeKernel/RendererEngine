#include <ZEngine/Gameplay/GameplaySchedule.h>
#include <ZEngine/Gameplay/LuaWorldBindings.h>
#include <gtest/gtest.h>
#include <array>
#include <limits>
#include <string>

using ZEngine::ECS::RuntimeSystemCatalog;
using ZEngine::ECS::Scene;
using ZEngine::ECS::SystemFn;
using ZEngine::ECS::WorldCommands;
using ZEngine::Gameplay::FixedPhaseDefinition;
using ZEngine::Gameplay::FixedSystemDefinition;
using ZEngine::Gameplay::InstallFixedSchedule;
using ZEngine::Gameplay::ScheduleInstallResult;

static void First(Scene&, float, WorldCommands&) {}
static void Second(Scene&, float, WorldCommands&) {}
static void Third(Scene&, float, WorldCommands&) {}

TEST(GameplayScheduleTest, BehaviorResourcesRequireTheirDeclaredType)
{
    using ZEngine::ECS::RuntimeBehaviorResources;
    const int                      values[] = {1, 2};
    const RuntimeBehaviorResources resources{"game.test.v1", values, 2};
    std::span<const int>           result = {};
    EXPECT_FALSE(resources.Read("game.other.v1", result));
    EXPECT_TRUE(result.empty());
    ASSERT_TRUE(resources.Read("game.test.v1", result));
    ASSERT_EQ(result.size(), 2u);
    EXPECT_EQ(result[1], 2);
    EXPECT_FALSE(RuntimeBehaviorResources{}.Read("", result));
    EXPECT_FALSE((RuntimeBehaviorResources{"game.test.v1", nullptr, 1}).Read("game.test.v1", result));
    EXPECT_FALSE((RuntimeBehaviorResources{"game.test.v1", values, (std::numeric_limits<size_t>::max)()}).Read("game.test.v1", result));
    alignas(int) std::byte unaligned[sizeof(int) + 1] = {};
    if constexpr (alignof(int) > 1)
    {
        EXPECT_FALSE((RuntimeBehaviorResources{"game.test.v1", unaligned + 1, 1}).Read("game.test.v1", result));
    }
    EXPECT_EQ(result.size(), 2u);
    ASSERT_TRUE(RuntimeBehaviorResources{}.Read("game.test.v1", result));
    EXPECT_TRUE(result.empty());
}

TEST(GameplayScheduleTest, SharedBindingValidationPreservesHostDiagnosticOrder)
{
    ZEngine::ECS::Components::LuaBehaviorComponent binding = {};
    binding.Numbers[0].Name[0]                             = 'p';
    constexpr float OutOfRangeValue                        = 2.f;
    binding.Numbers[0].Value                               = OutOfRangeValue;
    ZEngine::Gameplay::LuaBehaviorDeclaration declaration  = {};
    declaration.Numbers.Count                              = 1;
    declaration.Numbers.Entries[0].Name[0]                 = 'p';
    declaration.Numbers.Entries[0].Min                     = 0.f;
    declaration.Numbers.Entries[0].Max                     = 1.f;
    const auto targets                                     = [](const ZEngine::Gameplay::LuaReferenceUUIDs&, const ZEngine::Gameplay::LuaEntityReferenceSchema&, cstring& field) -> cstring {
        field = "target";
        return "target missing";
    };
    cstring field = nullptr;
    EXPECT_STREQ(ZEngine::Gameplay::ValidateLuaBindingParameters(binding, declaration, targets, ZEngine::Gameplay::LuaTargetValidationOrder::BeforeNumbers, field), "target missing");
    EXPECT_STREQ(field, "target");
    EXPECT_STREQ(ZEngine::Gameplay::ValidateLuaBindingParameters(binding, declaration, targets, ZEngine::Gameplay::LuaTargetValidationOrder::AfterNumbers, field), "numeric override is outside its declared range");
    EXPECT_STREQ(field, "p");
}

TEST(GameplayScheduleTest, IndependentGamesSupplyOrderWithoutEngineChanges)
{
    const std::array movement{
        FixedSystemDefinition{"pickup.move", First}
    };
    const std::array objectives{
        FixedSystemDefinition{   "pickup.collect", Second},
        FixedSystemDefinition{"pickup.check-goal",  Third}
    };
    const std::array pickup_game{
        FixedPhaseDefinition{  movement,   "movement"},
        FixedPhaseDefinition{objectives, "objectives"}
    };

    const std::array encounter{
        FixedSystemDefinition{   "combat.read-turn", Third},
        FixedSystemDefinition{"combat.resolve-turn", First}
    };
    const std::array turn_game{
        FixedPhaseDefinition{encounter, "encounter"}
    };

    RuntimeSystemCatalog pickup = {};
    RuntimeSystemCatalog turn   = {};
    ASSERT_EQ(InstallFixedSchedule(pickup, pickup_game, 4), ScheduleInstallResult::Installed);
    ASSERT_EQ(InstallFixedSchedule(turn, turn_game, 2), ScheduleInstallResult::Installed);
    const std::array<SystemFn, 3> pickup_order{First, Second, Third};
    const std::array<SystemFn, 2> turn_order{Third, First};
    EXPECT_TRUE(pickup.Matches(pickup_order, 4));
    EXPECT_TRUE(turn.Matches(turn_order, 2));
    EXPECT_EQ(InstallFixedSchedule(turn, pickup_game, 4), ScheduleInstallResult::CatalogUnavailable);
    EXPECT_TRUE(turn.Matches(turn_order, 2));
}

TEST(GameplayScheduleTest, MalformedSchedulesNeverPublishAPartialCatalog)
{
    const std::array valid{
        FixedSystemDefinition{"game.first", First}
    };
    const std::array duplicate{
        FixedSystemDefinition{"game.first", Second}
    };
    const std::array missing_callback{
        FixedSystemDefinition{"game.invalid", nullptr}
    };
    RuntimeSystemCatalog catalog = {};
    const std::array     duplicate_phase{
        FixedPhaseDefinition{    valid, "one"},
        FixedPhaseDefinition{duplicate, "one"}
    };
    const std::array duplicate_system{
        FixedPhaseDefinition{    valid, "one"},
        FixedPhaseDefinition{duplicate, "two"}
    };
    const std::array invalid_system{
        FixedPhaseDefinition{           valid, "one"},
        FixedPhaseDefinition{missing_callback, "two"}
    };
    const std::array invalid_phase{
        FixedPhaseDefinition{valid, "one"},
        FixedPhaseDefinition{   {}, "two"}
    };
    EXPECT_EQ(InstallFixedSchedule(catalog, duplicate_phase, 0), ScheduleInstallResult::DuplicatePhase);
    EXPECT_EQ(InstallFixedSchedule(catalog, duplicate_system, 0), ScheduleInstallResult::DuplicateSystem);
    EXPECT_EQ(InstallFixedSchedule(catalog, invalid_system, 0), ScheduleInstallResult::InvalidSystem);
    EXPECT_EQ(InstallFixedSchedule(catalog, invalid_phase, 0), ScheduleInstallResult::InvalidPhase);
    EXPECT_EQ(InstallFixedSchedule(catalog, {}, WorldCommands::DEFAULT_COMMAND_CAPACITY + 1), ScheduleInstallResult::InvalidCommandCapacity);
    EXPECT_EQ(InstallFixedSchedule(catalog, {}, 0, {.Prepare = +[](void*, Scene&, ZEngine::ECS::ActorManager&, ZEngine::ECS::RuntimeBehaviorResources) noexcept -> void* { return nullptr; }}), ScheduleInstallResult::InvalidWorldBehavior);
    EXPECT_FALSE(catalog.Sealed());
    ASSERT_EQ(InstallFixedSchedule(catalog, {}, 0), ScheduleInstallResult::Installed);
    EXPECT_TRUE(catalog.Matches({}, 0));
}

TEST(GameplayScheduleTest, CapacityAndLegacyRegistrationAreEnforced)
{
    constexpr auto                                     max_systems = RuntimeSystemCatalog::MaxSystems;
    std::array<std::string, max_systems + 1>           names       = {};
    std::array<FixedSystemDefinition, max_systems + 1> systems     = {};
    for (size_t i = 0; i < systems.size(); ++i)
    {
        names[i]   = "game.system." + std::to_string(i);
        systems[i] = {names[i], First};
    }
    RuntimeSystemCatalog catalog = {};
    const std::array     oversized{
        FixedPhaseDefinition{systems, "one"}
    };
    EXPECT_EQ(InstallFixedSchedule(catalog, oversized, 0), ScheduleInstallResult::TooManySystems);
    EXPECT_FALSE(catalog.Sealed());

    const std::array full{
        FixedPhaseDefinition{{systems.data(), max_systems}, "one"}
    };
    EXPECT_EQ(InstallFixedSchedule(catalog, full, 0), ScheduleInstallResult::Installed);
    EXPECT_EQ(catalog.Systems().size(), max_systems);

    RuntimeSystemCatalog legacy = {};
    ASSERT_TRUE(legacy.Register(Second));
    EXPECT_EQ(InstallFixedSchedule(legacy, full, 0), ScheduleInstallResult::CatalogUnavailable);
    ASSERT_TRUE(legacy.Seal(1));
    const std::array<SystemFn, 1> original{Second};
    EXPECT_TRUE(legacy.Matches(original, 1));
}
