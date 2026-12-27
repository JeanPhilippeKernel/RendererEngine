#include <ZEngine/Core/Memory/NativePages.h>
#include <ZEngine/Core/VFS/VFSPath.h>
#include <ZEngine/Gameplay/LuaFixedBehavior.h>
#include <ZEngine/Gameplay/LuaScriptBackend.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Profiling/Profiling.h>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <new>
#include <string_view>

extern "C"
{
#include <lua.h>
}

namespace ZEngine::Gameplay
{
    static constexpr size_t MaxLuaReloadLogEntries = LuaFixedBehavior::MaxInstances * 4;

    using LuaSourceName                            = Core::Containers::FixedArray<char, Core::VFS::VFS_MAX_PATH>;

    struct LuaScriptInstanceRuntime final : Core::Memory::NativePageObject<LuaScriptInstanceRuntime>
    {
        explicit LuaScriptInstanceRuntime(LuaBehaviorHeap* heap) noexcept : Script({}, heap) {}
        LuaFixedBehavior Script;
    };

    struct LuaScriptBackendInstance
    {
        ZE_ScriptInstanceId                         Id          = 0;
        ZE_ScriptActorHandle                        Actor       = 0;
        ZE_ScriptAssetId                            Asset       = {};
        LuaReferenceName                            Behavior    = {};
        LuaSourceName                               SourceName  = {};
        Helpers::Scope<LuaScriptInstanceRuntime>    Runtime     = {};
        ZEngine::Gameplay::LuaEntityReferenceSchema References  = {};
        ZEngine::Gameplay::LuaNumberValues          Numbers     = {};
        size_t                                      NumberCount = 0;
        bool                                        Retired     = false;
    };

    struct LuaScriptBackendWorld;

    struct LuaScriptReloadPlan final : Core::Memory::NativePageObject<LuaScriptReloadPlan>
    {
        LuaScriptReloadPlan()                                                                        = default;
        LuaScriptBackendWorld*                                                            World      = nullptr;
        ZE_ScriptBytes                                                                    Source     = {};
        LuaSourceName                                                                     SourceName = {};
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
            ZE_ScriptInstanceId                                             Instance = 0;
            size_t                                                          Size     = 0;
            uint32_t                                                        Level    = 0;
            Core::Containers::FixedArray<char, ZE_SCRIPT_LOG_MAX_BYTES + 1> Text     = {};
        };
        LuaScriptBackendWorld*                                                                                 World           = nullptr;
        Core::Containers::FixedArray<Helpers::Scope<LuaScriptInstanceRuntime>, LuaFixedBehavior::MaxInstances> Runtimes        = {};
        Core::Containers::FixedArray<size_t, LuaFixedBehavior::MaxInstances>                                   Indices         = {};
        Core::Containers::FixedArray<BufferedLog, MaxLuaReloadLogEntries>                                      Logs            = {};
        LuaSourceName                                                                                          SourceName      = {};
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
        return log.Host->log && log.Host->log(log.Host->context, log.Token, log.Instance, level, {text, size}) == ZE_SCRIPT_OK;
    }

    static bool BufferLuaReloadLog(void* context, uint32_t level, const char* text, size_t size) noexcept
    {
        auto&       candidate = *static_cast<LuaScriptReloadCandidate*>(context);
        const auto* host      = candidate.World->Host;
        if (!host || !host->log || !candidate.LoggingInstance || candidate.LogCount == candidate.Logs.size() || size > ZE_SCRIPT_LOG_MAX_BYTES || (!text && size) || (level != ZE_SCRIPT_LOG_INFO && level != ZE_SCRIPT_LOG_WARN && level != ZE_SCRIPT_LOG_ERROR))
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

    // Lua truncates its short source label to LUA_IDSIZE - 1 bytes before
    // adding the line number. Restore the full admitted filename only when
    // the message has that exact generated prefix and a numeric line.
    static ZE_ScriptStatus LuaSourceFailure(ZE_ScriptDiagnostic* diagnostic, ZE_ScriptStatus status, cstring message, const LuaSourceName& source) noexcept
    {
        constexpr size_t       ShortNameLength = LUA_IDSIZE - 1;
        const std::string_view name{source.data()};
        const std::string_view text{message};
        if (name.size() <= ShortNameLength || !text.starts_with(name.substr(0, ShortNameLength)))
        {
            return LuaFailure(diagnostic, status, message);
        }
        const auto suffix   = text.substr(ShortNameLength);
        size_t     position = 0;
        if (suffix.empty() || suffix[position++] != ':')
        {
            return LuaFailure(diagnostic, status, message);
        }
        const auto digits = position;
        while (position < suffix.size() && suffix[position] >= '0' && suffix[position] <= '9')
        {
            ++position;
        }
        if (position == digits || position == suffix.size() || suffix[position] != ':')
        {
            return LuaFailure(diagnostic, status, message);
        }
        char expanded[Core::VFS::VFS_MAX_PATH + LuaErrorCapacity] = {};
        std::snprintf(expanded, sizeof(expanded), "%s%s", source.data(), suffix.data());
        return LuaFailure(diagnostic, status, expanded);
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

    static bool CopySourceName(ZE_ScriptText text, LuaSourceName& output) noexcept
    {
        if (text.size >= output.size() || (!text.data && text.size))
        {
            return false;
        }
        if (!text.size)
        {
            return true;
        }
        if (!Helpers::IsValidUTF8(text.data, static_cast<size_t>(text.size), false))
        {
            return false;
        }
        return Helpers::secure_memcpy(output.data(), output.size(), text.data, static_cast<size_t>(text.size)) == Helpers::MEMORY_OP_SUCCESS;
    }

    static void MakeChunkName(char* output, size_t size, const LuaSourceName& source, const LuaReferenceName& behavior) noexcept
    {
        if (source[0])
        {
            std::snprintf(output, size, "=%s", source.data());
        }
        else
        {
            std::snprintf(output, size, "=component:%s", behavior[0] ? behavior.data() : "unknown");
        }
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

    static ZE_ScriptStatus ZE_SCRIPT_CALL CreateLuaWorld(const ZE_ScriptHostAPI* host, const ZE_ScriptWorldDesc* desc, ZE_ScriptBackendWorld** output, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        if (!output)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Lua backend requires an output pointer");
        }
        *output = nullptr;
        if (!host || host->struct_size < sizeof(ZE_ScriptHostAPI) || host->abi_major != ZE_SCRIPT_ABI_MAJOR || host->abi_minor != ZE_SCRIPT_ABI_MINOR || host->reserved || !host->read_position || !host->stage_position || !host->read_action || !host->stage_status || !desc || desc->struct_size < sizeof(ZE_ScriptWorldDesc) || desc->reserved || !desc->world || (desc->instance_count && !desc->instances) || desc->instance_count > LuaFixedBehavior::MaxInstances || desc->action_count > MaxLuaActions || (desc->action_count && !desc->actions))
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
            valid                     = input.struct_size >= sizeof(ZE_ScriptInstanceDesc) && !input.reserved && input.instance && input.actor && input.code.data && input.code.size && input.code.size <= MaxLuaSourceBytes && ScriptText(input.code_format, format) && format == ZE_LUA_SCRIPT_FORMAT && input.field_count <= MaxLuaEntityReferences + MaxLuaNumberParameters && (!input.field_count || input.fields);
            for (size_t j = 0; j < i && valid; ++j)
            {
                valid = input.instance != world->Instances[j].Id;
            }
            if (!valid)
            {
                break;
            }
            instance.Id    = input.instance;
            instance.Actor = input.actor;
            instance.Asset = input.asset;
            (void) CopyScriptName(input.behavior, instance.Behavior);
            valid      = !desc->source_names || CopySourceName(desc->source_names[i], instance.SourceName);
            sources[i] = {reinterpret_cast<const char*>(input.code.data), static_cast<size_t>(input.code.size)};
            valid      = valid && IsLuaSourceText(sources[i]);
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
                else if (field.type == ZE_SCRIPT_FIELD_ACTOR && instance.References.Count < MaxLuaEntityReferences && host->read_reference)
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
            auto& instance                                                    = world->Instances[i];
            auto& runtime                                                     = instance.Runtime;
            char  chunk_name[Core::VFS::VFS_MAX_PATH + sizeof("=component:")] = {};
            MakeChunkName(chunk_name, sizeof(chunk_name), instance.SourceName, instance.Behavior);
            runtime.reset(new (std::nothrow) LuaScriptInstanceRuntime{&world->Heap});
            if (!runtime || !runtime->Script.Prepare(sources[i], chunk_name))
            {
                const auto status = LuaSourceFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, runtime && runtime->Script.LastError()[0] ? runtime->Script.LastError() : "Could not prepare Lua script", instance.SourceName);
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
                return LuaSourceFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, script.LastError()[0] ? script.LastError() : "Lua script initialization failed", instance.SourceName);
            }
        }
        world->Activated = true;
        return ZE_SCRIPT_OK;
    }

    static bool ReadLuaAction(const ZE_ScriptHostAPI& host, ZE_ScriptCallToken token, std::string_view name, ZE_ScriptActionValue& output) noexcept
    {
        return host.read_action(host.context, token, BorrowText(name), &output) == ZE_SCRIPT_OK && output.is_button <= 1 && output.just_pressed <= 1 && std::isfinite(output.axis);
    }

    static ZE_ScriptStatus RunLuaWorld(ZE_ScriptBackendWorld* opaque, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic, bool frame) noexcept
    {
        auto* world = static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
        if (!world || !world->Activated || !step || step->struct_size < sizeof(ZE_ScriptStepDesc) || step->reserved || !step->token || !step->instance || !std::isfinite(step->delta_seconds))
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Invalid Lua Actor update request");
        }
        size_t index = 0;
        while (index < world->Count && world->Instances[index].Id != step->instance)
        {
            ++index;
        }
        if (index == world->Count || world->Instances[index].Retired)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Lua Actor does not belong to this world");
        }
        auto&         instance = world->Instances[index];
        auto&         script   = instance.Runtime->Script;
        const auto&   host     = *world->Host;
        LuaLogContext log      = {&host, step->token, step->instance};
        script.SetLogSink(SendLuaLog, &log);
        LuaLogLease   lease{&script};
        ZE_ScriptVec3 position = {};
        if (host.read_position(host.context, step->token, instance.Actor, &position) != ZE_SCRIPT_OK || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z))
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read Lua Actor position");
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
        Core::Containers::FixedArray<LuaPosition, MaxLuaEntityReferences>          tracked         = {};
        Core::Containers::FixedArray<ZE_ScriptActorHandle, MaxLuaEntityReferences> tracked_handles = {};
        for (size_t i = 0; i < instance.References.Count; ++i)
        {
            ZE_ScriptActorHandle target    = 0;
            ZE_ScriptVec3        value     = {};
            const auto           reference = host.read_reference(host.context, step->token, instance.Id, BorrowText(instance.References.Names[i].data()), &target);
            if (reference == ZE_SCRIPT_NOT_FOUND)
            {
                continue;
            }
            if (reference != ZE_SCRIPT_OK || !target || host.read_position(host.context, step->token, target, &value) != ZE_SCRIPT_OK || !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read Lua Actor reference");
            }
            tracked[i]         = {value.x, value.y, value.z};
            tracked_handles[i] = target;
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
        const LuaActorInput input = {
            .Actions        = {actions.data(), world->Actions.Count},
            .Tracked        = {tracked.data(), instance.References.Count},
            .Self           = {position.x, position.y, position.z},
            .Bindings       = &world->Actions,
            .TrackedNames   = {instance.References.Names.data(), instance.References.Count},
            .Numbers        = {instance.Numbers.data(), instance.NumberCount},
            .Host           = &host,
            .Token          = step->token,
            .Instance       = instance.Id,
            .SelfHandle     = instance.Actor,
            .TrackedHandles = {tracked_handles.data(), instance.References.Count},
        };
        const bool updated = frame ? script.EvaluateActorFrame(step->delta_seconds, 0, input) : script.FixedUpdate(step->delta_seconds, 0, input);
        return updated ? ZE_SCRIPT_OK : LuaSourceFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, script.LastError()[0] ? script.LastError() : "Lua Actor update failed", instance.SourceName);
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL UpdateLuaWorld(ZE_ScriptBackendWorld* world, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        return RunLuaWorld(world, step, diagnostic, false);
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL FrameLuaWorld(ZE_ScriptBackendWorld* world, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        return RunLuaWorld(world, step, diagnostic, true);
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL StopLuaInstance(ZE_ScriptBackendWorld* opaque, const ZE_ScriptStepDesc* step, ZE_ScriptDiagnostic* diagnostic) noexcept
    {
        auto* world = static_cast<LuaScriptBackendWorld*>(static_cast<void*>(opaque));
        if (!world || !world->Activated || !step || step->struct_size < sizeof(*step) || step->reserved || !step->token || !step->instance)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Invalid Lua Actor retirement request");
        }
        size_t index = 0;
        while (index < world->Count && world->Instances[index].Id != step->instance)
        {
            ++index;
        }
        if (index == world->Count || world->Instances[index].Retired)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Lua Actor does not belong to this world");
        }
        auto& instance = world->Instances[index];
        struct RetirementLease
        {
            LuaScriptBackendInstance& Instance;
            ~RetirementLease()
            {
                Instance.Retired = true;
                Instance.Runtime.reset();
            }
        } retirement{instance};
        auto& script = instance.Runtime->Script;
        if (!script.ActorCreated(0))
        {
            return ZE_SCRIPT_OK;
        }
        const auto&   host = *world->Host;
        LuaLogContext log  = {&host, step->token, step->instance};
        script.SetLogSink(SendLuaLog, &log);
        LuaLogLease   lease{&script};
        ZE_ScriptVec3 position = {};
        if (host.read_position(host.context, step->token, instance.Actor, &position) != ZE_SCRIPT_OK)
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read retiring Actor position");
        }
        for (size_t i = 0; i < instance.NumberCount; ++i)
        {
            double value = 0;
            if (host.read_number(host.context, step->token, instance.Id, BorrowText(instance.Numbers[i].Name.data()), &value) != ZE_SCRIPT_OK || !std::isfinite(value) || std::abs(value) > (std::numeric_limits<float>::max)())
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read retiring Actor field");
            }
            instance.Numbers[i].Value = static_cast<float>(value);
        }
        Core::Containers::FixedArray<LuaPosition, MaxLuaEntityReferences>          tracked = {};
        Core::Containers::FixedArray<ZE_ScriptActorHandle, MaxLuaEntityReferences> handles = {};
        size_t                                                                     count   = 0;
        for (size_t i = 0; i < instance.References.Count; ++i)
        {
            ZE_ScriptActorHandle target    = 0;
            ZE_ScriptVec3        value     = {};
            const auto           reference = host.read_reference(host.context, step->token, instance.Id, BorrowText(instance.References.Names[i].data()), &target);
            if (reference == ZE_SCRIPT_NOT_FOUND)
            {
                ++count;
                continue;
            }
            if (reference != ZE_SCRIPT_OK || !target || host.read_position(host.context, step->token, target, &value) != ZE_SCRIPT_OK)
            {
                return LuaFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, "Could not read retiring Actor reference");
            }
            tracked[count]   = {value.x, value.y, value.z};
            handles[count++] = target;
        }
        LuaActorInput input  = {};
        input.Self           = {position.x, position.y, position.z};
        input.Tracked        = {tracked.data(), count};
        input.TrackedHandles = {handles.data(), count};
        input.TrackedNames   = {instance.References.Names.data(), count};
        input.Numbers        = {instance.Numbers.data(), instance.NumberCount};
        input.Host           = &host;
        input.Token          = step->token;
        input.Instance       = instance.Id;
        input.SelfHandle     = instance.Actor;
        return script.StopActor(0, input) ? ZE_SCRIPT_OK : LuaSourceFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, script.LastError()[0] ? script.LastError() : "Lua Actor destruction callback failed", instance.SourceName);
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
        if (!CopySourceName(request->source_name, plan->SourceName))
        {
            return LuaFailure(diagnostic, ZE_SCRIPT_INVALID_ARGUMENT, "Invalid Lua source name");
        }
        plan->World      = world;
        plan->Source     = request->code;
        plan->Generation = world->Generation;
        for (size_t i = 0; i < world->Count; ++i)
        {
            if (!world->Instances[i].Retired && SameAsset(world->Instances[i].Asset, request->asset))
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
        candidate->SourceName = plan->SourceName;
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
            auto&       replacement                                                 = candidate->Runtimes[i];
            char        chunk_name[Core::VFS::VFS_MAX_PATH + sizeof("=component:")] = {};
            const auto& instance                                                    = world->Instances[index];
            const auto& source_name                                                 = plan->SourceName[0] ? plan->SourceName : instance.SourceName;
            MakeChunkName(chunk_name, sizeof(chunk_name), source_name, instance.Behavior);
            replacement.reset(new (std::nothrow) LuaScriptInstanceRuntime{&world->Heap});
            if (!replacement || !replacement->Script.Prepare(source, chunk_name))
            {
                return LuaSourceFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, replacement && replacement->Script.LastError()[0] ? replacement->Script.LastError() : "Could not initialize Lua replacement", source_name);
            }
            candidate->LoggingInstance = world->Instances[index].Id;
            replacement->Script.SetLogSink(BufferLuaReloadLog, candidate.get());
            const bool started = replacement->Script.Start();
            replacement->Script.SetLogSink(nullptr, nullptr);
            candidate->LoggingInstance = 0;
            if (!started)
            {
                return LuaSourceFailure(diagnostic, ZE_SCRIPT_BACKEND_ERROR, replacement->Script.LastError()[0] ? replacement->Script.LastError() : "Could not initialize Lua replacement", source_name);
            }
            const auto& prior = world->Instances[index].Runtime->Script;
            replacement->Script.InheritActorLifecycle(0, prior);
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
            auto& instance = world->Instances[candidate->Indices[i]];
            instance.Runtime.swap(candidate->Runtimes[i]);
            if (candidate->SourceName[0])
            {
                instance.SourceName = candidate->SourceName;
            }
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
            if (world->Retired && world->Host && world->Host->log)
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
    if (host_major != ZE_SCRIPT_ABI_MAJOR || host_max_minor < ZE_SCRIPT_ABI_MINOR)
    {
        return nullptr;
    }
    static const ZE_ScriptBackendAPI reload_api = {
        .struct_size     = sizeof(ZE_ScriptBackendAPI),
        .abi_major       = ZE_SCRIPT_ABI_MAJOR,
        .abi_minor       = ZE_SCRIPT_ABI_MINOR,
        .capabilities    = ZE_SCRIPT_CAP_CODE_RELOAD,
        .create_world    = ZEngine::Gameplay::CreateLuaWorld,
        .activate        = ZEngine::Gameplay::ActivateLuaWorld,
        .fixed_update    = ZEngine::Gameplay::UpdateLuaWorld,
        .frame_update    = ZEngine::Gameplay::FrameLuaWorld,
        .stop_instance   = ZEngine::Gameplay::StopLuaInstance,
        .destroy_world   = ZEngine::Gameplay::DestroyLuaWorld,
        .plan_reload     = ZEngine::Gameplay::PlanLuaReload,
        .read_affected   = ZEngine::Gameplay::ReadLuaAffected,
        .prepare_reload  = ZEngine::Gameplay::PrepareLuaReload,
        .publish_reload  = ZEngine::Gameplay::PublishLuaReload,
        .discard_reload  = ZEngine::Gameplay::DiscardLuaReload,
        .release_plan    = ZEngine::Gameplay::ReleaseLuaReloadPlan,
        .collect_retired = ZEngine::Gameplay::CollectLuaRetired,
    };
    return &reload_api;
}
