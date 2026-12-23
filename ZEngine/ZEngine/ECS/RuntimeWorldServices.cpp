#include <ZEngine/ECS/RuntimeSystemCatalog.h>
#include <ZEngine/ECS/RuntimeWorldServices.h>
#include <ZEngine/ECS/SceneInstance.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Input/InputManager.h>
#include <cmath>
#include <limits>

namespace ZEngine::ECS
{
    bool RuntimeWorldServices::CanPrepareAlongside(const EngineContext& engine, const RuntimeWorldServices* predecessor) noexcept
    {
        return !engine.SimulationInProgress && engine.RuntimeServices == predecessor && (!predecessor || (predecessor->m_instance && predecessor->QuiescentForStop(engine, *predecessor->m_instance)));
    }

    bool RuntimeWorldServices::Prepare(EngineContext& engine, SceneInstance& instance, uint64_t activation_generation, std::span<const SystemFn> systems, uint32_t max_commands, const RuntimeWorldServices* predecessor, RuntimeBehaviorResources resources) noexcept
    {
        if (m_owner != std::this_thread::get_id() || m_instance || m_in_step || !CanPrepareAlongside(engine, predecessor) || !engine.App || !engine.ScenePublication.Idle() || engine.ScenePublication.Generation() == std::numeric_limits<uint64_t>::max() || activation_generation != engine.ScenePublication.Generation() + 1 || engine.Scene == &instance.World() || instance.Actors().BoundScene() != &instance.World() || instance.Actors().Count() || instance.Tick().SystemCount() || instance.Tick().Arena() != instance.Arena() ||
            instance.Commands().Arena() != instance.Arena() || !instance.Commands().IsEmpty() || systems.size() > MaxSystems)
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
        const auto behavior = engine.RuntimeSystems.Behavior();
        auto*      state    = behavior.Prepare ? behavior.Prepare(behavior.Context, instance.World(), instance.Actors(), resources) : nullptr;
        if (behavior.Prepare && !state)
        {
            return false;
        }
        if (!instance.Commands().ConfigureBounds(max_commands, 0))
        {
            if (state)
            {
                behavior.Release(state);
            }
            return false;
        }
        for (size_t i = 0; i < systems.size(); ++i)
        {
            m_systems[i] = systems[i];
        }
        m_behavior       = behavior;
        m_behavior_state = state;
        m_engine         = &engine;
        m_predecessor    = predecessor;
        m_instance       = &instance;
        m_application    = engine.App;
        m_input_owner    = engine.InputManager;
        m_input_revision = m_input_owner ? m_input_owner->Revision() : 0;
        m_generation     = activation_generation;
        m_count          = static_cast<uint32_t>(systems.size());
        m_max_commands   = max_commands;
        m_actor_count    = instance.Actors().Count();
        m_failed         = false;
        return true;
    }

    bool RuntimeWorldServices::Matches(const EngineContext& engine) const noexcept
    {
        return m_owner == std::this_thread::get_id() && m_instance && m_engine == &engine && engine.RuntimeServices == this && engine.App == m_application && engine.InputManager == m_input_owner && (!m_input_owner || m_input_owner->Revision() == m_input_revision) && engine.ScenePublication.Idle() && engine.ScenePublication.Generation() == m_generation && engine.Scene == &m_instance->World() && engine.ActorManager == &m_instance->Actors() && engine.ActorManager->BoundScene() == engine.Scene && engine.ActorManager->Count() == m_actor_count &&
               engine.WorldCommands == &m_instance->Commands() && engine.WorldCommands->HasBounds(m_max_commands, 0) && !engine.WorldCommands->Failed() && engine.WorldTick == &m_instance->Tick() && !engine.WorldTick->SystemCount();
    }

    bool RuntimeWorldServices::PreparedFor(const EngineContext& engine, const SceneInstance& instance, uint64_t activation_generation) const noexcept
    {
        return m_owner == std::this_thread::get_id() && !m_failed && !m_in_step && m_engine == &engine && m_instance == &instance && m_application && engine.App == m_application && engine.InputManager == m_input_owner && (!m_input_owner || m_input_owner->Revision() == m_input_revision) && CanPrepareAlongside(engine, m_predecessor) && engine.ScenePublication.Idle() && engine.ScenePublication.Generation() != std::numeric_limits<uint64_t>::max() && activation_generation == engine.ScenePublication.Generation() + 1 && m_generation == activation_generation &&
               engine.Scene != &instance.World() && instance.Actors().BoundScene() == &instance.World() && instance.Actors().Count() == m_actor_count && instance.Tick().Arena() == instance.Arena() && !instance.Tick().SystemCount() && instance.Commands().Arena() == instance.Arena() && instance.Commands().HasBounds(m_max_commands, 0) && !instance.Commands().Failed() && instance.Commands().IsEmpty();
    }

    bool RuntimeWorldServices::IsActive(const EngineContext& engine) const noexcept
    {
        return !m_failed && Matches(engine);
    }

    bool RuntimeWorldServices::MatchesCatalog(const RuntimeSystemCatalog& catalog) const noexcept
    {
        return m_owner == std::this_thread::get_id() && m_instance && !m_failed && m_behavior == catalog.Behavior() && catalog.Matches({m_systems.data(), m_count}, m_max_commands);
    }

    bool RuntimeWorldServices::InputReady(const EngineContext& engine) const noexcept
    {
        return m_owner == std::this_thread::get_id() && m_instance && m_engine == &engine && m_input_owner && engine.InputManager == m_input_owner && m_input_owner->Revision() == m_input_revision && m_input_owner->CanRouteRuntimeActions() && !m_failed;
    }

    bool RuntimeWorldServices::Maintain(const EngineContext& engine, void* request) noexcept
    {
        if (m_in_step || engine.SimulationInProgress || !IsActive(engine) || !m_behavior_state || !m_behavior.Maintain || !m_instance->Commands().IsEmpty())
        {
            return false;
        }
        m_in_step = true;
        m_behavior.Maintain(m_behavior_state, m_instance->World(), request);
        m_in_step = false;
        return IsActive(engine) && m_instance->Commands().IsEmpty();
    }

    void RuntimeWorldServices::RevokeInput() noexcept
    {
        if (m_owner != std::this_thread::get_id())
        {
            return;
        }
        m_input.Reset();
        m_frame_input.Reset();
        m_input_blocked = {};
        m_input_granted = false;
    }

    void RuntimeWorldServices::SampleInput(const EngineContext& engine, const Input::InputFrame& source, bool granted) noexcept
    {
        if (m_owner != std::this_thread::get_id())
        {
            return;
        }
        if (!granted || m_in_step || !IsActive(engine) || source.ActionCount > Input::kMaxActions)
        {
            RevokeInput();
            return;
        }
        const bool first = !m_input_granted;
        if (first)
        {
            m_input.Reset();
            m_input_blocked = {};
        }
        m_input_granted        = true;
        m_frame_input          = source;
        m_input.FrameNumber    = source.FrameNumber;
        m_input.ActionCount    = source.ActionCount;
        m_input.ImpulseActions = source.ImpulseActions;
        for (uint32_t i = 0; i < source.ActionCount; ++i)
        {
            const auto& button  = source.ButtonStates[i];
            const auto& axis    = source.AxisStates[i];
            const bool  impulse = (source.ImpulseActions & (uint64_t{1} << i)) != 0;
            if (first)
            {
                m_input_blocked[i] = button.Held || (!impulse && axis.Value != 0.f);
            }
            if (m_input_blocked[i])
            {
                if (!button.Held && axis.Value == 0.f)
                {
                    m_input_blocked[i] = false;
                }
                m_input.ButtonStates[i]       = {};
                m_input.AxisStates[i]         = {};
                m_frame_input.ButtonStates[i] = {};
                m_frame_input.AxisStates[i]   = {};
                continue;
            }
            if (first)
            {
                m_frame_input.ButtonStates[i].JustDown = false;
                m_frame_input.ButtonStates[i].JustUp   = false;
                if (impulse)
                {
                    m_frame_input.AxisStates[i] = {};
                }
            }
            auto& destination    = m_input.ButtonStates[i];
            destination.Held     = button.Held;
            destination.JustDown = destination.JustDown || (!first && button.JustDown);
            destination.JustUp   = destination.JustUp || (!first && button.JustUp);
            if (impulse)
            {
                if (!first)
                {
                    m_input.AxisStates[i].Value += axis.Value;
                }
            }
            else
            {
                m_input.AxisStates[i].Value = axis.Value;
            }
            if (!first)
            {
                m_input.AxisStates[i].Value2D.x += axis.Value2D.x;
                m_input.AxisStates[i].Value2D.y += axis.Value2D.y;
            }
        }
    }

    bool RuntimeWorldServices::QuiescentForStop(const EngineContext& engine, const SceneInstance& instance) const noexcept
    {
        return m_owner == std::this_thread::get_id() && !m_in_step && m_engine == &engine && m_instance == &instance && m_application && engine.App == m_application && !engine.SimulationInProgress && engine.ScenePublication.Idle() && engine.ScenePublication.Generation() == m_generation && engine.RuntimeServices == this && engine.Scene == &instance.World() && engine.ActorManager == &instance.Actors() && instance.Actors().BoundScene() == &instance.World() && instance.Actors().Count() == m_actor_count && engine.WorldCommands == &instance.Commands() &&
               engine.WorldTick == &instance.Tick() && !instance.Tick().SystemCount();
    }

    bool RuntimeWorldServices::Frame(EngineContext& engine, float dt) noexcept
    {
        if (m_owner != std::this_thread::get_id() || m_failed || m_in_step || engine.SimulationInProgress || !std::isfinite(dt) || dt < 0.f || !Matches(engine) || !m_instance->Commands().IsEmpty())
        {
            return false;
        }
        if (!engine.App->ShouldSimulate() || !m_behavior_state || !m_behavior.FrameUpdate)
        {
            return true;
        }
        m_in_step                   = true;
        engine.SimulationInProgress = true;
        auto& commands              = m_instance->Commands();
        commands.m_runtime_input    = &m_frame_input;
        const bool updated          = m_behavior.FrameUpdate(m_behavior_state, m_instance->World(), dt, commands);
        commands.m_runtime_input    = nullptr;
        if (!updated || !Matches(engine))
        {
            commands.Clear();
            engine.SimulationInProgress = false;
            m_in_step                   = false;
            m_failed                    = true;
            return false;
        }
        commands.Flush(m_instance->World());
        m_actor_count               = m_instance->Actors().Count();
        const bool valid            = Matches(engine) && commands.IsEmpty();
        engine.SimulationInProgress = false;
        m_in_step                   = false;
        m_failed                    = !valid;
        return valid;
    }

    bool RuntimeWorldServices::Step(EngineContext& engine, float dt) noexcept
    {
        if (m_owner != std::this_thread::get_id())
        {
            return false;
        }
        if (m_failed || m_in_step || !std::isfinite(dt) || dt <= 0.f || !Matches(engine) || !m_instance->Commands().IsEmpty())
        {
            m_failed = true;
            return false;
        }
        m_in_step                = true;
        auto& commands           = m_instance->Commands();
        commands.m_runtime_input = &m_input;
        struct InputScope
        {
            const Input::InputFrame*& Input;
            ~InputScope()
            {
                Input = nullptr;
            }
        } input_scope{commands.m_runtime_input};
        for (uint32_t i = 0; i < m_count; ++i)
        {
            m_systems[i](m_instance->World(), dt, m_instance->Commands());
            if (m_failed || !Matches(engine))
            {
                m_failed  = true;
                m_in_step = false;
                return false;
            }
        }
        if (m_behavior_state && (!m_behavior.Update(m_behavior_state, m_instance->World(), dt, commands) || !Matches(engine)))
        {
            // Do not flush deferred effects from a failed step. Prior native
            // writes to the runtime world are not a rollback transaction.
            commands.Clear();
            m_failed  = true;
            m_in_step = false;
            return false;
        }
        m_instance->Commands().Flush(m_instance->World());
        m_actor_count = m_instance->Actors().Count();
        if (!Matches(engine) || !m_instance->Commands().IsEmpty())
        {
            m_failed  = true;
            m_in_step = false;
            return false;
        }
        m_instance->World().SnapshotTransforms();
        for (uint32_t i = 0; i < m_input.ActionCount; ++i)
        {
            m_input.ButtonStates[i].JustDown = false;
            m_input.ButtonStates[i].JustUp   = false;
            if (m_input.ImpulseActions & (uint64_t{1} << i))
            {
                m_input.AxisStates[i].Value = 0.f;
            }
            m_input.AxisStates[i].Value2D = {};
        }
        m_in_step = false;
        return true;
    }

    bool RuntimeWorldServices::Release() noexcept
    {
        if (m_owner != std::this_thread::get_id() || !m_instance || m_in_step || m_engine->RuntimeServices == this)
        {
            return false;
        }
        m_instance->Commands().Clear();
        if (m_instance->Commands().IsBounded() && !m_instance->Commands().ReleaseBounds())
        {
            return false;
        }
        if (m_behavior_state)
        {
            m_behavior.Release(m_behavior_state);
        }
        m_behavior       = {};
        m_behavior_state = nullptr;
        m_engine         = nullptr;
        m_predecessor    = nullptr;
        m_instance       = nullptr;
        m_application    = nullptr;
        m_input_owner    = nullptr;
        m_input_revision = 0;
        m_systems        = {};
        m_generation     = 0;
        m_count          = 0;
        m_max_commands   = 0;
        m_actor_count    = 0;
        m_failed         = false;
        RevokeInput();
        return true;
    }
} // namespace ZEngine::ECS
