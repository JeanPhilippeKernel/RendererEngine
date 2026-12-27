#include <ZEngine/ECS/ActorManager.h>
#include <ZEngine/ECS/Scene.h>
#include <ZEngine/ZEngineDef.h>

namespace ZEngine::ECS
{
    void ActorManager::Initialize(Core::Memory::ArenaAllocator* arena, Scene& scene)
    {
        m_arena              = arena;
        m_scene              = &scene;
        m_editor_proxy_count = 0;
        m_handles.Initialize(arena, MAX_ACTORS);
        m_owners.init(arena, MAX_ACTORS);
        m_next_scene_manager   = scene.m_actor_managers;
        scene.m_actor_managers = this;
    }

    ActorHandle ActorManager::PrepareFromEntity(EntityID id)
    {
        if (!m_arena || !m_scene || Count() >= MAX_ACTORS || !m_scene->IsAlive(id))
        {
            return {};
        }
        for (auto* manager = m_scene->m_actor_managers; manager; manager = manager->m_next_scene_manager)
        {
            if (manager->Find(id).Valid())
            {
                return {};
            }
        }
        Actor* actor             = ZPushStructCtor<Actor>(m_arena);
        actor->m_entity_id       = id;
        actor->m_scene           = m_scene;
        actor->m_prepared        = true;
        const ActorHandle handle = m_handles.Add(actor);
        if (!handle.Valid())
        {
            actor->~Actor();
        }
        else
        {
            InsertOwner(id, handle);
        }
        return handle;
    }

    bool ActorManager::ActivatePrepared(ActorHandle handle)
    {
        Actor* actor = Access(handle);
        if (!actor || !actor->m_prepared || actor->m_destroying || !actor->IsAlive())
        {
            return false;
        }
        actor->m_prepared = false;
        actor->OnCreate();
        return IsLive(handle);
    }

    bool ActorManager::DiscardPrepared(ActorHandle handle)
    {
        Actor* actor = Access(handle);
        if (!actor || !actor->m_prepared || actor->m_destroying)
        {
            return false;
        }
        RemoveOwner(actor->m_entity_id);
        actor->~Actor();
        m_handles.Remove(handle);
        return true;
    }

    bool ActorManager::SetPreparedRetirement(ActorHandle handle, bool (*callback)(void*, EntityID) noexcept, void* context)
    {
        Actor* actor = Access(handle);
        if (!actor || !actor->m_prepared || actor->m_destroying || !callback)
        {
            return false;
        }
        actor->m_before_destroy         = callback;
        actor->m_before_destroy_context = context;
        return true;
    }

    bool ActorManager::RetireBehavior(ActorHandle handle)
    {
        Actor* actor = Access(handle);
        if (!actor || actor->m_prepared || actor->m_destroying)
        {
            return false;
        }
        const auto callback             = actor->m_before_destroy;
        void*      context              = actor->m_before_destroy_context;
        actor->m_before_destroy         = nullptr;
        actor->m_before_destroy_context = nullptr;
        if (!callback)
        {
            return true;
        }
        actor->m_destroying = true;
        const bool retired  = callback(context, actor->m_entity_id);
        actor->m_destroying = false;
        return retired;
    }

    void ActorManager::Destroy(ActorHandle handle)
    {
        if (!m_handles.IsLive(handle))
        {
            return;
        }

        Actor** ptr = m_handles.Access(handle);
        if (ptr && *ptr)
        {
            Actor* actor = *ptr;
            if (actor->m_destroying)
            {
                return;
            }
            actor->m_destroying   = true;
            const EntityID entity = actor->m_entity_id;
            if (!actor->m_prepared && actor->m_before_destroy && !actor->m_before_destroy(actor->m_before_destroy_context, entity))
            {
                actor->m_destroying = false;
                return;
            }
            if (actor->m_editor_proxy)
            {
                ZENGINE_VALIDATE_ASSERT(m_editor_proxy_count, "Editor actor proxy count underflow")
                --m_editor_proxy_count;
            }
            else if (!actor->m_prepared)
            {
                actor->OnDestroy();
            }
            // Actor memory is arena-owned — no delete; destructor is called explicitly
            RemoveOwner(entity);
            actor->~Actor();
            m_handles.Remove(handle);
            if (m_scene && m_scene->IsAlive(entity))
            {
                m_scene->DestroyEntity(entity);
            }
            return;
        }

        m_handles.Remove(handle);
    }

    Actor* ActorManager::Access(ActorHandle handle)
    {
        if (!m_handles.IsLive(handle))
        {
            return nullptr;
        }
        Actor** ptr = m_handles.Access(handle);
        return ptr ? *ptr : nullptr;
    }

    const Actor* ActorManager::Access(ActorHandle handle) const
    {
        if (!m_handles.IsLive(handle))
        {
            return nullptr;
        }
        Actor** ptr = const_cast<Helpers::HandleManager<Actor*>&>(m_handles).Access(handle);
        return ptr ? *ptr : nullptr;
    }

    bool ActorManager::IsLive(ActorHandle handle) const
    {
        return m_handles.IsLive(handle);
    }

    ActorHandle ActorManager::Find(EntityID id) const
    {
        if (!id.IsValid() || m_owners.size() == 0)
        {
            return {};
        }
        const auto position = OwnerPosition(id.Index);
        if (position < m_owners.size() && m_owners[position].Entity == id)
        {
            return m_owners[position].Handle;
        }
        return {};
    }

    size_t ActorManager::OwnerPosition(uint32_t entity_index) const
    {
        size_t first = 0;
        size_t count = m_owners.size();
        while (count)
        {
            const size_t half   = count / 2;
            const size_t middle = first + half;
            if (m_owners[middle].Entity.Index < entity_index)
            {
                first  = middle + 1;
                count -= half + 1;
            }
            else
            {
                count = half;
            }
        }
        return first;
    }

    void ActorManager::InsertOwner(EntityID entity, ActorHandle handle)
    {
        const size_t position = OwnerPosition(entity.Index);
        m_owners.push({});
        for (size_t i = m_owners.size() - 1; i > position; --i)
        {
            m_owners[i] = m_owners[i - 1];
        }
        m_owners[position] = {handle, entity};
    }

    void ActorManager::RemoveOwner(EntityID entity)
    {
        const size_t position = OwnerPosition(entity.Index);
        if (position == m_owners.size() || m_owners[position].Entity != entity)
        {
            return;
        }
        for (size_t i = position + 1; i < m_owners.size(); ++i)
        {
            m_owners[i - 1] = m_owners[i];
        }
        m_owners.pop();
    }

    bool ActorManager::RetireEntity(EntityID id)
    {
        const ActorHandle handle = Find(id);
        Actor*            actor  = Access(handle);
        if (!actor)
        {
            return true;
        }
        if (actor->m_destroying)
        {
            return false;
        }
        Destroy(handle);
        return !IsLive(handle);
    }

    void ActorManager::Tick(float dt)
    {
        uint32_t head = m_handles.Head();
        for (uint32_t i = 0; i < head; ++i)
        {
            ActorHandle h = m_handles.ToHandle(i);
            if (!m_handles.IsLive(h))
            {
                continue;
            }
            Actor** ptr = m_handles.Access(h);
            if (ptr && *ptr && !(*ptr)->m_editor_proxy && !(*ptr)->m_prepared)
            {
                (*ptr)->OnTick(dt);
            }
        }
    }

    void ActorManager::AssertUniqueEntityID(EntityID id) const
    {
        uint32_t head = m_handles.Head();
        for (uint32_t i = 0; i < head; ++i)
        {
            ActorHandle slot = const_cast<Helpers::HandleManager<Actor*>&>(m_handles).ToHandle(i);
            if (!m_handles.IsLive(slot))
            {
                continue;
            }
            Actor** ptr = const_cast<Helpers::HandleManager<Actor*>&>(m_handles).Access(slot);
            if (ptr && *ptr && (*ptr)->m_entity_id == id)
            {
                ZENGINE_VALIDATE_ASSERT(false, "ActorManager: EntityID already wrapped by another Actor")
            }
        }
    }

#if !defined(NDEBUG)
    ActorHandle ActorManager::CreateWithExistingEntityID(EntityID id)
    {
        ZENGINE_VALIDATE_ASSERT(m_arena != nullptr, "ActorManager::CreateWithExistingEntityID: not initialized")
        Actor* actor       = ZPushStructCtor<Actor>(m_arena);
        actor->m_entity_id = id;
        actor->m_scene     = m_scene;
        AssertUniqueEntityID(actor->m_entity_id);
        ActorHandle handle = m_handles.Add(static_cast<Actor*>(actor));
        if (handle.Valid())
        {
            InsertOwner(id, handle);
        }
        return handle;
    }
#endif

    void ActorManager::Shutdown()
    {
        // Destroy all live Actors in reverse creation order (head-1 down to 0)
        uint32_t head = m_handles.Head();
        for (int64_t i = static_cast<int64_t>(head) - 1; i >= 0; --i)
        {
            ActorHandle h = m_handles.ToHandle(static_cast<uint32_t>(i));
            if (m_handles.IsLive(h))
            {
                Destroy(h);
            }
        }
        if (m_scene)
        {
            ActorManager** manager = &m_scene->m_actor_managers;
            while (*manager && *manager != this)
            {
                manager = &(*manager)->m_next_scene_manager;
            }
            if (*manager == this)
            {
                *manager = m_next_scene_manager;
            }
        }
        m_next_scene_manager = nullptr;
        m_scene              = nullptr;
        m_arena              = nullptr;
    }

    void ActorManager::DestroyAll()
    {
        // Destroy all live Actors in reverse creation order (head-1 down to 0)
        uint32_t head = m_handles.Head();
        for (int64_t i = static_cast<int64_t>(head) - 1; i >= 0; --i)
        {
            ActorHandle h = m_handles.ToHandle(static_cast<uint32_t>(i));
            if (m_handles.IsLive(h))
            {
                Destroy(h);
            }
        }
    }
} // namespace ZEngine::ECS
