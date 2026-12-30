#pragma once
#include <ZEngine/Applications/TemporalRenderState.h>
#include <ZEngine/Applications/ZUIOverlayMailbox.h>
#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Rendering/CookedSceneGpuMailbox.h>
#include <ZEngine/Rendering/RenderResourceManager.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <ZEngine/Rendering/Renderers/GizmoFrameData.h>
#include <ZEngine/Rendering/Renderers/GraphicRenderer.h>
#include <ZEngine/Rendering/Renderers/GridLabelData.h>
#include <ZEngine/Rendering/Renderers/Readback/RGReadbackRing.h>
#include <ZEngine/Rendering/Renderers/SelectionOutlineFrame.h>
#include <ZEngine/Rendering/Renderers/ZUIPass.h>
#include <ZEngine/Rendering/Scenes/AuthoringFrameMaterialCapture.h>
#include <ZEngine/Rendering/Scenes/SceneFrameData.h>
#include <ZEngine/Rendering/Scenes/SceneSubmissionProgress.h>
#include <memory>

struct TemporalFailureTestAccess;
struct TemporalSubmissionTestAccess;

namespace ZEngine::UI
{
    struct ZUIContext;
}

namespace ZEngine::Rendering::Renderers
{
    struct ViewportExportPass;
}

namespace ZEngine::Applications
{
    /// @brief Main-thread owned object-pick lifetime carried by one immutable
    /// render mailbox state. The callbacks keep editor state opaque to the
    /// render thread while it assigns compact GPU tokens.
    struct RenderObjectPickRequest
    {
        using BeginFn                                        = bool (*)(void* context);
        using TokenFn                                        = void (*)(void* context, uint32_t token, ECS::EntityID entity);
        using SubmitFn                                       = void (*)(void* context);

        uint32_t                                 X           = 0;
        uint32_t                                 Y           = 0;
        void*                                    Context     = nullptr;
        BeginFn                                  Begin       = nullptr;
        TokenFn                                  RecordToken = nullptr;
        SubmitFn                                 Submitted   = nullptr;
        Rendering::Renderers::RGReadbackFn       Complete    = nullptr;
        // Accepts cancellation after Begin, including before Submitted.
        Rendering::Renderers::RGReadbackCancelFn Cancelled   = nullptr;

        [[nodiscard]] bool                       Valid() const
        {
            return Context && Begin && RecordToken && Submitted && Complete && Cancelled;
        }
    };

    // Owns begun requests until the graph or submission callback takes them.
    class RenderFrameRequestGuard
    {
    public:
        RenderFrameRequestGuard(const RenderObjectPickRequest& object, bool object_started, const RenderObjectPickRequest& hover, bool hover_started, Rendering::Scenes::AuthoringFrameMaterialCapture* capture, uint64_t capture_ticket) noexcept : m_object(object), m_hover(hover), m_capture(capture), m_capture_ticket(capture_ticket), m_object_started(object_started), m_hover_started(hover_started) {}
        RenderFrameRequestGuard(const RenderFrameRequestGuard&)            = delete;
        RenderFrameRequestGuard& operator=(const RenderFrameRequestGuard&) = delete;
        ~RenderFrameRequestGuard()
        {
            if (m_object_started)
                m_object.Cancelled(m_object.Context);
            if (m_hover_started)
                m_hover.Cancelled(m_hover.Context);
            if (m_capture)
            {
                (void) m_capture->Cancel(m_capture_ticket);
                (void) m_capture->EndRecording(false);
            }
        }
        void ObjectSubmitted() noexcept
        {
            m_object_started = false;
        }
        void HoverSubmitted() noexcept
        {
            m_hover_started = false;
        }
        void CaptureFinished() noexcept
        {
            m_capture = nullptr;
        }

    private:
        const RenderObjectPickRequest&                    m_object;
        const RenderObjectPickRequest&                    m_hover;
        Rendering::Scenes::AuthoringFrameMaterialCapture* m_capture;
        uint64_t                                          m_capture_ticket;
        bool                                              m_object_started;
        bool                                              m_hover_started;
    };

    struct RenderSceneCaptureRequest
    {
        void* Context                                      = nullptr;
        bool (*Begin)(void*, uint32_t, uint32_t, uint64_t) = nullptr;
        Rendering::Renderers::RGReadbackFn       Complete  = nullptr;
        Rendering::Renderers::RGReadbackCancelFn Cancelled = nullptr;
    };

    /// @brief Ownership state for a producer/consumer payload slot.
    enum class PayloadSlotState : uint32_t
    {
        Free    = 0,
        Writing = 1,
        Ready   = 2,
        Reading = 3,
    };

    /// @brief Latest render state transferred from the main thread to the render thread.
    struct RenderFrameState
    {
        Rendering::Scenes::SceneFrameData                            Scene                    = {};
        uint64_t                                                     SkyRevision              = 0;
        // Main-thread activation identity, copied with the immutable payload.
        uint64_t                                                     SceneGeneration          = 0;
        /// Nonzero only on a post-suspension authoring snapshot selected by the host.
        uint64_t                                                     AuthoringMaterialCapture = 0;
        uint64_t                                                     ResizeSequence           = 0;
        Rendering::RenderResourceManager::SceneResourcePreparationId SceneResources           = {};
        RenderSceneCaptureRequest                                    SceneCapture             = {};
        /// One optional asynchronous object-ID readback. It carries only opaque
        /// callbacks and a physical image pixel; editor state remains main-thread owned.
        RenderObjectPickRequest                                      ObjectPick               = {};
        /// Hover has its own immutable token table and completion context. It
        /// must never consume or resolve a click-selection request.
        RenderObjectPickRequest                                      HoverPick                = {};
        Rendering::Renderers::GridLabelFontSnapshot                  GridLabelFont            = {};
        uint32_t                                                     RenderTargetW            = 0;
        uint32_t                                                     RenderTargetH            = 0;
        // Physical window size, captured on the main thread with platform events.
        uint32_t                                                     FramebufferW             = 0;
        uint32_t                                                     FramebufferH             = 0;
        Rendering::SceneViewMode                                     SceneViewMode            = Rendering::SceneViewMode::Lit;
        Rendering::RendererSettings                                  RendererSettings         = {};
        Rendering::Scenes::SkyCelestialLight                         CelestialLight           = {};
        Rendering::Cameras::CameraFrameData                          Camera                   = {};
        // Immutable authoring copy captured alongside draw/light/grid data.
        Rendering::Scenes::SkyConfig                                 Sky                      = {};
        /// Immutable entity membership for the editor outline. The renderer
        /// resolves this only while producing frame-local draw tokens.
        Rendering::Renderers::SelectionOutlineFrame                  SelectionOutline         = {};
        Rendering::Renderers::GizmoFrameData                         Gizmo                    = {};
        bool                                                         RenderWithoutPrimary     = false;
        bool                                                         RenderOverlay            = false;
        bool                                                         ShowGrid                 = true; // viewport preference, not an authored Grid setting mutation
    };

    struct AppRenderPipeline
    {
        enum class TemporalStatus : uint8_t
        {
            Unknown,
            Disabled,
            Preparing,
            Active,
            InstanceLimit,
            AllocationFailed,
            ProjectionUnsupported,
            FramePreparationFailed,
            GpuPreparationFailed,
            SceneIncomplete,
            ResolveNotRecorded,
            SubmissionCancelled
        };
        enum class ReturnViewRefreshState : uint8_t
        {
            Idle,
            Queued,
            Preparing,
            Ready,
            Failed,
        };
        /// Producer-to-render handoff for unpublished cooked scene uploads.
        Rendering::CookedSceneGpuMailbox CookedSceneUploads = {};
        /// Main-producer-thread reservation. The pipeline must outlive this token.
        /// Destruction cancels an unpublished frame; Publish only releases an
        /// already captured slot and cannot allocate, copy a scene or fail.
        class PreparedFrameState final
        {
        public:
            PreparedFrameState() = default;
            ~PreparedFrameState();
            PreparedFrameState(const PreparedFrameState&)            = delete;
            PreparedFrameState& operator=(const PreparedFrameState&) = delete;
            PreparedFrameState(PreparedFrameState&& other) noexcept;
            PreparedFrameState& operator=(PreparedFrameState&& other) noexcept;
            explicit            operator bool() const noexcept
            {
                return m_owner != nullptr;
            }
            void               Reset() noexcept;
            void               Publish() noexcept;
            /// Refresh this reserved slot without competing for another mailbox slot.
            /// Failure preserves the previously prepared frame and its resource lease.
            [[nodiscard]] bool Rewrite(const RenderFrameState&, const Rendering::Scenes::RenderScene*);
            /// Check the copied frame identity immediately before guarded publication.
            [[nodiscard]] bool Matches(const AppRenderPipeline&, const Rendering::Scenes::RenderScene*, uint64_t generation, Rendering::RenderResourceManager::SceneResourcePreparationId) const noexcept;

        private:
            friend struct AppRenderPipeline;
            AppRenderPipeline* m_owner = nullptr;
            uint32_t           m_slot  = 0;
        };

        static constexpr uint8_t                                        MaxFrameStateBufferCount                      = 3;
        static constexpr uint8_t                                        MaxOverlayBufferCount                         = ZUIOverlayMailbox::SlotCount;
        static constexpr uint32_t                                       TemporalRetryFrames                           = 300;
        const uint8_t                                                   RenderMainThreadIndex                         = 0;
        uint8_t                                                         RenderWorkerThreadCount                       = 0;
        uint32_t                                                        CurrentFrameContextIndex                      = 0;
        RenderFrameState                                                FrameStates[MaxFrameStateBufferCount]         = {};
        PaddedAtomic<uint32_t>                                          FrameStateSlots[MaxFrameStateBufferCount]     = {};
        PaddedAtomic<uint64_t>                                          FrameStateSequences[MaxFrameStateBufferCount] = {};
        ZUIOverlayMailbox                                               OverlayMailbox                                = {};
        ZEngine::Core::Memory::ArenaAllocator                           ZUIPayloadArenas[MaxOverlayBufferCount]       = {};
        ZEngine::UI::ZUIContext*                                        ZUICtx                                        = nullptr;
        Hardwares::VulkanDevicePtr                                      Device                                        = nullptr;
        Rendering::Renderers::GraphicRendererPtr                        SceneRenderer                                 = nullptr;
        Rendering::Renderers::ZUIPassPtr                                ZUIRenderPass                                 = nullptr;
        Hardwares::CommandBufferPtr                                     CurrentCmdBuf                                 = nullptr;

        [[nodiscard]] const Rendering::Scenes::SceneSubmissionProgress& SceneSubmissions() const noexcept
        {
            return m_scene_submissions;
        }
        [[nodiscard]] uint64_t TemporalCommittedFrames() const noexcept
        {
            return m_temporal_committed_frames.value.load(std::memory_order_acquire);
        }
        [[nodiscard]] uint64_t TemporalReusedHistoryFrames() const noexcept
        {
            return m_temporal_reused_history_frames.value.load(std::memory_order_acquire);
        }
        [[nodiscard]] bool TemporalAntiAliasingAvailable() const noexcept
        {
            return TemporalFrameStatus() < TemporalStatus::InstanceLimit;
        }
        [[nodiscard]] TemporalStatus TemporalFrameStatus() const noexcept
        {
            return m_temporal_status.value.load(std::memory_order_acquire);
        }

        void                                             Initialize(Hardwares::VulkanDevicePtr device);
        // Recovery is decided by the owner before GPU resource teardown begins.
        void                                             Shutdown(bool recovered);
        // Render owner only, or after it has joined. Recovers a frame whose
        // submission callbacks were never delivered before the next frame.
        [[nodiscard]] bool                               RecoverAbandonedFrame();

        bool                                             ResizeRenderTarget(uint32_t w, uint32_t h);
        /// Refusal preserves the applied sequence so the same immutable mailbox
        /// request can retry. Do not record that view into mismatched old targets.
        bool                                             ApplyRenderTargetResize(const RenderFrameState& state, uint64_t& applied_sequence);
        /// Render owner, before resize/recording. First-frame view remains tied
        /// to prepared storage even if newer mailbox frames have coalesced.
        bool                                             ResolvePreparedSceneView(RenderFrameState& state) const;

        bool                                             BeginFrame(bool render_without_primary = false);
        void                                             EndFrame();

        void                                             RenderScene(const RenderFrameState& state, const Rendering::Renderers::ZUIRenderPayload* overlay);
        void                                             SetAuxiliaryViewportEnabled(bool enabled);
        [[nodiscard]] Rendering::Textures::TextureHandle GetAuxiliaryViewportTexture() const;

        void                                             BeginOverlayFrame(float dt = 0.f);
        void                                             EndOverlayFrame();
        void                                             FillOverlayPayload(OverlayPayload& payload, uint32_t payload_slot);

        /// @brief Reserve bounded scene buffers once, before either mailbox thread starts.
        void                                             InitializeFrameStorage(Core::Memory::ArenaAllocator* arena, uint32_t max_instances = Rendering::Scenes::SceneFrameData::MaxInstances);
        /// @brief Capture source_scene on its main-thread owner, then publish immutable state.
        /// Returns false on capacity pressure; never publishes a partial scene snapshot.
        bool                                             PublishFrameState(const RenderFrameState& state, const Rendering::Scenes::RenderScene* source_scene = nullptr);
        /// Capture into a reserved slot without exposing it to the consumer.
        /// Failure preserves out. A reserved slot cannot be reclaimed by normal
        /// publication or read-side coalescing. This is CPU handoff, not GPU readiness.
        bool                                             PrepareFrameState(const RenderFrameState& state, const Rendering::Scenes::RenderScene* source_scene, PreparedFrameState* out);
        /// @brief Take and retain the newest complete state until the next read or explicit release.
        bool                                             TryReadFrameState(RenderFrameState& state);
        void                                             ReleaseFrameState();
        /// Main owner only, after render readers joined and before RRM shutdown.
        void                                             ReleaseSceneResourceFramesAfterReadersJoined();
        /// Producer-only. The caller holds the target request until the terminal
        /// result, and tags a post-suspension authoring frame with the ticket.
        [[nodiscard]] bool                               BeginAuthoringMaterialCapture(Rendering::RenderResourceManager&, Rendering::RenderResourceManager::SceneResourcePreparationId, uint64_t generation, std::span<const Rendering::Meshes::RetainedMaterialBinding>, uint64_t* ticket);
        [[nodiscard]] bool                               CancelAuthoringMaterialCapture(uint64_t ticket) noexcept;
        [[nodiscard]] bool                               PollAuthoringMaterialCapture(uint64_t ticket, Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome* output) const noexcept;
        [[nodiscard]] bool                               AcknowledgeAuthoringMaterialCapture(uint64_t ticket) noexcept;
        /// Only after the render owner and its callbacks have joined.
        void                                             DrainAuthoringMaterialCaptureAfterReadersJoined() noexcept;
        /// Single producer; the render owner rebuilds an unpublished return bank.
        [[nodiscard]] bool                               BeginReturnViewRefresh(Rendering::RenderResourceManager::SceneResourcePreparationId, const Rendering::Scenes::SceneInitialView&);
        [[nodiscard]] ReturnViewRefreshState             PollReturnViewRefresh() const noexcept;
        [[nodiscard]] bool                               AcknowledgeReturnViewRefresh() noexcept;
        /// Only after the render owner has joined.
        void                                             DrainReturnViewRefreshAfterReadersJoined() noexcept;

        /// @brief Claim a UI slot after the render thread completes a frame.
        bool                                             BeginOverlayWrite(OverlayPayloadPtr& payload, uint32_t& payload_slot);
        /// @brief Publish a completed UI payload to the render thread.
        void                                             PublishOverlay(uint32_t payload_slot);
        /// @brief Claim the newest UI payload, without waiting for one.
        bool                                             BeginOverlayRead(OverlayPayloadPtr& payload, uint32_t& payload_slot);
        /// @brief Release a UI payload after it is no longer retained for rendering.
        void                                             EndOverlayRead(uint32_t payload_slot);
        /// @brief Permit the main thread to build one replacement UI payload.
        void                                             NotifyOverlayFrameComplete();

    private:
        Rendering::Renderers::ViewportExportPass* m_viewport_export                = nullptr;
        TemporalRenderState                       m_temporal_storage               = {};
        TemporalRenderState*                      m_temporal_state                 = nullptr;
        PaddedAtomic<uint64_t>                    m_temporal_committed_frames      = {};
        PaddedAtomic<uint64_t>                    m_temporal_reused_history_frames = {};
        PaddedAtomic<bool>                        m_temporal_state_failed          = {};
        PaddedAtomic<TemporalStatus>              m_temporal_status                = {};
        uint32_t                                  m_temporal_retry_frames          = 0;
        bool                                      m_temporal_pending_history_reuse = false;
        bool                                      m_temporal_prepare_warning       = false;
        bool                                      m_temporal_gpu_prepare_warning   = false;
        bool                                      m_pending_scene_warning          = false;
        bool                                      m_frame_recovery_blocked         = false;
        VkResult                                  m_last_recovery_error            = VK_SUCCESS;
        bool                                      m_last_recovery_error_was_idle   = false;
        [[nodiscard]] bool                        EnsureTemporalRenderState(uint32_t instance_count);
        static void                               OnTemporalFrameSubmitted(void* context, uint64_t ticket, Rendering::Primitives::Semaphore* timeline, uint64_t value);
        static void                               OnTemporalFrameCancelled(void* context, uint64_t ticket);
        [[nodiscard]] bool                        ValidateFrameState(const RenderFrameState&, const Rendering::Scenes::RenderScene*, Rendering::RenderResourceManager::SceneResourceLease*);
        void                                      WriteFrameState(uint32_t slot, const RenderFrameState&, const Rendering::Scenes::RenderScene*, Rendering::RenderResourceManager::SceneResourceLease&&);
        friend struct ::RRMTestHelper;
        friend struct ::TemporalFailureTestAccess;
        friend struct ::TemporalSubmissionTestAccess;
        void                                                              PumpReturnViewRefresh();
        std::atomic<ReturnViewRefreshState>                               m_return_view_refresh_state = ReturnViewRefreshState::Idle;
        Rendering::RenderResourceManager::SceneResourcePreparationId      m_return_view_refresh_id    = {};
        Rendering::Scenes::SceneInitialView                               m_return_view_refresh_view  = {};
        Rendering::Scenes::SceneSubmissionProgress                        m_scene_submissions         = {};
        static void                                                       OnSceneFrameSubmitted(void* context, Rendering::Primitives::Semaphore* timeline, uint64_t value);
        static void                                                       OnAuthoringCaptureSubmitted(void* context, Rendering::Primitives::Semaphore* timeline, uint64_t value);
        static void                                                       OnAuthoringCaptureCancelled(void* context);
        std::unique_ptr<Rendering::Scenes::AuthoringFrameMaterialCapture> m_authoring_capture_owner                          = {};
        std::atomic<Rendering::Scenes::AuthoringFrameMaterialCapture*>    m_authoring_capture                                = nullptr;
        uint64_t                                                          m_recorded_scene_generation                        = 0; // Render owner, until synchronous submit callback.
        uint32_t                                                          m_recorded_scene_draw_count                        = 0;
        // Main-thread only. Stamps UI payloads so the render thread can select
        // the latest completed overlay rather than consume a FIFO backlog.
        uint64_t                                                          m_next_frame_state_sequence                        = 1;
        uint32_t                                                          m_prepared_frame_count                             = 0;
        Rendering::Scenes::SceneDrawInstance*                             m_frame_instances[MaxFrameStateBufferCount]        = {};
        const Rendering::Scenes::RenderScene*                             m_frame_snapshot_sources[MaxFrameStateBufferCount] = {};
        uint32_t                                                          m_frame_instance_capacity                          = 0;
        bool                                                              m_snapshot_capacity_reported                       = false;
        // Render-thread only. A retained scene's backing storage cannot be reused by the producer.
        uint32_t                                                          m_retained_frame_slot                              = MaxFrameStateBufferCount;
        uint64_t                                                          m_last_read_frame_sequence                         = 0;
        Rendering::RenderResourceManager::SceneResourceLease              m_frame_resources[MaxFrameStateBufferCount]        = {};
    };
    ZDEFINE_PTR(AppRenderPipeline);

} // namespace ZEngine::Applications
