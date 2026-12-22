#pragma once
#include <ZEngine/Core/Memory/SlabAllocationRoute.h>
#include <ZEngine/Gameplay/LuaActionMap.h>
#include <ZEngine/Gameplay/LuaBehaviorManifest.h>
#include <ZEngine/Gameplay/ScriptBackendABI.h>
#include <ZEngine/Helpers/UUID.h>
#include <cmath>
#include <optional>
#include <span>
#include <string_view>

struct lua_State;
struct lua_Debug;

namespace ZEngine::Gameplay
{
    struct LuaBehaviorLimits
    {
        size_t HeapBytes           = 256 * 1024;
        int    InstructionsPerCall = 10'000;
    };

    struct LuaHeapUsage
    {
        size_t LiveLuaBytes         = 0;
        size_t SlabAllocatedBytes   = 0;
        size_t SlabPeakBytes        = 0;
        size_t SlabCapacityBytes    = 0;
        size_t CommittedBytes       = 0;
        size_t TrackingBytes        = 0;
        size_t ReservedAddressBytes = 0;
    };

    /// Owner-thread pool shared by the live and candidate VMs of one world.
    /// Every VM must be destroyed before the pool.
    struct LuaBehaviorHeap
    {
        static constexpr size_t           CapacityMultiplier = 4;
        static constexpr size_t           Overhead           = 64 * 1024;

        /// Initialize the bounded pool with the requested Lua allocation limit.
        [[nodiscard]] bool                Initialize(size_t limit) noexcept;

        Core::Memory::ArenaAllocator      Arena     = {};
        Core::Memory::SlabAllocationRoute Route     = {};
        size_t                            UsedBytes = 0;
        size_t                            Limit     = 0;
    };

    // Values copied into one callback; Lua never retains a native object or input slot.
    struct LuaMovementInput
    {
        std::span<const LuaActionValue> Actions      = {};
        std::optional<float>            GoalX        = {};
        float                           LocalX       = 0.f;
        float                           MoveX        = 0.f;
        bool                            ResetPressed = false;
    };

    enum class LuaGoalStatus : unsigned char
    {
        Hidden,
        InProgress,
        Reached,
    };

    struct LuaMovementResult
    {
        float         Displacement = 0.f;
        LuaGoalStatus Goal         = LuaGoalStatus::Hidden;
    };

    struct LuaPosition
    {
        float              X = 0.f;
        float              Y = 0.f;
        float              Z = 0.f;

        [[nodiscard]] bool IsFinite() const noexcept
        {
            return std::isfinite(X) && std::isfinite(Y) && std::isfinite(Z);
        }
    };

    struct LuaEntityInput
    {
        std::span<const LuaActionValue>        Actions        = {};
        std::span<const LuaPosition>           Tracked        = {};
        LuaPosition                            Self           = {};
        const LuaActionMap*                    Bindings       = nullptr;
        std::span<const LuaReferenceName>      TrackedNames   = {};
        std::span<const LuaNumberValue>        Numbers        = {};
        const ZE_ScriptHostAPI*                Host           = nullptr;
        ZE_ScriptCallToken                     Token          = 0;
        ZE_ScriptEntityHandle                  SelfHandle     = 0;
        std::span<const ZE_ScriptEntityHandle> TrackedHandles = {};
    };

    inline constexpr size_t LuaStatusCapacity = 64;

    struct LuaEntityResult
    {
        Core::Containers::FixedArray<char, LuaStatusCapacity> Status   = {};
        std::optional<LuaPosition>                            Position = {};
    };

    // Prototype for trusted scripts: no native object bindings or standard libraries.
    // Compile privately; execute the chunk only once the world admits a step.
    struct LuaFixedBehavior
    {
        static constexpr size_t MaxInstances       = 16;
        static constexpr size_t MaxTrackedEntities = 4;
        using TrackedEntities                      = Core::Containers::FixedArray<uuids::uuid, MaxTrackedEntities>;
        using LogFn                                = bool (*)(void*, uint32_t, const char*, size_t) noexcept;
        explicit LuaFixedBehavior(LuaBehaviorLimits limits = {}, LuaBehaviorHeap* shared_heap = nullptr) noexcept : Heap(shared_heap ? shared_heap : &LocalHeap), Limits(limits) {}
        LuaFixedBehavior(const LuaFixedBehavior&)            = delete;
        LuaFixedBehavior& operator=(const LuaFixedBehavior&) = delete;

        ~LuaFixedBehavior();

        [[nodiscard]] bool                             Prepare(std::string_view source) noexcept;

        [[nodiscard]] bool                             PrepareAll(std::span<const std::string_view> sources) noexcept;

        [[nodiscard]] bool                             Start() noexcept;

        /// Owner-thread snapshot; slab bytes are included in committed arena bytes.
        [[nodiscard]] LuaHeapUsage                     MemoryUsage() const noexcept;

        [[nodiscard]] bool                             UsesEntityAPI(size_t instance) const noexcept;

        [[nodiscard]] std::span<const uuids::uuid>     TrackedEntityUUIDs(size_t instance) const noexcept;

        [[nodiscard]] std::optional<LuaEntityResult>   EvaluateEntity(float dt, size_t instance, LuaEntityInput input) noexcept;

        [[nodiscard]] std::optional<LuaMovementResult> Evaluate(float dt, size_t instance = 0, LuaMovementInput input = {}) noexcept;

        /// Install a borrowed sink and context for Lua diagnostics and log messages.
        void                                           SetLogSink(LogFn sink, void* context) noexcept
        {
            LogSink    = sink;
            LogContext = context;
        }
        /// Return the last stored error; the view is owned by this behavior.
        [[nodiscard]] const char* LastError() const noexcept
        {
            return Error.data();
        }

    private:
        static constexpr int UpdateArguments = 6;
        static constexpr int UpdateResults   = 2;

        struct EntityBehavior
        {
            TrackedEntities Tracked = {};
            bool            Active  = false;
        };

        bool                                                       InvalidEntityResult(const char* message) noexcept;

        static bool                                                ReadEntityResult(lua_State* state, LuaEntityResult& result) noexcept;

        static void                                                PushPosition(lua_State* state, const LuaPosition& position) noexcept;

        static void                                                PushActions(lua_State* state, std::span<const LuaActionValue> actions) noexcept;

        static int                                                 InvokeEntityUpdate(lua_State* state) noexcept;

        static int                                                 InvokeUpdate(lua_State* state) noexcept;

        static int                                                 SetPrivateEnvironment(lua_State* state) noexcept;

        static int                                                 LogMessage(lua_State* state) noexcept;

        static void                                                AttachEntityMethods(lua_State* state, ZE_ScriptCallToken token, ZE_ScriptEntityHandle entity) noexcept;

        static int                                                 GetComponent(lua_State* state) noexcept;

        static int                                                 SetPosition(lua_State* state) noexcept;

        void                                                       SetError(const char* message) noexcept;

        static void*                                               Allocate(void* context, void* block, size_t old_size, size_t new_size) noexcept;

        static void                                                OnInstructionLimit(lua_State* state, lua_Debug*) noexcept;

        [[nodiscard]] bool                                         ProtectedCall(int args, int results = 1) noexcept;

        void                                                       ReportError() noexcept;

        // Member order keeps the slab alive through lua_close, and destroys it
        // before the arena backing it.
        LuaBehaviorHeap                                            LocalHeap           = {};
        LuaBehaviorHeap*                                           Heap                = nullptr;
        Core::Containers::FixedArray<EntityBehavior, MaxInstances> EntityBehaviors     = {};
        Core::Containers::FixedArray<char, 512>                    Error               = {};
        const LuaBehaviorLimits                                    Limits              = {};
        size_t                                                     UsedBytes           = 0;
        lua_State*                                                 State               = nullptr;
        LogFn                                                      LogSink             = nullptr;
        void*                                                      LogContext          = nullptr;
        const LuaEntityInput*                                      ActiveInput         = nullptr;
        int                                                        Count               = 0;
        bool                                                       Started             = false;
        bool                                                       Failed              = false;
        bool                                                       InstructionLimitHit = false;
    };
} // namespace ZEngine::Gameplay
