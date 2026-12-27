#pragma once
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/ECS/Actor.h>
#include <ZEngine/Helpers/HandleManager.h>
#include <ZEngine/ZEngineDef.h>

namespace ZEngine::ECS
{
    class Scene;

    // Handle to an Actor — generational index, 16 bytes, no ref count.
    using ActorHandle = Helpers::Handle<Actor*>;

    class ActorManager
    {
    public:
        static constexpr uint32_t MAX_ACTORS = 1024;

        void                      Initialize(Core::Memory::ArenaAllocator* arena, Scene& scene);

        // Placement-allocates a T (must derive from Actor) from the arena,
        // creates an EntityID, calls OnCreate(), returns a generational handle.
        template <typename T = Actor>
        ActorHandle Create()
        {
            return CreateInternal<T>(false);
        }

        /// Creates a plain editor-only ECS wrapper. It has no actor lifecycle
        /// and is intentionally not restored into a runtime ActorManager.
        ActorHandle CreateEditorProxy()
        {
            return CreateInternal<Actor>(true);
        }

        /// Wrap a live, unowned scene entity without invoking gameplay callbacks.
        /// The prepared Actor is unpublished until ActivatePrepared succeeds.
        [[nodiscard]] ActorHandle PrepareFromEntity(EntityID id);

        /// Activate a prepared Actor after its world has been published.
        [[nodiscard]] bool        ActivatePrepared(ActorHandle handle);

        /// Discard an unpublished Actor without destroying its backing entity.
        [[nodiscard]] bool        DiscardPrepared(ActorHandle handle);

        /// Install a world-owned retirement callback before publishing an Actor.
        [[nodiscard]] bool        SetPreparedRetirement(ActorHandle handle, bool (*callback)(void*, EntityID) noexcept, void* context);

        /// End an Actor's gameplay behavior without destroying its scene entity.
        /// Used when a detached Play world still has pending render readers.
        [[nodiscard]] bool        RetireBehavior(ActorHandle handle);

#if !defined(NDEBUG)
        // Test-only: creates an Actor wrapping an existing EntityID without calling
        // Scene::CreateEntity(). Immediately triggers the duplicate-EntityID guard
        // if `id` is already owned by a live Actor — useful for EXPECT_DEATH tests.
        ActorHandle CreateWithExistingEntityID(EntityID id);
#endif

        // Calls OnDestroy(), destroys the EntityID, frees the handle slot.
        // Stale handles are silently ignored.
        void                      Destroy(ActorHandle handle);

        Actor*                    Access(ActorHandle handle);
        const Actor*              Access(ActorHandle handle) const;

        bool                      IsLive(ActorHandle handle) const;

        /// Find the Actor backed by this entity, or return an invalid handle.
        [[nodiscard]] ActorHandle Find(EntityID id) const;

        // Calls OnTick(dt) on all live Actors.
        void                      Tick(float dt);

        // Destroys all live Actors, then releases the handle array.
        // Must be called before Scene::Shutdown().
        void                      Shutdown();

        /// @brief Destroys all live Actors but keeps the manager usable afterward,
        ///        unlike Shutdown (m_scene/m_arena are left untouched).
        void                      DestroyAll();

        uint32_t                  Count() const
        {
            return static_cast<uint32_t>(m_handles.Size());
        }

        uint32_t EditorProxyCount() const
        {
            return m_editor_proxy_count;
        }

        const Scene* BoundScene() const
        {
            return m_scene;
        }
        const Core::Memory::ArenaAllocator* Arena() const
        {
            return m_arena;
        }

        // Visit every live Actor. Fn signature: void(ActorHandle, Actor*).
        template <typename Fn>
        void ForEach(Fn&& fn)
        {
            uint32_t head = m_handles.Head();
            for (uint32_t i = 0; i < head; ++i)
            {
                ActorHandle h   = m_handles.ToHandle(i);
                Actor**     ptr = m_handles.Access(h);
                if (ptr && *ptr)
                {
                    fn(h, *ptr);
                }
            }
        }

    private:
        friend class Scene;

        struct ActorOwner
        {
            ActorHandle Handle = {};
            EntityID    Entity = {};
        };

        [[nodiscard]] size_t OwnerPosition(uint32_t entity_index) const;
        void                 InsertOwner(EntityID entity, ActorHandle handle);
        void                 RemoveOwner(EntityID entity);

        /// Retire an owning Actor before its entity is removed. Returns false
        /// if that Actor is already executing its destruction callback.
        [[nodiscard]] bool   RetireEntity(EntityID id);

        template <typename T>
        ActorHandle CreateInternal(bool editor_proxy)
        {
            static_assert(sizeof(T) <= 4096, "Actor subclass exceeds maximum size");
            ZENGINE_VALIDATE_ASSERT(m_arena != nullptr, "ActorManager::Create: not initialized")
            if (!m_arena || !m_scene || Count() >= MAX_ACTORS)
            {
                return {};
            }
            T* actor           = ZPushStructCtor<T>(m_arena);
            actor->m_entity_id = m_scene->CreateEntity();
            if (!actor->m_entity_id.IsValid())
            {
                actor->~T();
                return {};
            }
            actor->m_scene                             = m_scene;
            static_cast<Actor*>(actor)->m_editor_proxy = editor_proxy;
#if !defined(NDEBUG)
            AssertUniqueEntityID(actor->m_entity_id);
#endif
            ActorHandle handle = m_handles.Add(static_cast<Actor*>(actor));
            ZENGINE_VALIDATE_ASSERT(handle.Valid(), "ActorManager::Create: MAX_ACTORS capacity reached")
            if (!handle.Valid())
            {
                if (m_scene->IsAlive(actor->m_entity_id))
                {
                    m_scene->DestroyEntity(actor->m_entity_id);
                }
                actor->~T();
                return {};
            }
            InsertOwner(actor->m_entity_id, handle);
            if (editor_proxy)
            {
                ++m_editor_proxy_count;
            }
            else
            {
                actor->OnCreate();
            }
            return handle;
        }
        void                                AssertUniqueEntityID(EntityID id) const;

        Helpers::HandleManager<Actor*>      m_handles;
        Core::Containers::Array<ActorOwner> m_owners             = {};
        Core::Memory::ArenaAllocator*       m_arena              = nullptr;
        Scene*                              m_scene              = nullptr;
        ActorManager*                       m_next_scene_manager = nullptr;
        uint32_t                            m_editor_proxy_count = 0;
    };
} // namespace ZEngine::ECS
