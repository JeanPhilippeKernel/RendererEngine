#include "FakeBackend.h"
#include <stddef.h>

struct FakeScriptBackendWorld
{
    const ZE_ScriptHostAPI* host;
    ZE_ScriptWorldId        world;
};

static struct FakeScriptBackendWorld  g_world     = {0};
static uint32_t                       g_mode      = 0;
static uint32_t                       g_created   = 0;
static uint32_t                       g_activated = 0;
static uint32_t                       g_updated   = 0;
static uint32_t                       g_destroyed = 0;
static uint32_t                       g_live      = 0;
static uint32_t                       g_published = 0;
static uint32_t                       g_discarded = 0;
static uint32_t                       g_released_plans = 0;
static uint32_t                       g_collected = 0;

struct FakeReloadPlan
{
    ZE_ScriptInstanceId ids[3];
    uint64_t count;
};
struct FakeReloadCandidate { uint32_t present; };
static struct FakeReloadPlan g_plan = {0};
static struct FakeReloadCandidate g_candidate = {0};

static ZE_ScriptStatus ZE_SCRIPT_CALL CreateWorld(const ZE_ScriptHostAPI* host, const ZE_ScriptWorldDesc* desc, ZE_ScriptBackendWorld** output, ZE_ScriptDiagnostic* diagnostic)
{
    (void) diagnostic;
    if (!host || !desc || !output || g_live || !desc->instances || (g_mode >= FAKE_BACKEND_RELOAD_VALID ? desc->instance_count != 3 : desc->instance_count != 1))
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    const ZE_ScriptInstanceDesc* instance = &desc->instances[0];
    if (g_mode < FAKE_BACKEND_RELOAD_VALID && (instance->struct_size < sizeof(*instance) || instance->instance != 7 || instance->actor != 9 || instance->code.size != 2 || !instance->code.data || instance->code.data[0] != 'g' || instance->code.data[1] != 'o' || instance->field_count != 1 || !instance->fields || instance->fields[0].type != ZE_SCRIPT_FIELD_NUMBER))
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    if (g_mode == FAKE_BACKEND_NULL_WORLD)
    {
        return ZE_SCRIPT_OK;
    }
    g_world.host  = host;
    g_world.world = desc->world;
    g_live        = 1;
    ++g_created;
    *output = (ZE_ScriptBackendWorld*) (void*) &g_world;
    return g_mode == FAKE_BACKEND_CREATE_FAIL ? ZE_SCRIPT_BACKEND_ERROR : ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL Activate(ZE_ScriptBackendWorld* world, ZE_ScriptDiagnostic* diagnostic)
{
    (void) diagnostic;
    if (world != (ZE_ScriptBackendWorld*) (void*) &g_world || !g_live)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    ++g_activated;
    return g_mode == FAKE_BACKEND_ACTIVATE_FAIL ? ZE_SCRIPT_BACKEND_ERROR : ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL Update(ZE_ScriptBackendWorld* world, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic)
{
    static const char field[]  = "speed";
    ZE_ScriptText     name     = {field, sizeof(field) - 1};
    ZE_ScriptVec3     position = {0.0f, 0.0f, 0.0f};
    double            speed    = 0.0;
    (void) diagnostic;
    struct FakeScriptBackendWorld* active = (struct FakeScriptBackendWorld*) (void*) world;
    if (active != &g_world || !g_live || !step || !active->host->read_number || !active->host->stage_position)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    ++g_updated;
    if (g_mode == FAKE_BACKEND_UPDATE_FAIL)
    {
        return ZE_SCRIPT_BACKEND_ERROR;
    }
    if (active->host->read_number(active->host->context, step->token, 7, name, &speed) != ZE_SCRIPT_OK)
    {
        return ZE_SCRIPT_BACKEND_ERROR;
    }
    position.x = (float) (speed * step->delta_seconds);
    return active->host->stage_position(active->host->context, step->token, 9, &position);
}

static void ZE_SCRIPT_CALL Destroy(ZE_ScriptBackendWorld* world)
{
    if (world == (ZE_ScriptBackendWorld*) (void*) &g_world && g_live)
    {
        ++g_destroyed;
        g_live = 0;
    }
}

static ZE_ScriptStatus ZE_SCRIPT_CALL Stop(ZE_ScriptBackendWorld* world, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic)
{
    (void) diagnostic;
    return world == (ZE_ScriptBackendWorld*) (void*) &g_world && g_live && step ? ZE_SCRIPT_OK : ZE_SCRIPT_INVALID_ARGUMENT;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL PlanReload(ZE_ScriptBackendWorld* world, const ZE_ScriptReloadRequest* request, ZE_ScriptReloadPlan** output, ZE_ScriptDiagnostic* diagnostic)
{
    (void) diagnostic;
    if (world != (ZE_ScriptBackendWorld*) (void*) &g_world || !g_live || !request || !output)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    g_plan.count = 3;
    g_plan.ids[0] = 7;
    g_plan.ids[1] = g_mode == FAKE_BACKEND_RELOAD_DUPLICATE ? 7 : 8;
    g_plan.ids[2] = g_mode == FAKE_BACKEND_RELOAD_UNKNOWN ? 99 : 9;
    if (g_mode == FAKE_BACKEND_RELOAD_OMITS)
    {
        g_plan.ids[1] = 9;
        g_plan.count = 2;
    }
    *output = (ZE_ScriptReloadPlan*) (void*) &g_plan;
    return ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL ReadAffected(const ZE_ScriptReloadPlan* plan, ZE_ScriptInstanceId* output, uint64_t capacity, uint64_t* required)
{
    if (plan != (const ZE_ScriptReloadPlan*) (const void*) &g_plan || !required || (!output && capacity))
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    *required = g_plan.count;
    if (!output)
    {
        return ZE_SCRIPT_OK;
    }
    if (capacity < g_plan.count)
    {
        return ZE_SCRIPT_BUFFER_TOO_SMALL;
    }
    for (uint64_t i = 0; i < g_plan.count; ++i)
    {
        output[i] = g_plan.ids[i];
    }
    return ZE_SCRIPT_OK;
}

static ZE_ScriptStatus ZE_SCRIPT_CALL PrepareReload(ZE_ScriptBackendWorld* world, const ZE_ScriptReloadPlan* plan, ZE_ScriptReloadCandidate** output, ZE_ScriptDiagnostic* diagnostic)
{
    (void) diagnostic;
    if (world != (ZE_ScriptBackendWorld*) (void*) &g_world || plan != (const ZE_ScriptReloadPlan*) (const void*) &g_plan || !output)
    {
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }
    g_candidate.present = 1;
    *output = (ZE_ScriptReloadCandidate*) (void*) &g_candidate;
    if (g_mode == FAKE_BACKEND_RELOAD_CHANGED)
    {
        g_plan.ids[2] = 99;
    }
    return g_mode == FAKE_BACKEND_RELOAD_FAIL ? ZE_SCRIPT_BACKEND_ERROR : ZE_SCRIPT_OK;
}

static void ZE_SCRIPT_CALL PublishReload(ZE_ScriptBackendWorld* world, ZE_ScriptReloadCandidate* candidate)
{
    if (world == (ZE_ScriptBackendWorld*) (void*) &g_world && candidate == (ZE_ScriptReloadCandidate*) (void*) &g_candidate && g_candidate.present)
    {
        ++g_published;
    }
}

static void ZE_SCRIPT_CALL DiscardReload(ZE_ScriptBackendWorld* world, ZE_ScriptReloadCandidate* candidate)
{
    if (world == (ZE_ScriptBackendWorld*) (void*) &g_world && candidate == (ZE_ScriptReloadCandidate*) (void*) &g_candidate && g_candidate.present)
    {
        g_candidate.present = 0;
        ++g_discarded;
    }
}

static void ZE_SCRIPT_CALL ReleasePlan(ZE_ScriptBackendWorld* world, ZE_ScriptReloadPlan* plan)
{
    if (world == (ZE_ScriptBackendWorld*) (void*) &g_world && plan == (ZE_ScriptReloadPlan*) (void*) &g_plan)
    {
        ++g_released_plans;
    }
}

static void ZE_SCRIPT_CALL CollectRetired(ZE_ScriptBackendWorld* world)
{
    if (world == (ZE_ScriptBackendWorld*) (void*) &g_world && g_candidate.present)
    {
        g_candidate.present = 0;
        ++g_collected;
    }
}

void FakeBackendReset(uint32_t mode)
{
    g_mode      = mode;
    g_created   = 0;
    g_activated = 0;
    g_updated   = 0;
    g_destroyed = 0;
    g_live      = 0;
    g_published = 0;
    g_discarded = 0;
    g_released_plans = 0;
    g_collected = 0;
    g_candidate.present = 0;
}

uint32_t FakeBackendCreated(void)
{
    return g_created;
}
uint32_t FakeBackendActivated(void)
{
    return g_activated;
}
uint32_t FakeBackendUpdated(void)
{
    return g_updated;
}
uint32_t FakeBackendDestroyed(void)
{
    return g_destroyed;
}
uint32_t FakeBackendPublished(void) { return g_published; }
uint32_t FakeBackendDiscarded(void) { return g_discarded; }
uint32_t FakeBackendReleasedPlans(void) { return g_released_plans; }
uint32_t FakeBackendCollected(void) { return g_collected; }

uint64_t FakeBackendLayout(uint32_t index)
{
    switch (index)
    {
        case 0:
            return sizeof(ZE_ScriptBackendAPI);
        case 1:
            return _Alignof(ZE_ScriptBackendAPI);
        case 2:
            return offsetof(ZE_ScriptBackendAPI, create_world);
        case 3:
            return offsetof(ZE_ScriptBackendAPI, destroy_world);
        case 4:
            return offsetof(ZE_ScriptBackendAPI, plan_reload);
        case 5:
            return sizeof(ZE_ScriptHostAPI);
        case 6:
            return offsetof(ZE_ScriptHostAPI, read_number);
        case 7:
            return sizeof(ZE_ScriptWorldDesc);
        case 8:
            return sizeof(ZE_ScriptStepDesc);
        case 9:
            return sizeof(ZE_ScriptInstanceDesc);
        case 10:
            return offsetof(ZE_ScriptInstanceDesc, code);
        default:
            return 0;
    }
}

const ZE_ScriptBackendAPI* ZE_SCRIPT_CALL FakeBackendQuery(uint32_t host_major, uint32_t host_max_minor)
{
    static ZE_ScriptBackendAPI api     = {0};
    const ZE_ScriptBackendAPI  current = {
        .struct_size   = sizeof(ZE_ScriptBackendAPI),
        .abi_major     = ZE_SCRIPT_ABI_MAJOR,
        .abi_minor     = ZE_SCRIPT_ABI_MINOR,
        .create_world  = CreateWorld,
        .activate      = Activate,
        .fixed_update  = Update,
        .frame_update  = Update,
        .stop_instance = Stop,
        .destroy_world = Destroy,
    };
    (void) host_max_minor;
    if (host_major != ZE_SCRIPT_ABI_MAJOR)
    {
        return NULL;
    }
    api = current;
    if (g_mode == FAKE_BACKEND_TRUNCATED)
    {
        api.struct_size = (uint32_t) offsetof(ZE_ScriptBackendAPI, destroy_world);
    }
    else if (g_mode == FAKE_BACKEND_WRONG_MAJOR)
    {
        api.abi_major += 1;
    }
    else if (g_mode == FAKE_BACKEND_NEWER_MINOR)
    {
        api.abi_minor += 1;
    }
    else if (g_mode == FAKE_BACKEND_MISSING_CALLBACK)
    {
        api.fixed_update = NULL;
    }
    else if (g_mode == FAKE_BACKEND_PARTIAL_RELOAD)
    {
        api.capabilities = ZE_SCRIPT_CAP_CODE_RELOAD;
    }
    else if (g_mode == FAKE_BACKEND_REQUIRED_PREFIX)
    {
        api.struct_size = (uint32_t) offsetof(ZE_ScriptBackendAPI, plan_reload);
    }
    else if (g_mode >= FAKE_BACKEND_RELOAD_VALID)
    {
        api.capabilities = ZE_SCRIPT_CAP_CODE_RELOAD;
        api.plan_reload = PlanReload;
        api.read_affected = ReadAffected;
        api.prepare_reload = PrepareReload;
        api.publish_reload = PublishReload;
        api.discard_reload = DiscardReload;
        api.release_plan = ReleasePlan;
        api.collect_retired = CollectRetired;
    }
    return &api;
}
