#include <ZEngine/Gameplay/ScriptBackendHost.h>
#include <gtest/gtest.h>
#include <tests/script_backend/FakeBackend.h>
#include <cstddef>
#include <limits>
#include <string_view>

struct ScriptBackendServiceObservation
{
    ZE_ScriptCallToken Token    = 0;
    uint64_t           Entity   = 0;
    ZE_ScriptVec3      Position = {};
    uint32_t           Reads    = 0;
    uint32_t           Writes   = 0;
};

static ZE_ScriptStatus ZE_SCRIPT_CALL ReadNumber(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText field, double* output)
{
    auto* observation = static_cast<ScriptBackendServiceObservation*>(context);
    if (!observation || !output || token != observation->Token || instance != 7 || !field.data || std::string_view(field.data, static_cast<size_t>(field.size)) != "speed")
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    ++observation->Reads;
    *output = 3.0;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL StagePosition(void* context, ZE_ScriptCallToken token, uint64_t entity, const ZE_ScriptVec3* position)
{
    auto* observation = static_cast<ScriptBackendServiceObservation*>(context);
    if (!observation || !position || token != observation->Token || entity != 9)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    observation->Entity   = entity;
    observation->Position = *position;
    ++observation->Writes;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptHostAPI MakeHost(ScriptBackendServiceObservation* observation)
{
    ZE_ScriptHostAPI host = {};
    host.struct_size      = sizeof(host);
    host.abi_major        = ZE_SCRIPT_ABI_MAJOR;
    host.abi_minor        = ZE_SCRIPT_ABI_MINOR;
    host.context          = observation;
    host.read_number      = ReadNumber;
    host.stage_position   = StagePosition;
    return host;
}

static ZE_ScriptWorldDesc MakeWorld()
{
    static const uint8_t            code[]   = {'g', 'o'};
    static const ZE_ScriptFieldDesc fields[] = {
        {sizeof(ZE_ScriptFieldDesc), ZE_SCRIPT_FIELD_NUMBER, {"speed", 5}}
    };
    static const ZE_ScriptInstanceDesc instance = [] {
        ZE_ScriptInstanceDesc value = {};
        value.struct_size           = sizeof(value);
        value.instance              = 7;
        value.actor                 = 9;
        value.asset.bytes[15]       = 1;
        value.behavior              = {"move", 4};
        value.code_format           = {"fixture", 7};
        value.code                  = {code, sizeof(code)};
        value.fields                = fields;
        value.field_count           = 1;
        return value;
    }();
    ZE_ScriptWorldDesc desc = {};
    desc.struct_size        = sizeof(desc);
    desc.world              = 42;
    desc.instances          = &instance;
    desc.instance_count     = 1;
    return desc;
}

static ZE_ScriptStepDesc MakeStep(ZE_ScriptCallToken token)
{
    ZE_ScriptStepDesc step = {};
    step.struct_size       = sizeof(step);
    step.token             = token;
    step.instance          = 7;
    step.delta_seconds     = 0.5f;
    return step;
}

TEST(ScriptBackendHostTest, CAndCppAgreeOnAbiLayout)
{
    EXPECT_EQ(FakeBackendLayout(0), sizeof(ZE_ScriptBackendAPI));
    EXPECT_EQ(FakeBackendLayout(1), alignof(ZE_ScriptBackendAPI));
    EXPECT_EQ(FakeBackendLayout(2), offsetof(ZE_ScriptBackendAPI, create_world));
    EXPECT_EQ(FakeBackendLayout(3), offsetof(ZE_ScriptBackendAPI, destroy_world));
    EXPECT_EQ(FakeBackendLayout(4), offsetof(ZE_ScriptBackendAPI, plan_reload));
    EXPECT_EQ(FakeBackendLayout(5), sizeof(ZE_ScriptHostAPI));
    EXPECT_EQ(FakeBackendLayout(6), offsetof(ZE_ScriptHostAPI, read_number));
    EXPECT_EQ(FakeBackendLayout(7), sizeof(ZE_ScriptWorldDesc));
    EXPECT_EQ(FakeBackendLayout(8), sizeof(ZE_ScriptStepDesc));
    EXPECT_EQ(FakeBackendLayout(9), sizeof(ZE_ScriptInstanceDesc));
    EXPECT_EQ(FakeBackendLayout(10), offsetof(ZE_ScriptInstanceDesc, code));
}

TEST(ScriptBackendHostTest, RunsSeparatelyCompiledCBackendAndHostServices)
{
    FakeBackendReset(FAKE_BACKEND_VALID);
    ScriptBackendServiceObservation observation = {.Token = 11};
    const auto                      host        = MakeHost(&observation);
    const auto                      desc        = MakeWorld();
    const auto                      step        = MakeStep(observation.Token);
    {
        ZEngine::Gameplay::ScriptBackendHost backend = {};
        EXPECT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_INVALID_STATE);
        ASSERT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
        EXPECT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_INVALID_STATE);
        ASSERT_EQ(backend.Prepare(MakeHost(&observation), desc), ZE_SCRIPT_OK);
        EXPECT_EQ(backend.Update(step), ZE_SCRIPT_INVALID_STATE);
        ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
        EXPECT_EQ(backend.Activate(), ZE_SCRIPT_INVALID_STATE);
        ASSERT_EQ(backend.Update(step), ZE_SCRIPT_OK);
        EXPECT_EQ(observation.Reads, 1u);
        EXPECT_EQ(observation.Writes, 1u);
        EXPECT_EQ(observation.Entity, 9u);
        EXPECT_FLOAT_EQ(observation.Position.x, 1.5f);
    }
    EXPECT_EQ(FakeBackendCreated(), 1u);
    EXPECT_EQ(FakeBackendActivated(), 1u);
    EXPECT_EQ(FakeBackendUpdated(), 1u);
    EXPECT_EQ(FakeBackendDestroyed(), 1u);
}

TEST(ScriptBackendHostTest, NegotiatesOnlyCompleteCompatibleFunctionTables)
{
    const uint32_t invalid_modes[] = {FAKE_BACKEND_TRUNCATED, FAKE_BACKEND_WRONG_MAJOR, FAKE_BACKEND_NEWER_MINOR, FAKE_BACKEND_MISSING_CALLBACK, FAKE_BACKEND_PARTIAL_RELOAD};
    for (const uint32_t mode : invalid_modes)
    {
        FakeBackendReset(mode);
        ZEngine::Gameplay::ScriptBackendHost backend = {};
        EXPECT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_INCOMPATIBLE_ABI) << mode;
        EXPECT_EQ(FakeBackendCreated(), 0u);
    }
    FakeBackendReset(FAKE_BACKEND_REQUIRED_PREFIX);
    ZEngine::Gameplay::ScriptBackendHost backend = {};
    EXPECT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
}

TEST(ScriptBackendHostTest, ReleasesPreparedWorldWithoutActivationAndCanPrepareAnother)
{
    FakeBackendReset(FAKE_BACKEND_VALID);
    ScriptBackendServiceObservation      observation = {};
    const auto                           host        = MakeHost(&observation);
    const auto                           desc        = MakeWorld();
    ZEngine::Gameplay::ScriptBackendHost backend     = {};
    ASSERT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_OK);
    backend.Reset();
    EXPECT_EQ(FakeBackendActivated(), 0u);
    EXPECT_EQ(FakeBackendDestroyed(), 1u);
    EXPECT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_OK);
    backend.Reset();
    EXPECT_EQ(FakeBackendDestroyed(), 2u);
}

TEST(ScriptBackendHostTest, CleansUpBackendWorldReturnedOnFailedPreparation)
{
    FakeBackendReset(FAKE_BACKEND_CREATE_FAIL);
    ScriptBackendServiceObservation      observation = {};
    const auto                           host        = MakeHost(&observation);
    const auto                           desc        = MakeWorld();
    ZEngine::Gameplay::ScriptBackendHost backend     = {};
    ASSERT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_EQ(FakeBackendCreated(), 1u);
    EXPECT_EQ(FakeBackendDestroyed(), 1u);
    EXPECT_EQ(backend.Activate(), ZE_SCRIPT_INVALID_STATE);
}

TEST(ScriptBackendHostTest, RejectsSuccessWithoutAWorld)
{
    FakeBackendReset(FAKE_BACKEND_NULL_WORLD);
    ScriptBackendServiceObservation      observation = {};
    const auto                           host        = MakeHost(&observation);
    const auto                           desc        = MakeWorld();
    ZEngine::Gameplay::ScriptBackendHost backend     = {};
    ASSERT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_BACKEND_ERROR);
    EXPECT_EQ(FakeBackendDestroyed(), 0u);
}

TEST(ScriptBackendHostTest, FailedActivationOrUpdatePreventsFurtherCallsUntilReset)
{
    const uint32_t modes[] = {FAKE_BACKEND_ACTIVATE_FAIL, FAKE_BACKEND_UPDATE_FAIL};
    for (const uint32_t mode : modes)
    {
        FakeBackendReset(mode);
        ScriptBackendServiceObservation      observation = {.Token = 11};
        const auto                           host        = MakeHost(&observation);
        const auto                           desc        = MakeWorld();
        const auto                           step        = MakeStep(observation.Token);
        ZEngine::Gameplay::ScriptBackendHost backend     = {};
        ASSERT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
        ASSERT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_OK);
        if (mode == FAKE_BACKEND_ACTIVATE_FAIL)
        {
            EXPECT_EQ(backend.Activate(), ZE_SCRIPT_BACKEND_ERROR);
            EXPECT_EQ(backend.Activate(), ZE_SCRIPT_INVALID_STATE);
        }
        else
        {
            ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
            EXPECT_EQ(backend.Update(step), ZE_SCRIPT_BACKEND_ERROR);
            EXPECT_EQ(backend.Update(step), ZE_SCRIPT_INVALID_STATE);
        }
        backend.Reset();
        EXPECT_EQ(FakeBackendDestroyed(), 1u);
    }
}

TEST(ScriptBackendHostTest, RejectsInvalidWorldAndStepDescriptions)
{
    FakeBackendReset(FAKE_BACKEND_VALID);
    ScriptBackendServiceObservation      observation = {.Token = 11};
    auto                                 host        = MakeHost(&observation);
    auto                                 desc        = MakeWorld();
    auto                                 step        = MakeStep(observation.Token);
    ZEngine::Gameplay::ScriptBackendHost backend     = {};
    EXPECT_EQ(backend.Admit(nullptr), ZE_SCRIPT_INVALID_ARGUMENT);
    ASSERT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
    host.abi_major += 1;
    EXPECT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_INVALID_ARGUMENT);
    host.abi_major = ZE_SCRIPT_ABI_MAJOR;
    desc.world     = 0;
    EXPECT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_INVALID_ARGUMENT);
    desc.world            = 42;
    const auto* instances = desc.instances;
    desc.instances        = nullptr;
    EXPECT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_INVALID_ARGUMENT);
    desc.instances = instances;
    ASSERT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    step.token = 0;
    EXPECT_EQ(backend.Update(step), ZE_SCRIPT_INVALID_ARGUMENT);
    step.token         = observation.Token;
    step.delta_seconds = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(backend.Update(step), ZE_SCRIPT_INVALID_ARGUMENT);
    EXPECT_EQ(FakeBackendUpdated(), 0u);
}

TEST(ScriptBackendHostTest, RetiredOrUnknownInstancesNeverReachBackendUpdates)
{
    FakeBackendReset(FAKE_BACKEND_VALID);
    ScriptBackendServiceObservation      observation = {.Token = 11};
    ZEngine::Gameplay::ScriptBackendHost backend     = {};
    ASSERT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Prepare(MakeHost(&observation), MakeWorld()), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
    auto step     = MakeStep(observation.Token);
    step.instance = 8;
    EXPECT_EQ(backend.Update(step), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(backend.Frame(step), ZE_SCRIPT_INVALID_STATE);
    step.instance = 7;
    ASSERT_EQ(backend.Frame(step), ZE_SCRIPT_OK);
    ASSERT_EQ(backend.Stop(step), ZE_SCRIPT_OK);
    EXPECT_EQ(backend.Update(step), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(backend.Frame(step), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(backend.Stop(step), ZE_SCRIPT_INVALID_STATE);
    EXPECT_EQ(FakeBackendUpdated(), 1u);
}

static bool AcceptReload(void*, const ZE_ScriptReloadRequest&) noexcept
{
    return true;
}

TEST(ScriptBackendHostTest, ValidatesBackendAffectedSetsAndDiscardsFailedCandidates)
{
    const uint32_t modes[] = {FAKE_BACKEND_RELOAD_VALID, FAKE_BACKEND_RELOAD_OMITS, FAKE_BACKEND_RELOAD_DUPLICATE, FAKE_BACKEND_RELOAD_UNKNOWN, FAKE_BACKEND_RELOAD_FAIL, FAKE_BACKEND_RELOAD_CHANGED};
    for (const auto mode : modes)
    {
        FakeBackendReset(mode);
        ScriptBackendServiceObservation observation  = {};
        const auto                      host         = MakeHost(&observation);
        auto                            desc         = MakeWorld();
        ZE_ScriptInstanceDesc           instances[]  = {*desc.instances, *desc.instances, *desc.instances};
        instances[1].instance                        = 8;
        instances[2].instance                        = 9;
        instances[2].asset.bytes[15]                 = 2;
        desc.instances                               = instances;
        desc.instance_count                          = 3;
        ZEngine::Gameplay::ScriptBackendHost backend = {};
        ASSERT_EQ(backend.Admit(FakeBackendQuery), ZE_SCRIPT_OK);
        ASSERT_EQ(backend.Prepare(host, desc), ZE_SCRIPT_OK);
        ASSERT_EQ(backend.Activate(), ZE_SCRIPT_OK);
        static constexpr uint8_t code[]  = {'g', 'o'};
        ZE_ScriptReloadRequest   request = {};
        request.struct_size              = sizeof(request);
        request.world                    = desc.world;
        request.request_generation       = 1;
        request.source_revision          = 1;
        request.asset                    = instances[0].asset;
        request.code_format              = {"fixture", 7};
        request.code                     = {code, sizeof(code)};
        const auto status                = backend.Reload(request, AcceptReload, nullptr);
        EXPECT_EQ(status, mode == FAKE_BACKEND_RELOAD_VALID ? ZE_SCRIPT_OK : ZE_SCRIPT_BACKEND_ERROR) << mode;
        EXPECT_EQ(FakeBackendReleasedPlans(), 1u) << mode;
        EXPECT_EQ(FakeBackendPublished(), mode == FAKE_BACKEND_RELOAD_VALID ? 1u : 0u) << mode;
        EXPECT_EQ(FakeBackendCollected(), mode == FAKE_BACKEND_RELOAD_VALID ? 1u : 0u) << mode;
        EXPECT_EQ(FakeBackendDiscarded(), mode == FAKE_BACKEND_RELOAD_FAIL || mode == FAKE_BACKEND_RELOAD_CHANGED ? 1u : 0u) << mode;
    }
}
