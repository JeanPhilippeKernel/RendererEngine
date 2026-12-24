#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/ECS/RuntimeBehaviorResources.h>
#include <ZEngine/ECS/WorldTick.h>
#include <cstdint>
#include <span>
#include <string_view>
#include <thread>

namespace ZEngine::ECS
{
    class ActorManager;

    /// Optional owner-thread behavior phase, after the native fixed systems and
    /// before the command flush. Prepare builds private state without running
    /// gameplay. Each successful Prepare transfers one state to the world;
    /// Release must accept both unactivated and previously active state.
    struct RuntimeWorldBehavior
    {
        void* (*Prepare)(void* context, Scene&, ActorManager&, RuntimeBehaviorResources resources) noexcept = nullptr;
        bool (*Update)(void*, Scene&, float, WorldCommands&) noexcept                                       = nullptr;
        void (*Release)(void*) noexcept                                                                     = nullptr;
        std::string_view (*StatusText)(const void*) noexcept                                                = nullptr;
        void* Context                                                                                       = nullptr;
        /// Optional owner-thread work between fixed steps, including while paused.
        void (*Maintain)(void*, Scene&, void* request) noexcept                                             = nullptr;
        /// Optional once-per-frame gameplay phase while continuous Play is active.
        bool (*FrameUpdate)(void*, Scene&, float, WorldCommands&) noexcept                                  = nullptr;

        [[nodiscard]] bool Valid() const noexcept
        {
            return (!Prepare && !Update && !Release && !StatusText && !Context && !Maintain && !FrameUpdate) || (Prepare && Update && Release);
        }

        bool operator==(const RuntimeWorldBehavior&) const noexcept = default;
    };

    /// Application-owned declaration of the complete trusted ECS gameplay
    /// system list. Registration is ordered, bounded and immutable after Seal.
    /// The application must keep callback code loaded through engine shutdown;
    /// callbacks must use their world argument and avoid shared authoring state.
    class RuntimeSystemCatalog final
    {
    public:
        static constexpr uint32_t MaxSystems                         = WorldTick::MAX_SYSTEMS;
        RuntimeSystemCatalog()                                       = default;
        RuntimeSystemCatalog(const RuntimeSystemCatalog&)            = delete;
        RuntimeSystemCatalog& operator=(const RuntimeSystemCatalog&) = delete;

        [[nodiscard]] bool    Register(SystemFn system) noexcept
        {
            if (m_owner != std::this_thread::get_id() || m_sealed || !system || m_count == MaxSystems)
            {
                return false;
            }
            m_systems[m_count++] = system;
            return true;
        }

        /// Sealing explicitly declares that no required gameplay system is
        /// omitted, including when the application deliberately registers none.
        [[nodiscard]] bool Seal(uint32_t max_commands) noexcept
        {
            if (m_owner != std::this_thread::get_id() || m_sealed)
            {
                return false;
            }
            m_max_commands = max_commands;
            m_sealed       = true;
            return true;
        }

        /// Publish a complete schedule without leaving a partial catalog on failure.
        /// Cannot be mixed with the incremental registration path.
        [[nodiscard]] bool Seal(std::span<const SystemFn> systems, uint32_t max_commands, RuntimeWorldBehavior behavior = {}) noexcept
        {
            if (m_owner != std::this_thread::get_id() || m_sealed || m_count != 0 || systems.size() > MaxSystems || !behavior.Valid())
            {
                return false;
            }
            for (const auto system : systems)
            {
                if (!system)
                {
                    return false;
                }
            }
            for (const auto system : systems)
            {
                m_systems[m_count++] = system;
            }
            m_behavior = behavior;
            return Seal(max_commands);
        }

        [[nodiscard]] bool Sealed() const noexcept
        {
            return m_owner == std::this_thread::get_id() && m_sealed;
        }

        [[nodiscard]] std::span<const SystemFn> Systems() const noexcept
        {
            return Sealed() ? std::span<const SystemFn>{m_systems.data(), m_count} : std::span<const SystemFn>{};
        }

        [[nodiscard]] uint32_t MaxCommands() const noexcept
        {
            return Sealed() ? m_max_commands : 0;
        }

        [[nodiscard]] RuntimeWorldBehavior Behavior() const noexcept
        {
            return Sealed() ? m_behavior : RuntimeWorldBehavior{};
        }

        [[nodiscard]] bool Matches(std::span<const SystemFn> systems, uint32_t max_commands) const noexcept
        {
            if (!Sealed() || max_commands != m_max_commands || systems.size() != m_count)
            {
                return false;
            }
            for (size_t i = 0; i < systems.size(); ++i)
            {
                if (systems[i] != m_systems[i])
                {
                    return false;
                }
            }
            return true;
        }

    private:
        const std::thread::id                              m_owner        = std::this_thread::get_id();
        Core::Containers::FixedArray<SystemFn, MaxSystems> m_systems      = {};
        RuntimeWorldBehavior                               m_behavior     = {};
        uint32_t                                           m_count        = 0;
        uint32_t                                           m_max_commands = 0;
        bool                                               m_sealed       = false;
    };
} // namespace ZEngine::ECS
