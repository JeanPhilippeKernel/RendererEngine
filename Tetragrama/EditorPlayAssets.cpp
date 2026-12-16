#include <Tetragrama/EditorPlayAssets.h>
#include <ZEngine/Managers/AssetManager.h>
#include <algorithm>
#include <mutex>

namespace Tetragrama
{
    bool PrepareRetainedPlayCandidate(std::unique_ptr<ZEngine::ECS::SceneInstance>& instance, const ZEngine::Core::VFS::VFSPath& source, ZEngine::Managers::AssetManager& assets, ZEngine::Helpers::Scope<EditorSceneCandidate>* output, ZEngine::ECS::SceneDiagnostics* diagnostics, const EditorSceneCandidateLimits& limits)
    {
        if (!instance || !instance->SourceAssets().Initialized() || !output || *output)
        {
            ZEngine::ECS::SceneDiagnosticError(diagnostics, "Play render preparation requires an exclusive snapshot with a retained CPU lease.", ZEngine::ECS::SceneDiagnosticCode::InvalidArgument);
            return false;
        }
        struct ResolverContext
        {
            ZEngine::Managers::AssetManager*          Assets = nullptr;
            const ZEngine::Managers::AssetCacheLease* Lease  = nullptr;
        } context                               = {&assets, &instance->SourceAssets()};
        const EditorSceneAssetResolver resolver = {&context, [](void* opaque, const uuids::uuid& uuid, uint32_t* draws, ZEngine::ECS::SceneDiagnostics*) {
                                                       const auto&                                     state = *static_cast<const ResolverContext*>(opaque);
                                                       ZEngine::Managers::AssetManager::LeasedMeshView mesh  = {};
                                                       return state.Assets->TryGetLeasedMeshView(uuid, *state.Lease, &mesh) && mesh.TryGetDrawCount(draws);
                                                   }};
        if (!EditorSceneCandidate::PreparePopulatedForPlay(std::move(instance), source, resolver, output, diagnostics, limits))
        {
            return false;
        }
        const bool retained = [&] {
            ZEngine::Core::Containers::Array<uint64_t> versions = {};
            versions.m_allocator                                = (*output)->Instance().Arena();
            const auto count                                    = (*output)->RequiredMeshCount();
            if (count > ZEngine::Rendering::RenderResourceManager::SceneGeometryMeshCapacity || (count && !versions.try_reserve(count)))
            {
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "Play candidate cannot retain its CPU mesh identities.", ZEngine::ECS::SceneDiagnosticCode::AllocationFailed);
                return false;
            }
            for (const auto& uuid : (*output)->RequiredMeshes())
            {
                ZEngine::Managers::AssetManager::LeasedMeshView mesh = {};
                if (!assets.TryGetLeasedMeshView(uuid, *context.Lease, &mesh))
                {
                    ZEngine::ECS::SceneDiagnosticError(diagnostics, "A Play mesh no longer has its retained CPU version.", ZEngine::ECS::SceneDiagnosticCode::InvalidData);
                    return false;
                }
                versions.push(mesh.Version);
            }
            if (!(*output)->SetRetainedMeshVersions({versions.data(), versions.size()}))
            {
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "Play candidate could not retain CPU mesh identities.", ZEngine::ECS::SceneDiagnosticCode::AllocationFailed);
                return false;
            }
            ZEngine::Core::Containers::Array<uuids::uuid> material_ids = {};
            material_ids.m_allocator                                   = (*output)->Instance().Arena();
            if ((*output)->DrawCount() && !material_ids.try_reserve((*output)->DrawCount()))
            {
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "Play candidate cannot retain material identities.", ZEngine::ECS::SceneDiagnosticCode::AllocationFailed);
                return false;
            }
            size_t mesh_index = 0;
            for (const auto& uuid : (*output)->RequiredMeshes())
            {
                ZEngine::Managers::AssetManager::LeasedMeshView mesh = {};
                if (!assets.TryGetLeasedMeshView(uuid, *context.Lease, &mesh) || mesh.Version != (*output)->RetainedMeshVersions()[mesh_index++])
                {
                    ZEngine::ECS::SceneDiagnosticError(diagnostics, "A Play mesh changed while gathering its material closure.", ZEngine::ECS::SceneDiagnosticCode::InvalidData);
                    return false;
                }
                for (const auto& submesh : mesh.SubMeshes)
                {
                    if (!submesh.MaterialUUID.is_nil())
                    {
                        if (material_ids.size() == (*output)->DrawCount())
                        {
                            ZEngine::ECS::SceneDiagnosticError(diagnostics, "The Play mesh material closure exceeds its reserved draw count.", ZEngine::ECS::SceneDiagnosticCode::LimitExceeded);
                            return false;
                        }
                        material_ids.push(submesh.MaterialUUID);
                    }
                }
            }
            if (!material_ids.empty())
            {
                std::sort(material_ids.begin(), material_ids.end());
                material_ids.m_size = static_cast<size_t>(std::unique(material_ids.begin(), material_ids.end()) - material_ids.begin());
            }
            if (material_ids.size() > ZEngine::Rendering::RenderResourceManager::SceneMaterialCapacity)
            {
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "Play candidate exceeds the material binding capacity.", ZEngine::ECS::SceneDiagnosticCode::LimitExceeded);
                return false;
            }
            ZEngine::Core::Containers::Array<ZEngine::Rendering::Meshes::RetainedMaterialBinding> bindings = {};
            bindings.m_allocator                                                                           = (*output)->Instance().Arena();
            if (!material_ids.empty() && !bindings.try_reserve(material_ids.size()))
            {
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "Play candidate cannot retain material bindings.", ZEngine::ECS::SceneDiagnosticCode::AllocationFailed);
                return false;
            }
            for (const auto& id : material_ids)
            {
                ZEngine::Rendering::Meshes::RetainedMaterialBinding binding = {};
                if (!assets.TryGetRetainedMaterialBinding(id, *context.Lease, &binding))
                {
                    ZEngine::ECS::SceneDiagnosticError(diagnostics, "A Play material or texture binding does not match the retained authoring version.", ZEngine::ECS::SceneDiagnosticCode::InvalidData);
                    return false;
                }
                bindings.push(binding);
            }
            if (!(*output)->SetRetainedMaterialBindings({bindings.data(), bindings.size()}))
            {
                return false;
            }
            return true;
        }();
        if (!retained)
        {
            output->reset();
            return false;
        }
        return true;
    }

    static bool ValidatePlayCandidate(EditorSceneCandidate& candidate, ZEngine::Managers::AssetManager& assets, const ZEngine::Managers::AssetManager::SourceFreeze* freeze, const std::atomic<bool>* cancelled, ZEngine::ECS::SceneDiagnostics* diagnostics)
    {
        const auto& lease = candidate.Instance().SourceAssets();
        if (!lease.Initialized() || !candidate.HasRetainedMeshVersions() || !candidate.HasRetainedMaterialBindings() || candidate.RetainedMeshVersions().size() != candidate.RequiredMeshCount())
        {
            ZEngine::ECS::SceneDiagnosticError(diagnostics, "Play candidate has no retained CPU asset lease.", ZEngine::ECS::SceneDiagnosticCode::InvalidArgument);
            return false;
        }
        size_t index = 0;
        for (const auto& uuid : candidate.RequiredMeshes())
        {
            if (cancelled && cancelled->load(std::memory_order_acquire))
            {
                return false;
            }
            const auto expected = candidate.RetainedMeshVersions()[index++];
            uint32_t   draws    = 0;
            uint64_t   version  = 0;
            const bool current  = freeze ? assets.MatchesFrozenRetainedMeshIdentity(uuid, lease, expected, *freeze) : assets.TryGetRetainedMeshVersion(uuid, lease, &draws, &version) && draws && version == expected;
            if (!current)
            {
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "A Play candidate CPU asset version changed or is unavailable.", ZEngine::ECS::SceneDiagnosticCode::InvalidData);
                return false;
            }
        }
        for (const auto& expected : candidate.RetainedMaterialBindings())
        {
            if (cancelled && cancelled->load(std::memory_order_acquire))
            {
                return false;
            }
            ZEngine::Rendering::Meshes::RetainedMaterialBinding actual = {};
            if (!assets.TryGetRetainedMaterialBinding(expected.UUID, lease, &actual) || actual != expected)
            {
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "A Play material or texture binding changed after preparation.", ZEngine::ECS::SceneDiagnosticCode::InvalidData);
                return false;
            }
        }
        return true;
    }

    bool ValidateRetainedPlayCandidate(EditorSceneCandidate& candidate, ZEngine::Managers::AssetManager& assets, ZEngine::ECS::SceneDiagnostics* diagnostics)
    {
        std::lock_guard lock(assets.IngestMutex);
        return ValidatePlayCandidate(candidate, assets, nullptr, nullptr, diagnostics);
    }

    bool ValidateFrozenPlayCandidate(EditorSceneCandidate& candidate, ZEngine::Managers::AssetManager& assets, const ZEngine::Managers::AssetManager::SourceFreeze& freeze, const std::atomic<bool>& cancelled, ZEngine::ECS::SceneDiagnostics* diagnostics)
    {
        return freeze.StillHeldFor(assets) && ValidatePlayCandidate(candidate, assets, &freeze, &cancelled, diagnostics) && !cancelled.load(std::memory_order_acquire) && freeze.StillHeldFor(assets);
    }
} // namespace Tetragrama
