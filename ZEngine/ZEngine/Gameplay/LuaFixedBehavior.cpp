#include <ZEngine/Gameplay/LuaFixedBehavior.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <cstdio>
#include <limits>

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
        (void) HeapArena.RetainedStorage(&storage);
        return {
            .LiveLuaBytes         = UsedBytes,
            .SlabAllocatedBytes   = HeapRoute.AllocatedBytes(),
            .SlabPeakBytes        = HeapRoute.PeakBytes(),
            .SlabCapacityBytes    = HeapRoute.Capacity(),
            .CommittedBytes       = storage.CommittedBytes,
            .TrackingBytes        = storage.TrackingBytes,
            .ReservedAddressBytes = storage.ReservedAddressBytes,
        };
    }

    bool LuaFixedBehavior::PrepareAll(std::span<const std::string_view> sources) noexcept
    {
        if (State || sources.empty() || sources.size() > MaxInstances || Limits.InstructionsPerCall <= 0 || Limits.HeapBytes > (std::numeric_limits<size_t>::max() - HeapOverhead) / HeapCapacityMultiplier)
        {
            return false;
        }
        // Lua's logical byte limit excludes allocator metadata and temporary
        // overlap when reallocating. Keep these inside a separate fixed slab.
        if (!HeapArena.m_memory)
        {
            const size_t capacity = Limits.HeapBytes * HeapCapacityMultiplier + HeapOverhead;
            HeapArena.Initialize(capacity, 0, "LuaBehaviorHeap");
            if (!HeapRoute.Initialize(&HeapArena, capacity))
            {
                HeapArena.Shutdown();
                return false;
            }
        }
        State = lua_newstate(Allocate, this);
        if (!State || !lua_checkstack(State, static_cast<int>(sources.size()) + UpdateArguments + 1))
        {
            std::fprintf(stderr, "Lua movement: could not create VM\n");
            return false;
        }
        for (const auto source : sources)
        {
            if (luaL_loadbufferx(State, source.data(), source.size(), "=fixture.behavior", "t") != LUA_OK)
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
                std::fprintf(stderr, "Lua movement: chunk must return an update function\n");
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
        if (!ProtectedCall(TrampolineArgumentCount, Results))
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
            std::fprintf(stderr, "Lua movement: update must return a finite float-range displacement\n");
            Failed = true;
            return std::nullopt;
        }
        if (type != LUA_TNIL && type != LUA_TBOOLEAN)
        {
            std::fprintf(stderr, "Lua movement: goal status must be nil or boolean\n");
            Failed = true;
            return std::nullopt;
        }
        return LuaMovementResult{.Displacement = static_cast<float>(value), .Goal = goal};
    }

    bool LuaFixedBehavior::InvalidEntityResult(const char* message) noexcept
    {
        std::fprintf(stderr, "Lua entity behavior: %s\n", message);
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
        PushActions(state, input.Actions);
        lua_createtable(state, input.TrackedNames.empty() ? static_cast<int>(input.Tracked.size()) : 0, static_cast<int>(input.TrackedNames.size()));
        for (size_t i = 0; i < input.Tracked.size(); ++i)
        {
            PushPosition(state, input.Tracked[i]);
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
        if (!lua_setupvalue(state, 1, 1))
        {
            lua_settop(state, 1);
        }
        return 1;
    }

    void* LuaFixedBehavior::Allocate(void* context, void* block, size_t old_size, size_t new_size) noexcept
    {
        auto&        vm       = *static_cast<LuaFixedBehavior*>(context);
        // For a new allocation Lua passes the object type as old_size.
        const size_t retained = vm.UsedBytes - (block ? old_size : 0);
        if (new_size == 0)
        {
            vm.HeapRoute.Free(block);
            vm.UsedBytes = retained;
            return nullptr;
        }
        if (new_size > vm.Limits.HeapBytes - retained)
        {
            return nullptr;
        }
        // Lua assumes shrinking an allocation always succeeds. The route
        // retains the original block until its next growth or free.
        if (block && new_size <= old_size)
        {
            vm.UsedBytes = retained + new_size;
            return block;
        }
        auto* resized = vm.HeapRoute.Reallocate(block, block ? old_size : 0, new_size);
        if (resized)
        {
            vm.UsedBytes = retained + new_size;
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

    void LuaFixedBehavior::ReportError() const noexcept
    {
        const char* message = lua_type(State, -1) == LUA_TSTRING ? lua_tostring(State, -1) : nullptr;
        std::fprintf(stderr, "Lua movement: %.512s\n", InstructionLimitHit ? "instruction limit exceeded" : (message ? message : "non-string error"));
        lua_pop(State, 1);
    }
} // namespace ZEngine::Gameplay
