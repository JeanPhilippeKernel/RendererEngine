#pragma once
#include <Tetragrama/EditorSceneCandidate.h>
#include <ZEngine/Managers/AssetManager.h>
#include <atomic>

namespace ZEngine::Managers
{
    struct AssetManager;
}

namespace Tetragrama
{
    /// Build CPU render bindings only from versions retained by the snapshot.
    /// The snapshot and its lease are exclusive to this call. Cache ingestion is
    /// locked while bindings are resolved. A later reimport still requires
    /// revalidation or a separately retained GPU version before activation.
    /// Failure may consume the unpublished snapshot and never replaces output.
    [[nodiscard]] bool PrepareRetainedPlayCandidate(std::unique_ptr<ZEngine::ECS::SceneInstance>& instance, const ZEngine::Core::VFS::VFSPath& source, ZEngine::Managers::AssetManager& assets, ZEngine::Helpers::Scope<EditorSceneCandidate>* output, ZEngine::ECS::SceneDiagnostics* diagnostics, const EditorSceneCandidateLimits& limits = {});
    /// Recheck every candidate mesh against its pinned CPU closure under the cache lock.
    /// Success is point-in-time; callers still need an activation/reimport guard.
    [[nodiscard]] bool ValidateRetainedPlayCandidate(EditorSceneCandidate& candidate, ZEngine::Managers::AssetManager& assets, ZEngine::ECS::SceneDiagnostics* diagnostics);
    /// The freeze must remain alive until this call finishes. Each cache lookup
    /// takes its own lock; frozen sources keep the complete closure stable.
    [[nodiscard]] bool ValidateFrozenPlayCandidate(EditorSceneCandidate& candidate, ZEngine::Managers::AssetManager& assets, const ZEngine::Managers::AssetManager::SourceFreeze& freeze, const std::atomic<bool>& cancelled, ZEngine::ECS::SceneDiagnostics* diagnostics);
} // namespace Tetragrama
