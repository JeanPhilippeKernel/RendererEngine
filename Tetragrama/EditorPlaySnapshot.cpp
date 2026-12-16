#include <Tetragrama/EditorPlaySnapshot.h>
#include <Tetragrama/EditorSession.h>

using ZEngine::ECS::SceneDiagnosticCode;
using ZEngine::ECS::SceneDiagnosticError;
using ZEngine::ECS::SceneInstance;

namespace Tetragrama
{
    bool CapturePlaySnapshot(EditorSession& session, EditorPlayCoordinator& coordinator, ZEngine::ECS::SceneRequestId request, ZEngine::ECS::SceneStorageLease&& storage, const ZEngine::ECS::SceneDocumentSettingsView& settings, const ZEngine::ECS::SceneComponentSchemaRegistry& schemas, size_t working_bytes, std::unique_ptr<ZEngine::ECS::SceneInstance>* output, ZEngine::ECS::SceneDiagnostics* diagnostics, const ZEngine::ECS::SceneDocumentLimits& limits)
    {
        if (!session.SuspendedAuthoringIntact() || !coordinator.CanPrepareEnter(request) || !storage.Arena() || !working_bytes || !output || *output)
        {
            SceneDiagnosticError(diagnostics, "Play snapshot requires a suspended authoring session, pending Enter, admitted storage and an empty output.", SceneDiagnosticCode::InvalidArgument);
            return false;
        }
        auto* const                    source     = session.Scene();
        const auto                     epoch      = session.SceneEpoch();
        const auto                     revision   = session.DocumentRevision();
        const auto                     structural = source->StructuralRevision();
        const auto                     hierarchy  = source->Hierarchy().Revision();
        std::unique_ptr<SceneInstance> candidate  = {};
        if (!SceneInstance::Create(std::move(storage), &candidate, diagnostics) || !candidate->CaptureAuthoring(*source, settings, schemas, working_bytes, diagnostics, limits))
        {
            return false;
        }
        // Capture callbacks are synchronous, but must not invalidate the owner
        // or transition while its immutable source snapshot is being produced.
        if (!session.SuspendedAuthoringIntact() || session.Scene() != source || session.SceneEpoch() != epoch || session.DocumentRevision() != revision || source->StructuralRevision() != structural || source->Hierarchy().Revision() != hierarchy || !coordinator.CanPrepareEnter(request))
        {
            SceneDiagnosticError(diagnostics, "Authoring scene or Play request changed during snapshot capture.", SceneDiagnosticCode::InvalidData);
            return false;
        }
        *output = std::move(candidate);
        return true;
    }
} // namespace Tetragrama
