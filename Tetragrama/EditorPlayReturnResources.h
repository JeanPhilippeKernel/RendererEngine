#pragma once
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/ECS/SceneLoadCoordinator.h>
#include <thread>

namespace Tetragrama
{
    struct EditorScene;
    class EditorSceneCandidate;

    /// Owner-thread return bundle for retained authoring. The scene, candidate,
    /// pipeline and resource manager must remain alive until cancellation has
    /// drained its capture and the resource record has retired.
    class EditorPlayReturnResources final
    {
    public:
        enum class State : uint8_t
        {
            Idle,
            CopyingInstances,
            Capturing,
            Preparing,
            Ready,
            Releasing
        };

        using Resources = ZEngine::Rendering::RenderResourceManager;

        [[nodiscard]] bool  Begin(Resources&, ZEngine::Applications::AppRenderPipeline&, EditorScene&, const EditorSceneCandidate&, uint64_t authoring_generation, const ZEngine::Rendering::Scenes::SceneInitialView&, Resources::ScenePreparationSlotReservation&);
        /// Returns false on terminal preparation failure. The caller must cancel.
        [[nodiscard]] bool  Pump();
        void                TagFrame(ZEngine::Applications::RenderFrameState&) const;
        [[nodiscard]] bool  Cancel();
        /// Shutdown only, after the render owner and submission callbacks joined.
        void                ShutdownAfterReadersJoined();
        [[nodiscard]] State Status() const noexcept
        {
            return m_state;
        }
        /// Point-in-time owner-thread check of both the return and source records.
        [[nodiscard]] bool                                  Ready() const noexcept;
        [[nodiscard]] Resources::SceneResourcePreparationId Id() const noexcept
        {
            return m_id;
        }

    private:
        [[nodiscard]] bool                        ReleaseStep();

        const std::thread::id                     m_owner                = std::this_thread::get_id();
        ZEngine::ECS::SceneLoadCoordinator        m_requests             = {};
        ZEngine::ECS::SceneRequestId              m_request              = {};
        Resources::SceneResourcePreparationId     m_id                   = {};
        Resources*                                m_resources            = nullptr;
        ZEngine::Applications::AppRenderPipeline* m_pipeline             = nullptr;
        EditorScene*                              m_authoring            = nullptr;
        const EditorSceneCandidate*               m_candidate            = nullptr;
        uint64_t                                  m_authoring_generation = 0;
        uint64_t                                  m_capture_ticket       = 0;
        size_t                                    m_instances_copied     = 0;
        size_t                                    m_instance_count       = 0;
        State                                     m_state                = State::Idle;
        bool                                      m_release_requested    = false;
    };
} // namespace Tetragrama
