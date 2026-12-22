#pragma once
#include <ZEngine/Core/Memory/SlabAllocationRoute.h>
#include <ZEngine/Gameplay/LuaActionMap.h>
#include <ZEngine/Gameplay/LuaBehaviorManifest.h>
#include <ZEngine/Gameplay/ScriptBackendABI.h>
#include <cmath>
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

    /// Borrowed, call-scoped Actor values and host services.
    struct LuaActorInput
    {
        std::span<const LuaActionValue>        Actions        = {};
        std::span<const LuaPosition>           Tracked        = {};
        LuaPosition                            Self           = {};
        const LuaActionMap*                    Bindings       = nullptr;
        std::span<const LuaReferenceName>      TrackedNames   = {};
        std::span<const LuaNumberValue>        Numbers        = {};
        const ZE_ScriptHostAPI*                Host           = nullptr;
        ZE_ScriptCallToken                     Token          = 0;
        ZE_ScriptInstanceId                    Instance       = 0;
        ZE_ScriptActorHandle                   SelfHandle     = 0;
        std::span<const ZE_ScriptActorHandle>  TrackedHandles = {};
    };

    inline constexpr size_t LuaStatusCapacity = 64;

    /// Bounded Lua VM for trusted Actor scripts, without standard libraries.
    /// Compilation is private; gameplay runs only after world admission.
    struct LuaFixedBehavior
    {
        static constexpr size_t MaxInstances       = 16;
        static constexpr size_t MaxTrackedEntities = 4;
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

        [[nodiscard]] bool                             ActorCreated(size_t instance) const noexcept;

        /// Preserve the Actor lifecycle across a source-only script replacement.
        void                                           InheritActorLifecycle(size_t instance, const LuaFixedBehavior& previous) noexcept;

        /// Run an Actor's fixed-step callback, after creation if needed.
        [[nodiscard]] bool                             FixedUpdate(float dt, size_t instance, LuaActorInput input) noexcept;

        /// Run an Actor's variable-rate frame callback, after creation if needed.
        [[nodiscard]] bool                             EvaluateActorFrame(float dt, size_t instance, LuaActorInput input) noexcept;

        /// Run an initialized Actor's destruction callback at most once.
        [[nodiscard]] bool                             StopActor(size_t instance, LuaActorInput input) noexcept;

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
        static constexpr int ActorCallbackArguments = 5;
        static constexpr int ActorCreate            = 0;
        static constexpr int ActorUpdate            = 1;
        static constexpr int ActorDestroy           = 2;
        static constexpr int ActorFrame             = 3;
        static constexpr int ActorReload            = 4;

        struct ActorBehavior
        {
            int  StateRef      = 0;
            bool Created       = false;
            bool ReloadPending = false;
        };

        static void                                                PushPosition(lua_State* state, const LuaPosition& position) noexcept;

        static void                                                PushActions(lua_State* state, std::span<const LuaActionValue> actions) noexcept;

        static void                                                PushBindings(lua_State* state, const LuaActionMap* bindings) noexcept;

        static int                                                 ValidateActorDescriptor(lua_State* state) noexcept;

        static int                                                 InvokeActorCallback(lua_State* state) noexcept;

        [[nodiscard]] bool                                         CallActorCallback(size_t instance, float dt, LuaActorInput& input, int callback) noexcept;
        [[nodiscard]] bool                                         RunActorCallback(size_t instance, float dt, LuaActorInput& input, int callback) noexcept;

        static int                                                 SetPrivateEnvironment(lua_State* state) noexcept;

        static int                                                 LogMessage(lua_State* state) noexcept;

        static void                                                AttachActorMethods(lua_State* state, ZE_ScriptCallToken token, ZE_ScriptActorHandle entity) noexcept;

        static int                                                 GetComponent(lua_State* state) noexcept;

        static int                                                 DestroyActor(lua_State* state) noexcept;

        static int                                                 SetActorStatus(lua_State* state) noexcept;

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
        Core::Containers::FixedArray<ActorBehavior, MaxInstances>  ActorBehaviors      = {};
        Core::Containers::FixedArray<char, 512>                    Error               = {};
        const LuaBehaviorLimits                                    Limits              = {};
        size_t                                                     UsedBytes           = 0;
        lua_State*                                                 State               = nullptr;
        LogFn                                                      LogSink             = nullptr;
        void*                                                      LogContext          = nullptr;
        const LuaActorInput*                                       ActiveInput         = nullptr;
        int                                                        Count               = 0;
        bool                                                       Started             = false;
        bool                                                       Failed              = false;
        bool                                                       InstructionLimitHit = false;
    };
} // namespace ZEngine::Gameplay
