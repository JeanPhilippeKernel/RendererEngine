#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSDiskBackend.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/ECS/Components/LuaBehaviorComponent.h>
#include <ZEngine/ECS/Components/RigidBodyComponent.h>
#include <ZEngine/ECS/Components/TransformComponent.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/ECS/Systems/TransformSyncSystem.h>
#include <ZEngine/Gameplay/LuaWorldBehavior.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Logging/Logger.h>
#include <ZEngine/Profiling/ProfilerBuffer.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace
{
    constexpr uint64_t FirstChangedRevision     = 2;
    constexpr uint64_t SecondChangedRevision    = 3;
    constexpr uint32_t ChangeOnValidationCall   = 5;
    constexpr size_t   LogArenaMegabytes        = 2;
    constexpr size_t   LogRingEntries           = 16;
    constexpr size_t   CapturedLogCount         = 3;
    constexpr size_t   CapturedLogTextCapacity  = 256;
    constexpr size_t   ReloadDiagnosticCapacity = 512;
} // namespace

class LuaWorldBackendTest : public testing::Test
{
protected:
    ZEngine::Core::Memory::MemoryManager Memory       = {};
    ZEngine::ECS::Scene                  World        = {};
    ZEngine::ECS::ActorManager           Actors       = {};
    const uuids::uuid                    Manifest     = uuids::uuid::from_string("00000000-0000-0000-0000-000000000010").value();
    const uuids::uuid                    FirstId      = uuids::uuid::from_string("00000000-0000-0000-0000-000000000001").value();
    const uuids::uuid                    SecondId     = uuids::uuid::from_string("00000000-0000-0000-0000-000000000002").value();
    const uuids::uuid                    FirstScript  = uuids::uuid::from_string("00000000-0000-0000-0000-000000000011").value();
    const uuids::uuid                    SecondScript = uuids::uuid::from_string("00000000-0000-0000-0000-000000000012").value();

    void                                 SetUp() override
    {
        Memory.Initialize(ZMega(64), {});
        World.Initialize(&Memory.MainArena);
        Actors.Initialize(&Memory.MainArena, World);
    }

    void TearDown() override
    {
        Actors.Shutdown();
        World.Shutdown();
        Memory.Shutdown();
    }

    ZEngine::ECS::EntityID Entity(const uuids::uuid& identity, float x, cstring behavior = nullptr)
    {
        const auto entity = World.CreateEntity();
        World.AddComponent<ZEngine::ECS::Components::UUIDComponent>(entity, {.Value = identity});
        World.AddComponent<ZEngine::ECS::Components::TransformComponent>(
            entity,
            {
            .Position = {x, 0.f, 0.f}
        });
        if (behavior)
        {
            ZEngine::ECS::Components::LuaBehaviorComponent component = {};
            component.ManifestUUID                                   = Manifest;
            EXPECT_EQ(ZEngine::Helpers::secure_strcpy(component.Behavior.data(), component.Behavior.size(), behavior), ZEngine::Helpers::MEMORY_OP_SUCCESS);
            World.AddComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(entity, component);
        }
        return entity;
    }

    float Position(ZEngine::ECS::EntityID entity)
    {
        return World.GetComponent<ZEngine::ECS::Components::TransformComponent>(entity)->Position.x;
    }
};

TEST_F(LuaWorldBackendTest, AbiPreservesFieldsReferencesAndWholeStepSnapshots)
{
    const auto first          = Entity(FirstId, 1.f, "first");
    const auto second         = Entity(SecondId, 10.f, "second");
    auto*      first_binding  = World.GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(first);
    auto*      second_binding = World.GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(second);
    ASSERT_NE(first_binding, nullptr);
    ASSERT_NE(second_binding, nullptr);
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(first_binding->Numbers[0].Name.data(), first_binding->Numbers[0].Name.size(), "speed"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    first_binding->Numbers[0].Value = 2.f;
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(second_binding->References[0].Name.data(), second_binding->References[0].Name.size(), "player"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    second_binding->References[0].Target         = FirstId;

    ZEngine::Gameplay::LuaWorldSource sources[2] = {};
    sources[0].Target                            = first;
    sources[0].Script                            = FirstScript;
    sources[0].Source                            = "return {on_fixed_update = function(self, dt) local t = self:get_component('Transform'); local p = t.position; t:set_position(p.x + self.fields.speed * dt, p.y, p.z); self:set_status('first') end}";
    sources[0].Numbers.Count                     = 1;
    auto& number                                 = sources[0].Numbers.Entries[0];
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(number.Name.data(), number.Name.size(), "speed"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    number.Default              = 1.f;
    number.Min                  = 0.f;
    number.Max                  = 3.f;
    sources[1].Target           = second;
    sources[1].Script           = SecondScript;
    sources[1].Source           = "return {on_fixed_update = function(self) local t = self:get_component('Transform'); local p = t.position; local r = self.references.player:get_component('Transform').position; t:set_position(p.x + r.x, p.y, p.z); self:set_status('second') end}";
    sources[1].References.Count = 1;
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(sources[1].References.Names[0].data(), sources[1].References.Names[0].size(), "player"), ZEngine::Helpers::MEMORY_OP_SUCCESS);

    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, sources)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
    EXPECT_FLOAT_EQ(Position(second), 11.f);
    EXPECT_STREQ(state->Text.data(), "first");
}

TEST_F(LuaWorldBackendTest, ActorCallbacksUseIndependentFieldsAndComponents)
{
    const auto first          = Entity(FirstId, 1.f, "first");
    const auto second         = Entity(SecondId, 10.f, "second");
    auto*      first_binding  = World.GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(first);
    auto*      second_binding = World.GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(second);
    ASSERT_NE(first_binding, nullptr);
    ASSERT_NE(second_binding, nullptr);
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(first_binding->Numbers[0].Name.data(), first_binding->Numbers[0].Name.size(), "speed"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(second_binding->Numbers[0].Name.data(), second_binding->Numbers[0].Name.size(), "speed"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    first_binding->Numbers[0].Value              = 2.f;
    second_binding->Numbers[0].Value             = 4.f;

    static constexpr std::string_view source     = R"lua(
        return {
            on_create = function(self) self.state.created = self.fields.speed end,
            on_update = function(self, dt)
                if self.state.created ~= self.fields.speed then local fail = nil + 1 end
                local transform = self:get_component("Transform")
                local p = transform.position
                transform:set_position(p.x, p.y + dt, p.z)
            end,
            on_fixed_update = function(self, dt)
                if self.state.created ~= self.fields.speed then local fail = nil + 1 end
                local transform = self:get_component("Transform")
                local p = transform.position
                transform:set_position(p.x + self.fields.speed * dt, p.y, p.z)
            end
        }
    )lua";
    ZEngine::Gameplay::LuaWorldSource sources[2] = {};
    for (size_t i = 0; i < 2; ++i)
    {
        sources[i].Target        = i == 0 ? first : second;
        sources[i].Script        = FirstScript;
        sources[i].Source        = source;
        sources[i].Numbers.Count = 1;
        auto& number             = sources[i].Numbers.Entries[0];
        ASSERT_EQ(ZEngine::Helpers::secure_strcpy(number.Name.data(), number.Name.size(), "speed"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
        number.Min = 0.f;
        number.Max = 10.f;
    }
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, sources)};
    ASSERT_NE(state, nullptr);
    EXPECT_EQ(Actors.Count(), 2u);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::FrameLuaWorld(*state, World, 0.25f, read));
    EXPECT_FLOAT_EQ(World.GetComponent<ZEngine::ECS::Components::TransformComponent>(first)->Position.y, 0.25f);
    EXPECT_FLOAT_EQ(World.GetComponent<ZEngine::ECS::Components::TransformComponent>(second)->Position.y, 0.25f);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
    EXPECT_FLOAT_EQ(Position(second), 12.f);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 3.f);
    EXPECT_FLOAT_EQ(Position(second), 14.f);
}

TEST_F(LuaWorldBackendTest, ActorDestructionRunsCallbackBeforeEntityRetirement)
{
    ZEngine::Core::Memory::ArenaAllocator arena = {};
    Memory.MainArena.CreateSubArena(ZMega(LogArenaMegabytes), &arena);
    ZEngine::Logging::LoggerConfiguration configuration = {};
    configuration.OutputDirectory                       = std::filesystem::temp_directory_path().string();
    configuration.RingBufferSize                        = LogRingEntries;
    ZEngine::Logging::Logger::Initialize(&arena, configuration);
    ZEngine::Logging::Logger::SetMinLevel(ZEngine::Logging::LogChannel::GAME, ZEngine::Logging::LogLevel::INFO);
    size_t callbacks = 0;
    const auto cookie = ZEngine::Logging::Logger::AddEventHandler({[](void* opaque, const ZEngine::Logging::LogMessage& message) {
        if (message.Channel == ZEngine::Logging::LogChannel::GAME && std::string_view(message.Message).find("Actor retired with Transform") != std::string_view::npos)
        {
            ++*static_cast<size_t*>(opaque);
        }
    }, &callbacks});
    const auto                        entity = Entity(FirstId, 3.f, "first");
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = entity;
    source.Script                            = FirstScript;
    source.Source                            = R"lua(return {
        on_create = function(self) end,
        on_destroy = function(self)
            local transform = self:get_component("Transform")
            if transform and transform.position.x == 3 then
                log.info("Actor retired with Transform")
            end
        end
    })lua";
    {
        ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
        ASSERT_NE(state, nullptr);
        ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
        const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
        ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
        World.DestroyEntity(entity);
        EXPECT_FALSE(World.IsAlive(entity));
        EXPECT_EQ(Actors.Count(), 0u);
        ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    }
    ZEngine::Logging::Logger::RemoveEventHandler(cookie);
    ZEngine::Logging::Logger::Dispose();
    arena.Shutdown();
    EXPECT_EQ(callbacks, 1u);
}

TEST_F(LuaWorldBackendTest, ActorCanRequestDeferredDestruction)
{
    const auto                              entity = Entity(FirstId, 3.f, "first");
    ZEngine::Rendering::Scenes::RenderScene render = {};
    render.Instances.init(&Memory.MainArena, 1);
    render.Instances.push({.Entity = entity, .Id = 1});
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = entity;
    source.Script                            = FirstScript;
    source.Source                            = R"lua(return {
        on_fixed_update = function(self, dt)
            self:destroy()
        end
    })lua";
    ZEngine::ECS::WorldCommands commands     = {};
    commands.Initialize(&Memory.MainArena);
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read, &commands));
    EXPECT_TRUE(World.IsAlive(entity));
    EXPECT_EQ(Actors.Count(), 1u);
    commands.Flush(World);
    EXPECT_FALSE(World.IsAlive(entity));
    EXPECT_EQ(Actors.Count(), 0u);
    EXPECT_TRUE(state->Retired[0]);
    ZEngine::ECS::Systems::SyncECSToRenderScene(World, 1.f, render);
    EXPECT_TRUE(render.Instances.empty());
    EXPECT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read, &commands));
}

TEST_F(LuaWorldBackendTest, FailedLaterInstanceDiscardsEarlierStagedWrites)
{
    const auto                        first      = Entity(FirstId, 1.f, "first");
    const auto                        second     = Entity(SecondId, 10.f, "second");
    ZEngine::Gameplay::LuaWorldSource sources[2] = {};
    sources[0].Target                            = first;
    sources[0].Script                            = FirstScript;
    sources[0].Source                            = "return {on_fixed_update = function(self) local t = self:get_component('Transform'); local p = t.position; t:set_position(p.x + 1, p.y, p.z) end}";
    sources[1].Target                            = second;
    sources[1].Script                            = SecondScript;
    sources[1].Source                            = "return {on_fixed_update = function(self, dt) if dt < 0 then while true do end end end}";
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, sources)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read  = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    const auto delta = [](size_t index) { return index == 0 ? 0.5f : -0.5f; };
    EXPECT_FALSE(ZEngine::Gameplay::Detail::StepLuaWorld(*state, World, read, delta));
    EXPECT_FLOAT_EQ(Position(first), 1.f);
    EXPECT_FLOAT_EQ(Position(second), 10.f);
    EXPECT_EQ(state->ActiveStep, nullptr);
}

TEST_F(LuaWorldBackendTest, ActorReferencesRemainUsableAcrossSteps)
{
    const auto first = Entity(FirstId, 1.f, "first");
    Entity(SecondId, 2.f);
    auto* binding = World.GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(first);
    ASSERT_NE(binding, nullptr);
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(binding->References[0].Name.data(), binding->References[0].Name.size(), "target"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    binding->References[0].Target            = SecondId;
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = first;
    source.Script                            = FirstScript;
    source.References.Count                  = 1;
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(source.References.Names[0].data(), source.References.Names[0].size(), "target"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    source.Source = R"lua(return { on_fixed_update = function(self, dt)
        local t = self:get_component("Transform")
        local other = self.references.target:get_component("Transform")
        t:set_position(t.position.x + other.position.x, t.position.y, t.position.z)
    end })lua";
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 3.f);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 5.f);
}

TEST_F(LuaWorldBackendTest, DestroyedActorReferenceBecomesNil)
{
    const auto first   = Entity(FirstId, 1.f, "first");
    const auto second  = Entity(SecondId, 2.f);
    auto*      binding = World.GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(first);
    ASSERT_NE(binding, nullptr);
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(binding->References[0].Name.data(), binding->References[0].Name.size(), "target"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    binding->References[0].Target            = SecondId;
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = first;
    source.Script                            = FirstScript;
    source.References.Count                  = 1;
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(source.References.Names[0].data(), source.References.Names[0].size(), "target"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    source.Source = R"lua(return { on_fixed_update = function(self, dt)
        local t = self:get_component("Transform")
        if self.references.target then
            t:set_position(2, t.position.y, t.position.z)
        else
            t:set_position(3, t.position.y, t.position.z)
        end
    end })lua";
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
    World.DestroyEntity(second);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 3.f);
}

TEST_F(LuaWorldBackendTest, SeparateWorldLifetimesReceiveDistinctOpaqueHandles)
{
    const auto                        first  = Entity(FirstId, 1.f, "first");
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = first;
    source.Script                            = FirstScript;
    source.Source                            = "return {on_fixed_update = function(self) end}";
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> one{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
    ASSERT_NE(one, nullptr);
    ASSERT_EQ(one->ActorIdentityCount, 1u);
    const auto first_instance = one->InstanceIds[0];
    const auto first_handle   = one->ActorIdentityHandles[0].Handle;
    one.reset();
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> two{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
    ASSERT_NE(two, nullptr);
    ASSERT_EQ(two->ActorIdentityCount, 1u);
    EXPECT_NE(first_instance, two->InstanceIds[0]);
    EXPECT_NE(first_handle, two->ActorIdentityHandles[0].Handle);
}

TEST_F(LuaWorldBackendTest, ScriptMessagesAndErrorsReachLoggerEvents)
{
    ZEngine::Core::Memory::ArenaAllocator arena = {};
    Memory.MainArena.CreateSubArena(ZMega(LogArenaMegabytes), &arena);
    ZEngine::Logging::LoggerConfiguration configuration = {};
    configuration.OutputDirectory                       = std::filesystem::temp_directory_path().string();
    configuration.RingBufferSize                        = LogRingEntries;
    ZEngine::Logging::Logger::Initialize(&arena, configuration);
    ZEngine::Logging::Logger::SetMinLevel(ZEngine::Logging::LogChannel::GAME, ZEngine::Logging::LogLevel::INFO);
    struct Capture
    {
        char                       Text[CapturedLogCount][CapturedLogTextCapacity] = {};
        ZEngine::Logging::LogLevel Levels[CapturedLogCount]                        = {};
        size_t                     Count                                           = 0;
    } capture;
    const auto cookie = ZEngine::Logging::Logger::AddEventHandler({[](void* opaque, const ZEngine::Logging::LogMessage& message) {
        auto& result = *static_cast<Capture*>(opaque);
        if (message.Channel == ZEngine::Logging::LogChannel::GAME && result.Count < 3)
        {
            (void) ZEngine::Helpers::secure_strcpy(result.Text[result.Count], sizeof(result.Text[0]), message.Message);
            result.Levels[result.Count++] = message.Level;
        }
    }, &capture});
    const auto                        entity = Entity(FirstId, 0.f, "first");
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = entity;
    source.Script                            = FirstScript;
    source.Source                            = "log.info('initialized'); return {on_fixed_update = function(self) log.warn('hello'); local x = nil + 1 end}";
    {
        ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
        ASSERT_NE(state, nullptr);
        ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
        const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
        EXPECT_FALSE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    }
    ZEngine::Logging::Logger::RemoveEventHandler(cookie);
    ZEngine::Logging::Logger::Dispose();
    arena.Shutdown();
    ASSERT_EQ(capture.Count, 3u);
    EXPECT_EQ(capture.Levels[0], ZEngine::Logging::LogLevel::INFO);
    EXPECT_NE(std::string_view(capture.Text[0]).find("initialized"), std::string_view::npos);
    EXPECT_EQ(capture.Levels[1], ZEngine::Logging::LogLevel::WARN);
    EXPECT_NE(std::string_view(capture.Text[1]).find("hello"), std::string_view::npos);
    EXPECT_EQ(capture.Levels[2], ZEngine::Logging::LogLevel::ERR);
    EXPECT_NE(std::string_view(capture.Text[2]).find("component:first:1"), std::string_view::npos);
}

TEST_F(LuaWorldBackendTest, ReadsComponentsAndStagesSelfPosition)
{
    const auto first   = Entity(FirstId, 1.f, "first");
    const auto second  = Entity(SecondId, 10.f);
    auto*      binding = World.GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(first);
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(binding->References[0].Name.data(), binding->References[0].Name.size(), "target"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    binding->References[0].Target = SecondId;
    World.AddComponent<ZEngine::ECS::Components::RigidBodyComponent>(second, {.Mass = 3.f});
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = first;
    source.Script                            = FirstScript;
    source.References.Count                  = 1;
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(source.References.Names[0].data(), source.References.Names[0].size(), "target"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    source.Source = "return {on_fixed_update = function(self) local t = self:get_component('Transform'); local b = self.references.target:get_component('RigidBody'); if self:get_component('RigidBody') == nil then t:set_position(t.position.x + b.mass, t.rotation.y, t.scale.z) end end}";
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    const auto* transform = World.GetComponent<ZEngine::ECS::Components::TransformComponent>(first);
    EXPECT_FLOAT_EQ(transform->Position.x, 4.f);
    EXPECT_FLOAT_EQ(transform->Position.y, 0.f);
    EXPECT_FLOAT_EQ(transform->Position.z, 1.f);
    EXPECT_FLOAT_EQ(Position(second), 10.f);
}

TEST_F(LuaWorldBackendTest, RetainedComponentHandlesExpireAtEndOfCallback)
{
    const auto                        first  = Entity(FirstId, 1.f, "first");
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = first;
    source.Script                            = FirstScript;
    source.Source                            = "local saved; return {on_fixed_update = function(self) saved = saved or self:get_component('Transform'); saved:set_position(7, 0, 0) end}";
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 7.f);
    EXPECT_FALSE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 7.f);
}

TEST_F(LuaWorldBackendTest, RejectsWritesToReferencedEntities)
{
    const auto first   = Entity(FirstId, 1.f, "first");
    const auto second  = Entity(SecondId, 10.f);
    auto*      binding = World.GetComponent<ZEngine::ECS::Components::LuaBehaviorComponent>(first);
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(binding->References[0].Name.data(), binding->References[0].Name.size(), "target"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    binding->References[0].Target            = SecondId;
    ZEngine::Gameplay::LuaWorldSource source = {};
    source.Target                            = first;
    source.Script                            = FirstScript;
    source.References.Count                  = 1;
    ASSERT_EQ(ZEngine::Helpers::secure_strcpy(source.References.Names[0].data(), source.References.Names[0].size(), "target"), ZEngine::Helpers::MEMORY_OP_SUCCESS);
    source.Source = "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(7, 0, 0); self.references.target:get_component('Transform'):set_position(9, 0, 0) end}";
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&source, 1})};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    EXPECT_FALSE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 1.f);
    EXPECT_FLOAT_EQ(Position(second), 10.f);
}

TEST_F(LuaWorldBackendTest, ReloadReadsFromMountedMemoryVFS)
{
    namespace VFS                 = ZEngine::Core::VFS;
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(8), 32).Succeeded());
    VFS::VFSContext files = {};
    files.Initialize(&Memory.MainArena);
    ASSERT_TRUE(files.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    const auto write = [&](cstring path, std::string_view text) { return backend.WriteFile(VFS::VFSPath::Parse(path).Value(), {reinterpret_cast<const uint8_t*>(text.data()), text.size()}).Succeeded(); };
    ASSERT_TRUE(write("/gameplay.zegameplay", R"({"version":1,"behaviors":{"first":"00000000-0000-0000-0000-000000000011"}})"));
    ASSERT_TRUE(write("/gameplay.zegameplay.meta", R"({"uuid":"00000000-0000-0000-0000-000000000010","importer":"LuaGameplayManifestImporter","settings":[]})"));
    ASSERT_TRUE(write("/first.lua.meta", R"({"uuid":"00000000-0000-0000-0000-000000000011","importer":"LuaScriptImporter","settings":[]})"));
    ASSERT_TRUE(write("/first.lua", "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(1, 0, 0) end}"));
    const auto                                                entity  = Entity(FirstId, 0.f, "first");
    const ZEngine::Gameplay::LuaProjectVFS                    project = {&files, VFS::VFSPath::Parse("/gameplay.zegameplay").Value()};
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(entity), 1.f);
    ASSERT_TRUE(write("/first.lua", "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(2, 0, 0) end}"));
    ZEngine::Gameplay::LuaLiveReloadPoll poll = {.Project = project, .IsCurrent = +[](void*, uint64_t revision) noexcept { return revision == 2; }, .WatchRevision = 2, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(entity), 2.f);
    state.reset();
    files.Shutdown();
}

struct LuaLiveReloadWatch
{
    const std::filesystem::path* ReplacePath   = nullptr;
    const char*                  Replacement   = nullptr;
    uint64_t                     Revision      = 1;
    size_t                       Calls         = 0;
    size_t                       ChangeOnCall  = 0;
    size_t                       ReplaceOnCall = 0;
};

static bool LuaLiveReloadCurrent(void* opaque, uint64_t expected) noexcept
{
    auto& watch = *static_cast<LuaLiveReloadWatch*>(opaque);
    ++watch.Calls;
    if (watch.ChangeOnCall && watch.Calls == watch.ChangeOnCall)
    {
        ++watch.Revision;
    }
    if (watch.ReplaceOnCall && watch.Calls == watch.ReplaceOnCall && watch.ReplacePath && watch.Replacement)
    {
        std::ofstream(*watch.ReplacePath, std::ios::trunc) << watch.Replacement;
    }
    return watch.Revision == expected;
}

class LuaLiveReloadTest : public LuaWorldBackendTest
{
protected:
    std::filesystem::path                                       Root         = {};
    std::filesystem::path                                       ManifestPath = {};
    std::filesystem::path                                       FirstPath    = {};
    ZEngine::Core::VFS::VFSContext                              Vfs          = {};
    ZEngine::Helpers::Scope<ZEngine::Core::VFS::VFSDiskBackend> Backend      = {};
    ZEngine::Gameplay::LuaProjectVFS                            Project      = {};

    size_t                                                      LongScriptStemLength() const
    {
        constexpr size_t MaximumStemLength = 245;
#ifdef _WIN32
        // Windows disk VFS paths must also fit the UTF-8 native path buffer.
        // Account for the separator, sidecar suffix, and terminating null.
        constexpr size_t MaximumNativePathLength = MAX_FILE_PATH_COUNT - 1;
        constexpr size_t SidecarSuffixLength     = sizeof(".lua.meta") - 1;
        const size_t     overhead                = Root.generic_u8string().size() + 1 + SidecarSuffixLength;
        return overhead < MaximumNativePathLength ? std::min(MaximumStemLength, MaximumNativePathLength - overhead) : 0;
#else
        return MaximumStemLength;
#endif
    }

    void SetUp() override
    {
        LuaWorldBackendTest::SetUp();
        Root = std::filesystem::temp_directory_path() / ("zengine-live-reload-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ASSERT_TRUE(std::filesystem::create_directory(Root));
        ManifestPath = Root / "gameplay.zegameplay";
        FirstPath    = Root / "first.lua";
        Vfs.Initialize(&Memory.MainArena);
        Backend.reset(new ZEngine::Core::VFS::VFSDiskBackend{});
        const auto native_root = Root.generic_u8string();
        Backend->Initialize(reinterpret_cast<cstring>(native_root.c_str()), ZEngine::Core::VFS::VFSBackendCaps::Read | ZEngine::Core::VFS::VFSBackendCaps::List, &Memory.MainArena, 4);
        ASSERT_TRUE(Vfs.Mount(Backend.get(), ZEngine::Core::VFS::VFSPath::Root(), 0).Succeeded());
        Project = {&Vfs, ZEngine::Core::VFS::VFSPath::Parse("/gameplay.zegameplay").Value()};
        std::ofstream(ManifestPath) << R"({"version":1,"behaviors":{"first":"00000000-0000-0000-0000-000000000011","second":"00000000-0000-0000-0000-000000000012"}})";
        std::ofstream(Root / "gameplay.zegameplay.meta") << R"({"uuid":"00000000-0000-0000-0000-000000000010","importer":"LuaGameplayManifestImporter","settings":[]})";
        std::ofstream(Root / "first.lua.meta") << R"({"uuid":"00000000-0000-0000-0000-000000000011","importer":"LuaScriptImporter","settings":[]})";
        std::ofstream(Root / "second.lua.meta") << R"({"uuid":"00000000-0000-0000-0000-000000000012","importer":"LuaScriptImporter","settings":[]})";
        const char* code = "local count = 0 return {on_fixed_update = function(self) count = count + 1; self:get_component('Transform'):set_position(count, 0, 0) end}";
        std::ofstream(FirstPath) << code;
        std::ofstream(Root / "second.lua") << code;
    }

    void TearDown() override
    {
        Vfs.Shutdown();
        Backend.reset();
        std::filesystem::remove_all(Root);
        LuaWorldBackendTest::TearDown();
    }
};

TEST_F(LuaLiveReloadTest, ActorReloadCallsReloadWithoutRecreatingActor)
{
    std::ofstream(FirstPath, std::ios::trunc) << R"lua(return {
        on_create = function(self) self.state.amount = 1 end,
        on_fixed_update = function(self, dt)
            local t = self:get_component("Transform")
            local p = t.position
            t:set_position(p.x + self.state.amount, p.y, p.z)
        end
    })lua";
    const auto                                                first = Entity(FirstId, 0.f, "first");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 1.f);
    const auto actor = Actors.Find(first);

    std::ofstream(FirstPath, std::ios::trunc) << R"lua(return {
        on_create = function(self) self.state.amount = 100 end,
        on_reload = function(self) self.state.amount = 7 end,
        on_fixed_update = function(self, dt)
            local t = self:get_component("Transform")
            local p = t.position
            t:set_position(p.x + self.state.amount, p.y, p.z)
        end
    })lua";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 8.f);
    EXPECT_EQ(Actors.Find(first), actor);
}

TEST_F(LuaLiveReloadTest, ReconcilesSourceAndPreservesUnaffectedState)
{
    const auto                                                first    = Entity(FirstId, 0.f, "first");
    const auto                                                second   = Entity(SecondId, 0.f, "second");
    const auto                                                third_id = uuids::uuid::from_string("00000000-0000-0000-0000-000000000003").value();
    const auto                                                third    = Entity(third_id, 0.f, "first");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    std::ofstream(FirstPath, std::ios::trunc) << "local count = 100 return {on_fixed_update = function(self) count = count + 1; self:get_component('Transform'):set_position(count, 0, 0) end}";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    EXPECT_EQ(state->Reload.SeenRevision, 2u);
    EXPECT_FLOAT_EQ(Position(first), 2.f);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 101.f);
    EXPECT_FLOAT_EQ(Position(second), 3.f);
    EXPECT_FLOAT_EQ(Position(third), 101.f);
}

TEST_F(LuaLiveReloadTest, RepeatedReplacementRetiresOldInstancesAndPreservesOthers)
{
#if ZENGINE_PROFILING && !ZENGINE_TRACY
    const char* profile_path = std::getenv("ZENGINE_LUA_RELOAD_PROFILE");
    struct CaptureGuard
    {
        bool Active = false;
        ~CaptureGuard()
        {
            if (Active)
            {
                ZEngine::Profiling::ProfilerBuffer::StopCapture();
            }
        }
    } capture;
    if (profile_path && profile_path[0])
    {
        capture.Active = ZEngine::Profiling::ProfilerBuffer::StartCapture("Gameplay.");
        ASSERT_TRUE(capture.Active);
    }
#endif
    const auto                                                first    = Entity(FirstId, 0.f, "first");
    const auto                                                second   = Entity(SecondId, 0.f, "second");
    const auto                                                third_id = uuids::uuid::from_string("00000000-0000-0000-0000-000000000003").value();
    const auto                                                third    = Entity(third_id, 0.f, "first");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto                           read  = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    LuaLiveReloadWatch                   watch = {};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    for (uint64_t generation = 1; generation <= 100; ++generation)
    {
        const bool alternate = generation % 2 == 0;
        std::ofstream(FirstPath, std::ios::trunc) << (alternate ? "local count = 10 return {on_fixed_update = function(self) count = count + 1; self:get_component('Transform'):set_position(count, 0, 0) end}" : "local count = 20 return {on_fixed_update = function(self) count = count + 1; self:get_component('Transform'):set_position(count, 0, 0) end}");
        ++watch.Revision;
        poll.WatchRevision       = watch.Revision;
        state->Reload.RetryAfter = {};
        ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
        ASSERT_EQ(state->Reload.SeenRevision, watch.Revision) << generation;
        ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read)) << generation;
        EXPECT_FLOAT_EQ(Position(first), alternate ? 11.f : 21.f) << generation;
        EXPECT_FLOAT_EQ(Position(third), alternate ? 11.f : 21.f) << generation;
        EXPECT_FLOAT_EQ(Position(second), static_cast<float>(generation)) << generation;
    }
#if ZENGINE_PROFILING && !ZENGINE_TRACY
    if (capture.Active)
    {
        ZEngine::Profiling::ProfilerBuffer::StopCapture();
        capture.Active = false;
        EXPECT_EQ(ZEngine::Profiling::ProfilerBuffer::CaptureDropped(), 0u);
        EXPECT_TRUE(ZEngine::Profiling::ProfilerBuffer::WriteCaptureCsv(profile_path));
    }
#endif
}

TEST_F(LuaLiveReloadTest, SupersededCandidateLeavesRunningInstancesUntouched)
{
    const auto first = Entity(FirstId, 0.f, "first");
    Entity(SecondId, 0.f, "second");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    std::ofstream(FirstPath, std::ios::trunc) << "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(99, 0, 0) end}";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision, .ChangeOnCall = ChangeOnValidationCall};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    EXPECT_EQ(state->Reload.SeenRevision, 1u);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
    state->Reload.RetryAfter = {};
    watch.ChangeOnCall       = 0;
    poll.WatchRevision       = watch.Revision;
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 99.f);
}

TEST_F(LuaLiveReloadTest, ChangedSourceBeforePublicationRejectsCandidateWithoutWatcherEvent)
{
    const auto                                                first  = Entity(FirstId, 0.f, "first");
    const auto                                                second = Entity(SecondId, 0.f, "second");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    std::ofstream(FirstPath, std::ios::trunc) << "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(99, 0, 0) end}";
    LuaLiveReloadWatch                   watch = {.ReplacePath = &FirstPath, .Replacement = "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(42, 0, 0) end}", .Revision = FirstChangedRevision, .ReplaceOnCall = ChangeOnValidationCall};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    ASSERT_GE(watch.Calls, 5u);
    EXPECT_EQ(state->Reload.SeenRevision, 1u);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
    EXPECT_FLOAT_EQ(Position(second), 2.f);
    state->Reload.RetryAfter = {};
    ++watch.Revision;
    poll.WatchRevision = watch.Revision;
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 42.f);
    EXPECT_FLOAT_EQ(Position(second), 3.f);
}

TEST_F(LuaLiveReloadTest, InvalidEditKeepsOldCodeAndLaterSaveRecovers)
{
    const auto first = Entity(FirstId, 0.f, "first");
    Entity(SecondId, 0.f, "second");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    std::ofstream(FirstPath, std::ios::trunc) << "not valid lua !!!";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    EXPECT_EQ(state->Reload.SeenRevision, 1u);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
    std::ofstream(FirstPath, std::ios::trunc) << "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(9, 0, 0) end}";
    state->Reload.RetryAfter = {};
    watch.Revision           = SecondChangedRevision;
    poll.WatchRevision       = watch.Revision;
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 9.f);
}

TEST_F(LuaLiveReloadTest, ManifestChangesRequireRestart)
{
    const auto first = Entity(FirstId, 0.f, "first");
    Entity(SecondId, 0.f, "second");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    std::ofstream(FirstPath, std::ios::trunc) << "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(9, 0, 0) end}";
    std::ofstream(ManifestPath, std::ios::trunc) << R"({"version":2,"actions":{"jump":"A"},"behaviors":{"first":"00000000-0000-0000-0000-000000000011","second":"00000000-0000-0000-0000-000000000012"}})";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    EXPECT_EQ(state->Reload.SeenRevision, 2u);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
}

TEST_F(LuaLiveReloadTest, UnverifiedWatcherDoesNotPublishChanges)
{
    const auto first = Entity(FirstId, 0.f, "first");
    Entity(SecondId, 0.f, "second");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    std::ofstream(FirstPath, std::ios::trunc) << "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(9, 0, 0) end}";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = false};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
    EXPECT_EQ(state->Reload.SeenRevision, 1u);
    poll.WatchCovered = true;
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 9.f);
}

TEST_F(LuaLiveReloadTest, ReplacedComponentRequiresRestart)
{
    const auto first = Entity(FirstId, 0.f, "first");
    Entity(SecondId, 0.f, "second");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    World.RemoveComponent<ZEngine::ECS::Components::TransformComponent>(first);
    World.AddComponent<ZEngine::ECS::Components::TransformComponent>(first, {});
    std::ofstream(FirstPath, std::ios::trunc) << "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(9, 0, 0) end}";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    EXPECT_EQ(state->Reload.SeenRevision, 2u);
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 2.f);
}

TEST_F(LuaLiveReloadTest, ComponentDeclarationChangesRequireRestart)
{
    std::ofstream(FirstPath, std::ios::trunc) << "--[[zengine-component\n{\"name\":\"first\"}\n]]\nreturn {on_fixed_update = function(self) self:get_component('Transform'):set_position(1, 0, 0) end}";
    const auto first = Entity(FirstId, 0.f, "first");
    Entity(SecondId, 0.f, "second");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    std::ofstream(FirstPath, std::ios::trunc) << "--[[zengine-component\n{\"name\":\"renamed\"}\n]]\nreturn {on_fixed_update = function(self) self:get_component('Transform'):set_position(9, 0, 0) end}";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    EXPECT_EQ(state->Reload.SeenRevision, 2u);
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    ASSERT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(first), 1.f);
}

TEST_F(LuaLiveReloadTest, ProjectNamesFollowSidecarIdentityAndRenames)
{
    const auto first = Entity(FirstId, 0.f, "first");
    (void) first;
    auto sources = ZEngine::Gameplay::ReadLuaProjectSources(Vfs, Project.Manifest);
    EXPECT_EQ(sources.FindName(sources.Catalog.ManifestUUID, "first"), "first.lua");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    std::filesystem::rename(FirstPath, Root / "different.lua");
    std::filesystem::rename(Root / "first.lua.meta", Root / "different.lua.meta");
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    EXPECT_EQ(state->Reload.SeenRevision, 2u);
    EXPECT_STREQ(state->Reload.Names[0].CStr(), "different.lua");
    sources = ZEngine::Gameplay::ReadLuaProjectSources(Vfs, Project.Manifest);
    EXPECT_EQ(sources.FindName(sources.Catalog.ManifestUUID, "first"), "different.lua");
}

TEST_F(LuaLiveReloadTest, CookedEditorPlayUsesVerifiedProjectFilenameForErrors)
{
    const auto        entity = Entity(FirstId, 0.f, "first");
    const std::string source = "invalid lua !!!";
    std::ofstream(FirstPath, std::ios::trunc) << source;
    ZEngine::Core::Memory::ArenaAllocator arena = {};
    Memory.MainArena.CreateSubArena(ZMega(LogArenaMegabytes), &arena);
    ZEngine::Logging::LoggerConfiguration configuration = {};
    configuration.OutputDirectory                       = std::filesystem::temp_directory_path().string();
    configuration.RingBufferSize                        = LogRingEntries;
    ZEngine::Logging::Logger::Initialize(&arena, configuration);
    char message[ReloadDiagnosticCapacity] = {};
    const auto cookie = ZEngine::Logging::Logger::AddEventHandler({[](void* context, const ZEngine::Logging::LogMessage& entry) {
        if (entry.Channel == ZEngine::Logging::LogChannel::GAME && entry.Level == ZEngine::Logging::LogLevel::ERR)
        {
            (void) ZEngine::Helpers::secure_strcpy(static_cast<char*>(context), ReloadDiagnosticCapacity, entry.Message);
        }
    }, message});
    ZEngine::Gameplay::LuaWorldSource cooked = {};
    cooked.Target                            = entity;
    cooked.Source                            = source;
    cooked.Script                            = FirstScript;
    auto* state                              = ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&cooked, 1}, &Project, true);
    EXPECT_EQ(state, nullptr);
    delete state;
    ZEngine::Logging::Logger::RemoveEventHandler(cookie);
    ZEngine::Logging::Logger::Dispose();
    arena.Shutdown();
    EXPECT_NE(std::string_view(message).find("first.lua:1"), std::string_view::npos);
}

TEST_F(LuaLiveReloadTest, EditorDiagnosticsKeepTheFullLongProjectFilename)
{
    const size_t long_name_length = LongScriptStemLength();
    ASSERT_GT(long_name_length, 64u);
    const std::string filename = std::string(long_name_length, 'a') + ".lua";
    std::filesystem::rename(FirstPath, Root / filename);
    std::filesystem::rename(Root / "first.lua.meta", Root / (filename + ".meta"));
    const auto        entity = Entity(FirstId, 0.f, "first");
    const std::string source = "invalid lua !!!";
    std::ofstream(Root / filename, std::ios::trunc) << source;
    const auto project_sources = ZEngine::Gameplay::ReadLuaProjectSources(Vfs, Project.Manifest);
    ASSERT_EQ(project_sources.Catalog.Status, ZEngine::Gameplay::LuaProjectStatus::Loaded);
    EXPECT_EQ(project_sources.Find(project_sources.Catalog.ManifestUUID, "first"), source);
    EXPECT_EQ(project_sources.FindName(project_sources.Catalog.ManifestUUID, "first"), filename);
    ZEngine::Core::Memory::ArenaAllocator arena = {};
    Memory.MainArena.CreateSubArena(ZMega(LogArenaMegabytes), &arena);
    ZEngine::Logging::LoggerConfiguration configuration = {};
    configuration.OutputDirectory                       = std::filesystem::temp_directory_path().string();
    configuration.RingBufferSize                        = LogRingEntries;
    ZEngine::Logging::Logger::Initialize(&arena, configuration);
    char message[ZE_SCRIPT_LOG_MAX_BYTES + 1] = {};
    const auto cookie = ZEngine::Logging::Logger::AddEventHandler({[](void* context, const ZEngine::Logging::LogMessage& entry) {
        if (entry.Channel == ZEngine::Logging::LogChannel::GAME && entry.Level == ZEngine::Logging::LogLevel::ERR)
        {
            (void) ZEngine::Helpers::secure_strcpy(static_cast<char*>(context), ZE_SCRIPT_LOG_MAX_BYTES + 1, entry.Message);
        }
    }, message});
    ZEngine::Gameplay::LuaWorldSource cooked = {};
    cooked.Target                            = entity;
    cooked.Source                            = source;
    cooked.Script                            = FirstScript;
    auto* state                              = ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {&cooked, 1}, &Project, true);
    EXPECT_EQ(state, nullptr);
    delete state;
    ZEngine::Logging::Logger::RemoveEventHandler(cookie);
    ZEngine::Logging::Logger::Dispose();
    arena.Shutdown();
    EXPECT_NE(std::string_view(message).find(filename + ":1:"), std::string_view::npos) << message;
    EXPECT_NE(std::string_view(message).find("near 'lua'"), std::string_view::npos);
}

TEST_F(LuaLiveReloadTest, EditorReloadDiagnosticsKeepTheFullLongFilename)
{
    const size_t long_name_length = LongScriptStemLength();
    ASSERT_GT(long_name_length, 64u);
    const std::string filename    = std::string(long_name_length, 'r') + ".lua";
    const auto        source_path = Root / filename;
    std::filesystem::rename(FirstPath, source_path);
    std::filesystem::rename(Root / "first.lua.meta", Root / (filename + ".meta"));
    const auto                                                actor = Entity(FirstId, 0.f, "first");
    ZEngine::Helpers::Scope<ZEngine::Gameplay::LuaWorldState> state{ZEngine::Gameplay::PrepareLuaWorld(World, Actors, {}, &Project, true)};
    ASSERT_NE(state, nullptr);
    ASSERT_TRUE(state->Reload.Captured);
    ASSERT_TRUE(ZEngine::Gameplay::StartLuaWorld(*state, World));
    ZEngine::Core::Memory::ArenaAllocator arena = {};
    Memory.MainArena.CreateSubArena(ZMega(LogArenaMegabytes), &arena);
    ZEngine::Logging::LoggerConfiguration configuration = {};
    configuration.OutputDirectory                       = std::filesystem::temp_directory_path().string();
    configuration.RingBufferSize                        = LogRingEntries;
    ZEngine::Logging::Logger::Initialize(&arena, configuration);
    ZEngine::Logging::Logger::SetMinLevel(ZEngine::Logging::LogChannel::GAME, ZEngine::Logging::LogLevel::INFO);
    char message[ZE_SCRIPT_LOG_MAX_BYTES + 1] = {};
    const auto cookie = ZEngine::Logging::Logger::AddEventHandler({[](void* context, const ZEngine::Logging::LogMessage& entry) {
        if (entry.Channel == ZEngine::Logging::LogChannel::GAME && entry.Level == ZEngine::Logging::LogLevel::WARN)
        {
            (void) ZEngine::Helpers::secure_strcpy(static_cast<char*>(context), ZE_SCRIPT_LOG_MAX_BYTES + 1, entry.Message);
        }
    }, message});
    std::ofstream(source_path, std::ios::trunc) << "invalid lua !!!";
    LuaLiveReloadWatch                   watch = {.Revision = FirstChangedRevision};
    ZEngine::Gameplay::LuaLiveReloadPoll poll  = {.Project = Project, .IsCurrent = LuaLiveReloadCurrent, .Context = &watch, .WatchRevision = watch.Revision, .WatchCovered = true};
    ZEngine::Gameplay::MaintainLuaWorld(*state, World, poll);
    EXPECT_NE(std::string_view(message).find(filename + ":1:"), std::string_view::npos) << message;
    EXPECT_NE(std::string_view(message).find("near 'lua'"), std::string_view::npos);
    const auto read = [](ZEngine::Gameplay::LuaKey) { return ZEngine::Input::InputButtonState{}; };
    EXPECT_TRUE(ZEngine::Gameplay::StepLuaWorld(*state, World, 0.5f, read));
    EXPECT_FLOAT_EQ(Position(actor), 1.f);
    state.reset();
    ZEngine::Logging::Logger::RemoveEventHandler(cookie);
    ZEngine::Logging::Logger::Dispose();
    arena.Shutdown();
}
