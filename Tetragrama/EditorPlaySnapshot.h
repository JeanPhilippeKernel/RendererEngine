#pragma once
#include <Tetragrama/EditorPlayCoordinator.h>
#include <ZEngine/ECS/SceneInstance.h>

namespace Tetragrama
{
    class EditorSession;

    /// @brief Capture the suspended in-memory scene into an unpublished runtime owner.
    /// @details Owner-thread only; request must be a pending Enter. The caller
    /// supplies an independently admitted scene slot and finite snapshot workspace.
    /// Settings must be the frozen authoring scene settings for that session.
    /// Success transfers an isolated pure-ECS instance to output. Failure preserves
    /// output; once instance creation succeeds, failure consumes and releases the
    /// slot. The session stays suspended until the host handles the result.
    [[nodiscard]] bool CapturePlaySnapshot(EditorSession& session, EditorPlayCoordinator& coordinator, ZEngine::ECS::SceneRequestId request, ZEngine::ECS::SceneStorageLease&& storage, const ZEngine::ECS::SceneDocumentSettingsView& settings, const ZEngine::ECS::SceneComponentSchemaRegistry& schemas, size_t working_bytes, std::unique_ptr<ZEngine::ECS::SceneInstance>* output, ZEngine::ECS::SceneDiagnostics* diagnostics, const ZEngine::ECS::SceneDocumentLimits& limits = {});
} // namespace Tetragrama
