#pragma once
#include <ZEngine/ECS/WorldTick.h>
#include <ZEngine/Input/InputTypes.h>
#include <array>
#include <cstdint>
#include <span>
#include <thread>

namespace ZEngine
{
    struct EngineContext;
    class Engine;
} // namespace ZEngine
namespace ZEngine::Applications
{
    struct GameApplication;
}
namespace ZEngine::Input
{
    struct InputManager;
}

namespace ZEngine::ECS
{
    class SceneInstance;
    class RuntimeSystemCatalog;

    /// Owner-thread service for trusted, explicitly registered ECS systems.
    /// Callbacks must not throw, must use their world argument and must not mutate global or
    /// authoring state. This boundary does not sandbox arbitrary plugins.
    /// The instance and engine must outlive the service until Release succeeds.
    class RuntimeWorldServices final
    {
    public:
        static constexpr uint32_t MaxSystems                         = 64;

        RuntimeWorldServices()                                       = default;
        RuntimeWorldServices(const RuntimeWorldServices&)            = delete;
        RuntimeWorldServices& operator=(const RuntimeWorldServices&) = delete;

        /// Prepare before publication; no system or lifecycle callback runs.
        /// Spawn callbacks are disabled until they have a lifetime contract.
        [[nodiscard]] bool    Prepare(EngineContext&, SceneInstance&, uint64_t activation_generation, std::span<const SystemFn>, uint32_t max_commands) noexcept;
        /// Revalidate the unpublished instance and exact future activation identity.
        [[nodiscard]] bool    PreparedFor(const EngineContext&, const SceneInstance&, uint64_t activation_generation) const noexcept;
        /// Check that no step is in progress and the active bindings still name
        /// this instance. A failed command batch can still be discarded on Stop.
        [[nodiscard]] bool    QuiescentForStop(const EngineContext&, const SceneInstance&) const noexcept;
        /// Fail closed if the active world or any world-scoped binding changed.
        [[nodiscard]] bool    IsActive(const EngineContext&) const noexcept;
        /// A prepared service matches only the exact sealed application list.
        [[nodiscard]] bool    MatchesCatalog(const RuntimeSystemCatalog&) const noexcept;
        [[nodiscard]] bool    InputReady(const EngineContext&) const noexcept;
        /// Route one polled action frame to this active world. Revoking input
        /// discards pending edges; held actions must return to neutral before
        /// they can reach a newly granted world.
        void                  SampleInput(const EngineContext&, const Input::InputFrame&, bool granted) noexcept;
        void                  RevokeInput() noexcept;
        /// Requires the engine binding to be detached and no step in progress.
        [[nodiscard]] bool    Release() noexcept;
        [[nodiscard]] bool    Failed() const noexcept
        {
            return m_failed;
        }
        [[nodiscard]] uint32_t SystemCount() const noexcept
        {
            return m_count;
        }

    private:
        friend class ZEngine::Engine;
        [[nodiscard]] bool                   Step(EngineContext&, float dt) noexcept;
        [[nodiscard]] bool                   Matches(const EngineContext&) const noexcept;

        const std::thread::id                m_owner          = std::this_thread::get_id();
        EngineContext*                       m_engine         = nullptr;
        SceneInstance*                       m_instance       = nullptr;
        Applications::GameApplication*       m_application    = nullptr;
        Input::InputManager*                 m_input_owner    = nullptr;
        uint64_t                             m_input_revision = 0;
        std::array<SystemFn, MaxSystems>     m_systems        = {};
        uint64_t                             m_generation     = 0;
        uint32_t                             m_count          = 0;
        uint32_t                             m_max_commands   = 0;
        bool                                 m_in_step        = false;
        bool                                 m_failed         = false;
        Input::InputFrame                    m_input          = {};
        std::array<bool, Input::kMaxActions> m_input_blocked  = {};
        bool                                 m_input_granted  = false;
    };
} // namespace ZEngine::ECS
