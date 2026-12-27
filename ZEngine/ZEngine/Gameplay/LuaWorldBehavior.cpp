#include <ZEngine/ECS/Components/RigidBodyComponent.h>
#include <ZEngine/Gameplay/LuaWorldBehavior.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Logging/Logger.h>
#include <atomic>
#include <limits>
#include <new>
#include <string_view>

namespace ZEngine::Gameplay
{
    static_assert(static_cast<uint32_t>(ECS::Components::RigidBodyComponent::MotionType::Static) == ZE_SCRIPT_MOTION_STATIC);
    static_assert(static_cast<uint32_t>(ECS::Components::RigidBodyComponent::MotionType::Kinematic) == ZE_SCRIPT_MOTION_KINEMATIC);
    static_assert(static_cast<uint32_t>(ECS::Components::RigidBodyComponent::MotionType::Dynamic) == ZE_SCRIPT_MOTION_DYNAMIC);

    static ZE_ScriptText LuaHostText(std::string_view value) noexcept
    {
        return {value.data(), value.size()};
    }

    static bool LuaHostTextEquals(ZE_ScriptText value, std::string_view expected) noexcept
    {
        return value.data && value.size == expected.size() && std::string_view{value.data, static_cast<size_t>(value.size)} == expected;
    }

    static ZE_ScriptActorHandle LuaHostActor(LuaWorldState& state, ECS::EntityID entity) noexcept
    {
        const auto actor = state.Actors ? state.Actors->Find(entity) : ECS::ActorHandle{};
        if (!actor.Valid())
        {
            return 0;
        }
        for (size_t i = 0; i < state.ActorIdentityCount; ++i)
        {
            if (state.ActorIdentityHandles[i].Actor == actor)
            {
                return state.ActorIdentityHandles[i].Handle;
            }
        }
        if (state.ActorIdentityCount == state.ActorIdentityHandles.size())
        {
            return 0;
        }
        const auto handle = Detail::ReserveLuaWorldTokens(1);
        if (handle)
        {
            state.ActorIdentityHandles[state.ActorIdentityCount++] = {handle, actor};
        }
        return handle;
    }

    static ECS::EntityID LuaHostActorEntity(const LuaWorldState& state, ZE_ScriptActorHandle handle) noexcept
    {
        for (size_t i = 0; i < state.ActorIdentityCount; ++i)
        {
            if (state.ActorIdentityHandles[i].Handle == handle)
            {
                const auto* actor = state.Actors ? state.Actors->Access(state.ActorIdentityHandles[i].Actor) : nullptr;
                return actor && actor->IsAlive() ? actor->GetEntityID() : ECS::EntityID{};
            }
        }
        return {};
    }

    static LuaWorldStepContext* LuaHostStep(void* context, ZE_ScriptCallToken token) noexcept
    {
        auto* state = static_cast<LuaWorldState*>(context);
        if (!state || !state->ActiveStep || !token || state->ActiveStep->Token != token || state->ActiveStep->World != state->BoundWorld || state->ActiveStep->Current >= state->Count)
        {
            return nullptr;
        }
        const auto  current = state->ActiveStep->Current;
        const auto* actor   = state->Actors ? state->Actors->Access(state->ActorHandles[current]) : nullptr;
        if (!actor || !actor->IsAlive() || actor->GetEntityID() != state->Targets[current])
        {
            return nullptr;
        }
        return state->ActiveStep;
    }

    static bool LuaHostAllow(LuaWorldStepContext& step, ECS::EntityID entity) noexcept
    {
        if (!entity.IsValid() || !step.World->IsAlive(entity))
        {
            return false;
        }
        for (size_t i = 0; i < step.AllowedCount; ++i)
        {
            if (step.Allowed[i] == entity)
            {
                return true;
            }
        }
        if (step.AllowedCount == step.Allowed.size())
        {
            return false;
        }
        step.Allowed[step.AllowedCount++] = entity;
        return true;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostNumber(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText field, double* output) noexcept
    {
        if (output)
        {
            *output = 0;
        }
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || !output || instance != state->InstanceIds[step->Current])
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        for (size_t i = 0; i < state->NumberCounts[step->Current]; ++i)
        {
            const auto& number = state->Numbers[step->Current][i];
            if (LuaHostTextEquals(field, number.Name.data()))
            {
                *output = number.Value;
                return ZE_SCRIPT_OK;
            }
        }
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostReference(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText field, ZE_ScriptActorHandle* output) noexcept
    {
        if (output)
        {
            *output = 0;
        }
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || !output || instance != state->InstanceIds[step->Current])
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        const auto& schema = state->ReferenceSchemas[step->Current];
        for (size_t i = 0; i < schema.Count; ++i)
        {
            if (LuaHostTextEquals(field, schema.Names[i].data()))
            {
                const auto entity = state->Tracked[step->Current][i];
                if (!step->World->IsAlive(entity))
                {
                    return ZE_SCRIPT_NOT_FOUND;
                }
                if (!LuaHostAllow(*step, entity))
                {
                    return ZE_SCRIPT_INVALID_STATE;
                }
                *output = LuaHostActor(*state, entity);
                return *output ? ZE_SCRIPT_OK : ZE_SCRIPT_INVALID_STATE;
            }
        }
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostAction(void* context, ZE_ScriptCallToken token, ZE_ScriptText action, ZE_ScriptActionValue* output) noexcept
    {
        if (output)
        {
            *output = {};
        }
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || !output)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        for (size_t i = 0; i < state->Actions.Count; ++i)
        {
            if (LuaHostTextEquals(action, state->Actions.Entries[i].Name.data()))
            {
                output->axis         = step->Actions[i].Axis;
                output->is_button    = step->Actions[i].IsButton ? 1u : 0u;
                output->just_pressed = step->Actions[i].JustPressed ? 1u : 0u;
                return ZE_SCRIPT_OK;
            }
        }
        return ZE_SCRIPT_INVALID_ARGUMENT;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostResolve(void* context, ZE_ScriptCallToken token, const ZE_ScriptUUID* uuid, ZE_ScriptActorHandle* output) noexcept
    {
        if (output)
        {
            *output = 0;
        }
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || !uuid || !output)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        ECS::EntityID found = {};
        step->World->ForEach<ECS::Components::UUIDComponent, ECS::Components::TransformComponent>([&](ECS::EntityID entity, const auto& identity, const auto&) {
            const auto bytes = identity.Value.as_bytes();
            bool       equal = true;
            for (size_t i = 0; i < sizeof(uuid->bytes); ++i)
            {
                equal = equal && static_cast<uint8_t>(bytes[i]) == uuid->bytes[i];
            }
            if (equal)
            {
                found = entity;
            }
        });
        if (!LuaHostAllow(*step, found))
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        *output = LuaHostActor(*state, found);
        return *output ? ZE_SCRIPT_OK : ZE_SCRIPT_INVALID_STATE;
    }

    static ECS::EntityID LuaHostAccessibleEntity(LuaWorldState& state, LuaWorldStepContext& step, ZE_ScriptActorHandle entity_handle) noexcept
    {
        const auto entity  = LuaHostActorEntity(state, entity_handle);
        bool       allowed = false;
        for (size_t i = 0; i < step.AllowedCount; ++i)
        {
            allowed = allowed || step.Allowed[i] == entity;
        }
        return allowed && step.World->IsAlive(entity) ? entity : ECS::EntityID{};
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostPosition(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity_handle, ZE_ScriptVec3* output) noexcept
    {
        if (output)
        {
            *output = {};
        }
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || !output)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        const auto  entity    = LuaHostAccessibleEntity(*state, *step, entity_handle);
        const auto* transform = entity.IsValid() ? step->World->GetComponent<ECS::Components::TransformComponent>(entity) : nullptr;
        if (!transform)
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        *output = {transform->Position.x, transform->Position.y, transform->Position.z};
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostTransform(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity_handle, ZE_ScriptTransform* output) noexcept
    {
        if (output)
        {
            *output = {};
        }
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || !output)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        const auto entity = LuaHostAccessibleEntity(*state, *step, entity_handle);
        if (!entity.IsValid())
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        const auto* value = step->World->GetComponent<ECS::Components::TransformComponent>(entity);
        if (!value)
        {
            return ZE_SCRIPT_NOT_FOUND;
        }
        if (!std::isfinite(value->Position.x) || !std::isfinite(value->Position.y) || !std::isfinite(value->Position.z) || !std::isfinite(value->Rotation.x) || !std::isfinite(value->Rotation.y) || !std::isfinite(value->Rotation.z) || !std::isfinite(value->Scale.x) || !std::isfinite(value->Scale.y) || !std::isfinite(value->Scale.z))
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        *output = {
            {value->Position.x, value->Position.y, value->Position.z},
            {value->Rotation.x, value->Rotation.y, value->Rotation.z},
            {   value->Scale.x,    value->Scale.y,    value->Scale.z}
        };
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostRigidBody(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity_handle, ZE_ScriptRigidBody* output) noexcept
    {
        if (output)
        {
            *output = {};
        }
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || !output)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        const auto entity = LuaHostAccessibleEntity(*state, *step, entity_handle);
        if (!entity.IsValid())
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        const auto* value = step->World->GetComponent<ECS::Components::RigidBodyComponent>(entity);
        if (!value)
        {
            return ZE_SCRIPT_NOT_FOUND;
        }
        if (static_cast<uint32_t>(value->MotionKind) > static_cast<uint32_t>(ECS::Components::RigidBodyComponent::MotionType::Dynamic) || !std::isfinite(value->Mass) || !std::isfinite(value->Friction) || !std::isfinite(value->Restitution))
        {
            return ZE_SCRIPT_INVALID_STATE;
        }
        *output = {static_cast<uint32_t>(value->MotionKind), value->Mass, value->Friction, value->Restitution};
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostStagePosition(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity_handle, const ZE_ScriptVec3* value) noexcept
    {
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || step->Retiring || !value || LuaHostActorEntity(*state, entity_handle) != state->Targets[step->Current] || !std::isfinite(value->x) || !std::isfinite(value->y) || !std::isfinite(value->z))
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        step->Positions[step->Current] = {value->x, value->y, value->z};
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostStageStatus(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, ZE_ScriptText text) noexcept
    {
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || step->Retiring || instance != state->InstanceIds[step->Current] || !text.data || text.size >= step->Text.size())
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        for (uint64_t i = 0; i < text.size; ++i)
        {
            if (text.data[i] < ' ' || text.data[i] > '~')
            {
                return ZE_SCRIPT_INVALID_ARGUMENT;
            }
        }
        if (!step->Text[0] && text.size && Helpers::secure_memcpy(step->Text.data(), step->Text.size(), text.data, static_cast<size_t>(text.size)) != Helpers::MEMORY_OP_SUCCESS)
        {
            return ZE_SCRIPT_BACKEND_ERROR;
        }
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostDestroyActor(void* context, ZE_ScriptCallToken token, ZE_ScriptActorHandle actor) noexcept
    {
        auto* step  = LuaHostStep(context, token);
        auto* state = static_cast<LuaWorldState*>(context);
        if (!step || step->Retiring || !step->Commands || LuaHostActorEntity(*state, actor) != state->Targets[step->Current])
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        return step->Commands->TryDestroyEntity(state->Targets[step->Current]) ? ZE_SCRIPT_OK : ZE_SCRIPT_BACKEND_ERROR;
    }

    static ZE_ScriptStatus ZE_SCRIPT_CALL LuaHostLog(void* context, ZE_ScriptCallToken token, ZE_ScriptInstanceId instance, uint32_t level, ZE_ScriptText text) noexcept
    {
        auto*  step    = LuaHostStep(context, token);
        auto*  state   = static_cast<LuaWorldState*>(context);
        size_t current = 0;
        if (step && instance == state->InstanceIds[step->Current])
        {
            current = step->Current;
        }
        else if (state && !token && state->LifecycleLogging)
        {
            while (current < state->Count && state->InstanceIds[current] != instance)
            {
                ++current;
            }
        }
        else
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        if (current >= state->Count || (!text.data && text.size) || text.size > ZE_SCRIPT_LOG_MAX_BYTES)
        {
            return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        for (uint64_t i = 0; i < text.size; ++i)
        {
            if (text.data[i] == '\0')
            {
                return ZE_SCRIPT_INVALID_ARGUMENT;
            }
        }
        Logging::LogLevel severity = {};
        switch (level)
        {
            case ZE_SCRIPT_LOG_INFO:
                severity = Logging::LogLevel::INFO;
                break;
            case ZE_SCRIPT_LOG_WARN:
                severity = Logging::LogLevel::WARN;
                break;
            case ZE_SCRIPT_LOG_ERROR:
                severity = Logging::LogLevel::ERR;
                break;
            default:
                return ZE_SCRIPT_INVALID_ARGUMENT;
        }
        // Logger currently expects a terminated buffer; format copies the
        // borrowed, length-delimited ABI text and adds instance context.
        Logging::Logger::Log(Logging::LogChannel::GAME, severity, fmt::format("[Script {} #{}] {}", state->BehaviorNames[current].data(), instance, text.size ? std::string_view{text.data, static_cast<size_t>(text.size)} : std::string_view{}));
        return ZE_SCRIPT_OK;
    }

    static ZE_ScriptHostAPI LuaHostServices(LuaWorldState* state) noexcept
    {
        ZE_ScriptHostAPI host = {};
        host.struct_size      = sizeof(host);
        host.abi_major        = ZE_SCRIPT_ABI_MAJOR;
        host.abi_minor        = ZE_SCRIPT_ABI_MINOR;
        host.context          = state;
        host.read_number      = LuaHostNumber;
        host.read_reference   = LuaHostReference;
        host.read_action      = LuaHostAction;
        host.resolve_actor    = LuaHostResolve;
        host.read_position    = LuaHostPosition;
        host.stage_position   = LuaHostStagePosition;
        host.stage_status     = LuaHostStageStatus;
        host.log              = LuaHostLog;
        host.read_transform   = LuaHostTransform;
        host.read_rigid_body  = LuaHostRigidBody;
        host.destroy_actor    = LuaHostDestroyActor;
        return host;
    }

    namespace Detail
    {
        ZE_ScriptCallToken ReserveLuaWorldTokens(uint64_t count) noexcept
        {
            if (!count)
            {
                return 0;
            }
            static std::atomic<uint64_t> next{1};
            auto                         current = next.load(std::memory_order_relaxed);
            while (current <= (std::numeric_limits<uint64_t>::max)() - count)
            {
                if (next.compare_exchange_weak(current, current + count, std::memory_order_relaxed))
                {
                    return current;
                }
            }
            return 0;
        }

        bool RunLuaBackendStep(LuaWorldState& state, size_t instance, float dt, ZE_ScriptCallToken token, bool frame) noexcept
        {
            ZE_ScriptStepDesc step                                 = {};
            step.struct_size                                       = sizeof(step);
            step.token                                             = token;
            step.instance                                          = state.InstanceIds[instance];
            step.delta_seconds                                     = dt;
            char                text[LuaBackendDiagnosticCapacity] = {};
            ZE_ScriptDiagnostic diagnostic                         = {.struct_size = sizeof(diagnostic), .data = text, .capacity = sizeof(text)};
            const auto          status                             = frame ? state.Script.Frame(step, &diagnostic) : state.Script.Update(step, &diagnostic);
            if (status != ZE_SCRIPT_OK)
            {
                Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, fmt::format("[Script {} #{}] {}", state.BehaviorNames[instance].data(), step.instance, text[0] ? text : "backend update failed"));
                return false;
            }
            return true;
        }
    } // namespace Detail

    bool LuaWorldState::OnActorRetiring(void* context, ECS::EntityID entity) noexcept
    {
        auto* state = static_cast<LuaWorldState*>(context);
        if (!state || !state->BoundWorld || state->ActiveStep)
        {
            return false;
        }
        size_t index = 0;
        while (index < state->Count && state->Targets[index] != entity)
        {
            ++index;
        }
        if (index == state->Count || state->Retired[index])
        {
            return false;
        }
        if (state->Started)
        {
            const auto token = Detail::ReserveLuaWorldTokens(1);
            if (!token)
            {
                return false;
            }
            LuaWorldStepContext step                               = {};
            step.World                                             = state->BoundWorld;
            step.Current                                           = index;
            step.Token                                             = token;
            step.Allowed[0]                                        = entity;
            step.AllowedCount                                      = 1;
            step.Retiring                                          = true;
            state->ActiveStep                                      = &step;
            char                text[LuaBackendDiagnosticCapacity] = {};
            ZE_ScriptDiagnostic diagnostic                         = {.struct_size = sizeof(diagnostic), .data = text, .capacity = sizeof(text)};
            ZE_ScriptStepDesc   desc                               = {.struct_size = sizeof(desc), .token = token, .instance = state->InstanceIds[index]};
            const auto          status                             = state->Script.Stop(desc, &diagnostic);
            state->ActiveStep                                      = nullptr;
            if (status != ZE_SCRIPT_OK)
            {
                Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, fmt::format("Lua Actor destruction: {}", text[0] ? text : "callback failed"));
            }
        }
        state->Retired[index] = true;
        return true;
    }

    LuaWorldState::~LuaWorldState()
    {
        if (!Actors)
        {
            Script.Reset();
            return;
        }
        for (size_t i = Count; i > 0; --i)
        {
            const auto handle = ActorHandles[i - 1];
            if (Actors->IsLive(handle) && !Actors->DiscardPrepared(handle) && !Actors->RetireBehavior(handle))
            {
                Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, "Lua gameplay: could not retire Actor behavior safely");
            }
        }
        for (size_t i = ReferencedActorCount; i > 0; --i)
        {
            const auto handle = ReferencedActors[i - 1];
            if (Actors->IsLive(handle))
            {
                (void) Actors->DiscardPrepared(handle);
            }
        }
        Script.Reset();
    }

    LuaWorldState* PrepareLuaWorld(ECS::Scene& world, ECS::ActorManager& actors, std::span<const LuaWorldSource> cooked_sources, const LuaProjectVFS* project, bool capture_reload) noexcept
    {
        Gameplay::LuaWorldBindings bindings = {};
        if (actors.BoundScene() != &world || !Gameplay::CollectLuaWorldBindings(world, bindings) || (!cooked_sources.empty() && cooked_sources.size() != bindings.Count))
        {
            Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, "Lua gameplay: expected declared behaviors with verified source");
            return nullptr;
        }
        auto* state = new (std::nothrow) LuaWorldState{};
        if (!state)
        {
            return nullptr;
        }
        state->BoundWorld = &world;
        state->Actors     = &actors;
        if (!bindings.Count)
        {
            return state;
        }
        const auto                                                      read_project      = [&]() { return project && project->Context ? ReadLuaProjectSources(*project->Context, project->Manifest) : LuaProjectSources{}; };
        const auto                                                      authoring_sources = (cooked_sources.empty() || capture_reload) ? read_project() : LuaProjectSources{};
        Core::Containers::FixedArray<std::string_view, MaxLuaInstances> sources           = {};
        Core::Containers::FixedArray<uuids::uuid, MaxLuaInstances>      script_ids        = {};
        Core::Containers::FixedArray<ZE_ScriptText, MaxLuaInstances>    source_names      = {};
        for (size_t i = 0; i < bindings.Count; ++i)
        {
            const auto& binding = bindings.Entries[i];
            if (!world.GetComponent<ECS::Components::TransformComponent>(binding.Target))
            {
                delete state;
                return nullptr;
            }
            if (cooked_sources.empty())
            {
                const auto* declaration = authoring_sources.Catalog.Manifest.Find(binding.Component->Behavior.data());
                if (!declaration)
                {
                    delete state;
                    return nullptr;
                }
                script_ids[i]   = declaration->Script;
                sources[i]      = authoring_sources.Find(binding.Component->ManifestUUID, binding.Component->Behavior.data());
                const auto name = authoring_sources.FindName(binding.Component->ManifestUUID, binding.Component->Behavior.data());
                source_names[i] = {name.data(), name.size()};
            }
            else
            {
                if (cooked_sources[i].Target != binding.Target)
                {
                    delete state;
                    return nullptr;
                }
                script_ids[i]           = cooked_sources[i].Script;
                sources[i]              = cooked_sources[i].Source;
                const auto* declaration = authoring_sources.Catalog.Manifest.Find(binding.Component->Behavior.data());
                if (declaration && declaration->Script == script_ids[i] && authoring_sources.Find(binding.Component->ManifestUUID, binding.Component->Behavior.data()) == sources[i])
                {
                    const auto name = authoring_sources.FindName(binding.Component->ManifestUUID, binding.Component->Behavior.data());
                    source_names[i] = {name.data(), name.size()};
                }
            }
            if (sources[i].empty() || script_ids[i].is_nil())
            {
                delete state;
                return nullptr;
            }
        }
        state->Count           = bindings.Count;
        const auto* action_map = cooked_sources.empty() ? &authoring_sources.Catalog.Manifest.Actions : cooked_sources.front().Actions;
        if (action_map)
        {
            state->Actions = *action_map;
        }
        for (size_t i = 0; i < bindings.Count; ++i)
        {
            const auto& binding          = *bindings.Entries[i].Component;
            state->Targets[i]            = bindings.Entries[i].Target;
            state->BehaviorNames[i]      = binding.Behavior;
            state->BehaviorLifetimes[i]  = world.ComponentLifetime<ECS::Components::LuaBehaviorComponent>(state->Targets[i]);
            state->TransformLifetimes[i] = world.ComponentLifetime<ECS::Components::TransformComponent>(state->Targets[i]);
            const auto* declaration      = cooked_sources.empty() ? authoring_sources.Catalog.Manifest.Find(binding.Behavior.data()) : nullptr;
            if (cooked_sources.empty() && !declaration)
            {
                delete state;
                return nullptr;
            }
            state->ReferenceSchemas[i] = declaration ? declaration->References : cooked_sources[i].References;
            const auto& numbers        = declaration ? declaration->Numbers : cooked_sources[i].Numbers;
            state->NumberCounts[i]     = numbers.Count;
            cstring field              = nullptr;
            if (const auto* error = Gameplay::ResolveLuaReferences(world, binding, state->ReferenceSchemas[i], state->Tracked[i], field))
            {
                Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, fmt::format("Lua behavior {}.{}: {}", binding.Behavior.data(), field, error));
                delete state;
                return nullptr;
            }
            if (const auto* error = Gameplay::ResolveLuaNumbers(binding, numbers, state->Numbers[i], field))
            {
                Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, fmt::format("Lua behavior {}.{}: {}", binding.Behavior.data(), field, error));
                delete state;
                return nullptr;
            }
            for (size_t j = 0; j < state->ReferenceSchemas[i].Count; ++j)
            {
                state->ReferenceTransformLifetimes[i][j] = world.ComponentLifetime<ECS::Components::TransformComponent>(state->Tracked[i][j]);
            }
        }
        for (size_t i = 0; i < state->Count; ++i)
        {
            state->ActorHandles[i] = actors.PrepareFromEntity(state->Targets[i]);
            if (!state->ActorHandles[i].Valid() || !actors.SetPreparedRetirement(state->ActorHandles[i], LuaWorldState::OnActorRetiring, state))
            {
                Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, "Lua gameplay: could not prepare a scripted Actor");
                delete state;
                return nullptr;
            }
        }
        for (size_t i = 0; i < state->Count; ++i)
        {
            for (size_t j = 0; j < state->ReferenceSchemas[i].Count; ++j)
            {
                const auto target = state->Tracked[i][j];
                if (actors.Find(target).Valid())
                {
                    continue;
                }
                const auto actor = actors.PrepareFromEntity(target);
                if (!actor.Valid() || state->ReferencedActorCount == state->ReferencedActors.size())
                {
                    if (actor.Valid())
                    {
                        (void) actors.DiscardPrepared(actor);
                    }
                    delete state;
                    return nullptr;
                }
                state->ReferencedActors[state->ReferencedActorCount++] = actor;
            }
        }
        Core::Containers::FixedArray<ZE_ScriptInstanceDesc, MaxLuaInstances>                                                                             instances      = {};
        Core::Containers::FixedArray<Core::Containers::FixedArray<ZE_ScriptFieldDesc, MaxLuaEntityReferences + MaxLuaNumberParameters>, MaxLuaInstances> fields         = {};
        Core::Containers::FixedArray<ZE_ScriptActionDesc, MaxLuaActions>                                                                                 actions        = {};
        const auto                                                                                                                                       first_instance = Detail::ReserveLuaWorldTokens(state->Count);
        if (!first_instance)
        {
            delete state;
            return nullptr;
        }
        for (size_t i = 0; i < state->Actions.Count; ++i)
        {
            const auto& binding = state->Actions.Entries[i];
            auto&       action  = actions[i];
            action.struct_size  = sizeof(action);
            action.name         = LuaHostText(binding.Name.data());
            action.positive_key = LuaHostText(LuaKeyLabel(binding.Positive));
            action.negative_key = binding.Negative == LuaKey::Unbound ? ZE_ScriptText{} : LuaHostText(LuaKeyLabel(binding.Negative));
        }
        for (size_t i = 0; i < state->Count; ++i)
        {
            auto& instance        = instances[i];
            instance.struct_size  = sizeof(instance);
            state->InstanceIds[i] = first_instance + i;
            instance.instance     = state->InstanceIds[i];
            instance.actor        = LuaHostActor(*state, state->Targets[i]);
            if (!instance.actor)
            {
                delete state;
                return nullptr;
            }
            const auto uuid = script_ids[i].as_bytes();
            for (size_t j = 0; j < sizeof(instance.asset.bytes); ++j)
            {
                instance.asset.bytes[j] = static_cast<uint8_t>(uuid[j]);
            }
            instance.behavior    = LuaHostText(bindings.Entries[i].Component->Behavior.data());
            instance.code_format = LuaHostText(ZE_LUA_SCRIPT_FORMAT);
            instance.code        = {reinterpret_cast<const uint8_t*>(sources[i].data()), sources[i].size()};
            size_t count         = 0;
            for (size_t j = 0; j < state->ReferenceSchemas[i].Count; ++j)
            {
                if (!LuaHostActor(*state, state->Tracked[i][j]))
                {
                    delete state;
                    return nullptr;
                }
                fields[i][count] = {sizeof(ZE_ScriptFieldDesc), ZE_SCRIPT_FIELD_ACTOR, LuaHostText(state->ReferenceSchemas[i].Names[j].data())};
                ++count;
            }
            for (size_t j = 0; j < state->NumberCounts[i]; ++j)
            {
                fields[i][count] = {sizeof(ZE_ScriptFieldDesc), ZE_SCRIPT_FIELD_NUMBER, LuaHostText(state->Numbers[i][j].Name.data())};
                ++count;
            }
            instance.fields      = count ? fields[i].data() : nullptr;
            instance.field_count = count;
        }
        ZE_ScriptWorldDesc desc                                = {};
        desc.struct_size                                       = sizeof(desc);
        desc.world                                             = Detail::ReserveLuaWorldTokens(1);
        desc.instances                                         = instances.data();
        desc.instance_count                                    = state->Count;
        desc.actions                                           = state->Actions.Count ? actions.data() : nullptr;
        desc.action_count                                      = state->Actions.Count;
        desc.source_names                                      = source_names.data();
        char                text[LuaBackendDiagnosticCapacity] = {};
        ZE_ScriptDiagnostic diagnostic                         = {.struct_size = sizeof(diagnostic), .data = text, .capacity = sizeof(text)};
        if (!desc.world || state->Script.Admit(ZE_QueryLuaScriptBackend) != ZE_SCRIPT_OK || state->Script.Prepare(LuaHostServices(state), desc, &diagnostic) != ZE_SCRIPT_OK)
        {
            Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, fmt::format("Lua gameplay: {}", text[0] ? text : "backend preparation failed"));
            delete state;
            return nullptr;
        }
        state->WorldId = desc.world;
        if (capture_reload && project && project->Context && project->Manifest.IsValid())
        {
            Detail::CaptureLuaLiveReload(*state, authoring_sources, bindings, cooked_sources, {sources.data(), state->Count}, {script_ids.data(), state->Count});
        }
        return state;
    }

    bool StartLuaWorld(LuaWorldState& state, ECS::Scene& world) noexcept
    {
        if (state.BoundWorld != &world)
        {
            return false;
        }
        if (state.Count && !state.Started)
        {
            char                text[LuaBackendDiagnosticCapacity] = {};
            ZE_ScriptDiagnostic diagnostic                         = {.struct_size = sizeof(diagnostic), .data = text, .capacity = sizeof(text)};
            state.LifecycleLogging                                 = true;
            state.Started                                          = state.Script.Activate(&diagnostic) == ZE_SCRIPT_OK;
            for (size_t i = 0; state.Started && i < state.Count; ++i)
            {
                state.Started = state.Actors && state.Actors->ActivatePrepared(state.ActorHandles[i]);
            }
            for (size_t i = 0; state.Started && i < state.ReferencedActorCount; ++i)
            {
                state.Started = state.Actors && state.Actors->ActivatePrepared(state.ReferencedActors[i]);
            }
            state.LifecycleLogging = false;
            if (!state.Started)
            {
                Logging::Logger::Log(Logging::LogChannel::GAME, Logging::LogLevel::ERR, fmt::format("Lua gameplay: {}", text[0] ? text : "backend activation failed"));
            }
            return state.Started;
        }
        return true;
    }
} // namespace ZEngine::Gameplay
