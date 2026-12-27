#include <ZEngine/Core/VFS/VFSPath.h>
#include <ZEngine/Gameplay/LuaScriptBackend.h>
#include <ZEngine/Gameplay/ScriptBackendHost.h>
#include <gtest/gtest.h>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>

namespace
{
    constexpr size_t              DiagnosticCapacity       = 256;
    constexpr size_t              ReloadDiagnosticCapacity = 128;
    constexpr size_t              LastUUIDByte             = ZE_SCRIPT_UUID_SIZE - 1;
    constexpr size_t              ThirdInstanceIndex       = 2;
    constexpr ZE_ScriptInstanceId SecondInstanceId         = 8;
    constexpr ZE_ScriptInstanceId ThirdInstanceId          = 9;
    constexpr uint8_t             OtherAssetTag            = 2;
} // namespace

struct LuaBackendTestContext
{
    ZE_ScriptCallToken Token          = 17;
    ZE_ScriptVec3      Self           = {1.f, 0.f, 0.f};
    ZE_ScriptVec3      Target         = {2.f, 0.f, 0.f};
    ZE_ScriptVec3      Staged         = {};
    ZE_ScriptVec3      OtherStaged    = {};
    ZE_ScriptVec3      ThirdStaged    = {};
    char               Status[64]     = {};
    uint32_t           PositionWrites = 0;
    uint32_t           StatusWrites   = 0;
    uint32_t           RigidReads     = 0;
    uint32_t           LogCount       = 0;
    uint32_t           LogLevel       = 0;
    char               LogText[128]   = {};
};

template <size_t N>
static constexpr ZE_ScriptText LuaTestText(const char (&text)[N]) noexcept
{
    return {text, N - 1};
}

static bool LuaTestName(ZE_ScriptText text, std::string_view expected) noexcept
{
    return text.data && text.size == expected.size() && std::string_view{text.data, static_cast<size_t>(text.size)} == expected;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestNumber(void* opaque, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText field, double* output)
{
    const auto& context = *static_cast<LuaBackendTestContext*>(opaque);
    if (token != context.Token || instance != 7 || !output || !LuaTestName(field, "speed"))
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    *output = 3.0;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestReference(void* opaque, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText field, ZE_ScriptActorHandle* output)
{
    const auto& context = *static_cast<LuaBackendTestContext*>(opaque);
    if (token != context.Token || instance != 7 || !output || !LuaTestName(field, "target"))
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    *output = 6;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestAction(void* opaque, ZE_ScriptCallToken token, ZE_ScriptText action, ZE_ScriptActionValue* output)
{
    const auto& context = *static_cast<LuaBackendTestContext*>(opaque);
    if (token != context.Token || !output)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    *output = {};
    if (LuaTestName(action, "move"))
    {
        output->axis = 1.f;
        return ZE_SCRIPT_OK;
    }
    return ZE_SCRIPT_INVALID_ARGUMENT;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestPosition(void* opaque, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity, ZE_ScriptVec3* output)
{
    const auto& context = *static_cast<LuaBackendTestContext*>(opaque);
    if (token != context.Token || !output)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    if (entity == 5)
    {
        *output = context.Self;
        return ZE_SCRIPT_OK;
    }
    if (entity == 6)
    {
        *output = context.Target;
        return ZE_SCRIPT_OK;
    }
    if (entity == 8 || entity == 9)
    {
        *output = context.Self;
        return ZE_SCRIPT_OK;
    }
    return ZE_SCRIPT_INVALID_ARGUMENT;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestStagePosition(void* opaque, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity, const ZE_ScriptVec3* value)
{
    auto& context = *static_cast<LuaBackendTestContext*>(opaque);
    if (token != context.Token || (entity != 5 && entity != 8 && entity != 9) || !value)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    if (entity == 5)
    {
        context.Staged = *value;
    }
    else if (entity == 8)
    {
        context.OtherStaged = *value;
    }
    else
    {
        context.ThirdStaged = *value;
    }
    ++context.PositionWrites;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestStageStatus(void* opaque, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText text)
{
    auto& context = *static_cast<LuaBackendTestContext*>(opaque);
    if (token != context.Token || instance != 7 || !text.data || text.size >= sizeof(context.Status))
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    for (size_t i = 0; i < text.size; ++i)
    {
        context.Status[i] = text.data[i];
    }
    context.Status[text.size] = '\0';
    ++context.StatusWrites;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestLog(void* opaque, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, uint32_t level, ZE_ScriptText text)
{
    auto& context = *static_cast<LuaBackendTestContext*>(opaque);
    if ((token != context.Token && token != 0) || instance != 7 || !text.data || text.size >= sizeof(context.LogText))
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    for (size_t i = 0; i < text.size; ++i)
    {
        context.LogText[i] = text.data[i];
    }
    context.LogText[text.size] = '\0';
    context.LogLevel           = level;
    ++context.LogCount;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestTransform(void* opaque, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity, ZE_ScriptTransform* output)
{
    if (!output)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    *output = {};
    return LuaTestPosition(opaque, token, entity, &output->position);
}

static ZE_ScriptStatus ZE_SCRIPT_CALL LuaTestRigidBody(void* opaque, ZE_ScriptCallToken, ZE_ScriptActorHandle, ZE_ScriptRigidBody*)
{
    ++static_cast<LuaBackendTestContext*>(opaque)->RigidReads;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptHostAPI LuaTestHost(LuaBackendTestContext& context)
{
    ZE_ScriptHostAPI host = {};
    host.struct_size      = sizeof(host);
    host.abi_major        = ZE_SCRIPT_ABI_MAJOR;
    host.abi_minor        = ZE_SCRIPT_ABI_MINOR;
    host.context          = &context;
    host.read_number      = LuaTestNumber;
    host.read_reference   = LuaTestReference;
    host.read_action      = LuaTestAction;
    host.read_position    = LuaTestPosition;
    host.stage_position   = LuaTestStagePosition;
    host.stage_status     = LuaTestStageStatus;
    host.log              = LuaTestLog;
    host.read_transform   = LuaTestTransform;
    return host;
}

static ZE_ScriptInstanceDesc LuaTestInstance(const char* source, size_t size)
{
    ZE_ScriptInstanceDesc instance = {};
    instance.struct_size           = sizeof(instance);
    instance.instance              = 7;
    instance.actor                 = 5;
    instance.asset.bytes[15]       = 1;
    instance.behavior              = LuaTestText("move");
    instance.code_format           = LuaTestText(ZE_LUA_SCRIPT_FORMAT);
    instance.code                  = {reinterpret_cast<const uint8_t*>(source), size};
    return instance;
}

static ZE_ScriptWorldDesc LuaTestWorld(const ZE_ScriptInstanceDesc* instance)
{
    ZE_ScriptWorldDesc world = {};
    world.struct_size        = sizeof(world);
    world.world              = 1;
    world.instances          = instance;
    world.instance_count     = instance ? 1 : 0;
    return world;
}

static ZE_ScriptStepDesc LuaTestStep()
{
    ZE_ScriptStepDesc step = {};
    step.struct_size       = sizeof(step);
    step.token             = 17;
    step.instance          = 7;
    step.delta_seconds     = 0.5f;
    return step;
}

TEST(LuaScriptBackendTest, ExecutesEntityScriptThroughTypedHostServices)
{
    char               source[] = "return {on_fixed_update = function(self, dt) local t = self:get_component('Transform'); local r = self.references.target:get_component('Transform'); t:set_position(t.position.x + self.fields.speed * self.actions.move * dt + r.position.x, t.position.y, t.position.z); self:set_status(self.bindings.move[2]) end}";
    ZE_ScriptFieldDesc fields[] = {
        {sizeof(ZE_ScriptFieldDesc), ZE_SCRIPT_FIELD_NUMBER,  LuaTestText("speed")},
        {sizeof(ZE_ScriptFieldDesc),  ZE_SCRIPT_FIELD_ACTOR, LuaTestText("target")},
    };
    ZE_ScriptActionDesc action                   = {};
    action.struct_size                           = sizeof(action);
    action.name                                  = LuaTestText("move");
    action.positive_key                          = LuaTestText("D");
    action.negative_key                          = LuaTestText("A");
    auto instance                                = LuaTestInstance(source, sizeof(source) - 1);
    instance.fields                              = fields;
    instance.field_count                         = 2;
    auto world                                   = LuaTestWorld(&instance);
    world.actions                                = &action;
    world.action_count                           = 1;
    LuaBackendTestContext                context = {};
    const auto                           host    = LuaTestHost(context);
    ZEngine::Gameplay::ScriptBackendHost backend = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    source[0] = '\0'; // The backend compiled the borrowed bytes during Prepare.
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Update(LuaTestStep()), ZE_SCRIPT_OK);
    EXPECT_EQ(context.PositionWrites, 1u);
    EXPECT_FLOAT_EQ(context.Staged.x, 4.5f);
    EXPECT_EQ(context.StatusWrites, 1u);
    EXPECT_STREQ(context.Status, "D");
    EXPECT_FLOAT_EQ(context.Self.x, 1.f); // The host owns publication.
}

TEST(LuaScriptBackendTest, RejectsShortHostTablesAndLegacyCallbacks)
{
    static constexpr char source[]               = "return {}";
    const auto            instance               = LuaTestInstance(source, sizeof(source) - 1);
    const auto            world                  = LuaTestWorld(&instance);
    LuaBackendTestContext context                = {};
    auto                  host                   = LuaTestHost(context);
    host.struct_size                             = offsetof(ZE_ScriptHostAPI, read_rigid_body);
    ZEngine::Gameplay::ScriptBackendHost backend = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Prepare(host, world), ZE_SCRIPT_INVALID_ARGUMENT);

    static constexpr char legacy[]     = "return function() return 0 end";
    const auto            old_instance = LuaTestInstance(legacy, sizeof(legacy) - 1);
    const auto            old_world    = LuaTestWorld(&old_instance);
    host                               = LuaTestHost(context);
    ASSERT_EQ(backend.Prepare(host, old_world), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Activate(), ZE_SCRIPT_BACKEND_ERROR);
}

TEST(LuaScriptBackendTest, KeepsPerInstanceStateIndependentAcrossAbiCalls)
{
    static constexpr char source[]               = "local count = 0 return {on_fixed_update = function(self) count = count + 1; self:get_component('Transform'):set_position(count, 0, 0) end}";
    ZE_ScriptInstanceDesc instances[]            = {LuaTestInstance(source, sizeof(source) - 1), LuaTestInstance(source, sizeof(source) - 1)};
    instances[1].instance                        = SecondInstanceId;
    instances[1].actor                           = SecondInstanceId;
    ZE_ScriptActionDesc action                   = {};
    action.struct_size                           = sizeof(action);
    action.name                                  = LuaTestText("move");
    action.positive_key                          = LuaTestText("D");
    action.negative_key                          = LuaTestText("A");
    auto world                                   = LuaTestWorld(instances);
    world.instance_count                         = 2;
    world.actions                                = &action;
    world.action_count                           = 1;
    LuaBackendTestContext                context = {};
    const auto                           host    = LuaTestHost(context);
    ZEngine::Gameplay::ScriptBackendHost backend = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    auto step = LuaTestStep();
    ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
    EXPECT_FLOAT_EQ(context.Staged.x, 1.f);
    ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
    EXPECT_FLOAT_EQ(context.Staged.x, 2.f);
    step.instance = 8;
    ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
    EXPECT_FLOAT_EQ(context.OtherStaged.x, 1.f);
}

TEST(LuaScriptBackendTest, InvalidScriptDoesNotPublishAWorld)
{
    static constexpr char                source[]    = "not valid lua !!!";
    const auto                           instance    = LuaTestInstance(source, sizeof(source) - 1);
    const auto                           world       = LuaTestWorld(&instance);
    LuaBackendTestContext                context     = {};
    const auto                           host        = LuaTestHost(context);
    char                                 message[64] = {};
    ZE_ScriptDiagnostic                  diagnostic  = {.struct_size = sizeof(diagnostic), .data = message, .capacity = sizeof(message)};
    ZEngine::Gameplay::ScriptBackendHost backend     = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Prepare(host, world, &diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_GT(diagnostic.size, 0u);
    EXPECT_NE(std::string_view(message).find("component:move:1"), std::string_view::npos);
    EXPECT_EQ(backend.Activate(), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(context.PositionWrites, 0u);
}

TEST(LuaScriptBackendTest, MissingLogServiceFailsClearly)
{
    static constexpr char source[]               = "return {on_fixed_update = function(self) log.info('hello') end}";
    const auto            instance               = LuaTestInstance(source, sizeof(source) - 1);
    const auto            world                  = LuaTestWorld(&instance);
    LuaBackendTestContext context                = {};
    auto                  host                   = LuaTestHost(context);
    host.log                                     = nullptr;
    ZEngine::Gameplay::ScriptBackendHost backend = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Update(LuaTestStep()), ZE_SCRIPT_BACKEND_ERROR);
}

TEST(LuaScriptBackendTest, EmptyWorldCanActivateAndRelease)
{
    const auto                           world   = LuaTestWorld(nullptr);
    LuaBackendTestContext                context = {};
    const auto                           host    = LuaTestHost(context);
    ZEngine::Gameplay::ScriptBackendHost backend = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Activate(), ZE_SCRIPT_OK);
}

TEST(LuaScriptBackendTest, LogsThroughHostAndRetainsLuaFailureDiagnostic)
{
    static constexpr char                source[] = "return {on_fixed_update = function(self) log.warn('pickup ready'); local x = nil + 1 end}";
    const auto                           instance = LuaTestInstance(source, sizeof(source) - 1);
    const auto                           world    = LuaTestWorld(&instance);
    LuaBackendTestContext                context  = {};
    const auto                           host     = LuaTestHost(context);
    ZEngine::Gameplay::ScriptBackendHost backend  = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    char                message[DiagnosticCapacity] = {};
    ZE_ScriptDiagnostic diagnostic                  = {.struct_size = sizeof(diagnostic), .data = message, .capacity = sizeof(message)};
    EXPECT_EQ(backend.Update(LuaTestStep(), &diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_EQ(context.LogCount, 1u);
    EXPECT_EQ(context.LogLevel, ZE_SCRIPT_LOG_WARN);
    EXPECT_STREQ(context.LogText, "pickup ready");
    EXPECT_NE(std::string_view(message).find("component:move:1"), std::string_view::npos);
    EXPECT_EQ(context.PositionWrites, 0u);
}

struct LuaReloadValidation
{
    ZEngine::Gameplay::ScriptBackendHost* ResetHost         = nullptr;
    uint32_t                              Calls             = 0;
    bool                                  RejectPublication = false;
};

static bool ValidateLuaReload(void* opaque, const ZE_ScriptReloadRequest&) noexcept
{
    auto& state = *static_cast<LuaReloadValidation*>(opaque);
    ++state.Calls;
    if (state.ResetHost && state.Calls == 2)
    {
        state.ResetHost->Reset();
    }
    return !state.RejectPublication || state.Calls != 2;
}

static ZE_ScriptReloadRequest LuaReloadRequest(const char* code, size_t size, uint64_t generation)
{
    ZE_ScriptReloadRequest request    = {};
    request.struct_size               = sizeof(request);
    request.world                     = 1;
    request.request_generation        = generation;
    request.source_revision           = generation;
    request.asset.bytes[LastUUIDByte] = 1;
    request.code_format               = LuaTestText(ZE_LUA_SCRIPT_FORMAT);
    request.code                      = {reinterpret_cast<const uint8_t*>(code), size};
    return request;
}

TEST(LuaScriptBackendTest, ReloadIsAtomicAndOnlyResetsAffectedInstances)
{
    static constexpr char original[]                        = "local count = 0 return {on_fixed_update = function(self) count = count + 1; self:get_component('Transform'):set_position(count, 0, 0) end}";
    static constexpr char invalid[]                         = "invalid lua !!!";
    static constexpr char bad_start[]                       = "local x = nil + 1 return {}";
    static constexpr char changed_descriptor[]              = "return function() return 0 end";
    static constexpr char replacement[]                     = "local count = 100 return {on_fixed_update = function(self) count = count + 1; self:get_component('Transform'):set_position(count, 0, 0) end}";
    ZE_ScriptInstanceDesc instances[]                       = {LuaTestInstance(original, sizeof(original) - 1), LuaTestInstance(original, sizeof(original) - 1), LuaTestInstance(original, sizeof(original) - 1)};
    instances[1].instance                                   = SecondInstanceId;
    instances[1].actor                                      = SecondInstanceId;
    instances[ThirdInstanceIndex].instance                  = ThirdInstanceId;
    instances[ThirdInstanceIndex].actor                     = ThirdInstanceId;
    instances[ThirdInstanceIndex].asset.bytes[LastUUIDByte] = OtherAssetTag;
    auto world                                              = LuaTestWorld(instances);
    world.instance_count                                    = std::size(instances);
    LuaBackendTestContext                context            = {};
    const auto                           host               = LuaTestHost(context);
    ZEngine::Gameplay::ScriptBackendHost backend            = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    auto step = LuaTestStep();
    for (int pass = 0; pass < 2; ++pass)
    {
        for (ZE_ScriptInstanceId id = 7; id <= 9; ++id)
        {
            step.instance = id;
            ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
        }
    }
    LuaReloadValidation validation                               = {};
    char                reload_message[ReloadDiagnosticCapacity] = {};
    ZE_ScriptDiagnostic reload_diagnostic                        = {.struct_size = sizeof(reload_diagnostic), .data = reload_message, .capacity = sizeof(reload_message)};
    EXPECT_EQ(backend.Reload(LuaReloadRequest(invalid, sizeof(invalid) - 1, 1), ValidateLuaReload, &validation, &reload_diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_NE(std::string_view(reload_message).find("component:move:1"), std::string_view::npos);
    validation = {};
    EXPECT_EQ(backend.Reload(LuaReloadRequest(bad_start, sizeof(bad_start) - 1, 2), ValidateLuaReload, &validation), ZE_SCRIPT_BACKEND_ERROR);
    validation = {};
    EXPECT_EQ(backend.Reload(LuaReloadRequest(changed_descriptor, sizeof(changed_descriptor) - 1, 3), ValidateLuaReload, &validation), ZE_SCRIPT_BACKEND_ERROR);
    validation = {.RejectPublication = true};
    EXPECT_EQ(backend.Reload(LuaReloadRequest(replacement, sizeof(replacement) - 1, 4), ValidateLuaReload, &validation), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(validation.Calls, 2u);
    step.instance = 7;
    ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
    EXPECT_FLOAT_EQ(context.Staged.x, 3.f);
    step.instance = 8;
    ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
    EXPECT_FLOAT_EQ(context.OtherStaged.x, 3.f);
    validation = {};
    ASSERT_EQ(backend.Reload(LuaReloadRequest(replacement, sizeof(replacement) - 1, 5), ValidateLuaReload, &validation), ZE_SCRIPT_OK);
    EXPECT_EQ(validation.Calls, 2u);
    EXPECT_EQ(backend.Reload(LuaReloadRequest(replacement, sizeof(replacement) - 1, 5), ValidateLuaReload, &validation), ZE_SCRIPT_INVALID_ARGUMENT);
    step.instance = 7;
    ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
    EXPECT_FLOAT_EQ(context.Staged.x, 101.f);
    step.instance = 8;
    ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
    EXPECT_FLOAT_EQ(context.OtherStaged.x, 101.f);
    step.instance = 9;
    ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
    EXPECT_FLOAT_EQ(context.ThirdStaged.x, 3.f);
}

TEST(LuaScriptBackendTest, StopDuringCandidateValidationCancelsPublication)
{
    static constexpr char                source[]      = "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(1, 0, 0) end}";
    static constexpr char                replacement[] = "return {on_fixed_update = function(self) self:get_component('Transform'):set_position(9, 0, 0) end}";
    const auto                           instance      = LuaTestInstance(source, sizeof(source) - 1);
    const auto                           world         = LuaTestWorld(&instance);
    LuaBackendTestContext                context       = {};
    const auto                           host          = LuaTestHost(context);
    ZEngine::Gameplay::ScriptBackendHost backend       = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    LuaReloadValidation validation = {.ResetHost = &backend};
    EXPECT_EQ(backend.Reload(LuaReloadRequest(replacement, sizeof(replacement) - 1, 1), ValidateLuaReload, &validation), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(backend.Update(LuaTestStep()), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(context.PositionWrites, 0u);
}

TEST(LuaScriptBackendTest, StartupLogsArePublishedOnlyForAcceptedGenerations)
{
    static constexpr char                source[]      = "log.info('initial'); return {}";
    static constexpr char                replacement[] = "log.warn('replacement'); return {}";
    static constexpr char                failing[]     = "log.error('discarded'); local x = nil + 1; return {}";
    const auto                           instance      = LuaTestInstance(source, sizeof(source) - 1);
    const auto                           world         = LuaTestWorld(&instance);
    LuaBackendTestContext                context       = {};
    const auto                           host          = LuaTestHost(context);
    ZEngine::Gameplay::ScriptBackendHost backend       = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    EXPECT_EQ(context.LogCount, 1u);
    EXPECT_STREQ(context.LogText, "initial");
    LuaReloadValidation validation = {.RejectPublication = true};
    EXPECT_EQ(backend.Reload(LuaReloadRequest(replacement, sizeof(replacement) - 1, 1), ValidateLuaReload, &validation), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(context.LogCount, 1u);
    validation = {};
    EXPECT_EQ(backend.Reload(LuaReloadRequest(failing, sizeof(failing) - 1, 2), ValidateLuaReload, &validation), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_EQ(context.LogCount, 1u);
    validation = {};
    ASSERT_EQ(backend.Reload(LuaReloadRequest(replacement, sizeof(replacement) - 1, 3), ValidateLuaReload, &validation), ZE_SCRIPT_OK);
    EXPECT_EQ(context.LogCount, 2u);
    EXPECT_EQ(context.LogLevel, ZE_SCRIPT_LOG_WARN);
    EXPECT_STREQ(context.LogText, "replacement");
}

TEST(LuaScriptBackendTest, ActualSourceNameSurvivesErrorsAndReload)
{
    static constexpr char invalid[]                                  = "not valid lua !!!";
    static constexpr char original[]                                 = "return {}";
    auto                  instance                                   = LuaTestInstance(invalid, sizeof(invalid) - 1);
    auto                  world                                      = LuaTestWorld(&instance);
    const ZE_ScriptText   initial_name                               = LuaTestText("player.lua");
    world.source_names                                               = &initial_name;
    LuaBackendTestContext                context                     = {};
    const auto                           host                        = LuaTestHost(context);
    char                                 message[DiagnosticCapacity] = {};
    ZE_ScriptDiagnostic                  diagnostic                  = {.struct_size = sizeof(diagnostic), .data = message, .capacity = sizeof(message)};
    ZEngine::Gameplay::ScriptBackendHost backend                     = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Prepare(host, world, &diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_NE(std::string_view(message).find("player.lua:1"), std::string_view::npos);
    instance = LuaTestInstance(original, sizeof(original) - 1);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    LuaReloadValidation validation = {};
    auto                request    = LuaReloadRequest(invalid, sizeof(invalid) - 1, 1);
    request.source_name            = LuaTestText("renamed.lua");
    EXPECT_EQ(backend.Reload(request, ValidateLuaReload, &validation, &diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_NE(std::string_view(message).find("renamed.lua:1"), std::string_view::npos);
}

TEST(LuaScriptBackendTest, LongUtf8FilenameIsPreservedForLoadAndRuntimeErrors)
{
    constexpr size_t  PrefixBeforeSplitCodepoint = 58;
    constexpr size_t  SuffixLength               = 191;
    const std::string filename                   = std::string(PrefixBeforeSplitCodepoint, 'a') + "é" + std::string(SuffixLength, 'b') + ".lua";
    ASSERT_EQ(filename.size() + 1, ZEngine::Core::VFS::VFS_MAX_PATH);
    static constexpr char invalid[]                                           = "not valid lua !!!";
    static constexpr char runtime_error[]                                     = "return {on_fixed_update = function(self)\n local x = nil + 1\nend}";
    auto                  instance                                            = LuaTestInstance(invalid, sizeof(invalid) - 1);
    auto                  world                                               = LuaTestWorld(&instance);
    const ZE_ScriptText   source_name                                         = {filename.data(), filename.size()};
    world.source_names                                                        = &source_name;
    LuaBackendTestContext                context                              = {};
    const auto                           host                                 = LuaTestHost(context);
    char                                 message[ZE_SCRIPT_LOG_MAX_BYTES + 1] = {};
    ZE_ScriptDiagnostic                  diagnostic                           = {.struct_size = sizeof(diagnostic), .data = message, .capacity = sizeof(message)};
    ZEngine::Gameplay::ScriptBackendHost backend                              = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Prepare(host, world, &diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_NE(std::string_view(message).find(filename + ":1:"), std::string_view::npos);
    EXPECT_EQ(diagnostic.size, diagnostic.required);
    constexpr size_t    SmallDiagnosticCapacity                = 8;
    char                small_message[SmallDiagnosticCapacity] = {};
    ZE_ScriptDiagnostic small                                  = {.struct_size = sizeof(small), .data = small_message, .capacity = sizeof(small_message)};
    EXPECT_EQ(backend.Prepare(host, world, &small), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_EQ(small.required, diagnostic.required);
    EXPECT_EQ(small.size, sizeof(small_message) - 1);
    instance = LuaTestInstance(runtime_error, sizeof(runtime_error) - 1);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Update(LuaTestStep(), &diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_NE(std::string_view(message).find(filename + ":2:"), std::string_view::npos);
}

TEST(LuaScriptBackendTest, LongRenamedFilenameIsPreservedForReloadAndLaterErrors)
{
    constexpr size_t                     LongNameLength                       = 230;
    constexpr uint64_t                   SuccessfulReloadGeneration           = 2;
    const std::string                    filename                             = std::string(LongNameLength, 'r') + ".lua";
    static constexpr char                original[]                           = "return {}";
    static constexpr char                invalid[]                            = "invalid lua !!!";
    static constexpr char                runtime_error[]                      = "return {on_fixed_update = function(self)\n local x = nil + 1\nend}";
    const auto                           instance                             = LuaTestInstance(original, sizeof(original) - 1);
    const auto                           world                                = LuaTestWorld(&instance);
    LuaBackendTestContext                context                              = {};
    const auto                           host                                 = LuaTestHost(context);
    char                                 message[ZE_SCRIPT_LOG_MAX_BYTES + 1] = {};
    ZE_ScriptDiagnostic                  diagnostic                           = {.struct_size = sizeof(diagnostic), .data = message, .capacity = sizeof(message)};
    ZEngine::Gameplay::ScriptBackendHost backend                              = {};
    ASSERT_EQ(backend.Admit(ZE_QueryLuaScriptBackend), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, world), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    LuaReloadValidation validation = {};
    auto                request    = LuaReloadRequest(invalid, sizeof(invalid) - 1, 1);
    request.source_name            = {filename.data(), filename.size()};
    EXPECT_EQ(backend.Reload(request, ValidateLuaReload, &validation, &diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_NE(std::string_view(message).find(filename + ":1:"), std::string_view::npos);
    validation          = {};
    request             = LuaReloadRequest(runtime_error, sizeof(runtime_error) - 1, SuccessfulReloadGeneration);
    request.source_name = {filename.data(), filename.size()};
    ASSERT_EQ(backend.Reload(request, ValidateLuaReload, &validation, &diagnostic), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Update(LuaTestStep(), &diagnostic), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_NE(std::string_view(message).find(filename + ":2:"), std::string_view::npos);
}
