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
    static constexpr int TrampolineArgumentCount = 3;
    static constexpr int TrampolineInputIndex    = 3;
    static constexpr int UpdateStackArguments    = 2;
    static constexpr int ParentTableIndex        = -2;
    static constexpr int PositionFieldCount      = 3;
    static constexpr int AxisBindingKeyCount     = 2;
    static constexpr int PositiveAxisKeyIndex    = 2;

    struct LuaEntityKey
    {
        ZE_ScriptCallToken    Token  = 0;
        ZE_ScriptEntityHandle Entity = 0;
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

    bool LuaFixedBehavior::Prepare(std::string_view source) noexcept
    {
        return PrepareAll({&source, 1});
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

    bool LuaFixedBehavior::PrepareAll(std::span<const std::string_view> sources) noexcept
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
        if (!State || !lua_checkstack(State, static_cast<int>(sources.size()) + UpdateArguments + 1))
        {
            SetError("could not create Lua VM");
            return false;
        }
        for (const auto source : sources)
        {
            if (luaL_loadbufferx(State, source.data(), source.size(), "=gameplay.lua", "t") != LUA_OK)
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
            if (lua_istable(State, -1))
            {
                // An entity chunk returns {update, tracked_uuid_1, ...}.
                // Raw reads avoid invoking script metamethods from native code.
                auto& descriptor = EntityBehaviors[i - 1];
                bool  end        = false;
                for (size_t slot = 0; slot <= MaxTrackedEntities; ++slot)
                {
                    const auto  type  = lua_rawgeti(State, -1, static_cast<lua_Integer>(slot) + 2);
                    size_t      size  = 0;
                    const char* text  = type == LUA_TSTRING ? lua_tolstring(State, -1, &size) : nullptr;
                    const bool  valid = type == LUA_TNIL || (!end && slot < MaxTrackedEntities && Helpers::ParseCanonicalUUID(text, size, &descriptor.Tracked[slot]));
                    end               = end || type == LUA_TNIL;
                    lua_pop(State, 1);
                    if (!valid)
                    {
                        return InvalidEntityResult("expected up to four consecutive canonical tracked UUIDs");
                    }
                }
                descriptor.Active = true;
                lua_rawgeti(State, -1, 1);
                lua_remove(State, -2);
            }
            if (!lua_isfunction(State, -1))
            {
                lua_pop(State, 1);
                SetError("chunk must return an update function");
                Failed = true;
                return false;
            }
            lua_replace(State, i);
        }
        Started = true;
        return true;
    }

    bool LuaFixedBehavior::UsesEntityAPI(size_t instance) const noexcept
    {
        return instance < static_cast<size_t>(Count) && EntityBehaviors[instance].Active;
    }

    std::span<const uuids::uuid> LuaFixedBehavior::TrackedEntityUUIDs(size_t instance) const noexcept
    {
        return UsesEntityAPI(instance) ? std::span<const uuids::uuid>{EntityBehaviors[instance].Tracked} : std::span<const uuids::uuid>{};
    }

    std::optional<LuaEntityResult> LuaFixedBehavior::EvaluateEntity(float dt, size_t instance, LuaEntityInput input) noexcept
    {
        if (!Started || Failed || !UsesEntityAPI(instance))
        {
            return std::nullopt;
        }
        constexpr int Results = 4;
        lua_pushcfunction(State, InvokeEntityUpdate);
        lua_pushvalue(State, static_cast<int>(instance) + 1);
        lua_pushnumber(State, dt);
        lua_pushlightuserdata(State, &input);
        ActiveInput       = &input;
        const bool called = ProtectedCall(TrampolineArgumentCount, Results);
        ActiveInput       = nullptr;
        if (!called)
        {
            return std::nullopt;
        }
        LuaEntityResult result = {};
        const bool      valid  = ReadEntityResult(State, result);
        lua_pop(State, Results);
        if (!valid)
        {
            (void) InvalidEntityResult("expected nil or three finite coordinates, and optional bounded printable status text");
            return std::nullopt;
        }
        return result;
    }

    std::optional<LuaMovementResult> LuaFixedBehavior::Evaluate(float dt, size_t instance, LuaMovementInput input) noexcept
    {
        if (!Started || Failed || instance >= static_cast<size_t>(Count) || UsesEntityAPI(instance))
        {
            return std::nullopt;
        }
        lua_pushcfunction(State, InvokeUpdate);
        lua_pushvalue(State, static_cast<int>(instance) + 1);
        lua_pushnumber(State, dt);
        lua_pushlightuserdata(State, &input);
        if (!ProtectedCall(TrampolineArgumentCount, UpdateResults))
        {
            return std::nullopt;
        }
        const bool numeric = lua_type(State, -2) == LUA_TNUMBER;
        const auto value   = numeric ? lua_tonumber(State, -2) : lua_Number{};
        const auto type    = lua_type(State, -1);
        const auto goal    = type == LUA_TBOOLEAN ? (lua_toboolean(State, -1) ? LuaGoalStatus::Reached : LuaGoalStatus::InProgress) : LuaGoalStatus::Hidden;
        lua_pop(State, UpdateResults);
        if (!numeric || !std::isfinite(value) || std::abs(value) > (std::numeric_limits<float>::max)())
        {
            SetError("update must return a finite float-range displacement");
            Failed = true;
            return std::nullopt;
        }
        if (type != LUA_TNIL && type != LUA_TBOOLEAN)
        {
            SetError("goal status must be nil or boolean");
            Failed = true;
            return std::nullopt;
        }
        return LuaMovementResult{.Displacement = static_cast<float>(value), .Goal = goal};
    }

    bool LuaFixedBehavior::InvalidEntityResult(const char* message) noexcept
    {
        SetError(message);
        Failed = true;
        return false;
    }

    bool LuaFixedBehavior::ReadEntityResult(lua_State* state, LuaEntityResult& result) noexcept
    {
        constexpr int X      = -4;
        constexpr int Y      = -3;
        constexpr int Z      = -2;
        constexpr int Status = -1;
        if (!(lua_isnil(state, X) && lua_isnil(state, Y) && lua_isnil(state, Z)))
        {
            const auto read = [state](int index, float& output) {
                if (lua_type(state, index) != LUA_TNUMBER)
                {
                    return false;
                }
                const auto value = lua_tonumber(state, index);
                if (!std::isfinite(value) || std::abs(value) > (std::numeric_limits<float>::max)())
                {
                    return false;
                }
                output = static_cast<float>(value);
                return true;
            };
            LuaPosition position = {};
            if (!read(X, position.X) || !read(Y, position.Y) || !read(Z, position.Z))
            {
                return false;
            }
            result.Position = position;
        }
        if (lua_isnil(state, Status))
        {
            return true;
        }
        if (lua_type(state, Status) != LUA_TSTRING)
        {
            return false;
        }
        size_t      size = 0;
        const auto* text = lua_tolstring(state, Status, &size);
        if (size >= result.Status.size())
        {
            return false;
        }
        for (size_t i = 0; i < size; ++i)
        {
            if (text[i] < ' ' || text[i] > '~')
            {
                return false;
            }
        }
        return !size || Helpers::secure_memcpy(result.Status.data(), result.Status.size(), text, size) == Helpers::MEMORY_OP_SUCCESS;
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

    int LuaFixedBehavior::InvokeEntityUpdate(lua_State* state) noexcept
    {
        const auto& input = *static_cast<const LuaEntityInput*>(lua_touserdata(state, TrampolineInputIndex));
        lua_settop(state, UpdateStackArguments);
        PushPosition(state, input.Self);
        if (input.Host && input.Token && input.SelfHandle)
        {
            AttachEntityMethods(state, input.Token, input.SelfHandle);
        }
        PushActions(state, input.Actions);
        lua_createtable(state, input.TrackedNames.empty() ? static_cast<int>(input.Tracked.size()) : 0, static_cast<int>(input.TrackedNames.size()));
        for (size_t i = 0; i < input.Tracked.size(); ++i)
        {
            PushPosition(state, input.Tracked[i]);
            if (input.Host && input.Token && i < input.TrackedHandles.size() && input.TrackedHandles[i])
            {
                AttachEntityMethods(state, input.Token, input.TrackedHandles[i]);
            }
            if (i < input.TrackedNames.size())
            {
                lua_setfield(state, ParentTableIndex, input.TrackedNames[i].data());
            }
            else
            {
                lua_rawseti(state, ParentTableIndex, static_cast<lua_Integer>(i) + 1);
            }
        }
        const auto count = input.Bindings ? input.Bindings->Count : 0;
        lua_createtable(state, 0, static_cast<int>(count));
        for (size_t i = 0; i < count; ++i)
        {
            const auto& binding  = input.Bindings->Entries[i];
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
        lua_createtable(state, 0, static_cast<int>(input.Numbers.size()));
        for (const auto& number : input.Numbers)
        {
            lua_pushnumber(state, number.Value);
            lua_setfield(state, ParentTableIndex, number.Name.data());
        }
        constexpr int Arguments = 6;
        constexpr int Results   = 4;
        lua_call(state, Arguments, Results);
        return Results;
    }

    int LuaFixedBehavior::InvokeUpdate(lua_State* state) noexcept
    {
        // All allocating Lua calls are under lua_pcall. The native pointer
        // is only a trampoline argument; scripts receive copied values.
        const auto& input = *static_cast<const LuaMovementInput*>(lua_touserdata(state, TrampolineInputIndex));
        lua_settop(state, UpdateStackArguments);
        lua_pushnumber(state, input.LocalX);
        lua_pushnumber(state, input.MoveX);
        lua_pushboolean(state, input.ResetPressed);
        if (input.GoalX)
        {
            lua_pushnumber(state, *input.GoalX);
        }
        else
        {
            lua_pushnil(state);
        }
        if (input.Actions.empty())
        {
            lua_pushnil(state);
        }
        else
        {
            PushActions(state, input.Actions);
        }
        lua_call(state, UpdateArguments, UpdateResults);
        return UpdateResults;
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

    void LuaFixedBehavior::AttachEntityMethods(lua_State* state, ZE_ScriptCallToken token, ZE_ScriptEntityHandle entity) noexcept
    {
        auto* key = static_cast<LuaEntityKey*>(lua_newuserdatauv(state, sizeof(LuaEntityKey), 0));
        new (key) LuaEntityKey{token, entity};
        lua_pushcclosure(state, GetComponent, 1);
        lua_setfield(state, -2, "get_component");
    }

    int LuaFixedBehavior::GetComponent(lua_State* state) noexcept
    {
        void* context = nullptr;
        (void) lua_getallocf(state, &context);
        auto*                 behavior = static_cast<LuaFixedBehavior*>(context);
        auto*                 key      = static_cast<LuaEntityKey*>(lua_touserdata(state, lua_upvalueindex(1)));
        const LuaEntityInput* input    = behavior->ActiveInput;
        if (!key || !input || input->Token != key->Token || !input->Host)
        {
            return luaL_error(state, "entity handle has expired");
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
            if (host->abi_minor < 2 || host->struct_size < offsetof(ZE_ScriptHostAPI, read_transform) + sizeof(ZE_ScriptHostAPI::read_transform) || !host->read_transform)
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
            if (host->abi_minor < 2 || host->struct_size < offsetof(ZE_ScriptHostAPI, read_rigid_body) + sizeof(ZE_ScriptHostAPI::read_rigid_body) || !host->read_rigid_body)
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
        auto*                 behavior = static_cast<LuaFixedBehavior*>(context);
        auto*                 key      = static_cast<LuaEntityKey*>(lua_touserdata(state, lua_upvalueindex(1)));
        const LuaEntityInput* input    = behavior->ActiveInput;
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
