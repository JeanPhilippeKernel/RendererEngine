#pragma once
#include <ZEngine/ECS/WorldTick.h>
#include <array>
#include <cstdint>
#include <span>
#include <thread>

namespace ZEngine::ECS
{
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
        const std::thread::id            m_owner        = std::this_thread::get_id();
        std::array<SystemFn, MaxSystems> m_systems      = {};
        uint32_t                         m_count        = 0;
        uint32_t                         m_max_commands = 0;
        bool                             m_sealed       = false;
    };
} // namespace ZEngine::ECS
