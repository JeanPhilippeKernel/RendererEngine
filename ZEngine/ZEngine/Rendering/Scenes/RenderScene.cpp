#include <ZEngine/ECS/Scene.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Rendering/RenderResourceManager.h>
#include <ZEngine/Rendering/Scenes/RenderScene.h>
#include <cstring>

namespace ZEngine::Rendering::Scenes
{
    void RenderScene::SeqBeginWrite()
    {
        // Increment to odd → signals readers to spin.
        m_seq.value.fetch_add(1, std::memory_order_release);
    }

    void RenderScene::SeqEndWrite()
    {
        // Increment to even → data is stable again.
        m_seq.value.fetch_add(1, std::memory_order_release);
    }

    uint32_t RenderScene::AddMeshInstance(const uuids::uuid& uuid, const char* name)
    {
        uint32_t id = NextInstanceId++;

        SeqBeginWrite();

        MeshInstance inst = {};
        inst.Id           = id;
        inst.MeshUUID     = uuid;
        inst.Transform    = Core::Maths::Identity<Core::Maths::Mat4f>();
        if (name)
        {
            Helpers::secure_strncpy(inst.Name, sizeof(inst.Name), name, sizeof(inst.Name) - 1);
        }

        Instances.push(inst);

        SeqEndWrite();
        MarkInstancesDirty();
        return id;
    }

    void RenderScene::RemoveMeshInstance(uint32_t id, Rendering::RenderResourceManager* rrm)
    {
        uuids::uuid freed_uuid = {};

        SeqBeginWrite();

        for (uint32_t i = 0; i < Instances.size(); ++i)
        {
            if (Instances[i].Id == id)
            {
                freed_uuid = Instances[i].MeshUUID;
                Instances.erase(i);
                break;
            }
        }

        SeqEndWrite();

        // Release geometry if no other instance references the same mesh UUID.
        if (rrm && !freed_uuid.is_nil())
        {
            bool still_used = false;
            for (uint32_t i = 0; i < Instances.size(); ++i)
            {
                if (Instances[i].MeshUUID == freed_uuid)
                {
                    still_used = true;
                    break;
                }
            }
            if (!still_used)
            {
                rrm->ReleaseMeshGeometry(freed_uuid);
            }
        }

        MarkInstancesDirty();
    }

    void RenderScene::RemoveDestroyedEntityInstances(const ECS::Scene& scene)
    {
        size_t first = 0;
        while (first < Instances.size() && (!Instances[first].Entity.IsValid() || scene.IsAlive(Instances[first].Entity)))
        {
            ++first;
        }
        if (first == Instances.size())
        {
            return;
        }

        SeqBeginWrite();
        size_t output = first;
        for (size_t input = first + 1; input < Instances.size(); ++input)
        {
            const auto entity = Instances[input].Entity;
            if (!entity.IsValid() || scene.IsAlive(entity))
            {
                Instances[output++] = Instances[input];
            }
        }
        while (Instances.size() > output)
        {
            Instances.pop();
        }
        SeqEndWrite();
        MarkInstancesDirty();
    }

    void RenderScene::SetInstanceTransform(uint32_t id, const Core::Maths::Mat4f& t)
    {
        SeqBeginWrite();

        for (uint32_t i = 0; i < Instances.size(); ++i)
        {
            if (Instances[i].Id == id)
            {
                Instances[i].Transform = t;
                break;
            }
        }

        SeqEndWrite();
        MarkInstancesDirty();
    }

    void RenderScene::SetInstanceEntity(uint32_t id, ECS::EntityID entity)
    {
        for (uint32_t i = 0; i < Instances.size(); ++i)
        {
            MeshInstance& instance = Instances[i];
            if (instance.Id != id || instance.Entity == entity)
            {
                continue;
            }
            SeqBeginWrite();
            instance.Entity = entity;
            SeqEndWrite();
            MarkInstancesDirty();
            return;
        }
    }

    bool RenderScene::SetInstanceStateAtIndex(uint32_t index, const Core::Maths::Mat4f& transform, ECS::EntityID entity)
    {
        if (index >= Instances.size())
        {
            return false;
        }
        SeqBeginWrite();
        Instances[index].Transform = transform;
        Instances[index].Entity    = entity;
        SeqEndWrite();
        MarkInstancesDirty();
        return true;
    }

    bool RenderScene::TryGetInstanceEntity(uint32_t id, ECS::EntityID& out_entity) const
    {
        if (id == 0)
        {
            return false;
        }

        for (const MeshInstance& instance : Instances)
        {
            if (instance.Id == id && instance.Entity.IsValid())
            {
                out_entity = instance.Entity;
                return true;
            }
        }
        return false;
    }

    void RenderScene::MarkInstancesDirty()
    {
        for (auto& flag : InstancesDirty)
        {
            flag.value.store(true, std::memory_order_release);
        }
    }

    void RenderScene::MarkSkyDirty()
    {
        SkyRevision.value.fetch_add(1, std::memory_order_release);
    }

    void RenderScene::GetInstancesSnapshot(Core::Memory::ArenaAllocator* scratch, Core::Containers::Array<MeshInstance>& out) const
    {
        while (true)
        {
            // Wait until sequence is even (no write in progress).
            uint64_t seq1 = m_seq.value.load(std::memory_order_acquire);
            if (seq1 & 1u)
            {
                continue; // writer active — spin
            }

            out.init(scratch, Instances.size() + 1);
            for (uint32_t i = 0; i < Instances.size(); ++i)
            {
                out.push(Instances[i]);
            }

            std::atomic_thread_fence(std::memory_order_acquire);
            uint64_t seq2 = m_seq.value.load(std::memory_order_acquire);
            if (seq1 == seq2)
            {
                return; // consistent snapshot
            }

            // Writer modified data during our read — retry.
            out.clear();
        }
    }

} // namespace ZEngine::Rendering::Scenes
