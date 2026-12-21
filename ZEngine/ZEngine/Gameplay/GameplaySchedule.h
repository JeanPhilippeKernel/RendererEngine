#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/ECS/RuntimeSystemCatalog.h>
#include <string_view>

namespace ZEngine::Gameplay
{
    struct FixedSystemDefinition
    {
        std::string_view Key      = {};
        ECS::SystemFn    Callback = nullptr;
    };

    struct FixedPhaseDefinition
    {
        std::span<const FixedSystemDefinition> Systems = {};
        std::string_view                       Key     = {};
    };

    enum class ScheduleInstallResult : uint8_t
    {
        Installed = 0,
        InvalidPhase,
        DuplicatePhase,
        InvalidSystem,
        DuplicateSystem,
        TooManySystems,
        InvalidCommandCapacity,
        CatalogUnavailable,
        InvalidWorldBehavior,
    };

    /// Phase order and the order within each phase come from the game definition.
    /// Keys are compared before publication and are not retained. A callback may
    /// be reused under separate keys. Its code must outlive the catalog.
    /// This only sets dispatch order; it does not add a phase-boundary flush to
    /// WorldCommands or define a transaction for future script writes.
    [[nodiscard]] inline ScheduleInstallResult InstallFixedSchedule(ECS::RuntimeSystemCatalog& catalog, std::span<const FixedPhaseDefinition> phases, uint32_t max_commands, ECS::RuntimeWorldBehavior behavior = {}) noexcept
    {
        constexpr auto max_systems = ECS::RuntimeSystemCatalog::MaxSystems;
        if (!behavior.Valid())
        {
            return ScheduleInstallResult::InvalidWorldBehavior;
        }
        if (max_commands > ECS::WorldCommands::DEFAULT_COMMAND_CAPACITY)
        {
            return ScheduleInstallResult::InvalidCommandCapacity;
        }
        if (phases.size() > max_systems)
        {
            return ScheduleInstallResult::TooManySystems;
        }

        Core::Containers::FixedArray<std::string_view, max_systems> keys      = {};
        Core::Containers::FixedArray<ECS::SystemFn, max_systems>    callbacks = {};
        size_t                                                      count     = 0;
        for (size_t i = 0; i < phases.size(); ++i)
        {
            const auto& phase = phases[i];
            if (phase.Key.empty() || phase.Systems.empty())
            {
                return ScheduleInstallResult::InvalidPhase;
            }
            for (size_t earlier = 0; earlier < i; ++earlier)
            {
                if (phases[earlier].Key == phase.Key)
                {
                    return ScheduleInstallResult::DuplicatePhase;
                }
            }
            if (phase.Systems.size() > max_systems - count)
            {
                return ScheduleInstallResult::TooManySystems;
            }
            for (const auto& system : phase.Systems)
            {
                if (system.Key.empty() || !system.Callback)
                {
                    return ScheduleInstallResult::InvalidSystem;
                }
                for (size_t earlier = 0; earlier < count; ++earlier)
                {
                    if (keys[earlier] == system.Key)
                    {
                        return ScheduleInstallResult::DuplicateSystem;
                    }
                }
                keys[count]      = system.Key;
                callbacks[count] = system.Callback;
                ++count;
            }
        }

        return catalog.Seal({callbacks.data(), count}, max_commands, behavior) ? ScheduleInstallResult::Installed : ScheduleInstallResult::CatalogUnavailable;
    }
} // namespace ZEngine::Gameplay
