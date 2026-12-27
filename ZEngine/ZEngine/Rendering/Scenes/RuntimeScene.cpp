#include <ZEngine/Gameplay/LuaBehaviorManifest.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Managers/CookedCpuAssetSet.h>
#include <ZEngine/Rendering/Scenes/RuntimeScene.h>
#include <new>

namespace ZEngine::Rendering::Scenes
{
    bool RuntimeScene::PrepareFromCooked(Helpers::Scope<ECS::SceneInstance>&& instance, const Managers::CookedCpuAssetSet& assets, Helpers::Scope<RuntimeScene>* output, ECS::SceneDiagnostics* diagnostics, const SceneMeshBindingLimits& limits)
    {
        if (!output || *output || !instance || !assets.IsValid() || !instance->MatchesCookedClosure(assets.ManifestDigest(), assets.SceneUUID()) || !instance->Document().Settings() || !instance->Arena() || instance->Actors().Count() || !instance->Commands().IsEmpty() || instance->Tick().SystemCount())
        {
            ECS::SceneDiagnosticError(diagnostics, "Runtime binding requires an unpublished scene and its verified cooked closure.");
            return false;
        }
        Gameplay::LuaWorldBindings bindings = {};
        if (!Gameplay::CollectLuaWorldBindings(instance->World(), bindings))
        {
            ECS::SceneDiagnosticError(diagnostics, "Invalid Lua bindings: expected one project manifest and bounded, uniquely identified instances.");
            return false;
        }
        Core::Containers::FixedArray<std::string_view, Gameplay::MaxLuaInstances> sources = {};
        for (size_t i = 0; i < bindings.Count; ++i)
        {
            const auto& binding = *bindings.Entries[i].Component;
            sources[i]          = assets.LuaBehaviorSource(binding.ManifestUUID, binding.Behavior.data());
            if (sources[i].empty())
            {
                ECS::SceneDiagnosticError(diagnostics, "Lua behavior does not resolve to a script in the verified package closure.");
                return false;
            }
        }
        auto candidate = Helpers::Scope<RuntimeScene>(new (std::nothrow) RuntimeScene{});
        if (!candidate)
        {
            return false;
        }
        candidate->m_instance                         = std::move(instance);
        Gameplay::LuaActionMap*              actions  = nullptr;
        const Gameplay::LuaBehaviorManifest* manifest = nullptr;
        if (bindings.Count)
        {
            manifest = assets.FindLuaManifest(bindings.Entries[0].Component->ManifestUUID);
            if (!manifest)
            {
                return false;
            }
            if (manifest->Actions.Count)
            {
                auto* storage = candidate->m_instance->Arena()->AllocateNoZero(sizeof(Gameplay::LuaActionMap), alignof(Gameplay::LuaActionMap));
                if (!storage)
                {
                    ECS::SceneDiagnosticError(diagnostics, "Could not retain Lua actions in the runtime scene arena.");
                    return false;
                }
                actions = new (storage) Gameplay::LuaActionMap(manifest->Actions);
            }
        }
        for (size_t i = 0; i < bindings.Count; ++i)
        {
            const auto* declaration = manifest->Find(bindings.Entries[i].Component->Behavior.data());
            if (!declaration)
            {
                return false;
            }
            const auto  lua_source = sources[i];
            const auto* existing   = std::find_if(sources.begin(), sources.begin() + i, [&](std::string_view other) { return other.data() == lua_source.data(); });
            if (existing != sources.begin() + i)
            {
                candidate->m_lua_sources[i] = {bindings.Entries[i].Target, candidate->m_lua_sources[static_cast<size_t>(existing - sources.begin())].Source, actions, declaration->References, declaration->Numbers, declaration->Script};
                continue;
            }
            auto* destination = static_cast<char*>(candidate->m_instance->Arena()->AllocateNoZero(lua_source.size(), alignof(char)));
            if (Helpers::secure_memcpy(destination, lua_source.size(), lua_source.data(), lua_source.size()) != Helpers::MEMORY_OP_SUCCESS)
            {
                ECS::SceneDiagnosticError(diagnostics, "Could not retain verified Lua source in the runtime scene arena.");
                return false;
            }
            candidate->m_lua_sources[i] = {
                bindings.Entries[i].Target, {destination, lua_source.size()},
                 actions, declaration->References, declaration->Numbers, declaration->Script
            };
        }
        candidate->m_lua_source_count             = bindings.Count;
        candidate->m_render.Instances.m_allocator = candidate->m_instance->Arena();
        const auto*             closure           = &assets;
        const SceneMeshResolver resolver          = {&closure, [](void* context, const uuids::uuid& uuid, uint32_t* draws, ECS::SceneDiagnostics*) {
                                                const auto& set  = **static_cast<const Managers::CookedCpuAssetSet**>(context);
                                                const auto* mesh = set.FindMesh({Cook::CookAssetKind::Mesh, uuid});
                                                if (!draws || !mesh || mesh->SubMeshes.empty() || mesh->SubMeshes.size() > UINT32_MAX)
                                                {
                                                    return false;
                                                }
                                                *draws = static_cast<uint32_t>(mesh->SubMeshes.size());
                                                return true;
                                                     }};
        if (!BuildSceneMeshBindings(*candidate->m_instance, candidate->m_render, resolver, limits, candidate->m_meshes, candidate->m_draw_count, diagnostics))
        {
            return false;
        }
        const auto& settings    = *candidate->m_instance->Document().Settings();
        candidate->m_render.Sky = settings.Sky;
        if (!MakeSceneGridRenderSnapshot(settings.Grid, candidate->m_render.Grid))
        {
            candidate->m_render.Grid         = {};
            candidate->m_render.Grid.Enabled = false;
        }
        candidate->m_render.MarkInstancesDirty();
        candidate->m_render.MarkSkyDirty();
        candidate->m_instance->RecordMemoryUsage();
        *output = std::move(candidate);
        return true;
    }
    ECS::SceneInstance& RuntimeScene::Instance() noexcept
    {
        return *m_instance;
    }

    RenderScene& RuntimeScene::Render() noexcept
    {
        return m_render;
    }

    SceneResourcePreparation& RuntimeScene::Resources() noexcept
    {
        return m_resources;
    }

    std::span<const uuids::uuid> RuntimeScene::RequiredMeshes() const noexcept
    {
        return {m_meshes.data(), m_meshes.size()};
    }

    uint32_t RuntimeScene::DrawCount() const noexcept
    {
        return m_draw_count;
    }

} // namespace ZEngine::Rendering::Scenes
