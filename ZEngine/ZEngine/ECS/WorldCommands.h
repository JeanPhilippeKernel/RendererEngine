#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/ECS/ComponentTypeID.h>
#include <ZEngine/ECS/EntityID.h>
#include <ZEngine/ECS/Scene.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Input/InputTypes.h>
#include <cstdint>
#include <utility>

namespace ZEngine::ECS
{
    class Scene;

    // Callback invoked in Flush() after a SpawnEntity command is applied.
    // Plain fn-ptr + context to avoid std::function heap allocation.
    struct SpawnCallback
    {
        void* Context               = nullptr;
        void (*Fn)(void*, EntityID) = nullptr;

        bool IsValid() const
        {
            return Fn != nullptr;
        }
        void Invoke(EntityID id) const
        {
            if (Fn)
            {
                Fn(Context, id);
            }
        }
    };

    class WorldCommands
    {
    public:
        static constexpr uint32_t MAX_COMPONENT_DATA_BYTES = 256;
        static constexpr uint32_t DEFAULT_COMMAND_CAPACITY = 256;

        void                      Initialize(Core::Memory::ArenaAllocator* arena);

        /// Opt into a fixed, already-reserved queue budget. A failed append
        /// seals the current batch until Clear; Flush refuses batches that have
        /// already failed. Callback-side mutations during Flush are not transactional.
        [[nodiscard]] bool        ConfigureBounds(uint32_t max_commands, uint32_t max_callbacks) noexcept;
        [[nodiscard]] bool        ReleaseBounds() noexcept;
        [[nodiscard]] bool        Failed() const noexcept
        {
            return m_failed;
        }
        [[nodiscard]] bool IsBounded() const noexcept
        {
            return m_bounded;
        }
        [[nodiscard]] bool HasBounds(uint32_t commands, uint32_t callbacks) const noexcept
        {
            return m_bounded && m_max_commands == commands && m_max_callbacks == callbacks;
        }
        [[nodiscard]] Core::Memory::ArenaAllocator* Arena() const noexcept
        {
            return m_commands.m_allocator;
        }
        /// Read-only input for the current isolated runtime step. The view is
        /// valid only during the callback and must never be retained.
        [[nodiscard]] const Input::InputFrame* RuntimeInput() const noexcept
        {
            return m_runtime_input;
        }

        void               SpawnEntity(SpawnCallback cb = {});
        void               DestroyEntity(EntityID id);
        [[nodiscard]] bool TrySpawnEntity(SpawnCallback cb = {});
        [[nodiscard]] bool TryDestroyEntity(EntityID id);

        template <typename T>
        void AddComponent(EntityID id, T component)
        {
            (void) TryAddComponent(id, std::move(component));
        }

        template <typename T>
        [[nodiscard]] bool TryAddComponent(EntityID id, T component)
        {
            static_assert(sizeof(T) <= MAX_COMPONENT_DATA_BYTES, "WorldCommands::AddComponent: component exceeds MAX_COMPONENT_DATA_BYTES");

            Command cmd{};
            cmd.Kind   = CommandKind::AddComponent;
            cmd.Target = id;
            cmd.TypeID = ComponentTypeOf<T>();
            cmd.Apply  = [](Scene& scene, EntityID target, const uint8_t* data) {
                T comp{};
                Helpers::secure_memcpy(&comp, sizeof(T), data, sizeof(T));
                scene.AddComponent<T>(target, static_cast<T&&>(comp));
            };
            Helpers::secure_memcpy(cmd.Data, MAX_COMPONENT_DATA_BYTES, &component, sizeof(T));
            return Append(cmd);
        }

        template <typename T>
        void RemoveComponent(EntityID id)
        {
            (void) TryRemoveComponent<T>(id);
        }

        template <typename T>
        [[nodiscard]] bool TryRemoveComponent(EntityID id)
        {
            Command cmd{};
            cmd.Kind   = CommandKind::RemoveComponent;
            cmd.Target = id;
            cmd.TypeID = ComponentTypeOf<T>();
            cmd.Apply  = [](Scene& scene, EntityID target, const uint8_t*) { scene.RemoveComponent<T>(target); };
            return Append(cmd);
        }

        void Flush(Scene& scene);
        void Clear();

        // Append all commands from src into this buffer.
        // SpawnCallbackIndex values in src are offset so they remain valid
        // after the two m_spawn_callbacks arrays are concatenated.
        // Called by WorldTick after a parallel wave to merge per-system
        // staging buffers into the authoritative command buffer in order.
        void Merge(const WorldCommands& src);

        bool IsEmpty() const
        {
            return m_commands.empty() && m_spawn_callbacks.empty();
        }

    private:
        friend class RuntimeWorldServices;
        enum class CommandKind : uint8_t
        {
            SpawnEntity,
            DestroyEntity,
            AddComponent,
            RemoveComponent,
        };

        using ApplyFn = void (*)(Scene&, EntityID, const uint8_t*);

        struct Command
        {
            CommandKind     Kind                           = CommandKind::SpawnEntity;
            EntityID        Target                         = INVALID_ENTITY;
            ComponentTypeID TypeID                         = 0;
            ApplyFn         Apply                          = nullptr;
            uint8_t         Data[MAX_COMPONENT_DATA_BYTES] = {};
            int32_t         SpawnCallbackIndex             = -1; // index into m_spawn_callbacks; -1 = none
        };

        [[nodiscard]] bool                     CanAppend(size_t commands, size_t callbacks) noexcept;
        [[nodiscard]] bool                     Append(const Command& command);

        Core::Containers::Array<Command>       m_commands;
        Core::Containers::Array<SpawnCallback> m_spawn_callbacks;
        uint32_t                               m_max_commands  = 0;
        uint32_t                               m_max_callbacks = 0;
        bool                                   m_bounded       = false;
        bool                                   m_failed        = false;
        const Input::InputFrame*               m_runtime_input = nullptr;
    };
} // namespace ZEngine::ECS
