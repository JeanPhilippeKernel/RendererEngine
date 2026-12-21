#include <ZEngine/ECS/Scene.h>
#include <ZEngine/ECS/WorldCommands.h>
#include <ZEngine/ZEngineDef.h>
#include <limits>

namespace ZEngine::ECS
{
    void WorldCommands::Initialize(Core::Memory::ArenaAllocator* arena)
    {
        m_commands.init(arena, DEFAULT_COMMAND_CAPACITY);
        m_spawn_callbacks.init(arena, 64);
    }

    bool WorldCommands::ConfigureBounds(uint32_t max_commands, uint32_t max_callbacks) noexcept
    {
        if (m_bounded || m_failed || !IsEmpty() || !m_commands.m_allocator || m_commands.m_allocator != m_spawn_callbacks.m_allocator || max_commands > m_commands.capacity() || max_callbacks > m_spawn_callbacks.capacity())
        {
            return false;
        }
        m_max_commands  = max_commands;
        m_max_callbacks = max_callbacks;
        m_bounded       = true;
        return true;
    }

    bool WorldCommands::ReleaseBounds() noexcept
    {
        if (!m_bounded || m_failed || !IsEmpty())
        {
            return false;
        }
        m_bounded       = false;
        m_max_commands  = 0;
        m_max_callbacks = 0;
        return true;
    }

    bool WorldCommands::CanAppend(size_t commands, size_t callbacks) noexcept
    {
        if (m_failed)
        {
            return false;
        }
        const size_t max_callback_count = static_cast<size_t>(std::numeric_limits<int32_t>::max());
        if (m_spawn_callbacks.size() > max_callback_count || callbacks > max_callback_count - m_spawn_callbacks.size())
        {
            m_failed = true;
            return false;
        }
        if (m_bounded && (m_commands.size() > m_max_commands || commands > m_max_commands - m_commands.size() || m_spawn_callbacks.size() > m_max_callbacks || callbacks > m_max_callbacks - m_spawn_callbacks.size()))
        {
            m_failed = true;
            return false;
        }
        return true;
    }

    bool WorldCommands::Append(const Command& command)
    {
        if (!CanAppend(1, 0))
        {
            return false;
        }
        m_commands.push(command);
        return true;
    }

    void WorldCommands::SpawnEntity(SpawnCallback cb)
    {
        (void) TrySpawnEntity(cb);
    }

    bool WorldCommands::TrySpawnEntity(SpawnCallback cb)
    {
        if (!CanAppend(1, cb.IsValid() ? 1 : 0))
        {
            return false;
        }
        Command cmd{};
        cmd.Kind = CommandKind::SpawnEntity;

        if (cb.IsValid())
        {
            cmd.SpawnCallbackIndex = static_cast<int32_t>(m_spawn_callbacks.size());
            m_spawn_callbacks.push(cb);
        }

        m_commands.push(cmd);
        return true;
    }

    void WorldCommands::DestroyEntity(EntityID id)
    {
        (void) TryDestroyEntity(id);
    }

    bool WorldCommands::TryDestroyEntity(EntityID id)
    {
        if (m_failed)
        {
            return false;
        }
        // Deduplicate: skip if already queued for destruction
        for (size_t i = 0; i < m_commands.size(); ++i)
        {
            if (m_commands[i].Kind == CommandKind::DestroyEntity && m_commands[i].Target == id)
            {
                return true;
            }
        }

        Command cmd{};
        cmd.Kind   = CommandKind::DestroyEntity;
        cmd.Target = id;
        return Append(cmd);
    }

    void WorldCommands::Flush(Scene& scene)
    {
        if (m_failed)
        {
            return;
        }
        for (size_t i = 0; i < m_commands.size(); ++i)
        {
            Command& cmd = m_commands[i];

            switch (cmd.Kind)
            {
                case CommandKind::SpawnEntity:
                {
                    EntityID id = scene.CreateEntity();
                    if (cmd.SpawnCallbackIndex >= 0)
                    {
                        SpawnCallback& cb = m_spawn_callbacks[static_cast<size_t>(cmd.SpawnCallbackIndex)];
                        cb.Invoke(id);
                    }
                    break;
                }

                case CommandKind::DestroyEntity:
                {
                    // Guard: entity may have been destroyed by a prior command in this flush
                    if (scene.IsAlive(cmd.Target))
                    {
                        scene.DestroyEntity(cmd.Target);
                    }
                    break;
                }

                case CommandKind::AddComponent:
                case CommandKind::RemoveComponent:
                {
                    ZENGINE_VALIDATE_ASSERT(cmd.Apply != nullptr, "WorldCommands::Flush: component command has null Apply fn")
                    if (scene.IsAlive(cmd.Target))
                    {
                        cmd.Apply(scene, cmd.Target, cmd.Data);
                    }
                    break;
                }
            }
        }

        Clear();
    }

    void WorldCommands::Merge(const WorldCommands& src)
    {
        if (src.m_failed || &src == this || m_spawn_callbacks.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max()) || src.m_spawn_callbacks.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max()) - m_spawn_callbacks.size())
        {
            m_failed = true;
            return;
        }
        if (src.IsEmpty())
        {
            return;
        }

        if (!CanAppend(src.m_commands.size(), src.m_spawn_callbacks.size()))
        {
            return;
        }

        // Callbacks from src are appended after our existing ones, so indices
        // in src's SpawnEntity commands must be shifted by the current count.
        int32_t callback_offset = static_cast<int32_t>(m_spawn_callbacks.size());

        for (size_t i = 0; i < src.m_spawn_callbacks.size(); ++i)
        {
            m_spawn_callbacks.push(src.m_spawn_callbacks[i]);
        }

        for (size_t i = 0; i < src.m_commands.size(); ++i)
        {
            Command cmd = src.m_commands[i];
            if (cmd.Kind == CommandKind::SpawnEntity && cmd.SpawnCallbackIndex >= 0)
            {
                cmd.SpawnCallbackIndex += callback_offset;
            }
            m_commands.push(cmd);
        }
    }

    void WorldCommands::Clear()
    {
        // Reset size to 0; arena memory is not reclaimed (reused next frame)
        while (!m_commands.empty())
        {
            m_commands.pop();
        }
        while (!m_spawn_callbacks.empty())
        {
            m_spawn_callbacks.pop();
        }
        m_failed = false;
    }
} // namespace ZEngine::ECS
