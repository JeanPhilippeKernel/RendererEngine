#include <ZEngine/Core/Memory/NativePages.h>
#include <ZEngine/Gameplay/LuaFixedBehavior.h>
#include <ZEngine/Gameplay/LuaScriptBackend.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Profiling/Profiling.h>
#include <cmath>
#include <cstddef>
#include <limits>
#include <new>
#include <string_view>

namespace ZEngine::Gameplay
{
    static constexpr size_t MaxLuaReloadLogEntries = LuaFixedBehavior::MaxInstances * 4;

    struct LuaScriptInstanceRuntime final : Core::Memory::NativePageObject<LuaScriptInstanceRuntime>
    {
        explicit LuaScriptInstanceRuntime(LuaBehaviorHeap* heap) noexcept : Script({}, heap) {}
        LuaFixedBehavior Script;
    };

    struct LuaScriptBackendInstance
    {
        ZE_ScriptInstanceId                                                                                     Id               = 0;
        ZE_ScriptEntityHandle                                                                                   Entity           = 0;
        ZE_ScriptAssetId                                                                                        Asset            = {};
        Helpers::Scope<LuaScriptInstanceRuntime>                                                                Runtime          = {};
        ZEngine::Gameplay::LuaEntityReferenceSchema                                                             References       = {};
        ZEngine::Gameplay::LuaNumberValues                                                                      Numbers          = {};
        ZEngine::Core::Containers::FixedArray<ZE_ScriptEntityHandle, ZEngine::Gameplay::MaxLuaEntityReferences> Embedded         = {};
        size_t                                                                                                  NumberCount      = 0;
        bool                                                                                                    EmbeddedResolved = false;
    };

    struct LuaScriptBackendWorld;

    struct LuaScriptReloadPlan final : Core::Memory::NativePageObject<LuaScriptReloadPlan>
    {
        LuaScriptReloadPlan()                                                                        = default;
        LuaScriptBackendWorld*                                                            World      = nullptr;
        ZE_ScriptBytes                                                                    Source     = {};
        Core::Containers::FixedArray<size_t, LuaFixedBehavior::MaxInstances>              Indices    = {};
        Core::Containers::FixedArray<ZE_ScriptInstanceId, LuaFixedBehavior::MaxInstances> Ids        = {};
        uint64_t                                                                          Generation = 0;
        size_t                                                                            Count      = 0;
    };

    struct LuaScriptReloadCandidate final : Core::Memory::NativePageObject<LuaScriptReloadCandidate>
    {
        LuaScriptReloadCandidate() = default;
        struct BufferedLog
        {
            Core::Containers::FixedArray<char, ZE_SCRIPT_LOG_MAX_BYTES + 1> Text     = {};
            ZE_ScriptInstanceId                                             Instance = 0;
            size_t                                                          Size     = 0;
            uint32_t                                                        Level    = 0;
        };
        LuaScriptBackendWorld*                                                                                 World           = nullptr;
        Core::Containers::FixedArray<Helpers::Scope<LuaScriptInstanceRuntime>, LuaFixedBehavior::MaxInstances> Runtimes        = {};
        Core::Containers::FixedArray<size_t, LuaFixedBehavior::MaxInstances>                                   Indices         = {};
        Core::Containers::FixedArray<BufferedLog, MaxLuaReloadLogEntries>                                      Logs            = {};
        ZE_ScriptInstanceId                                                                                    LoggingInstance = 0;
        uint64_t                                                                                               Generation      = 0;
        size_t                                                                                                 Count           = 0;
        size_t                                                                                                 LogCount        = 0;
    };

    struct LuaScriptBackendWorld final : ZEngine::Core::Memory::NativePageObject<LuaScriptBackendWorld>
    {
        LuaScriptBackendWorld()                                                                                                       = default;
        LuaBehaviorHeap                                                                                                    Heap       = {};
        const ZE_ScriptHostAPI*                                                                                            Host       = nullptr;
        ZEngine::Gameplay::LuaActionMap                                                                                    Actions    = {};
        ZEngine::Core::Containers::FixedArray<LuaScriptBackendInstance, ZEngine::Gameplay::LuaFixedBehavior::MaxInstances> Instances  = {};
        Helpers::Scope<LuaScriptReloadCandidate>                                                                           Retired    = {};
        ZE_ScriptWorldId                                                                                                   WorldId    = 0;
        uint64_t                                                                                                           Generation = 1;
        size_t                                                                                                             Count      = 0;
        bool                                                                                                               Activated  = false;
    };

    struct LuaLogContext
    {
        const ZE_ScriptHostAPI* Host     = nullptr;
        ZE_ScriptCallToken      Token    = 0;
        ZE_ScriptInstanceId     Instance = 0;
    };

    static bool SendLuaLog(void* context, uint32_t level, const char* text, size_t size) noexcept
    {
        const auto& log = *static_cast<LuaLogContext*>(context);
        return log.Host->abi_minor >= 1 && log.Host->struct_size >= offsetof(ZE_ScriptHostAPI, read_transform) && log.Host->log && log.Host->log(log.Host->context, log.Token, log.Instance, level, {text, size}) == ZE_SCRIPT_OK;
    }

    static bool BufferLuaReloadLog(void* context, uint32_t level, const char* text, size_t size) noexcept
    {
        auto&       candidate = *static_cast<LuaScriptReloadCandidate*>(context);
        const auto* host      = candidate.World->Host;
        if (!host || host->abi_minor < 1 || host->struct_size < offsetof(ZE_ScriptHostAPI, read_transform) || !host->log || !candidate.LoggingInstance || candidate.LogCount == candidate.Logs.size() || size > ZE_SCRIPT_LOG_MAX_BYTES || (!text && size) || (level != ZE_SCRIPT_LOG_INFO && level != ZE_SCRIPT_LOG_WARN && level != ZE_SCRIPT_LOG_ERROR))
        {
            return false;
        }
        for (size_t i = 0; i < size; ++i)
        {
            if (text[i] == '\0')
            {
                return false;
            }
        }
        auto& entry = candidate.Logs[candidate.LogCount];
        if (size && Helpers::secure_memcpy(entry.Text.data(), entry.Text.size(), text, size) != Helpers::MEMORY_OP_SUCCESS)
        {
            return false;
        }
        entry.Text[size] = '\0';
        entry.Instance   = candidate.LoggingInstance;
        entry.Size       = size;
        entry.Level      = level;
        ++candidate.LogCount;
        return true;
    }

    struct LuaLogLease
    {
        LuaFixedBehavior* Script = nullptr;
        ~LuaLogLease()
        {
            Script->SetLogSink(nullptr, nullptr);
        }
    };

    static ZE_ScriptStatus LuaFailure(ZE_ScriptDiagnostic* diagnostic, ZE_ScriptStatus status, cstring message) noexcept
    {
        if (diagnostic && diagnostic->struct_size >= sizeof(ZE_ScriptDiagnostic) && !diagnostic->reserved)
        {
            const auto length    = Helpers::secure_strlen(message);
            diagnostic->required = length;
            diagnostic->size     = 0;
            if (diagnostic->data && diagnostic->capacity)
            {
                const auto count = length < diagnostic->capacity - 1 ? length : diagnostic->capacity - 1;
                for (size_t i = 0; i < count; ++i)
                {
                    diagnostic->data[i] = message[i];
                }
                diagnostic->data[count] = '\0';
                diagnostic->size        = count;
            }
        }
        return status;
    }

    static bool ScriptText(ZE_ScriptText text, std::string_view& result) noexcept
    {
        if (text.size > MaxBehaviorNameBytes || (!text.data && text.size))
        {
            return false;
        }
        result = text.size ? std::string_view{text.data, static_cast<size_t>(text.size)} : std::string_view{};
        return true;
    }

    static bool CopyScriptName(ZE_ScriptText text, LuaReferenceName& name) noexcept
    {
        std::string_view view = {};
        return ScriptText(text, view) && IsBehaviorName(view) && Helpers::secure_memcpy(name.data(), name.size(), view.data(), view.size()) == Helpers::MEMORY_OP_SUCCESS;
    }

    static ZE_ScriptText BorrowText(std::string_view value) noexcept
    {
        return {value.data(), value.size()};
    }

    static bool SameAsset(const ZE_ScriptAssetId& left, const ZE_ScriptAssetId& right) noexcept
    {
        for (size_t i = 0; i < ZE_SCRIPT_UUID_SIZE; ++i)
        {
            if (left.bytes[i] != right.bytes[i])
            {
                return false;
            }
        }
        return true;
    }

    static bool CompatibleLuaDescriptor(const LuaScriptBackendInstance& instance, const LuaFixedBehavior& script) noexcept
    {
        const auto tracked = script.TrackedEntityUUIDs(0);
        return !(instance.NumberCount && !script.UsesEntityAPI(0)) && !(instance.References.Count && (!script.UsesEntityAPI(0) || (!tracked.empty() && !tracked.front().is_nil())));
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL CreateLuaWorld(const ZE_ScriptHostAPI* host, const ZE_ScriptWorldDesc* desc, ZE_ScriptBackendWorld** output, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        if (!output)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Lua backend requires an output pointer");
        }
        *output = nullptr;
        if (!host || host->struct_size < offsetof(ZE_ScriptHostAPI, log) || host->abi_major != ZE_SCRIPT_ABI_MAJOR || host->abi_minor > ZE_SCRIPT_ABI_MINOR || host->reserved || !host->read_position || !host->stage_position || !host->read_action || !host->stage_status || !desc || desc->struct_size < sizeof(ZE_ScriptWorldDesc) || desc->reserved || !desc->world || (desc->instance_count && !desc->instances) || desc->instance_count > LuaFixedBehavior::MaxInstances || desc->action_count > MaxLuaActions || (desc->action_count && !desc->actions))
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Invalid Lua backend world or host services");
        }
        auto* world = new (std::nothrow) LuaScriptBackendWorld{};
        if (!world)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not allocate Lua backend world");
        }
        world->Host                                                                            = host;
        world->WorldId                                                                         = desc->world;
        world->Count                                                                           = static_cast<size_t>(desc->instance_count);
        world->Actions.Count                                                                   = static_cast<size_t>(desc->action_count);
        Core::Containers::FixedArray<std::string_view, LuaFixedBehavior::MaxInstances> sources = {};
        bool                                                                           valid   = true;
        for (size_t i = 0; i < world->Actions.Count && valid; ++i)
        {
            const auto&      input    = desc->actions[i];
            auto&            action   = world->Actions.Entries[i];
            std::string_view positive = {};
            std::string_view negative = {};
            valid                     = input.struct_size >= sizeof(ZE_ScriptActionDesc) && !input.reserved && CopyScriptName(input.name, action.Name) && ScriptText(input.positive_key, positive) && ScriptText(input.negative_key, negative);
            if (valid)
            {
                action.Positive = ParseLuaKey(positive);
                action.Negative = negative.empty() ? LuaKey::Unbound : ParseLuaKey(negative);
                valid           = action.Positive != LuaKey::Unbound && (negative.empty() || (action.Negative != LuaKey::Unbound && action.Negative != action.Positive));
            }
            for (size_t j = 0; j < i && valid; ++j)
            {
                valid = action.Name != world->Actions.Entries[j].Name;
            }
        }
        for (size_t i = 0; i < world->Count && valid; ++i)
        {
            const auto&      input    = desc->instances[i];
            auto&            instance = world->Instances[i];
            std::string_view format   = {};
            valid                     = input.struct_size >= sizeof(ZE_ScriptInstanceDesc) && !input.reserved && input.instance && input.entity && input.code.data && input.code.size && input.code.size <= MaxLuaSourceBytes && ScriptText(input.code_format, format) && format == ZE_LUA_SCRIPT_FORMAT && input.field_count <= MaxLuaEntityReferences + MaxLuaNumberParameters && (!input.field_count || input.fields);
            for (size_t j = 0; j < i && valid; ++j)
            {
                valid = input.instance != world->Instances[j].Id;
            }
            if (!valid)
            {
                break;
            }
            instance.Id     = input.instance;
            instance.Entity = input.entity;
            instance.Asset  = input.asset;
            sources[i]      = {reinterpret_cast<const char*>(input.code.data), static_cast<size_t>(input.code.size)};
            valid           = IsLuaSourceText(sources[i]);
            for (size_t j = 0; j < input.field_count && valid; ++j)
            {
                const auto& field = input.fields[j];
                valid             = field.struct_size >= sizeof(ZE_ScriptFieldDesc);
                if (!valid)
                {
                    break;
                }
                if (field.type == ZE_SCRIPT_FIELD_NUMBER && instance.NumberCount < MaxLuaNumberParameters && host->read_number)
                {
                    auto& name = instance.Numbers[instance.NumberCount++].Name;
                    valid      = CopyScriptName(field.key, name);
                    for (size_t k = 0; k + 1 < instance.NumberCount && valid; ++k)
                    {
                        valid = name != instance.Numbers[k].Name;
                    }
                }
                else if (field.type == ZE_SCRIPT_FIELD_ENTITY && instance.References.Count < MaxLuaEntityReferences && host->read_reference)
                {
                    auto& name = instance.References.Names[instance.References.Count++];
                    valid      = CopyScriptName(field.key, name);
                    for (size_t k = 0; k + 1 < instance.References.Count && valid; ++k)
                    {
                        valid = name != instance.References.Names[k];
                    }
                }
                else
                {
                    valid = false;
                }
            }
        }
        if (!valid)
        {
            delete world;
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Invalid Lua script descriptors");
        }
        if (world->Count && !world->Heap.Initialize(LuaBehaviorLimits{}.HeapBytes))
        {
            delete world;
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not allocate Lua world heap");
        }
        for (size_t i = 0; i < world->Count; ++i)
        {
            auto& runtime = world->Instances[i].Runtime;
            runtime.reset(new (std::nothrow) LuaScriptInstanceRuntime{&world->Heap});
            if (!runtime || !runtime->Script.Prepare(sources[i]))
            {
                const auto status = LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, runtime && runtime->Script.LastError()[0] ? runtime->Script.LastError() : "Could not prepare Lua script");
                delete world;
                return status;
            }
        }
        *output = static_cast<ZE_ScriptBackendWorld*>(static_cast<void*>(world));
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL ActivateLuaWorld(ZE_ScriptBackendWorld* opaque, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        auto* world = static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
        if (!world || world->Activated)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_STATE, "Lua world cannot be activated");
        }
        for (size_t i = 0; i < world->Count; ++i)
        {
            const auto&   instance = world->Instances[i];
            auto&         script   = instance.Runtime->Script;
            LuaLogContext log      = {world->Host, 0, instance.Id};
            script.SetLogSink(SendLuaLog, &log);
            LuaLogLease lease{&script};
            if (!script.Start())
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, script.LastError()[0] ? script.LastError() : "Lua script initialization failed");
            }
            if (!CompatibleLuaDescriptor(instance, script))
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Lua script descriptor is incompatible with its fields");
            }
        }
        world->Activated = true;
        return ZE_SCRIPT_OK;
    }

    static bool ReadLuaAction(const ZE_ScriptHostAPI& host, ZE_ScriptCallToken token, std::string_view name, ZE_ScriptActionValue& output) noexcept
    {
        return host.read_action(host.context, token, BorrowText(name), &output) == ZE_SCRIPT_OK && output.is_button <= 1 && output.just_pressed <= 1 && std::isfinite(output.axis);
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL UpdateLuaWorld(ZE_ScriptBackendWorld* opaque, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        auto* world = static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
        if (!world || !world->Activated || !step || step->struct_size < sizeof(ZE_ScriptStepDesc) || step->reserved || !step->token || !step->instance || !std::isfinite(step->delta_seconds))
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Invalid Lua update request");
        }
        size_t index = 0;
        while (index < world->Count && world->Instances[index].Id != step->instance)
        {
            ++index;
        }
        if (index == world->Count)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Lua instance does not belong to this world");
        }
        auto&         instance = world->Instances[index];
        auto&         script   = instance.Runtime->Script;
        const auto&   host     = *world->Host;
        LuaLogContext log      = {&host, step->token, step->instance};
        script.SetLogSink(SendLuaLog, &log);
        LuaLogLease   lease{&script};
        ZE_ScriptVec3 position = {};
        if (host.read_position(host.context, step->token, instance.Entity, &position) != ZE_SCRIPT_OK || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read Lua entity position");
        }
        Core::Containers::FixedArray<LuaActionValue, MaxLuaActions> actions = {};
        for (size_t i = 0; i < world->Actions.Count; ++i)
        {
            const auto&          binding = world->Actions.Entries[i];
            ZE_ScriptActionValue value   = {};
            if (!ReadLuaAction(host, step->token, binding.Name.data(), value) || (value.is_button != 0) != (binding.Negative == LuaKey::Unbound))
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read Lua action");
            }
            actions[i] = {.Name = binding.Name.data(), .Axis = value.axis, .JustPressed = value.just_pressed != 0, .IsButton = value.is_button != 0};
        }
        if (!script.UsesEntityAPI(0))
        {
            LuaMovementInput input = {
                .Actions = {actions.data(), world->Actions.Count},
                  .LocalX = position.x
            };
            if (!world->Actions.Count)
            {
                ZE_ScriptActionValue move  = {};
                ZE_ScriptActionValue reset = {};
                if (!ReadLuaAction(host, step->token, ZE_LUA_LEGACY_MOVE_ACTION, move) || !ReadLuaAction(host, step->token, ZE_LUA_LEGACY_RESET_ACTION, reset) || move.is_button || !reset.is_button)
                {
                    return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read legacy Lua movement actions");
                }
                input.MoveX        = move.axis;
                input.ResetPressed = reset.just_pressed != 0;
            }
            const auto result = script.Evaluate(step->delta_seconds, 0, input);
            if (!result || !std::isfinite(position.x + result->Displacement))
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, script.LastError()[0] ? script.LastError() : "Lua update failed");
            }
            position.x += result->Displacement;
            return host.stage_position(host.context, step->token, instance.Entity, &position);
        }
        Core::Containers::FixedArray<LuaPosition, MaxLuaEntityReferences>           tracked         = {};
        Core::Containers::FixedArray<ZE_ScriptEntityHandle, MaxLuaEntityReferences> tracked_handles = {};
        size_t                                                                      tracked_count   = 0;
        if (instance.References.Count)
        {
            for (size_t i = 0; i < instance.References.Count; ++i)
            {
                ZE_ScriptEntityHandle target = 0;
                ZE_ScriptVec3         value  = {};
                if (host.read_reference(host.context, step->token, instance.Id, BorrowText(instance.References.Names[i].data()), &target) != ZE_SCRIPT_OK || !target || host.read_position(host.context, step->token, target, &value) != ZE_SCRIPT_OK || !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
                {
                    return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read Lua entity reference");
                }
                tracked[tracked_count]           = {value.x, value.y, value.z};
                tracked_handles[tracked_count++] = target;
            }
        }
        else
        {
            const auto uuids = script.TrackedEntityUUIDs(0);
            for (size_t i = 0; i < uuids.size() && !uuids[i].is_nil(); ++i)
            {
                if (!instance.EmbeddedResolved)
                {
                    ZE_ScriptUUID uuid  = {};
                    const auto    bytes = uuids[i].as_bytes();
                    for (size_t j = 0; j < sizeof(uuid.bytes); ++j)
                    {
                        uuid.bytes[j] = static_cast<uint8_t>(bytes[j]);
                    }
                    if (!host.resolve_entity || host.resolve_entity(host.context, step->token, &uuid, &instance.Embedded[i]) != ZE_SCRIPT_OK || !instance.Embedded[i])
                    {
                        return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not resolve Lua tracked entity");
                    }
                }
                ZE_ScriptVec3 value = {};
                if (host.read_position(host.context, step->token, instance.Embedded[i], &value) != ZE_SCRIPT_OK || !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
                {
                    return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read Lua tracked entity");
                }
                tracked[tracked_count]           = {value.x, value.y, value.z};
                tracked_handles[tracked_count++] = instance.Embedded[i];
            }
            instance.EmbeddedResolved = true;
        }
        for (size_t i = 0; i < instance.NumberCount; ++i)
        {
            double value = 0;
            if (host.read_number(host.context, step->token, instance.Id, BorrowText(instance.Numbers[i].Name.data()), &value) != ZE_SCRIPT_OK || !std::isfinite(value) || std::abs(value) > (std::numeric_limits<float>::max)())
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read Lua number field");
            }
            instance.Numbers[i].Value = static_cast<float>(value);
        }
        const LuaEntityInput input = {
            .Actions        = {actions.data(), world->Actions.Count},
            .Tracked        = {tracked.data(), tracked_count},
            .Self           = {position.x, position.y, position.z},
            .Bindings       = &world->Actions,
            .TrackedNames   = {instance.References.Names.data(), instance.References.Count},
            .Numbers        = {instance.Numbers.data(), instance.NumberCount},
            .Host           = &host,
            .Token          = step->token,
            .SelfHandle     = instance.Entity,
            .TrackedHandles = {tracked_handles.data(), tracked_count},
        };
        const auto result = script.EvaluateEntity(step->delta_seconds, 0, input);
        if (!result)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, script.LastError()[0] ? script.LastError() : "Lua update failed");
        }
        if (result->Position)
        {
            const ZE_ScriptVec3 value = {result->Position->X, result->Position->Y, result->Position->Z};
            if (host.stage_position(host.context, step->token, instance.Entity, &value) != ZE_SCRIPT_OK)
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not stage Lua position");
            }
        }
        if (result->Status[0] && host.stage_status(host.context, step->token, instance.Id, BorrowText(result->Status.data())) != ZE_SCRIPT_OK)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not stage Lua status");
        }
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL PlanLuaReload(ZE_ScriptBackendWorld* opaque, const ZE_ScriptReloadRequest* request, ZE_ScriptReloadPlan** output, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        if (!output)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        *output                 = nullptr;
        auto*            world  = static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
        std::string_view format = {};
        if (!world || !world->Activated || world->Retired || !request || request->struct_size < sizeof(*request) || request->reserved || request->world != world->WorldId || !request->request_generation || !request->source_revision || !request->code.data || !request->code.size || request->code.size > MaxLuaSourceBytes || !ScriptText(request->code_format, format) || format != ZE_LUA_SCRIPT_FORMAT || SameAsset(request->asset, ZE_ScriptAssetId{}))
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Invalid Lua reload request");
        }
        if (world->Generation == (std::numeric_limits<uint64_t>::max)())
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_RESTART_REQUIRED, "Lua generation exhausted; restart Play");
        }
        const std::string_view source{reinterpret_cast<const char*>(request->code.data), static_cast<size_t>(request->code.size)};
        if (!IsLuaSourceText(source))
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Invalid Lua source snapshot");
        }
        Helpers::Scope<LuaScriptReloadPlan> plan{new (std::nothrow) LuaScriptReloadPlan{}};
        if (!plan)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not allocate Lua reload plan");
        }
        plan->World      = world;
        plan->Source     = request->code;
        plan->Generation = world->Generation;
        for (size_t i = 0; i < world->Count; ++i)
        {
            if (SameAsset(world->Instances[i].Asset, request->asset))
            {
                plan->Indices[plan->Count] = i;
                plan->Ids[plan->Count++]   = world->Instances[i].Id;
            }
        }
        if (!plan->Count)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_NOT_FOUND, "No active instances use this script");
        }
        *output = static_cast<ZE_ScriptReloadPlan*>(static_cast<void*>(plan.release()));
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL ReadLuaAffected(const ZE_ScriptReloadPlan* opaque, ZE_ScriptInstanceId* output, uint64_t capacity, uint64_t* required) noexcept
    {
        const auto* plan = static_cast<const LuaScriptReloadPlan*>(static_cast<const void*>(opaque));
        if (!plan || !required || (!output && capacity))
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        *required = plan->Count;
        if (!output)
        {
            return ZE_SCRIPT_OK;
        }
        if (capacity < plan->Count)
        {
            return ZE_SCRIPT_BUFFER_TOO_SMALL;
        }
        for (size_t i = 0; i < plan->Count; ++i)
        {
            output[i] = plan->Ids[i];
        }
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL PrepareLuaReload(ZE_ScriptBackendWorld* opaque, const ZE_ScriptReloadPlan* opaque_plan, ZE_ScriptReloadCandidate** output, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        ZENGINE_PROFILE_SCOPE("Gameplay.LuaReload.Prepare");
        if (!output)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        *output           = nullptr;
        auto*       world = static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
        const auto* plan  = static_cast<const LuaScriptReloadPlan*>(static_cast<const void*>(opaque_plan));
        if (!world || !plan || plan->World != world || !world->Activated || world->Retired || plan->Generation != world->Generation)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_STATE, "Lua reload plan is stale");
        }
        Helpers::Scope<LuaScriptReloadCandidate> candidate{new (std::nothrow) LuaScriptReloadCandidate{}};
        if (!candidate)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not allocate Lua reload candidate");
        }
        candidate->World      = world;
        candidate->Generation = world->Generation;
        const std::string_view source{reinterpret_cast<const char*>(plan->Source.data), static_cast<size_t>(plan->Source.size)};
        for (size_t i = 0; i < plan->Count; ++i)
        {
            const size_t index = plan->Indices[i];
            if (index >= world->Count || world->Instances[index].Id != plan->Ids[i])
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_STATE, "Lua instance changed during reload");
            }
            auto& replacement = candidate->Runtimes[i];
            replacement.reset(new (std::nothrow) LuaScriptInstanceRuntime{&world->Heap});
            if (!replacement || !replacement->Script.Prepare(source))
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, replacement && replacement->Script.LastError()[0] ? replacement->Script.LastError() : "Could not initialize Lua replacement");
            }
            candidate->LoggingInstance = world->Instances[index].Id;
            replacement->Script.SetLogSink(BufferLuaReloadLog, candidate.get());
            const bool started = replacement->Script.Start();
            replacement->Script.SetLogSink(nullptr, nullptr);
            candidate->LoggingInstance = 0;
            if (!started)
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, replacement->Script.LastError()[0] ? replacement->Script.LastError() : "Could not initialize Lua replacement");
            }
            const auto& instance = world->Instances[index];
            const auto& prior    = instance.Runtime->Script;
            const auto& next     = replacement->Script;
            if (!CompatibleLuaDescriptor(instance, next) || prior.UsesEntityAPI(0) != next.UsesEntityAPI(0))
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_RESTART_REQUIRED, "Lua behavior descriptor changed; restart Play");
            }
            const auto old_refs = prior.TrackedEntityUUIDs(0);
            const auto new_refs = next.TrackedEntityUUIDs(0);
            if (old_refs.size() != new_refs.size())
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_RESTART_REQUIRED, "Lua entity references changed; restart Play");
            }
            for (size_t j = 0; j < old_refs.size(); ++j)
            {
                if (old_refs[j] != new_refs[j])
                {
                    return LuaFailure(diagnostic, ZE_SCRIPT_RESTART_REQUIRED, "Lua entity references changed; restart Play");
                }
            }
            candidate->Indices[i] = index;
            ++candidate->Count;
        }
        *output = static_cast<ZE_ScriptReloadCandidate*>(static_cast<void*>(candidate.release()));
        return ZE_SCRIPT_OK;
    }

    static void ZE_SCRIPT_CALL PublishLuaReload(ZE_ScriptBackendWorld* opaque, ZE_ScriptReloadCandidate* opaque_candidate) noexcept
    {
        ZENGINE_PROFILE_SCOPE("Gameplay.LuaReload.Publish");
        auto* world     = static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
        auto* candidate = static_cast<LuaScriptReloadCandidate*>(static_cast<void*>(opaque_candidate));
        ZENGINE_VALIDATE_ASSERT(world && candidate && candidate->World == world && !world->Retired && candidate->Generation == world->Generation, "Invalid Lua reload publication");
        world->Retired.reset(candidate);
        for (size_t i = 0; i < candidate->Count; ++i)
        {
            world->Instances[candidate->Indices[i]].Runtime.swap(candidate->Runtimes[i]);
        }
        ++world->Generation;
    }

    static void ZE_SCRIPT_CALL DiscardLuaReload(ZE_ScriptBackendWorld*, ZE_ScriptReloadCandidate* candidate) noexcept
    {
        delete static_cast<LuaScriptReloadCandidate*>(static_cast<void*>(candidate));
    }

    static void ZE_SCRIPT_CALL ReleaseLuaReloadPlan(ZE_ScriptBackendWorld*, ZE_ScriptReloadPlan* plan) noexcept
    {
        delete static_cast<LuaScriptReloadPlan*>(static_cast<void*>(plan));
    }

    static void ZE_SCRIPT_CALL CollectLuaRetired(ZE_ScriptBackendWorld* opaque) noexcept
    {
        ZENGINE_PROFILE_SCOPE("Gameplay.LuaReload.Collect");
        auto* world = static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
        if (world)
        {
            if (world->Retired && world->Host && world->Host->abi_minor >= 1 && world->Host->struct_size >= offsetof(ZE_ScriptHostAPI, read_transform) && world->Host->log)
            {
                for (size_t i = 0; i < world->Retired->LogCount; ++i)
                {
                    const auto& entry = world->Retired->Logs[i];
                    (void) world->Host->log(world->Host->context, 0, entry.Instance, entry.Level, {entry.Text.data(), entry.Size});
                }
            }
            world->Retired.reset();
        }
    }

    static void ZE_SCRIPT_CALL DestroyLuaWorld(ZE_ScriptBackendWorld* opaque) noexcept
    {
        delete static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
    }
} // namespace ZEngine::Gameplay

extern "C" const ZE_ScriptBackendAPI* ZE_SCRIPT_CALL ZE_QueryLuaScriptBackend(uint32_t host_major, uint32_t host_max_minor)
{
    if (host_major != ZE_SCRIPT_ABI_MAJOR)
    {
        return nullptr;
    }
    static const ZE_ScriptBackendAPI legacy_api = {
        .struct_size   = sizeof(ZE_ScriptBackendAPI),
        .abi_major     = ZE_SCRIPT_ABI_MAJOR,
        // The backend table itself has no 1.1 additions; the log callback is
        // an optional host service and is checked before use.
        .abi_minor     = 0,
        .create_world  = ZEngine::Gameplay::CreateLuaWorld,
        .activate      = ZEngine::Gameplay::ActivateLuaWorld,
        .fixed_update  = ZEngine::Gameplay::UpdateLuaWorld,
        .destroy_world = ZEngine::Gameplay::DestroyLuaWorld,
    };
    static const ZE_ScriptBackendAPI reload_api = {
        .struct_size     = sizeof(ZE_ScriptBackendAPI),
        .abi_major       = ZE_SCRIPT_ABI_MAJOR,
        .abi_minor       = ZE_SCRIPT_ABI_MINOR,
        .capabilities    = ZE_SCRIPT_CAP_CODE_RELOAD,
        .create_world    = ZEngine::Gameplay::CreateLuaWorld,
        .activate        = ZEngine::Gameplay::ActivateLuaWorld,
        .fixed_update    = ZEngine::Gameplay::UpdateLuaWorld,
        .destroy_world   = ZEngine::Gameplay::DestroyLuaWorld,
        .plan_reload     = ZEngine::Gameplay::PlanLuaReload,
        .read_affected   = ZEngine::Gameplay::ReadLuaAffected,
        .prepare_reload  = ZEngine::Gameplay::PrepareLuaReload,
        .publish_reload  = ZEngine::Gameplay::PublishLuaReload,
        .discard_reload  = ZEngine::Gameplay::DiscardLuaReload,
        .release_plan    = ZEngine::Gameplay::ReleaseLuaReloadPlan,
        .collect_retired = ZEngine::Gameplay::CollectLuaRetired,
    };
    return host_max_minor >= 3 ? &reload_api : &legacy_api;
}
