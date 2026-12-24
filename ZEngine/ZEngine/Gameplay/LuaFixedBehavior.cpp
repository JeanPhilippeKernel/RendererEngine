#include <ZEngine/Gameplay/LuaFixedBehavior.h>
#include <ZEngine/Gameplay/ScriptBackendABI.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <new>

extern "C"
{
#include <lauxlib.h>
#include <lua.h>
}

namespace ZEngine::Gameplay
{
    static constexpr int ParentTableIndex     = -2;
    static constexpr int PositionFieldCount   = 3;
    static constexpr int AxisBindingKeyCount  = 2;
    static constexpr int PositiveAxisKeyIndex = 2;

    struct LuaActorKey
    {
        ZE_ScriptCallToken   Token  = 0;
        ZE_ScriptActorHandle Entity = 0;
    };

    bool LuaBehaviorHeap::Initialize(size_t limit) noexcept
    {
        if (Arena.m_memory || !limit || limit > ((std::numeric_limits<size_t>::max)() - Overhead) / CapacityMultiplier)
        {
            return false;
        }
        const size_t capacity = limit * CapacityMultiplier + Overhead;
        Arena.Initialize(capacity, 0, "LuaBehaviorHeap");
        if (!Arena.m_memory || !Route.Initialize(&Arena, capacity))
        {
            Arena.Shutdown();
            return false;
        }
        Limit = limit;
        return true;
    }

    LuaFixedBehavior::~LuaFixedBehavior()
    {
        if (State)
        {
            lua_close(State);
        }
    }

    bool LuaFixedBehavior::Prepare(std::string_view source, const char* chunk_name) noexcept
    {
        return PrepareAll({&source, 1}, chunk_name);
    }

    LuaHeapUsage LuaFixedBehavior::MemoryUsage() const noexcept
    {
        Core::Memory::ArenaRetainedStorage storage = {};
        (void) Heap->Arena.RetainedStorage(&storage);
        return {
            .LiveLuaBytes         = UsedBytes,
            .SlabAllocatedBytes   = Heap->Route.AllocatedBytes(),
            .SlabPeakBytes        = Heap->Route.PeakBytes(),
            .SlabCapacityBytes    = Heap->Route.Capacity(),
            .CommittedBytes       = storage.CommittedBytes,
            .TrackingBytes        = storage.TrackingBytes,
            .ReservedAddressBytes = storage.ReservedAddressBytes,
        };
    }

    bool LuaFixedBehavior::PrepareAll(std::span<const std::string_view> sources, const char* chunk_name) noexcept
    {
        if (State || sources.empty() || sources.size() > MaxInstances || Limits.InstructionsPerCall <= 0)
        {
            return false;
        }
        // Lua's logical byte limit excludes allocator metadata and temporary
        // overlap when reallocating. Keep these inside a separate fixed slab.
        if (!Heap->Arena.m_memory && !Heap->Initialize(Limits.HeapBytes))
        {
            return false;
        }
        State = lua_newstate(Allocate, this);
        if (!State || !lua_checkstack(State, static_cast<int>(sources.size()) + ActorCallbackArguments + 2))
        {
            SetError("could not create Lua VM");
            return false;
        }
        for (const auto source : sources)
        {
            if (luaL_loadbufferx(State, source.data(), source.size(), chunk_name ? chunk_name : "=script", "t") != LUA_OK)
            {
                ReportError();
                return false;
            }
            lua_pushcfunction(State, SetPrivateEnvironment);
            lua_insert(State, -2);
            if (lua_pcall(State, 1, 1, 0) != LUA_OK)
            {
                ReportError();
                return false;
            }
        }
        Count = static_cast<int>(sources.size());
        return true;
    }

    bool LuaFixedBehavior::Start() noexcept
    {
        if (!Count || Started || Failed)
        {
            return false;
        }
        for (int i = 1; i <= Count; ++i)
        {
            lua_pushvalue(State, i);
            if (!ProtectedCall(0))
            {
                return false;
            }
            if (!lua_istable(State, -1))
            {
                lua_pop(State, 1);
                SetError("script must return an Actor callback table");
                Failed = true;
                return false;
            }
            lua_pushcfunction(State, ValidateActorDescriptor);
            lua_pushvalue(State, -2);
            if (!ProtectedCall(1, 1))
            {
                return false;
            }
            ActorBehaviors[i - 1].StateRef = static_cast<int>(lua_tointeger(State, -1));
            lua_pop(State, 1);
            lua_replace(State, i);
        }
        Started = true;
        return true;
    }

    bool LuaFixedBehavior::ActorCreated(size_t instance) const noexcept
    {
        return Started && instance < static_cast<size_t>(Count) && ActorBehaviors[instance].Created;
    }

    void LuaFixedBehavior::InheritActorLifecycle(size_t instance, const LuaFixedBehavior& previous) noexcept
    {
        if (Started && previous.Started && instance < static_cast<size_t>(Count) && instance < static_cast<size_t>(previous.Count))
        {
            ActorBehaviors[instance].Created       = previous.ActorBehaviors[instance].Created;
            ActorBehaviors[instance].ReloadPending = previous.ActorBehaviors[instance].Created;
        }
    }

    bool LuaFixedBehavior::RunActorCallback(size_t instance, float dt, LuaActorInput& input, int callback) noexcept
    {
        if (!Started || Failed || instance >= static_cast<size_t>(Count))
        {
            return false;
        }
        auto& actor = ActorBehaviors[instance];
        if (!actor.Created)
        {
            if (!CallActorCallback(instance, dt, input, ActorCreate))
            {
                return false;
            }
            actor.Created = true;
        }
        else if (actor.ReloadPending)
        {
            actor.ReloadPending = false;
            if (!CallActorCallback(instance, dt, input, ActorReload))
            {
                return false;
            }
        }
        return CallActorCallback(instance, dt, input, callback);
    }

    bool LuaFixedBehavior::FixedUpdate(float dt, size_t instance, LuaActorInput input) noexcept
    {
        return RunActorCallback(instance, dt, input, ActorUpdate);
    }

    bool LuaFixedBehavior::EvaluateActorFrame(float dt, size_t instance, LuaActorInput input) noexcept
    {
        return RunActorCallback(instance, dt, input, ActorFrame);
    }

    bool LuaFixedBehavior::StopActor(size_t instance, LuaActorInput input) noexcept
    {
        if (!ActorCreated(instance))
        {
            return true;
        }
        ActorBehaviors[instance].Created = false;
        return CallActorCallback(instance, 0.f, input, ActorDestroy);
    }

    void LuaFixedBehavior::PushPosition(lua_State* state, const LuaPosition& position) noexcept
    {
        lua_createtable(state, 0, PositionFieldCount);
        lua_pushnumber(state, position.X);
        lua_setfield(state, ParentTableIndex, "x");
        lua_pushnumber(state, position.Y);
        lua_setfield(state, ParentTableIndex, "y");
        lua_pushnumber(state, position.Z);
        lua_setfield(state, ParentTableIndex, "z");
    }

    void LuaFixedBehavior::PushActions(lua_State* state, std::span<const LuaActionValue> actions) noexcept
    {
        lua_createtable(state, 0, static_cast<int>(actions.size()));
        for (const auto& value : actions)
        {
            if (value.IsButton)
            {
                lua_pushboolean(state, value.JustPressed);
            }
            else
            {
                lua_pushnumber(state, value.Axis);
            }
            lua_setfield(state, ParentTableIndex, value.Name);
        }
    }

    void LuaFixedBehavior::PushBindings(lua_State* state, const LuaActionMap* bindings) noexcept
    {
        const auto count = bindings ? bindings->Count : 0;
        lua_createtable(state, 0, static_cast<int>(count));
        for (size_t i = 0; i < count; ++i)
        {
            const auto& binding  = bindings->Entries[i];
            const auto  positive = LuaKeyLabel(binding.Positive);
            if (binding.Negative != LuaKey::Unbound)
            {
                const auto negative = LuaKeyLabel(binding.Negative);
                lua_createtable(state, AxisBindingKeyCount, 0);
                lua_pushlstring(state, negative.data(), negative.size());
                lua_rawseti(state, ParentTableIndex, 1);
                lua_pushlstring(state, positive.data(), positive.size());
                lua_rawseti(state, ParentTableIndex, PositiveAxisKeyIndex);
            }
            else
            {
                lua_pushlstring(state, positive.data(), positive.size());
            }
            lua_setfield(state, ParentTableIndex, binding.Name.data());
        }
    }

    int LuaFixedBehavior::ValidateActorDescriptor(lua_State* state) noexcept
    {
        lua_pushnil(state);
        while (lua_next(state, 1) != 0)
        {
            if (lua_type(state, -2) != LUA_TSTRING || lua_type(state, -1) != LUA_TFUNCTION)
            {
                return luaL_error(state, "Actor callback table accepts only named functions");
            }
            size_t                 length = 0;
            const char*            text   = lua_tolstring(state, -2, &length);
            const std::string_view name{text, length};
            if (name != "on_create" && name != "on_update" && name != "on_fixed_update" && name != "on_reload" && name != "on_destroy")
            {
                return luaL_error(state, "unknown Actor lifecycle callback");
            }
            lua_pop(state, 1);
        }
        lua_newtable(state);
        const int state_ref = luaL_ref(state, LUA_REGISTRYINDEX);
        lua_pushinteger(state, state_ref);
        return 1;
    }

    int LuaFixedBehavior::InvokeActorCallback(lua_State* state) noexcept
    {
        const auto& input    = *static_cast<const LuaActorInput*>(lua_touserdata(state, 3));
        const int   callback = static_cast<int>(lua_tointeger(state, 4));
        const char* name     = callback == ActorCreate ? "on_create" : callback == ActorDestroy ? "on_destroy" : callback == ActorFrame ? "on_update" : callback == ActorReload ? "on_reload" : "on_fixed_update";
        lua_pushstring(state, name);
        if (lua_rawget(state, 1) == LUA_TNIL)
        {
            return 0;
        }
        lua_createtable(state, 0, 6);
        if (input.Host && input.Token && input.SelfHandle)
        {
            AttachActorMethods(state, input.Token, input.SelfHandle);
        }
        PushActions(state, input.Actions);
        lua_setfield(state, ParentTableIndex, "actions");
        PushBindings(state, input.Bindings);
        lua_setfield(state, ParentTableIndex, "bindings");
        lua_createtable(state, 0, static_cast<int>(input.Numbers.size()));
        for (const auto& number : input.Numbers)
        {
            lua_pushnumber(state, number.Value);
            lua_setfield(state, ParentTableIndex, number.Name.data());
        }
        lua_setfield(state, ParentTableIndex, "fields");
        lua_createtable(state, 0, static_cast<int>(input.TrackedNames.size()));
        for (size_t i = 0; i < input.Tracked.size() && i < input.TrackedNames.size(); ++i)
        {
            if (i >= input.TrackedHandles.size() || !input.TrackedHandles[i])
            {
                lua_pushnil(state);
                lua_setfield(state, ParentTableIndex, input.TrackedNames[i].data());
                continue;
            }
            PushPosition(state, input.Tracked[i]);
            if (input.Host && input.Token && i < input.TrackedHandles.size() && input.TrackedHandles[i])
            {
                AttachActorMethods(state, input.Token, input.TrackedHandles[i]);
            }
            lua_setfield(state, ParentTableIndex, input.TrackedNames[i].data());
        }
        lua_setfield(state, ParentTableIndex, "references");
        lua_rawgeti(state, LUA_REGISTRYINDEX, lua_tointeger(state, 5));
        lua_setfield(state, ParentTableIndex, "state");
        if (callback == ActorCreate || callback == ActorDestroy || callback == ActorReload)
        {
            lua_call(state, 1, 0);
        }
        else
        {
            lua_pushvalue(state, 2);
            lua_call(state, 2, 0);
        }
        return 0;
    }

    bool LuaFixedBehavior::CallActorCallback(size_t instance, float dt, LuaActorInput& input, int callback) noexcept
    {
        lua_pushcfunction(State, InvokeActorCallback);
        lua_pushvalue(State, static_cast<int>(instance) + 1);
        lua_pushnumber(State, dt);
        lua_pushlightuserdata(State, &input);
        lua_pushinteger(State, callback);
        lua_pushinteger(State, ActorBehaviors[instance].StateRef);
        ActiveInput       = &input;
        const bool called = ProtectedCall(5, 0);
        ActiveInput       = nullptr;
        return called;
    }

    int LuaFixedBehavior::SetPrivateEnvironment(lua_State* state) noexcept
    {
        // Runs inside lua_pcall so table-allocation errors cannot escape into C++.
        lua_newtable(state);
        lua_createtable(state, 0, 3);
        lua_pushinteger(state, ZE_SCRIPT_LOG_INFO);
        lua_pushcclosure(state, LogMessage, 1);
        lua_setfield(state, -2, "info");
        lua_pushinteger(state, ZE_SCRIPT_LOG_WARN);
        lua_pushcclosure(state, LogMessage, 1);
        lua_setfield(state, -2, "warn");
        lua_pushinteger(state, ZE_SCRIPT_LOG_ERROR);
        lua_pushcclosure(state, LogMessage, 1);
        lua_setfield(state, -2, "error");
        lua_setfield(state, -2, "log");
        if (!lua_setupvalue(state, 1, 1))
        {
            lua_settop(state, 1);
        }
        return 1;
    }

    int LuaFixedBehavior::LogMessage(lua_State* state) noexcept
    {
        void* context = nullptr;
        (void) lua_getallocf(state, &context);
        auto* behavior = static_cast<LuaFixedBehavior*>(context);
        if (lua_gettop(state) != 1 || lua_type(state, 1) != LUA_TSTRING)
        {
            return luaL_error(state, "log expects one string");
        }
        size_t      length  = 0;
        const char* message = lua_tolstring(state, 1, &length);
        if (length > ZE_SCRIPT_LOG_MAX_BYTES)
        {
            return luaL_error(state, "log message exceeds maximum length");
        }
        if (!behavior->LogSink || !behavior->LogSink(behavior->LogContext, static_cast<uint32_t>(lua_tointeger(state, lua_upvalueindex(1))), message, length))
        {
            return luaL_error(state, "logging is unavailable outside an active update");
        }
        return 0;
    }

    void LuaFixedBehavior::AttachActorMethods(lua_State* state, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity) noexcept
    {
        auto* key = static_cast<LuaActorKey*>(lua_newuserdatauv(state, sizeof(LuaActorKey), 0));
        new (key) LuaActorKey{token, entity};
        lua_pushcclosure(state, GetComponent, 1);
        lua_setfield(state, -2, "get_component");
        key = static_cast<LuaActorKey*>(lua_newuserdatauv(state, sizeof(LuaActorKey), 0));
        new (key) LuaActorKey{token, entity};
        lua_pushcclosure(state, DestroyActor, 1);
        lua_setfield(state, -2, "destroy");
        key = static_cast<LuaActorKey*>(lua_newuserdatauv(state, sizeof(LuaActorKey), 0));
        new (key) LuaActorKey{token, entity};
        lua_pushcclosure(state, SetActorStatus, 1);
        lua_setfield(state, -2, "set_status");
    }

    int LuaFixedBehavior::SetActorStatus(lua_State* state) noexcept
    {
        void* context = nullptr;
        (void) lua_getallocf(state, &context);
        auto*                behavior = static_cast<LuaFixedBehavior*>(context);
        const auto*          key      = static_cast<const LuaActorKey*>(lua_touserdata(state, lua_upvalueindex(1)));
        const LuaActorInput* input    = behavior->ActiveInput;
        if (!key || !input || input->Token != key->Token || !input->Host || key->Entity != input->SelfHandle || !input->Instance)
        {
            return luaL_error(state, "Actor handle has expired or is not owned by this script");
        }
        if (lua_gettop(state) != 2 || lua_type(state, 2) != LUA_TSTRING || !input->Host->stage_status)
        {
            return luaL_error(state, "set_status expects a string");
        }
        size_t      size = 0;
        const char* text = lua_tolstring(state, 2, &size);
        if (input->Host->stage_status(input->Host->context, key->Token, input->Instance, {text, size}) != ZE_SCRIPT_OK)
        {
            return luaL_error(state, "Actor status is unavailable or invalid");
        }
        return 0;
    }

    int LuaFixedBehavior::DestroyActor(lua_State* state) noexcept
    {
        void* context = nullptr;
        (void) lua_getallocf(state, &context);
        auto*                behavior = static_cast<LuaFixedBehavior*>(context);
        const auto*          key      = static_cast<const LuaActorKey*>(lua_touserdata(state, lua_upvalueindex(1)));
        const LuaActorInput* input    = behavior->ActiveInput;
        if (!key || !input || input->Token != key->Token || !input->Host || key->Entity != input->SelfHandle)
        {
            return luaL_error(state, "Actor handle has expired or is not owned by this script");
        }
        if (lua_gettop(state) != 1 || !input->Host->destroy_actor || input->Host->destroy_actor(input->Host->context, key->Token, key->Entity) != ZE_SCRIPT_OK)
        {
            return luaL_error(state, "Actor destruction is unavailable");
        }
        return 0;
    }

    int LuaFixedBehavior::GetComponent(lua_State* state) noexcept
    {
        void* context = nullptr;
        (void) lua_getallocf(state, &context);
        auto*                behavior = static_cast<LuaFixedBehavior*>(context);
        auto*                key      = static_cast<LuaActorKey*>(lua_touserdata(state, lua_upvalueindex(1)));
        const LuaActorInput* input    = behavior->ActiveInput;
        if (!key || !input || input->Token != key->Token || !input->Host)
        {
            return luaL_error(state, "Actor handle has expired");
        }
        const ZE_ScriptHostAPI* host = input->Host;
        if (lua_gettop(state) != 2 || lua_type(state, 2) != LUA_TSTRING)
        {
            return luaL_error(state, "get_component expects a component name");
        }
        size_t                 length = 0;
        const char*            name   = lua_tolstring(state, 2, &length);
        const std::string_view component{name, length};
        if (component == "Transform")
        {
            if (host->struct_size < offsetof(ZE_ScriptHostAPI, read_transform) + sizeof(ZE_ScriptHostAPI::read_transform) || !host->read_transform)
            {
                return luaL_error(state, "Transform access is unavailable");
            }
            ZE_ScriptTransform    value  = {};
            const ZE_ScriptStatus result = host->read_transform(host->context, key->Token, key->Entity, &value);
            if (result == ZE_SCRIPT_NOT_FOUND)
            {
                lua_pushnil(state);
                return 1;
            }
            if (result != ZE_SCRIPT_OK)
            {
                return luaL_error(state, "could not read Transform");
            }
            lua_createtable(state, 0, 4);
            PushPosition(state, {value.position.x, value.position.y, value.position.z});
            lua_setfield(state, -2, "position");
            PushPosition(state, {value.rotation_radians.x, value.rotation_radians.y, value.rotation_radians.z});
            lua_setfield(state, -2, "rotation");
            PushPosition(state, {value.scale.x, value.scale.y, value.scale.z});
            lua_setfield(state, -2, "scale");
            lua_pushvalue(state, lua_upvalueindex(1));
            lua_pushcclosure(state, SetPosition, 1);
            lua_setfield(state, -2, "set_position");
            return 1;
        }
        if (component == "RigidBody")
        {
            if (host->struct_size < offsetof(ZE_ScriptHostAPI, read_rigid_body) + sizeof(ZE_ScriptHostAPI::read_rigid_body) || !host->read_rigid_body)
            {
                return luaL_error(state, "RigidBody access is unavailable");
            }
            ZE_ScriptRigidBody    value  = {};
            const ZE_ScriptStatus result = host->read_rigid_body(host->context, key->Token, key->Entity, &value);
            if (result == ZE_SCRIPT_NOT_FOUND)
            {
                lua_pushnil(state);
                return 1;
            }
            if (result != ZE_SCRIPT_OK)
            {
                return luaL_error(state, "could not read RigidBody");
            }
            lua_createtable(state, 0, 4);
            lua_pushinteger(state, value.motion_type);
            lua_setfield(state, -2, "motion_type");
            lua_pushnumber(state, value.mass);
            lua_setfield(state, -2, "mass");
            lua_pushnumber(state, value.friction);
            lua_setfield(state, -2, "friction");
            lua_pushnumber(state, value.restitution);
            lua_setfield(state, -2, "restitution");
            return 1;
        }
        return luaL_error(state, "unknown component type");
    }

    int LuaFixedBehavior::SetPosition(lua_State* state) noexcept
    {
        void* context = nullptr;
        (void) lua_getallocf(state, &context);
        auto*                behavior = static_cast<LuaFixedBehavior*>(context);
        auto*                key      = static_cast<LuaActorKey*>(lua_touserdata(state, lua_upvalueindex(1)));
        const LuaActorInput* input    = behavior->ActiveInput;
        if (!key || !input || input->Token != key->Token || !input->Host || !input->Host->stage_position)
        {
            return luaL_error(state, "component handle has expired");
        }
        if (lua_gettop(state) != 4 || lua_type(state, 2) != LUA_TNUMBER || lua_type(state, 3) != LUA_TNUMBER || lua_type(state, 4) != LUA_TNUMBER)
        {
            return luaL_error(state, "set_position expects three numbers");
        }
        const lua_Number x       = lua_tonumber(state, 2);
        const lua_Number y       = lua_tonumber(state, 3);
        const lua_Number z       = lua_tonumber(state, 4);
        constexpr auto   maximum = (std::numeric_limits<float>::max)();
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || std::abs(x) > maximum || std::abs(y) > maximum || std::abs(z) > maximum)
        {
            return luaL_error(state, "set_position requires finite coordinates");
        }
        const ZE_ScriptVec3 value = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
        if (input->Host->stage_position(input->Host->context, key->Token, key->Entity, &value) != ZE_SCRIPT_OK)
        {
            return luaL_error(state, "position write is not permitted");
        }
        return 0;
    }

    void* LuaFixedBehavior::Allocate(void* context, void* block, size_t old_size, size_t new_size) noexcept
    {
        auto&        vm       = *static_cast<LuaFixedBehavior*>(context);
        // For a new allocation Lua passes the object type as old_size.
        const size_t retained = vm.UsedBytes - (block ? old_size : 0);
        if (new_size == 0)
        {
            vm.Heap->Route.Free(block);
            vm.UsedBytes        = retained;
            vm.Heap->UsedBytes -= block ? old_size : 0;
            return nullptr;
        }
        const size_t shared_retained = vm.Heap->UsedBytes - (block ? old_size : 0);
        if (retained > vm.Limits.HeapBytes || new_size > vm.Limits.HeapBytes - retained || shared_retained > vm.Heap->Limit || new_size > vm.Heap->Limit - shared_retained)
        {
            return nullptr;
        }
        // Lua assumes shrinking an allocation always succeeds. The route
        // retains the original block until its next growth or free.
        if (block && new_size <= old_size)
        {
            vm.UsedBytes       = retained + new_size;
            vm.Heap->UsedBytes = shared_retained + new_size;
            return block;
        }
        auto* resized = vm.Heap->Route.Reallocate(block, block ? old_size : 0, new_size);
        if (resized)
        {
            vm.UsedBytes       = retained + new_size;
            vm.Heap->UsedBytes = shared_retained + new_size;
        }
        return resized;
    }

    void LuaFixedBehavior::OnInstructionLimit(lua_State* state, lua_Debug*) noexcept
    {
        void* context = nullptr;
        (void) lua_getallocf(state, &context);
        static_cast<LuaFixedBehavior*>(context)->InstructionLimitHit = true;
        // No allocation or non-trivial C++ locals on the Lua longjmp path.
        lua_pushnil(state);
        lua_error(state);
    }

    bool LuaFixedBehavior::ProtectedCall(int args, int results) noexcept
    {
        InstructionLimitHit = false;
        lua_sethook(State, OnInstructionLimit, LUA_MASKCOUNT, Limits.InstructionsPerCall);
        const int status = lua_pcall(State, args, results, 0);
        lua_sethook(State, nullptr, 0, 0);
        if (status == LUA_OK && !InstructionLimitHit)
        {
            return true;
        }
        Failed = true;
        ReportError();
        return false;
    }

    void LuaFixedBehavior::SetError(const char* message) noexcept
    {
        std::snprintf(Error.data(), Error.size(), "%s", message ? message : "unknown Lua error");
    }

    void LuaFixedBehavior::ReportError() noexcept
    {
        const char* message = lua_type(State, -1) == LUA_TSTRING ? lua_tostring(State, -1) : nullptr;
        SetError(InstructionLimitHit ? "instruction limit exceeded" : (message ? message : "non-string error"));
        lua_pop(State, 1);
    }
} // namespace ZEngine::Gameplay
