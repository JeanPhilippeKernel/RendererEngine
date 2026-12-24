#pragma once
#include <ZEngine/ECS/RuntimeSystemCatalog.h>
#include <ZEngine/Input/InputTypes.h>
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

    /// Owner-thread service for trusted, explicitly registered ECS systems.
    /// Callbacks must not throw, must use their world argument and must not mutate global or
    /// authoring state. This boundary does not sandbox arbitrary plugins.
    /// The instance and engine must outlive the service until Release succeeds.
    class RuntimeWorldServices final
    {
    public:
        static constexpr uint32_t MaxSystems                                  = 64;

        RuntimeWorldServices()                                                = default;
        RuntimeWorldServices(const RuntimeWorldServices&)                     = delete;
        RuntimeWorldServices&          operator=(const RuntimeWorldServices&) = delete;

        /// Prepare before publication; only the private behavior factory runs.
        /// Spawn callbacks are disabled until they have a lifetime contract.
        /// An explicit predecessor must still be the quiescent, bound world.
        [[nodiscard]] bool             Prepare(EngineContext&, SceneInstance&, uint64_t activation_generation, std::span<const SystemFn>, uint32_t max_commands, const RuntimeWorldServices* predecessor = nullptr, RuntimeBehaviorResources resources = {}) noexcept;
        /// Revalidate the unpublished instance and exact future activation identity.
        [[nodiscard]] bool             PreparedFor(const EngineContext&, const SceneInstance&, uint64_t activation_generation) const noexcept;
        /// Check that no step is in progress and the active bindings still name
        /// this instance. A failed command batch can still be discarded on Stop.
        [[nodiscard]] bool             QuiescentForStop(const EngineContext&, const SceneInstance&) const noexcept;
        /// Fail closed if the active world or any world-scoped binding changed.
        [[nodiscard]] bool             IsActive(const EngineContext&) const noexcept;
        [[nodiscard]] std::string_view StatusText(const EngineContext& engine) const noexcept
        {
            return m_behavior_state && m_behavior.StatusText && IsActive(engine) ? m_behavior.StatusText(m_behavior_state) : std::string_view{};
        }
        /// A prepared service matches only the exact sealed application list.
        [[nodiscard]] bool MatchesCatalog(const RuntimeSystemCatalog&) const noexcept;
        [[nodiscard]] bool InputReady(const EngineContext&) const noexcept;
        /// Runs an optional behavior operation only on the owner thread between
        /// steps, with the same active-world and empty-command invariants.
        [[nodiscard]] bool Maintain(const EngineContext&, void* request) noexcept;
        /// Run the variable-rate gameplay phase once while continuous Play is active.
        [[nodiscard]] bool Frame(EngineContext&, float dt) noexcept;
        /// Route one polled action frame to this active world. Revoking input
        /// discards pending edges; held actions must return to neutral before
        /// they can reach a newly granted world.
        void               SampleInput(const EngineContext&, const Input::InputFrame&, bool granted) noexcept;
        void               RevokeInput() noexcept;
        /// Requires the engine binding to be detached and no step in progress.
        [[nodiscard]] bool Release() noexcept;
        [[nodiscard]] bool Failed() const noexcept
        {
            return m_failed;
        }
        [[nodiscard]] uint32_t SystemCount() const noexcept
        {
            return m_count + (m_behavior_state ? 1u : 0u);
        }

    private:
        friend class ZEngine::Engine;
        [[nodiscard]] bool                                     Step(EngineContext&, float dt) noexcept;
        [[nodiscard]] bool                                     Matches(const EngineContext&) const noexcept;
        [[nodiscard]] static bool                              CanPrepareAlongside(const EngineContext&, const RuntimeWorldServices*) noexcept;

        const std::thread::id                                  m_owner          = std::this_thread::get_id();
        EngineContext*                                         m_engine         = nullptr;
        const RuntimeWorldServices*                            m_predecessor    = nullptr;
        SceneInstance*                                         m_instance       = nullptr;
        Applications::GameApplication*                         m_application    = nullptr;
        Input::InputManager*                                   m_input_owner    = nullptr;
        uint64_t                                               m_input_revision = 0;
        Core::Containers::FixedArray<SystemFn, MaxSystems>     m_systems        = {};
        RuntimeWorldBehavior                                   m_behavior       = {};
        void*                                                  m_behavior_state = nullptr;
        uint64_t                                               m_generation     = 0;
        uint32_t                                               m_count          = 0;
        uint32_t                                               m_max_commands   = 0;
        uint32_t                                               m_actor_count    = 0;
        bool                                                   m_in_step        = false;
        bool                                                   m_failed         = false;
        Input::InputFrame                                      m_input          = {};
        Input::InputFrame                                      m_frame_input    = {};
        Core::Containers::FixedArray<bool, Input::kMaxActions> m_input_blocked  = {};
        bool                                                   m_input_granted  = false;
    };
} // namespace ZEngine::ECS
