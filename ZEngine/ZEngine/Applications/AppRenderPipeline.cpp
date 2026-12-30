#include <GLFW/glfw3.h>
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/Applications/TemporalRenderState.h>
#include <ZEngine/Core/Containers/Array.h>
#include <ZEngine/Core/Maths/Matrix.h>
#include <ZEngine/Core/Maths/Vec.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/Profiling/Profiling.h>
#include <ZEngine/Rendering/RenderResourceManager.h>
#include <ZEngine/Rendering/Renderers/Graphics/GbufferPass.h>
#include <ZEngine/Rendering/Renderers/Graphics/ViewportExportPass.h>
#include <ZEngine/Rendering/Renderers/Pipelines/PSOCache.h>
#include <ZEngine/Rendering/Specifications/FormatSpecification.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/Windows/CoreWindow.h>
#include <ZEngine/Windows/GLFWRuntime.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <new>
#include <utility>

using namespace ZEngine::Core::Containers;
using namespace ZEngine::Core::Maths;

namespace
{
    struct TransparentCommand
    {
        ZEngine::Rendering::Scenes::FrustumCullingInput Input     = {};
        float                                           ViewDepth = 0.f;
    };
    // Gribb-Hartmann frustum extraction from a combined VP matrix (row-major, Vulkan NDC z∈[0,1]).
    // Each plane is stored as (nx, ny, nz, d) — normalized so distance = dot(n,p)+d.
    struct FrustumPlane
    {
        float x = 0.f, y = 0.f, z = 0.f, w = 0.f;
    };

    void ExtractFrustumPlanes(const Mat4f& vp, FrustumPlane out[6])
    {
        // Row vectors
        auto row       = [&](int r) -> FrustumPlane { return {vp(r, 0), vp(r, 1), vp(r, 2), vp(r, 3)}; };
        auto add       = [](FrustumPlane a, FrustumPlane b) -> FrustumPlane { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; };
        auto sub       = [](FrustumPlane a, FrustumPlane b) -> FrustumPlane { return {a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; };
        auto normalize = [](FrustumPlane p) -> FrustumPlane {
            float len = Vec3f(p.x, p.y, p.z).magnitude();
            if (len < 1e-6f)
            {
                return p;
            }
            return {p.x / len, p.y / len, p.z / len, p.w / len};
        };

        out[0] = normalize(add(row(3), row(0))); // left
        out[1] = normalize(sub(row(3), row(0))); // right
        out[2] = normalize(add(row(3), row(1))); // bottom
        out[3] = normalize(sub(row(3), row(1))); // top
        out[4] = normalize(row(2));              // near  (Vulkan z≥0)
        out[5] = normalize(sub(row(3), row(2))); // far
    }

} // anonymous namespace

namespace ZEngine::Applications
{
    void AppRenderPipeline::Initialize(Hardwares::VulkanDevicePtr device)
    {
        Device                         = device;
        m_frame_recovery_blocked       = false;
        m_last_recovery_error          = VK_SUCCESS;
        m_temporal_prepare_warning     = false;
        m_temporal_gpu_prepare_warning = false;
        m_temporal_state_failed.value.store(false, std::memory_order_release);
        m_temporal_status.value.store(TemporalStatus::Unknown, std::memory_order_release);
        m_temporal_retry_frames = 0;
        m_temporal_committed_frames.value.store(0, std::memory_order_relaxed);
        m_temporal_reused_history_frames.value.store(0, std::memory_order_relaxed);
        RenderWorkerThreadCount = Device->CommandBufferMgr->TotalThreadCount > 0u ? Device->CommandBufferMgr->TotalThreadCount - 1u : 0u;
        SceneRenderer           = ZPushStructCtor<Rendering::Renderers::GraphicRenderer>(Device->Arena);
        ZUIRenderPass           = ZPushStructCtor<Rendering::Renderers::ZUIPass>(Device->Arena);

        ZUIRenderPass->Initialize(Device);
        SceneRenderer->Initialize(Device);
        m_viewport_export = ZPushStructCtor<Rendering::Renderers::ViewportExportPass>(Device->Arena);
        m_viewport_export->AddToGraph(*SceneRenderer->RenderGraph);
        SceneRenderer->RenderGraph->AddCallbackPass("ZUI Draw Pass", ZUIRenderPass);

        m_next_frame_state_sequence = 1;
        ZENGINE_VALIDATE_ASSERT(OverlayMailbox.Reset(), "UI overlay mailbox has outstanding readers or writers")
        for (uint32_t slot = 0; slot < MaxFrameStateBufferCount; ++slot)
        {
            FrameStates[slot] = {};
            FrameStateSlots[slot].value.store(static_cast<uint32_t>(PayloadSlotState::Free), std::memory_order_relaxed);
            FrameStateSequences[slot].value.store(0, std::memory_order_relaxed);
        }
        // UIContext arena: created by Engine::Initialize via MemoryBudgetConfig::Editor().UIContext
        // (128 MB budgeted: UI arenas ~60 MB, immutable scene-instance slots ~15 MB).
        auto* ui_arena = &Engine::GetContext()->UIContextArena;
        InitializeFrameStorage(ui_arena);
        ZUICtx = ZPushStructCtor<ZEngine::UI::ZUIContext>(ui_arena);
        ZEngine::UI::ZUIContextInit(ZUICtx, ui_arena, ZMega(32), ZMega(1), 8192, 8192);
        for (uint32_t i = 0; i < MaxOverlayBufferCount; ++i)
        {
            ui_arena->CreateSubArena(ZMega(9), &ZUIPayloadArenas[i], "UIContext/OverlayPayload");
        }

        // The scene graph owns editor-viewport-sized images, while the UI pass
        // resolves the current swapchain image at record time.  A window/swapchain
        // recreation must therefore not resize the viewport targets: doing so
        // replaces their image views with the window extent and races panel-driven
        // resize requests.  Legacy swapchain framebuffers are recreated by
        // DeviceSwapchain itself.
        Device->SwapchainPtr->OnSwapchainResized    = nullptr;
        Device->SwapchainPtr->OnSwapchainResizedCtx = nullptr;
    }

    void AppRenderPipeline::Shutdown(bool recovered)
    {
        if (!recovered)
        {
            ZENGINE_CORE_ERROR("Retaining GPU resources after failed abandoned-frame recovery")
            // The render owner has joined. Do not invoke callbacks that may
            // retire GPU resources, but prevent them from referencing CPU state
            // after it is destroyed below.
            if (Device && Device->SwapchainPtr)
            {
                Device->SwapchainPtr->RenderWorkSubmittedCallbacks.clear();
            }
        }
        ZENGINE_VALIDATE_ASSERT(!recovered || m_prepared_frame_count == 0, "Prepared frames must retire before pipeline shutdown")
        ZENGINE_VALIDATE_ASSERT(OverlayMailbox.Reset(), "UI overlay mailbox has outstanding readers or writers")
        if (recovered && SceneRenderer)
        {
            SceneRenderer->Deinitialize();
            SceneRenderer = nullptr;
        }
        if (m_temporal_state)
        {
            m_temporal_state->Shutdown();
            m_temporal_state = nullptr;
        }
        if (ZUICtx)
        {
            if (Device && Device->CurrentWindow)
            {
                Windows::GLFWRuntime::ResetZUITextInput(Device->CurrentWindow->GetNativeWindow());
            }
            ZEngine::UI::ZUIContextDestroy(ZUICtx);
            ZUICtx = nullptr;
        }
        for (uint32_t i = 0; i < MaxOverlayBufferCount; ++i)
        {
            ZUIPayloadArenas[i].Shutdown();
        }
    }

    bool AppRenderPipeline::EnsureTemporalRenderState(uint32_t instance_count)
    {
        if (m_temporal_state && m_temporal_state->PendingTicket())
        {
            return false;
        }
        if (instance_count > Rendering::Scenes::SceneFrameData::MaxInstances)
        {
            m_temporal_status.value.store(TemporalStatus::InstanceLimit, std::memory_order_release);
            if (!m_temporal_state_failed.value.exchange(true, std::memory_order_acq_rel))
            {
                ZENGINE_CORE_WARN("[TAA] Scene exceeds the temporal instance limit ({})", Rendering::Scenes::SceneFrameData::MaxInstances)
            }
            return false;
        }
        if (!Device || !Device->Arena)
        {
            m_temporal_status.value.store(TemporalStatus::AllocationFailed, std::memory_order_release);
            return false;
        }
        constexpr uint32_t MinimumCapacity = 64;
        const uint32_t     capacity        = std::bit_ceil(std::max(instance_count, MinimumCapacity));
        if (m_temporal_state && m_temporal_state->IsInitialized() && m_temporal_state->Capacity() >= capacity)
        {
            m_temporal_state_failed.value.store(false, std::memory_order_release);
            m_temporal_status.value.store(TemporalStatus::Preparing, std::memory_order_release);
            return true;
        }
        if (m_temporal_retry_frames)
        {
            --m_temporal_retry_frames;
            m_temporal_state_failed.value.store(true, std::memory_order_release);
            m_temporal_status.value.store(TemporalStatus::AllocationFailed, std::memory_order_release);
            return false;
        }
        if (!m_temporal_state)
        {
            m_temporal_state = &m_temporal_storage;
        }
        if (m_temporal_state->IsInitialized() ? m_temporal_state->EnsureCapacity(capacity) : m_temporal_state->Initialize(*Device->Arena, Rendering::Scenes::SceneFrameData::MaxInstances, capacity))
        {
            m_temporal_state_failed.value.store(false, std::memory_order_release);
            m_temporal_status.value.store(TemporalStatus::Preparing, std::memory_order_release);
            return true;
        }
        if (!m_temporal_state_failed.value.exchange(true, std::memory_order_acq_rel))
        {
            ZENGINE_CORE_WARN("[TAA] Temporal history allocation failed; retrying later")
        }
        m_temporal_retry_frames = TemporalRetryFrames;
        m_temporal_status.value.store(TemporalStatus::AllocationFailed, std::memory_order_release);
        return false;
    }

    void AppRenderPipeline::OnTemporalFrameSubmitted(void* context, uint64_t ticket, Rendering::Primitives::Semaphore*, uint64_t)
    {
        auto& pipeline = *static_cast<AppRenderPipeline*>(context);
        if (!pipeline.m_temporal_state || pipeline.m_temporal_state->PendingTicket() != ticket)
        {
            // Reuse is accounting for the current ticket, not a history-validity
            // input. A stale callback must not clear another frame's accounting.
            return;
        }
        if (pipeline.m_temporal_state->Commit(ticket))
        {
            pipeline.m_temporal_committed_frames.value.fetch_add(1, std::memory_order_release);
            if (pipeline.m_temporal_pending_history_reuse)
            {
                pipeline.m_temporal_reused_history_frames.value.fetch_add(1, std::memory_order_release);
            }
        }
        else
        {
            pipeline.m_temporal_state->Invalidate();
        }
        pipeline.m_temporal_pending_history_reuse = false;
    }

    void AppRenderPipeline::OnTemporalFrameCancelled(void* context, uint64_t ticket)
    {
        auto& pipeline = *static_cast<AppRenderPipeline*>(context);
        if (pipeline.m_temporal_state && pipeline.m_temporal_state->PendingTicket() == ticket)
        {
            pipeline.m_temporal_state->Invalidate();
            pipeline.m_temporal_pending_history_reuse = false;
            pipeline.m_temporal_status.value.store(TemporalStatus::SubmissionCancelled, std::memory_order_release);
        }
    }

    bool AppRenderPipeline::RecoverAbandonedFrame()
    {
        if (!Device || !Device->SwapchainPtr)
        {
            return (!m_temporal_state || !m_temporal_state->PendingTicket()) && (!SceneRenderer || !SceneRenderer->TemporalSubmissionPending());
        }
        auto* const swapchain = Device->SwapchainPtr;
        if (!swapchain->HasAbandonedFrame() && swapchain->RenderWorkSubmittedCallbacks.empty() && (!m_temporal_state || !m_temporal_state->PendingTicket()) && (!SceneRenderer || !SceneRenderer->TemporalSubmissionPending()))
        {
            m_last_recovery_error = VK_SUCCESS;
            return true;
        }
        const auto report_failure = [&](VkResult error, bool idle) {
            if (m_last_recovery_error != error || m_last_recovery_error_was_idle != idle)
            {
                if (idle)
                {
                    ZENGINE_CORE_ERROR("[Render] Cannot recover abandoned frame: device idle failed ({})", static_cast<int32_t>(error))
                }
                else
                {
                    ZENGINE_CORE_ERROR("[Render] Cannot prepare abandoned frame recovery ({})", static_cast<int32_t>(error))
                }
                m_last_recovery_error          = error;
                m_last_recovery_error_was_idle = idle;
            }
        };
        // Graph batches may already be in flight even though Present never
        // submitted its final command buffer. Do not retire their resources
        // until the device is idle or device loss makes progress impossible.
        const VkResult prepared = swapchain->PrepareAbandonedFrameRecovery();
        // Async uploads can legitimately outlive one bounded wait. Keep all
        // frame resources intact and retry without reporting a device error.
        if (prepared == VK_TIMEOUT)
        {
            return false;
        }
        if (prepared != VK_SUCCESS && prepared != VK_ERROR_DEVICE_LOST)
        {
            report_failure(prepared, false);
            return false;
        }
        const VkResult idle = prepared == VK_ERROR_DEVICE_LOST || Device->IsDeviceLost.load(std::memory_order_acquire) ? VK_ERROR_DEVICE_LOST : swapchain->WaitForAbandonedWork();
        if (idle != VK_SUCCESS && idle != VK_ERROR_DEVICE_LOST)
        {
            report_failure(idle, true);
            return false;
        }
        if (idle == VK_ERROR_DEVICE_LOST)
        {
            Device->CheckDeviceLost(idle, "Abandoned frame recovery");
        }
        if (Device->CommandBufferMgr)
        {
            Device->CommandBufferMgr->ResetEnqueuedBufferIndex();
        }
        if (Device->RRM)
        {
            static_cast<Rendering::RenderResourceManager*>(Device->RRM)->FinishResourceFrame();
        }
        swapchain->CancelPendingRenderWorkCallbacks();
        swapchain->FrameAsyncOperations.clear();
        swapchain->FinishAbandonedFrameRecovery();
        m_last_recovery_error = VK_SUCCESS;
        if (m_temporal_state && m_temporal_state->PendingTicket())
        {
            m_temporal_state->Invalidate();
        }
        m_temporal_pending_history_reuse = false;
        if (SceneRenderer)
        {
            SceneRenderer->AbandonTemporalFrameAfterDeviceIdle();
        }
        ZENGINE_CORE_WARN("[Render] Recovered an abandoned frame; temporal history was discarded")
        return true;
    }

    bool AppRenderPipeline::ResizeRenderTarget(uint32_t w, uint32_t h)
    {
        if (w > 0 && h > 0 && SceneRenderer && SceneRenderer->RenderGraph)
        {
            return SceneRenderer->RenderGraph->Resize(w, h);
        }
        return false;
    }

    bool AppRenderPipeline::ApplyRenderTargetResize(const RenderFrameState& state, uint64_t& applied_sequence)
    {
        if (state.ResizeSequence == applied_sequence)
        {
            return true;
        }
        if (SceneRenderer && SceneRenderer->HasPreparedSceneTargets(state.SceneResources, state.RenderTargetW, state.RenderTargetH))
        {
            // Activation will install the already prepared images in RenderScene.
            // Resizing the outgoing pool here would allocate and wait needlessly.
            applied_sequence = state.ResizeSequence;
            return true;
        }
        auto*                                 rrm     = Device && Device->RRM ? static_cast<Rendering::RenderResourceManager*>(Device->RRM) : nullptr;
        Rendering::Scenes::PreparedSceneFrame initial = {};
        if (rrm && state.SceneResources && rrm->GetPreparedSceneFrame(state.SceneResources, &initial) && initial.View.Captured)
        {
            // A prepared transition cannot fall back to allocating replacement
            // targets while its exact bank is unavailable or has a stale extent.
            return false;
        }
        if (!ResizeRenderTarget(state.RenderTargetW, state.RenderTargetH))
        {
            return false;
        }
        applied_sequence = state.ResizeSequence;
        return true;
    }

    bool AppRenderPipeline::ResolvePreparedSceneView(RenderFrameState& state) const
    {
        auto*                                 rrm     = Device && Device->RRM ? static_cast<Rendering::RenderResourceManager*>(Device->RRM) : nullptr;
        Rendering::Scenes::PreparedSceneFrame initial = {};
        if (!rrm || !state.SceneResources || !rrm->GetPreparedSceneFrame(state.SceneResources, &initial) || !initial.View.Captured)
        {
            return false;
        }
        state.Camera         = initial.View.Camera;
        state.RenderTargetW  = initial.View.Width;
        state.RenderTargetH  = initial.View.Height;
        state.ResizeSequence = initial.View.ResizeSequence;
        state.ShowGrid       = initial.View.ShowGrid;
        return true;
    }

    bool AppRenderPipeline::BeginFrame(bool render_without_primary)
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Render.BeginFrame");
        if (!RecoverAbandonedFrame())
        {
            m_frame_recovery_blocked = true;
            return false;
        }
        m_frame_recovery_blocked = false;
        PumpReturnViewRefresh();
        Device->FlushShaderReloadRequests();
        if (Device->PipelineStateCache)
        {
            Device->PipelineStateCache->FlushAsyncPipelineJobs();
        }

        auto swapchain = Device->SwapchainPtr;

        if (render_without_primary)
        {
            swapchain->BeginFrameWithoutImage(CurrentFrameContextIndex);
        }
        else
        {
            swapchain->AcquireNextImage(CurrentFrameContextIndex);
        }
        if (!swapchain->IsFrameValid())
        {
            if (Device->IsDeviceLost.load(std::memory_order_acquire))
            {
                return false;
            }
            if (Device->RRM)
            {
                static_cast<Rendering::RenderResourceManager*>(Device->RRM)->PollFrameResources();
                static_cast<Rendering::RenderResourceManager*>(Device->RRM)->PollSceneResourcePreparations();
            }
            if (SceneRenderer)
            {
                SceneRenderer->PollSceneEnvironmentPreparations();
            }
            PumpReturnViewRefresh();
            return false;
        }

        if (Device->RRM)
        {
            static_cast<Rendering::RenderResourceManager*>(Device->RRM)->BeginFrame(swapchain->CurrentFrame->Index);
        }
        if (SceneRenderer)
        {
            SceneRenderer->PollSceneEnvironmentPreparations();
        }
        PumpReturnViewRefresh();
        swapchain->FrameAsyncOperations.clear();
        swapchain->TraceSubmission = false;
        swapchain->CollectAsyncGPUOperations();
        Managers::AssetManager::FlushTextureReleases();

        for (uint8_t thread_idx = 0; thread_idx < Device->CommandBufferMgr->TotalThreadCount; ++thread_idx)
        {
            Device->CommandBufferMgr->ResetPool(swapchain->CurrentFrame->Index, thread_idx);
            if (Device->RRM)
            {
                static_cast<Rendering::RenderResourceManager*>(Device->RRM)->RetireTextureSlots(swapchain->CurrentFrame->Index, thread_idx);
            }
        }

        if (Device->RRM)
        {
            static_cast<Rendering::RenderResourceManager*>(Device->RRM)->CompleteDeferrals(swapchain->CurrentFrame->Index);
        }

        CurrentCmdBuf = Device->CommandBufferMgr->GetCommandBuffer(Rendering::QueueType::GRAPHIC_QUEUE, swapchain->CurrentFrame->Index, RenderMainThreadIndex, 0, false);
        vkResetCommandBuffer(CurrentCmdBuf->GetHandle(), 0);
        CurrentCmdBuf->ResetState();
        CurrentCmdBuf->Begin();

        return swapchain->IsFrameValid();
    }

    bool AppRenderPipeline::BeginReturnViewRefresh(Rendering::RenderResourceManager::SceneResourcePreparationId id, const Rendering::Scenes::SceneInitialView& view)
    {
        if (!id || !view.Captured || !view.Width || !view.Height || m_return_view_refresh_state.load(std::memory_order_acquire) != ReturnViewRefreshState::Idle)
        {
            return false;
        }
        m_return_view_refresh_id   = id;
        m_return_view_refresh_view = view;
        m_return_view_refresh_state.store(ReturnViewRefreshState::Queued, std::memory_order_release);
        return true;
    }

    AppRenderPipeline::ReturnViewRefreshState AppRenderPipeline::PollReturnViewRefresh() const noexcept
    {
        return m_return_view_refresh_state.load(std::memory_order_acquire);
    }

    bool AppRenderPipeline::AcknowledgeReturnViewRefresh() noexcept
    {
        const auto state = m_return_view_refresh_state.load(std::memory_order_acquire);
        if (state != ReturnViewRefreshState::Ready && state != ReturnViewRefreshState::Failed)
        {
            return false;
        }
        m_return_view_refresh_state.store(ReturnViewRefreshState::Idle, std::memory_order_release);
        return true;
    }

    void AppRenderPipeline::DrainReturnViewRefreshAfterReadersJoined() noexcept
    {
        m_return_view_refresh_state.store(ReturnViewRefreshState::Idle, std::memory_order_release);
        m_return_view_refresh_id   = {};
        m_return_view_refresh_view = {};
    }

    void AppRenderPipeline::PumpReturnViewRefresh()
    {
        auto state = m_return_view_refresh_state.load(std::memory_order_acquire);
        if (state != ReturnViewRefreshState::Queued && state != ReturnViewRefreshState::Preparing)
        {
            return;
        }
        auto* resources = Device && Device->RRM ? static_cast<Rendering::RenderResourceManager*>(Device->RRM) : nullptr;
        if (!resources || !SceneRenderer)
        {
            m_return_view_refresh_state.store(ReturnViewRefreshState::Failed, std::memory_order_release);
            return;
        }
        if (state == ReturnViewRefreshState::Queued)
        {
            const auto result = SceneRenderer->BeginSharedSceneViewRefresh(m_return_view_refresh_id, m_return_view_refresh_view);
            if (result == Rendering::RenderResourceManager::SceneViewRefreshAdmission::Busy)
            {
                return;
            }
            if (result == Rendering::RenderResourceManager::SceneViewRefreshAdmission::Rejected)
            {
                m_return_view_refresh_state.store(ReturnViewRefreshState::Failed, std::memory_order_release);
                return;
            }
            state = ReturnViewRefreshState::Preparing;
            m_return_view_refresh_state.store(state, std::memory_order_release);
        }
        Rendering::RenderResourceManager::SceneResourcePreparationResult result = {};
        if (!resources->PollSceneResourcePreparation(m_return_view_refresh_id, &result) || result.State == Rendering::RenderResourceManager::SceneResourcePreparationState::Failed || result.State == Rendering::RenderResourceManager::SceneResourcePreparationState::Releasing)
        {
            SceneRenderer->PollSceneEnvironmentPreparations();
            m_return_view_refresh_state.store(ReturnViewRefreshState::Failed, std::memory_order_release);
            return;
        }
        if (result.State == Rendering::RenderResourceManager::SceneResourcePreparationState::ResourcesRetained && result.Environment == Rendering::RenderResourceManager::SceneEnvironmentPreparationState::Ready)
        {
            m_return_view_refresh_state.store(ReturnViewRefreshState::Ready, std::memory_order_release);
        }
    }

    void AppRenderPipeline::EndFrame()
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Render.EndFrame");
        if (m_frame_recovery_blocked)
        {
            return;
        }
        if (!Device->SwapchainPtr->IsFrameValid())
        {
            Device->SwapchainPtr->Present();
            return;
        }
        if (Device->RRM)
        {
            static_cast<Rendering::RenderResourceManager*>(Device->RRM)->EndFrame();
        }

        // A frame without UI geometry never enters dynamic rendering. The acquired
        // image must still be in PRESENT_SRC_KHR before the presentation bridge.
        if (!Device->SwapchainPtr->IsRenderingWithoutImage())
        {
            CurrentCmdBuf->TransitionSwapchainImageToPresent();
        }
        Device->CommandBufferMgr->EnqueueBuffer(CurrentCmdBuf);
        Device->CommandBufferMgr->EndEnqueuedBuffers();

        // Present before SubmitAsyncUploads: texture upload ops go into the deferred
        // queues and are waited on by the next frame's submit_1, not the current one.
        Device->SwapchainPtr->Present();
        if (Device->SwapchainPtr->HasAbandonedFrame())
        {
            return;
        }
        if (Device->RRM)
        {
            static_cast<Rendering::RenderResourceManager*>(Device->RRM)->SubmitAsyncUploads();
        }
    }

    void AppRenderPipeline::RenderScene(const RenderFrameState& state, const Rendering::Renderers::ZUIRenderPayload* overlay)
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Render.RecordScene");
        // A second scene record before Present would overwrite the first
        // graph's pending resources. Leave the first ticket with its owner.
        if (m_temporal_state && m_temporal_state->PendingTicket())
        {
            if (!m_pending_scene_warning)
            {
                ZENGINE_CORE_WARN("[Render] Scene recording skipped while the previous submission is pending")
                m_pending_scene_warning = true;
            }
            return;
        }
        m_pending_scene_warning = false;
        m_temporal_status.value.store(state.RendererSettings.AntiAliasingMode == Rendering::AntiAliasing::Taa ? TemporalStatus::Preparing : TemporalStatus::Disabled, std::memory_order_release);
        const auto&                                                      scene              = state.Scene;
        auto                                                             swpachain          = Device->SwapchainPtr;
        auto                                                             frame_index        = swpachain->CurrentFrame->Index;
        auto                                                             thread_index       = RenderMainThreadIndex;
        auto*                                                            rrm                = Device->RRM ? static_cast<Rendering::RenderResourceManager*>(Device->RRM) : nullptr;
        Rendering::RenderResourceManager::SceneResourcePreparationResult retained_resources = {};
        if (state.SceneResources && (!rrm || !rrm->PollSceneResourcePreparation(state.SceneResources, &retained_resources)))
        {
            if (state.RendererSettings.AntiAliasingMode == Rendering::AntiAliasing::Taa)
                m_temporal_status.value.store(TemporalStatus::SceneIncomplete, std::memory_order_release);
            return;
        }
        const bool                            cooked_resources  = state.SceneResources && retained_resources.Cooked;
        Rendering::Scenes::PreparedSceneFrame initial_frame     = {};
        const bool                            use_initial_frame = rrm && state.SceneResources && rrm->GetPreparedSceneFrame(state.SceneResources, &initial_frame);
        if (use_initial_frame && !rrm->GetFramePreparedSceneFrame(state.SceneResources, &initial_frame))
        {
            if (state.RendererSettings.AntiAliasingMode == Rendering::AntiAliasing::Taa)
                m_temporal_status.value.store(TemporalStatus::SceneIncomplete, std::memory_order_release);
            return; // Never replace a required initial dependency with a partial draw.
        }
        const bool use_initial_view   = use_initial_frame && initial_frame.View.Captured;
        const auto original_camera    = use_initial_view ? initial_frame.View.Camera : state.Camera;
        auto       camera             = original_camera;
        bool       temporal_requested = state.RendererSettings.AntiAliasingMode == Rendering::AntiAliasing::Taa && !use_initial_frame && EnsureTemporalRenderState(scene.InstanceCount);
        if (!temporal_requested)
        {
            SceneRenderer->DisableTemporalFrame();
            if (m_temporal_state)
            {
                m_temporal_state->Invalidate();
            }
        }
        constexpr uint64_t TemporalContentOffset = 14695981039346656037ULL;
        uint64_t           temporal_content      = TemporalContentOffset;
        if (temporal_requested)
        {
            AppendTemporalContent(temporal_content, &state.SkyRevision, sizeof(state.SkyRevision));
            AppendTemporalContent(temporal_content, &state.SceneViewMode, sizeof(state.SceneViewMode));
            AppendTemporalShadowDiscontinuities(temporal_content, state.RendererSettings.Shadows);
            // Preserve history for continuous light animation, but reject it
            // when a light is added, removed, switched on or switched off.
            AppendTemporalLightDiscontinuities(temporal_content, scene.Lights);
        }
        Rendering::TemporalViewFrame temporal_frame = {};
        TemporalFrameGuard           temporal_guard(m_temporal_state);
        SceneRenderer->SetViewMode(state.SceneViewMode);
        SceneRenderer->SetRendererSettings(state.RendererSettings);
        if (!SceneRenderer->PrepareCascadeShadows(frame_index, camera, use_initial_frame ? initial_frame.Lights : scene.Lights, state.RendererSettings.Shadows))
        {
            if (temporal_requested)
                m_temporal_status.value.store(TemporalStatus::GpuPreparationFailed, std::memory_order_release);
            return;
        }

        if (!SceneRenderer->ApplySkyConfig(state.Sky, state.CelestialLight, state.SkyRevision, state.SceneGeneration, state.SceneResources))
        {
            if (temporal_requested)
                m_temporal_status.value.store(TemporalStatus::SceneIncomplete, std::memory_order_release);
            return; // Never draw a newly published scene with another world's sky.
        }
        auto*      capture           = m_authoring_capture.load(std::memory_order_acquire);
        const bool capture_recording = capture && !use_initial_frame && capture->Start(state.AuthoringMaterialCapture, state.SceneGeneration);
        auto       grid              = use_initial_frame ? initial_frame.Grid : scene.Grid;
        grid.Enabled                 = grid.Enabled && (use_initial_view ? initial_frame.View.ShowGrid : state.ShowGrid);
        SceneRenderer->ApplyGridConfig(grid);
        Rendering::Renderers::GridLabelFrameData grid_labels = {};
        const auto                               view_width  = use_initial_view ? initial_frame.View.Width : state.RenderTargetW;
        const auto                               view_height = use_initial_view ? initial_frame.View.Height : state.RenderTargetH;
        (void) Rendering::Renderers::BuildGridLabelFrame(grid, camera, use_initial_view ? initial_frame.View.GridLabelFont : state.GridLabelFont, view_width, view_height, grid_labels);
        SceneRenderer->ApplyGridLabels(grid_labels);
        SceneRenderer->ApplyGizmo(state.Gizmo);
        SceneRenderer->ApplySelectionOutline(state.SelectionOutline.Enabled());

        auto* gpu                                  = SceneRenderer->RenderSceneData;
        gpu->ShadowIndirectValid                   = false;
        // Begin exactly once. A mailbox may retain the same request for several
        // render opportunities while it waits for a free consumer slot.
        const auto              object_pick        = state.ObjectPick;
        const auto              hover_pick         = state.HoverPick;
        const bool              record_object_pick = object_pick.Valid() && object_pick.Begin(object_pick.Context);
        const bool              record_hover_pick  = hover_pick.Valid() && hover_pick.Begin(hover_pick.Context);
        RenderFrameRequestGuard request_guard(object_pick, record_object_pick, hover_pick, record_hover_pick, capture_recording ? capture : nullptr, state.AuthoringMaterialCapture);
        bool                    prepared_frame_complete = true;

        {
            auto         scratch   = ZGetScratch(&Engine::GetContext()->UIContextArena);

            // Extract camera frustum once for this frame.
            Mat4f        vp        = camera.Projection * camera.View;
            FrustumPlane planes[6] = {};
            ExtractFrustumPlanes(vp, planes);

            Core::Containers::Array<Rendering::Meshes::SubMeshAllocation>   allocs;
            Core::Containers::Array<Rendering::Scenes::FrustumCullingInput> culling_inputs;
            Core::Containers::Array<TransparentCommand>                     transparent_inputs{};
            Core::Containers::Array<Core::Maths::Mat4f>                     transforms;
            Core::Containers::Array<Rendering::TemporalMotionInstance>      temporal_instances;
            Core::Containers::Array<uint32_t>                               selection_token_states;
            const uint32_t                                                  draw_capacity = use_initial_frame ? static_cast<uint32_t>(initial_frame.Draws.size()) : scene.InstanceCount * 4;
            allocs.init(scratch.Arena, draw_capacity);
            culling_inputs.init(scratch.Arena, draw_capacity);
            transparent_inputs.init(scratch.Arena, draw_capacity);
            transforms.init(scratch.Arena, use_initial_frame ? initial_frame.Transforms.size() : scene.InstanceCount);
            if (temporal_requested)
            {
                temporal_instances.m_allocator = scratch.Arena;
                if (!temporal_instances.try_reserve(scene.InstanceCount))
                {
                    m_temporal_status.value.store(TemporalStatus::AllocationFailed, std::memory_order_release);
                    temporal_requested = false;
                    SceneRenderer->DisableTemporalFrame();
                    m_temporal_state->Invalidate();
                }
            }
            if (state.SelectionOutline.Enabled())
            {
                const auto token_count = use_initial_frame ? static_cast<uint32_t>(initial_frame.Draws.size()) + 1 : Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS + 1;
                selection_token_states.init(scratch.Arena, token_count, token_count);
                ZEngine::Helpers::secure_memset(selection_token_states.data(), 0, selection_token_states.size() * sizeof(uint32_t), selection_token_states.size() * sizeof(uint32_t));
            }

            auto append_draw = [&](Rendering::Meshes::SubMeshAllocation alloc, const Vec4f& world_bounds, ECS::EntityID entity, bool transparent) {
                const uint32_t draw_index = static_cast<uint32_t>(allocs.size());
                const bool     selected   = state.SelectionOutline.Contains(entity);
                const bool     hovered    = !selected && entity == state.SelectionOutline.Hovered;
                const uint32_t feedback   = selected ? 2u : hovered ? 1u : 0u;
                if (!use_initial_frame)
                {
                    alloc.PickToken = entity.IsValid() && (record_object_pick || record_hover_pick || feedback) && draw_index < Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS ? draw_index + 1 : 0;
                }
                if (record_object_pick && alloc.PickToken)
                {
                    object_pick.RecordToken(object_pick.Context, alloc.PickToken, entity);
                }
                if (record_hover_pick && alloc.PickToken)
                {
                    hover_pick.RecordToken(hover_pick.Context, alloc.PickToken, entity);
                }
                if (feedback && alloc.PickToken)
                {
                    selection_token_states[alloc.PickToken] = feedback;
                }
                allocs.push(alloc);
                if (use_initial_frame && initial_frame.PresentationPrepared)
                {
                    return; // Captured-view ordering is already in the private GPU inputs.
                }
                const Rendering::Scenes::FrustumCullingInput input = {
                    .WorldBounds = world_bounds, .Command = {.vertexCount = alloc.IndexCount, .instanceCount = 1, .firstVertex = 0, .firstInstance = draw_index}
                };
                if (transparent)
                {
                    const auto view_center = camera.View * Vec4f(world_bounds.x, world_bounds.y, world_bounds.z, 1.f);
                    transparent_inputs.push({.Input = input, .ViewDepth = -view_center.z});
                }
                else
                {
                    culling_inputs.push(input);
                }
            };

            for (uint32_t inst_i = 0; !use_initial_frame && inst_i < scene.InstanceCount; ++inst_i)
            {
                const auto&                                            inst          = scene.Instances[inst_i];

                Rendering::RenderResourceManager::MeshGeometrySnapshot geometry      = {};
                const bool                                             prepared_mesh = rrm && state.SceneResources && rrm->GetPreparedSceneGeometry(state.SceneResources, inst.MeshUUID, &geometry);
                if (prepared_mesh)
                {
                    if (!rrm->GetFramePreparedSceneGeometry(state.SceneResources, inst.MeshUUID, &geometry))
                    {
                        prepared_frame_complete = false;
                        continue;
                    }
                }
                else
                {
                    if (cooked_resources)
                    {
                        prepared_frame_complete = false;
                        continue;
                    }
                    // Ordinary frames, including assets added by authoring after
                    // activation, keep the existing streaming path. Initial
                    // prepared meshes never resolve their newer public handles.
                    const auto handle = rrm ? rrm->FindMeshBuffer(inst.MeshUUID) : Rendering::BufferHandle{};
                    if (!handle.IsValid())
                    {
                        prepared_frame_complete = false;
                        continue;
                    }
                    if (!rrm->IsMeshResident(handle))
                    {
                        rrm->RequestMeshLoad(handle, inst.MeshUUID);
                        prepared_frame_complete = false;
                        continue;
                    }
                    if (!rrm->GetFrameMeshGeometry(handle, &geometry))
                    {
                        prepared_frame_complete = false;
                        continue;
                    }
                }
                if (!geometry.DrawMetadata)
                {
                    prepared_frame_complete = false;
                    continue;
                }
                const uint32_t vtx_base     = geometry.VertexOffset();
                const uint32_t idx_base     = geometry.IndexOffset();

                // Layout and bounds belong to the pinned upload version, never
                // the latest CPU mesh under this UUID. Material admission below
                // copies and retains its exact shader values and texture versions.
                const auto*    mesh         = geometry.DrawMetadata;

                // Build a world-space sphere for the GPU culling pass. A mesh with
                // no authored bound is deliberately retained as always visible.
                const auto     world_bounds = Rendering::Scenes::MakeDrawWorldBounds(inst.Transform, mesh->BoundsCenter, mesh->BoundsRadius);

                transforms.push(inst.Transform);
                if (temporal_requested)
                {
                    temporal_instances.push({.Transform = inst.Transform, .Mesh = inst.MeshUUID, .GeometryVersion = geometry.Version, .Entity = inst.Entity});
                }
                uint32_t transform_idx = static_cast<uint32_t>(transforms.size() - 1);

                for (uint32_t sub_i = 0; sub_i < static_cast<uint32_t>(mesh->SubMeshes.size()); ++sub_i)
                {
                    const auto&                                               sub      = mesh->SubMeshes[sub_i];
                    uint32_t                                                  mat_idx  = 0;
                    Rendering::RenderResourceManager::MaterialVersionSnapshot material = {};
                    // Preserve the legacy missing-material fallback explicitly;
                    // a known material with an unretainable map is never replaced.
                    const bool                                                admitted = prepared_mesh ? rrm->GetFramePreparedSceneMaterial(state.SceneResources, sub.MaterialUUID, &mat_idx, &material) : rrm->GetFrameMaterialVersion(sub.MaterialUUID, &mat_idx, &material, true);
                    if (!admitted)
                    {
                        prepared_frame_complete = false;
                        continue;
                    }
                    if (temporal_requested)
                    {
                        // Texture and shading changes are discrete; scalar
                        // material edits continue to blend through history.
                        AppendTemporalMaterialDiscontinuities(temporal_content, material.Material);
                    }
                    if (capture_recording)
                    {
                        capture->Observe(sub.MaterialUUID, mat_idx);
                    }
                    Rendering::Meshes::SubMeshAllocation alloc = {};
                    alloc.VertexOffset                         = vtx_base + sub.VertexOffset;
                    alloc.VertexCount                          = sub.VertexCount;
                    alloc.IndexOffset                          = idx_base + sub.IndexOffset;
                    alloc.IndexCount                           = sub.IndexCount;
                    alloc.InstanceCount                        = 1;
                    alloc.TransformId                          = transform_idx;
                    alloc.MaterialId                           = mat_idx;
                    append_draw(alloc, world_bounds, inst.Entity, material.Material.AlphaMode == Rendering::Materials::AlphaMode::Blend);
                }
            }
            if (use_initial_frame)
            {
                for (const auto& draw : initial_frame.Draws)
                {
                    append_draw(draw.Allocation, draw.WorldBounds, draw.Entity, draw.Transparent);
                }
            }

            const bool prepared_presentation     = use_initial_frame && initial_frame.PresentationPrepared;
            gpu->OpaqueIndirectCommandCount      = prepared_presentation ? initial_frame.OpaqueDrawCount : static_cast<uint32_t>(culling_inputs.size());
            gpu->TransparentIndirectCommandCount = prepared_presentation ? static_cast<uint32_t>(initial_frame.Draws.size()) - initial_frame.OpaqueDrawCount : static_cast<uint32_t>(transparent_inputs.size());
            const auto& shadow_data              = SceneRenderer->ShadowData();
            if (!prepared_presentation && shadow_data.Count && gpu->OpaqueIndirectCommandCount <= Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS && gpu->ShadowIndirectBuffers[frame_index].Handle)
            {
                Core::Containers::Array<VkDrawIndirectCommand> shadow_commands;
                shadow_commands.m_allocator = scratch.Arena;
                bool uploaded               = shadow_commands.try_reserve(gpu->OpaqueIndirectCommandCount);
                for (uint32_t cascade = 0; cascade < shadow_data.Count && uploaded; ++cascade)
                {
                    shadow_commands.clear();
                    const auto frustum = Rendering::Shadows::BuildCascadeFrustum(shadow_data.LightViewProjection[cascade]);
                    for (const auto& input : culling_inputs)
                    {
                        if (Rendering::Shadows::IntersectsCascade(frustum, input.WorldBounds))
                        {
                            shadow_commands.push(input.Command);
                        }
                    }
                    gpu->ShadowIndirectCounts[cascade] = static_cast<uint32_t>(shadow_commands.size());
                    if (!shadow_commands.empty())
                    {
                        VkResult     status = VK_SUCCESS;
                        const size_t offset = size_t(cascade) * Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS * sizeof(VkDrawIndirectCommand);
                        uploaded            = Device->GpuMem.WriteHostBuffer(gpu->ShadowIndirectBuffers[frame_index], shadow_commands.data(), shadow_commands.size() * sizeof(VkDrawIndirectCommand), offset, &status);
                        if (!uploaded)
                            Device->CheckDeviceLost(status, "Cascade shadow indirect upload");
                    }
                }
                gpu->ShadowIndirectValid = uploaded;
            }
            if (transparent_inputs.size() > 1)
            {
                std::sort(transparent_inputs.data(), transparent_inputs.data() + transparent_inputs.size(), [](const TransparentCommand& a, const TransparentCommand& b) { return Rendering::Materials::TransparentDepthBefore(a.ViewDepth, a.Input.Command.firstInstance, b.ViewDepth, b.Input.Command.firstInstance); });
            }
            for (const auto& transparent : transparent_inputs)
            {
                culling_inputs.push(transparent.Input);
            }
            gpu->IndirectCommandCount = gpu->OpaqueIndirectCommandCount + gpu->TransparentIndirectCommandCount;
            ZENGINE_VALIDATE_ASSERT(gpu->IndirectCommandCount <= Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS, "Too many draw commands — increase SceneData::MAX_DRAW_COMMANDS")

            if (rrm && !initial_frame.TransformBuffer && gpu->TransformBuffers[frame_index].Handle && transforms.size() > 0)
            {
                rrm->UpdateBuffer(gpu->TransformBuffers[frame_index], transforms.data(), transforms.size() * sizeof(Core::Maths::Mat4f));
            }
            if (rrm && !initial_frame.DrawBuffer && gpu->RenderDataBuffers[frame_index].Handle && allocs.size() > 0)
            {
                rrm->UpdateBuffer(gpu->RenderDataBuffers[frame_index], allocs.data(), allocs.size() * sizeof(Rendering::Meshes::SubMeshAllocation));
            }
            if (rrm && culling_inputs.size() > 0 && frame_index < initial_frame.CullingInputBuffers.size())
            {
                VkResult status = VK_SUCCESS;
                if (!Device->GpuMem.WriteHostBuffer(initial_frame.CullingInputBuffers[frame_index], culling_inputs.data(), culling_inputs.size() * sizeof(Rendering::Scenes::FrustumCullingInput), 0, &status))
                {
                    Device->CheckDeviceLost(status, "Prepared scene camera-dependent culling input");
                    ZReleaseScratch(scratch);
                    return;
                }
            }
            else if (rrm && gpu->CullingInputBuffers[frame_index].Handle && culling_inputs.size() > 0)
            {
                rrm->UpdateBuffer(gpu->CullingInputBuffers[frame_index], culling_inputs.data(), culling_inputs.size() * sizeof(Rendering::Scenes::FrustumCullingInput));
            }
            if (rrm && state.SelectionOutline.Enabled() && frame_index < initial_frame.SelectionTokenBuffers.size())
            {
                VkResult status = VK_SUCCESS;
                if (!Device->GpuMem.WriteHostBuffer(initial_frame.SelectionTokenBuffers[frame_index], selection_token_states.data(), selection_token_states.size() * sizeof(uint32_t), 0, &status))
                {
                    Device->CheckDeviceLost(status, "Prepared scene selection feedback");
                    ZReleaseScratch(scratch);
                    return;
                }
            }
            else if (rrm && state.SelectionOutline.Enabled() && gpu->SelectionTokenStateBuffers[frame_index].Handle)
            {
                rrm->UpdateBuffer(gpu->SelectionTokenStateBuffers[frame_index], selection_token_states.data(), selection_token_states.size() * sizeof(uint32_t));
            }

            if (temporal_requested && prepared_frame_complete)
            {
                if (m_temporal_state->Prepare(state.SceneGeneration, temporal_content, view_width, view_height, original_camera, {temporal_instances.data(), temporal_instances.size()}, &temporal_frame, state.RendererSettings.Taa))
                {
                    m_temporal_prepare_warning = false;
                    temporal_guard.Arm(temporal_frame.Temporal.Ticket);
                    camera.Projection = temporal_frame.Projection;
                    vp                = camera.Projection * camera.View;
                    ExtractFrustumPlanes(vp, planes);
                }
                else
                {
                    m_temporal_status.value.store(TemporalStatus::FramePreparationFailed, std::memory_order_release);
                    if (!m_temporal_prepare_warning)
                    {
                        ZENGINE_CORE_WARN("[TAA] Temporal frame preparation failed; check for invalid camera or transform data")
                        m_temporal_prepare_warning = true;
                    }
                    temporal_requested = false;
                    SceneRenderer->DisableTemporalFrame();
                    m_temporal_state->Invalidate();
                }
            }
            else if (temporal_requested)
            {
                m_temporal_status.value.store(TemporalStatus::SceneIncomplete, std::memory_order_release);
                temporal_requested = false;
                SceneRenderer->DisableTemporalFrame();
                m_temporal_state->Invalidate();
            }
            for (uint32_t i = 0; i < 6; ++i)
            {
                gpu->CullingPushConstants.FrustumPlanes[i] = Vec4f(planes[i].x, planes[i].y, planes[i].z, planes[i].w);
            }
            gpu->CullingPushConstants.DrawCount = gpu->IndirectCommandCount;

            ZReleaseScratch(scratch);
        }

        if (Device->RRM)
        {
            auto* rrm      = reinterpret_cast<Rendering::RenderResourceManager*>(Device->RRM);
            auto* gpu_data = SceneRenderer->RenderSceneData;
            // Mark global buffers ready so draw guard allows rendering.
            if (!gpu_data->RMMVertexHandle.IsValid() && rrm->GlobalBuffersReady())
            {
                gpu_data->RMMVertexHandle = {0, 1}; // sentinel — just needs IsValid() == true
            }
        }

        if (Device->RRM)
        {
            auto* rrm     = reinterpret_cast<Rendering::RenderResourceManager*>(Device->RRM);
            auto* gpu_buf = SceneRenderer->RenderSceneData;
            if (!initial_frame.LightBuffer && gpu_buf->LightBuffers[frame_index].Handle)
            {
                const auto& lights = use_initial_frame ? initial_frame.Lights : scene.Lights;
                rrm->UpdateBuffer(gpu_buf->LightBuffers[frame_index], &lights, sizeof(Rendering::Scenes::LightArrayUBO));
            }
        }

        ZUIRenderPass->SetPayload(overlay);
        if (record_object_pick)
        {
            SceneRenderer->RequestObjectIdPick({.X = object_pick.X, .Y = object_pick.Y, .Callback = object_pick.Complete, .Cancelled = object_pick.Cancelled, .Context = object_pick.Context});
            // The request has been declared before DrawScene rebuilds the graph.
            // The completion callback owns the final Submitted -> Completed edge.
            object_pick.Submitted(object_pick.Context);
            request_guard.ObjectSubmitted();
        }
        if (record_hover_pick)
        {
            SceneRenderer->RequestObjectIdPick({.X = hover_pick.X, .Y = hover_pick.Y, .Callback = hover_pick.Complete, .Cancelled = hover_pick.Cancelled, .Context = hover_pick.Context});
            hover_pick.Submitted(hover_pick.Context);
            request_guard.HoverSubmitted();
        }
        const Rendering::TemporalJitter jitter_delta = {temporal_frame.Temporal.Jitter.X - temporal_frame.Temporal.PreviousJitter.X, temporal_frame.Temporal.Jitter.Y - temporal_frame.Temporal.PreviousJitter.Y};
        if (temporal_requested && !SceneRenderer->PrepareTemporalFrame(frame_index, view_width, view_height, m_temporal_state->PreviousTransforms(), m_temporal_state->PreviousValidity(), temporal_frame.PreviousViewProjection, temporal_frame.Temporal.HistoryValid, jitter_delta, temporal_frame.Temporal.Jitter, original_camera.Projection))
        {
            m_temporal_status.value.store(Rendering::Renderers::GraphicRenderer::SupportsTemporalProjection(original_camera.Projection) ? TemporalStatus::GpuPreparationFailed : TemporalStatus::ProjectionUnsupported, std::memory_order_release);
            if (!m_temporal_gpu_prepare_warning)
            {
                ZENGINE_CORE_WARN("[TAA] Temporal GPU frame preparation failed; rendering without temporal resolve")
                m_temporal_gpu_prepare_warning = true;
            }
            (void) m_temporal_state->Cancel(temporal_frame.Temporal.Ticket);
            temporal_guard.Release();
            m_temporal_state->Invalidate();
            temporal_requested                           = false;
            camera                                       = original_camera;
            constexpr uint32_t FrustumPlaneCount         = 6;
            FrustumPlane       planes[FrustumPlaneCount] = {};
            ExtractFrustumPlanes(camera.Projection * camera.View, planes);
            for (uint32_t index = 0; index < FrustumPlaneCount; ++index)
            {
                gpu->CullingPushConstants.FrustumPlanes[index] = Vec4f(planes[index].x, planes[index].y, planes[index].z, planes[index].w);
            }
        }
        else if (temporal_requested)
        {
            m_temporal_gpu_prepare_warning = false;
        }
        SceneRenderer->BeginSkyFrame(camera);
        if (prepared_frame_complete && state.SceneCapture.Context && state.SceneCapture.Begin && state.SceneCapture.Complete && state.SceneCapture.Cancelled && state.SceneCapture.Begin(state.SceneCapture.Context, state.RenderTargetW, state.RenderTargetH, state.SceneGeneration))
        {
            SceneRenderer->RequestSceneColorCapture(state.SceneCapture.Complete, state.SceneCapture.Cancelled, state.SceneCapture.Context);
        }
        auto* const recorded = SceneRenderer->DrawScene(frame_index, thread_index, CurrentCmdBuf, camera, original_camera, use_initial_frame ? &initial_frame : nullptr);
        if (temporal_requested)
        {
            if (recorded && SceneRenderer->TemporalFrameRecorded())
            {
                m_temporal_status.value.store(TemporalStatus::Active, std::memory_order_release);
                m_temporal_pending_history_reuse = SceneRenderer->TemporalFrameReusesHistory();
                Device->SwapchainPtr->EnqueueRenderWorkSubmittedTicketCallback(&AppRenderPipeline::OnTemporalFrameSubmitted, this, temporal_frame.Temporal.Ticket, &AppRenderPipeline::OnTemporalFrameCancelled);
                temporal_guard.Release();
            }
            else
            {
                m_temporal_status.value.store(TemporalStatus::ResolveNotRecorded, std::memory_order_release);
                m_temporal_state->Invalidate();
                temporal_guard.Release();
            }
        }
        if (m_viewport_export)
        {
            m_viewport_export->FinishRecording(*Device, recorded != nullptr);
        }
        if (recorded)
        {
            CurrentCmdBuf = recorded;
        }
        if (capture_recording)
        {
            const bool awaiting_submission = capture->EndRecording(prepared_frame_complete && recorded);
            request_guard.CaptureFinished();
            if (awaiting_submission)
            {
                Device->SwapchainPtr->EnqueueRenderWorkSubmittedCallback(&AppRenderPipeline::OnAuthoringCaptureSubmitted, capture, &AppRenderPipeline::OnAuthoringCaptureCancelled);
            }
        }
        // A rejected graph leaves the acquired primary buffer open for the
        // presentation bridge, but is not a recorded first scene frame.
        if (state.SceneResources && prepared_frame_complete && recorded && Device->RRM)
        {
            static_cast<Rendering::RenderResourceManager*>(Device->RRM)->NotifyPreparedSceneFrameRecorded(state.SceneResources);
        }
        if (prepared_frame_complete && recorded && state.SceneGeneration)
        {
            m_recorded_scene_generation = state.SceneGeneration;
            m_recorded_scene_draw_count = SceneRenderer->RenderSceneData->IndirectCommandCount;
            Device->SwapchainPtr->EnqueueRenderWorkSubmittedCallback(&AppRenderPipeline::OnSceneFrameSubmitted, this);
        }
        ZUIRenderPass->SetPayload(nullptr);
    }

    void AppRenderPipeline::SetAuxiliaryViewportEnabled(bool enabled)
    {
        if (m_viewport_export)
        {
            m_viewport_export->SetEnabled(enabled);
        }
    }

    Rendering::Textures::TextureHandle AppRenderPipeline::GetAuxiliaryViewportTexture() const
    {
        return m_viewport_export ? m_viewport_export->GetPublishedTexture() : Rendering::Textures::TextureHandle{};
    }

    void AppRenderPipeline::OnSceneFrameSubmitted(void* context, Rendering::Primitives::Semaphore* timeline, uint64_t timeline_value)
    {
        auto&      owner             = *static_cast<AppRenderPipeline*>(context);
        const auto now               = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const bool expected_timeline = owner.Device && owner.Device->SwapchainPtr && owner.Device->SwapchainPtr->RenderTimeline == timeline;
        owner.m_scene_submissions.Record(owner.m_recorded_scene_generation, static_cast<uint64_t>(now), owner.m_recorded_scene_draw_count, expected_timeline ? timeline_value : 0);
    }

    void AppRenderPipeline::OnAuthoringCaptureSubmitted(void* context, Rendering::Primitives::Semaphore*, uint64_t)
    {
        static_cast<Rendering::Scenes::AuthoringFrameMaterialCapture*>(context)->SubmissionAccepted();
    }

    void AppRenderPipeline::OnAuthoringCaptureCancelled(void* context)
    {
        static_cast<Rendering::Scenes::AuthoringFrameMaterialCapture*>(context)->SubmissionCancelled();
    }

    void AppRenderPipeline::BeginOverlayFrame(float dt)
    {
        if (ZUICtx)
        {
            const uint32_t previous_screen_w = ZUICtx->ScreenW;
            const uint32_t previous_screen_h = ZUICtx->ScreenH;
            const float    previous_scale    = ZUICtx->UIScale;
            // ZUI uses DPI-independent coordinates.  The render pass projects them into
            // the physical swapchain, while input is converted to the same UI space.
            if (Device->CurrentWindow)
            {
                auto* native        = Device->CurrentWindow->GetNativeWindow();
                float content_scale = 1.f;
                if (native)
                {
                    float xs = 1.f, ys = 1.f;
                    glfwGetWindowContentScale(native, &xs, &ys);
                    content_scale = (xs > ys ? xs : ys);
                    if (content_scale < 0.5f)
                    {
                        content_scale = 1.f;
                    }
                }

                // GLFW's content scale is the UI-metric scale.  On Wayland and macOS it
                // normally matches framebuffer/window, while X11 can report a scaled
                // desktop with a 1:1 framebuffer.  Build one DPI-independent ZUI space
                // from the larger factor so text and controls remain readable on all
                // three platforms.
                int win_w = (int) Device->CurrentWindow->GetWidth();
                int win_h = (int) Device->CurrentWindow->GetHeight();
                int fb_w  = win_w;
                int fb_h  = win_h;
                if (native)
                {
                    glfwGetWindowSize(native, &win_w, &win_h);
                    glfwGetFramebufferSize(native, &fb_w, &fb_h);
                }

                win_w = win_w > 0 ? win_w : 1;
                win_h = win_h > 0 ? win_h : 1;
                fb_w  = fb_w > 0 ? fb_w : win_w;
                fb_h  = fb_h > 0 ? fb_h : win_h;

                ZEngine::UI::ZUIUpdateWindowMetrics(ZUICtx, win_w, win_h, fb_w, fb_h, content_scale);
                if (!ZUICtx->UIScaleLogged || previous_screen_w != ZUICtx->ScreenW || previous_screen_h != ZUICtx->ScreenH || previous_scale != ZUICtx->UIScale)
                {
                    ZENGINE_CORE_INFO("[ZUI] UIScale={:.2f} Screen={}x{} Window={}x{} Framebuffer={}x{} ContentScale={:.2f} InputScale={:.2f}x{:.2f}", ZUICtx->UIScale, ZUICtx->ScreenW, ZUICtx->ScreenH, win_w, win_h, fb_w, fb_h, content_scale, ZUICtx->InputScale[0], ZUICtx->InputScale[1]);
                    ZUICtx->UIScaleLogged = true;
                }
            }
            else
            {
                ZUICtx->ScreenW       = Device->SwapchainPtr->SwapchainImageWidth;
                ZUICtx->ScreenH       = Device->SwapchainPtr->SwapchainImageHeight;
                ZUICtx->UIScale       = 1.f;
                ZUICtx->InputScale[0] = 1.f;
                ZUICtx->InputScale[1] = 1.f;
            }
            ZEngine::UI::ZUIBeginFrame(ZUICtx, dt);
        }
    }

    void AppRenderPipeline::FillOverlayPayload(OverlayPayload& payload, uint32_t payload_slot)
    {
        ZENGINE_VALIDATE_ASSERT(payload_slot < MaxOverlayBufferCount, "AppRenderPipeline::FillOverlayPayload: invalid payload slot")

        payload.ZUIOverlay        = {};
        payload.FramebufferWidth  = Device && Device->CurrentWindow ? Device->CurrentWindow->GetWidth() : 0;
        payload.FramebufferHeight = Device && Device->CurrentWindow ? Device->CurrentWindow->GetHeight() : 0;
        if (ZUIRenderPass && ZUICtx && ZUICtx->Root)
        {
            ZUIPayloadArenas[payload_slot].Clear();
            ZUIRenderPass->PreparePayload(ZUICtx, &payload.ZUIOverlay, &ZUIPayloadArenas[payload_slot]);
        }
    }

    void AppRenderPipeline::InitializeFrameStorage(Core::Memory::ArenaAllocator* arena, uint32_t max_instances)
    {
        ZENGINE_VALIDATE_ASSERT(arena && m_frame_instance_capacity == 0 && max_instances > 0 && max_instances <= Rendering::Scenes::SceneFrameData::MaxInstances, "Invalid frame snapshot storage initialization")
        for (auto& instances : m_frame_instances)
        {
            instances = static_cast<Rendering::Scenes::SceneDrawInstance*>(arena->AllocateNoZero(sizeof(Rendering::Scenes::SceneDrawInstance) * max_instances, alignof(Rendering::Scenes::SceneDrawInstance)));
            ZENGINE_VALIDATE_ASSERT(instances, "Unable to allocate bounded frame snapshot storage")
        }
        m_frame_instance_capacity = max_instances;
    }

    bool AppRenderPipeline::PublishFrameState(const RenderFrameState& state, const Rendering::Scenes::RenderScene* source_scene)
    {
        PreparedFrameState prepared = {};
        if (!PrepareFrameState(state, source_scene, &prepared))
        {
            return false;
        }
        prepared.Publish();
        return true;
    }

    AppRenderPipeline::PreparedFrameState::~PreparedFrameState()
    {
        Reset();
    }

    AppRenderPipeline::PreparedFrameState::PreparedFrameState(PreparedFrameState&& other) noexcept : m_owner(std::exchange(other.m_owner, nullptr)), m_slot(other.m_slot) {}

    AppRenderPipeline::PreparedFrameState& AppRenderPipeline::PreparedFrameState::operator=(PreparedFrameState&& other) noexcept
    {
        if (this != &other)
        {
            Reset();
            m_owner = std::exchange(other.m_owner, nullptr);
            m_slot  = other.m_slot;
        }
        return *this;
    }

    void AppRenderPipeline::PreparedFrameState::Reset() noexcept
    {
        if (m_owner)
        {
            --m_owner->m_prepared_frame_count;
            m_owner->m_frame_snapshot_sources[m_slot] = nullptr;
            m_owner->m_frame_resources[m_slot].Reset();
            m_owner->FrameStateSlots[m_slot].value.store(static_cast<uint32_t>(PayloadSlotState::Free), std::memory_order_release);
            m_owner = nullptr;
        }
    }

    void AppRenderPipeline::PreparedFrameState::Publish() noexcept
    {
        ZENGINE_VALIDATE_ASSERT(m_owner, "Cannot publish an empty prepared frame")
        auto* owner = std::exchange(m_owner, nullptr);
        --owner->m_prepared_frame_count;
        owner->m_frame_snapshot_sources[m_slot] = nullptr;
        owner->FrameStateSequences[m_slot].value.store(owner->m_next_frame_state_sequence++, std::memory_order_relaxed);
        owner->FrameStateSlots[m_slot].value.store(static_cast<uint32_t>(PayloadSlotState::Ready), std::memory_order_release);
    }

    bool AppRenderPipeline::PreparedFrameState::Rewrite(const RenderFrameState& state, const Rendering::Scenes::RenderScene* source_scene)
    {
        if (!m_owner || m_slot >= MaxFrameStateBufferCount || m_owner->FrameStateSlots[m_slot].value.load(std::memory_order_acquire) != static_cast<uint32_t>(PayloadSlotState::Writing))
        {
            return false;
        }
        Rendering::RenderResourceManager::SceneResourceLease resources = {};
        if (!m_owner->ValidateFrameState(state, source_scene, &resources))
        {
            return false;
        }
        m_owner->WriteFrameState(m_slot, state, source_scene, std::move(resources));
        return true;
    }

    bool AppRenderPipeline::PreparedFrameState::Matches(const AppRenderPipeline& pipeline, const Rendering::Scenes::RenderScene* source, uint64_t generation, Rendering::RenderResourceManager::SceneResourcePreparationId resources) const noexcept
    {
        return m_owner == &pipeline && m_slot < MaxFrameStateBufferCount && pipeline.FrameStateSlots[m_slot].value.load(std::memory_order_acquire) == static_cast<uint32_t>(PayloadSlotState::Writing) && source && pipeline.m_frame_snapshot_sources[m_slot] == source && pipeline.FrameStates[m_slot].Scene.HasScene && pipeline.FrameStates[m_slot].SceneGeneration == generation && pipeline.FrameStates[m_slot].SceneResources == resources;
    }

    bool AppRenderPipeline::ValidateFrameState(const RenderFrameState& state, const Rendering::Scenes::RenderScene* source_scene, Rendering::RenderResourceManager::SceneResourceLease* output)
    {
        if (!output || *output || !state.Gizmo.ValidCounts() || !state.Gizmo.ValidMeshLineGroups())
        {
            return false;
        }
        const auto instance_count = source_scene ? source_scene->Instances.size() : 0;
        if (source_scene && (!m_frame_instance_capacity || instance_count > m_frame_instance_capacity))
        {
            if (!m_snapshot_capacity_reported)
            {
                ZENGINE_CORE_WARN("Render snapshot requires {} instances; capacity is {}. Scene publication rejected without truncation.", instance_count, m_frame_instance_capacity)
            }
            m_snapshot_capacity_reported = true;
            return false;
        }
        m_snapshot_capacity_reported = false;
        if (state.SceneResources)
        {
            auto* rrm = Device ? static_cast<Rendering::RenderResourceManager*>(Device->RRM) : nullptr;
            if (!rrm)
            {
                return false;
            }
            auto resources = rrm->AcquireSceneResourceLease(state.SceneResources, state.SceneGeneration);
            if (!resources)
            {
                return false;
            }
            *output = std::move(resources);
        }
        return true;
    }

    void AppRenderPipeline::WriteFrameState(uint32_t slot, const RenderFrameState& state, const Rendering::Scenes::RenderScene* source_scene, Rendering::RenderResourceManager::SceneResourceLease&& resources)
    {
        auto& destination              = FrameStates[slot];
        m_frame_resources[slot]        = std::move(resources);
        m_frame_snapshot_sources[slot] = source_scene;
        destination                    = state;
        destination.Scene              = {};
        if (source_scene)
        {
            auto*          instances = m_frame_instances[slot];
            const uint32_t count     = static_cast<uint32_t>(source_scene->Instances.size());
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto& source = source_scene->Instances[i];
                std::construct_at(instances + i, Rendering::Scenes::SceneDrawInstance{source.Transform, source.MeshUUID, source.Entity});
            }
            destination.Scene.Instances     = instances;
            destination.Scene.InstanceCount = count;
            destination.Scene.Lights        = source_scene->PendingLights;
            destination.Scene.Grid          = source_scene->Grid;
            destination.Scene.Grid.Enabled  = source_scene->Grid.Enabled && state.ShowGrid;
            destination.Scene.HasScene      = true;
            destination.Sky                 = source_scene->Sky;
            destination.CelestialLight      = source_scene->CelestialLight;
            destination.SkyRevision         = source_scene->SkyRevision.value.load(std::memory_order_acquire);
        }
    }

    bool AppRenderPipeline::PrepareFrameState(const RenderFrameState& state, const Rendering::Scenes::RenderScene* source_scene, PreparedFrameState* out)
    {
        constexpr uint32_t free_state    = static_cast<uint32_t>(PayloadSlotState::Free);
        constexpr uint32_t ready_state   = static_cast<uint32_t>(PayloadSlotState::Ready);
        constexpr uint32_t writing_state = static_cast<uint32_t>(PayloadSlotState::Writing);

        // Reject before claiming a slot: an invalid frame must not evict valid unread data.
        if (!out || *out || m_next_frame_state_sequence >= std::numeric_limits<uint64_t>::max() - m_prepared_frame_count)
        {
            return false;
        }
        Rendering::RenderResourceManager::SceneResourceLease resources = {};
        if (!ValidateFrameState(state, source_scene, &resources))
        {
            return false;
        }

        // Prefer a free slot, then replace the oldest unread state.
        uint32_t selected_slot   = MaxFrameStateBufferCount;
        uint64_t oldest_sequence = std::numeric_limits<uint64_t>::max();
        bool     claimed         = false;
        for (uint32_t slot = 0; slot < MaxFrameStateBufferCount; ++slot)
        {
            uint32_t expected = free_state;
            if (FrameStateSlots[slot].value.compare_exchange_strong(expected, writing_state, std::memory_order_acq_rel, std::memory_order_acquire))
            {
                selected_slot = slot;
                claimed       = true;
                break;
            }

            const uint64_t sequence = FrameStateSequences[slot].value.load(std::memory_order_acquire);
            if (expected == ready_state && sequence < oldest_sequence)
            {
                oldest_sequence = sequence;
                selected_slot   = slot;
            }
        }

        if (selected_slot == MaxFrameStateBufferCount)
        {
            return false;
        }

        uint32_t expected = ready_state;
        if (!claimed && !FrameStateSlots[selected_slot].value.compare_exchange_strong(expected, writing_state, std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return false;
        }

        WriteFrameState(selected_slot, state, source_scene, std::move(resources));
        ++m_prepared_frame_count;
        out->m_owner = this;
        out->m_slot  = selected_slot;
        return true;
    }

    bool AppRenderPipeline::TryReadFrameState(RenderFrameState& state)
    {
        constexpr uint32_t free_state    = static_cast<uint32_t>(PayloadSlotState::Free);
        constexpr uint32_t ready_state   = static_cast<uint32_t>(PayloadSlotState::Ready);
        constexpr uint32_t reading_state = static_cast<uint32_t>(PayloadSlotState::Reading);

        for (;;)
        {
            uint32_t newest_slot     = MaxFrameStateBufferCount;
            uint64_t newest_sequence = 0;
            for (uint32_t slot = 0; slot < MaxFrameStateBufferCount; ++slot)
            {
                if (FrameStateSlots[slot].value.load(std::memory_order_acquire) == ready_state)
                {
                    const uint64_t sequence = FrameStateSequences[slot].value.load(std::memory_order_relaxed);
                    if (sequence > newest_sequence)
                    {
                        newest_slot     = slot;
                        newest_sequence = sequence;
                    }
                }
            }

            if (newest_slot == MaxFrameStateBufferCount)
            {
                return false;
            }

            uint32_t expected = ready_state;
            if (!FrameStateSlots[newest_slot].value.compare_exchange_strong(expected, reading_state, std::memory_order_acq_rel, std::memory_order_acquire))
            {
                continue;
            }

            // A producer can replace Ready while we scan. Inspect the actual sequence only
            // after acquiring ownership, and never return a state older than the last read.
            newest_sequence = FrameStateSequences[newest_slot].value.load(std::memory_order_relaxed);
            if (newest_sequence <= m_last_read_frame_sequence)
            {
                m_frame_resources[newest_slot].Reset();
                FrameStateSlots[newest_slot].value.store(free_state, std::memory_order_release);
                continue;
            }
            state = FrameStates[newest_slot];

            // Claim before checking age to avoid an ABA race discarding a newly published
            // state. A newer racing publication must remain available for the next read.
            for (uint32_t slot = 0; slot < MaxFrameStateBufferCount; ++slot)
            {
                if (slot == newest_slot)
                {
                    continue;
                }
                expected = ready_state;
                if (FrameStateSlots[slot].value.compare_exchange_strong(expected, reading_state, std::memory_order_acq_rel, std::memory_order_acquire))
                {
                    const auto sequence = FrameStateSequences[slot].value.load(std::memory_order_relaxed);
                    if (sequence <= newest_sequence)
                    {
                        m_frame_resources[slot].Reset();
                    }
                    FrameStateSlots[slot].value.store(sequence <= newest_sequence ? free_state : ready_state, std::memory_order_release);
                }
            }

            ReleaseFrameState();
            m_retained_frame_slot      = newest_slot;
            m_last_read_frame_sequence = newest_sequence;
            return true;
        }
    }

    void AppRenderPipeline::ReleaseFrameState()
    {
        if (m_retained_frame_slot < MaxFrameStateBufferCount)
        {
            m_frame_resources[m_retained_frame_slot].Reset();
            FrameStateSlots[m_retained_frame_slot].value.store(static_cast<uint32_t>(PayloadSlotState::Free), std::memory_order_release);
            m_retained_frame_slot = MaxFrameStateBufferCount;
        }
    }

    void AppRenderPipeline::ReleaseSceneResourceFramesAfterReadersJoined()
    {
        ZENGINE_VALIDATE_ASSERT(m_prepared_frame_count == 0, "Unpublished frame reservation survived shutdown")
        DrainAuthoringMaterialCaptureAfterReadersJoined();
        if (SceneRenderer)
        {
            SceneRenderer->ReleaseSceneResourceBindingsAfterReadersJoined();
        }
        for (auto& resources : m_frame_resources)
        {
            resources.Reset();
        }
    }

    bool AppRenderPipeline::BeginAuthoringMaterialCapture(Rendering::RenderResourceManager& resources, Rendering::RenderResourceManager::SceneResourcePreparationId target, uint64_t generation, std::span<const Rendering::Meshes::RetainedMaterialBinding> expected, uint64_t* ticket)
    {
        if (!Device || Device->RRM != &resources)
        {
            return false;
        }
        if (!m_authoring_capture_owner)
        {
            m_authoring_capture_owner.reset(new (std::nothrow) Rendering::Scenes::AuthoringFrameMaterialCapture());
            if (!m_authoring_capture_owner)
            {
                return false;
            }
            m_authoring_capture.store(m_authoring_capture_owner.get(), std::memory_order_release);
        }
        return m_authoring_capture_owner->Begin(resources, target, generation, expected, ticket);
    }

    bool AppRenderPipeline::CancelAuthoringMaterialCapture(uint64_t ticket) noexcept
    {
        return m_authoring_capture_owner && m_authoring_capture_owner->Cancel(ticket);
    }

    bool AppRenderPipeline::PollAuthoringMaterialCapture(uint64_t ticket, Rendering::Scenes::AuthoringFrameMaterialCapture::Outcome* output) const noexcept
    {
        return m_authoring_capture_owner && m_authoring_capture_owner->Poll(ticket, output);
    }

    bool AppRenderPipeline::AcknowledgeAuthoringMaterialCapture(uint64_t ticket) noexcept
    {
        return m_authoring_capture_owner && m_authoring_capture_owner->Acknowledge(ticket);
    }

    void AppRenderPipeline::DrainAuthoringMaterialCaptureAfterReadersJoined() noexcept
    {
        if (m_authoring_capture_owner)
        {
            m_authoring_capture_owner->DrainAfterReadersJoined();
        }
    }

    bool AppRenderPipeline::BeginOverlayWrite(OverlayPayloadPtr& payload, uint32_t& payload_slot)
    {
        return OverlayMailbox.BeginWrite(payload, payload_slot);
    }

    void AppRenderPipeline::PublishOverlay(uint32_t payload_slot)
    {
        ZENGINE_VALIDATE_ASSERT(OverlayMailbox.Publish(payload_slot), "AppRenderPipeline::PublishOverlay: slot is not being written")
    }

    bool AppRenderPipeline::BeginOverlayRead(OverlayPayloadPtr& payload, uint32_t& payload_slot)
    {
        return OverlayMailbox.BeginRead(payload, payload_slot);
    }

    void AppRenderPipeline::EndOverlayRead(uint32_t payload_slot)
    {
        ZENGINE_VALIDATE_ASSERT(OverlayMailbox.EndRead(payload_slot), "AppRenderPipeline::EndOverlayRead: slot is not being read")
    }

    void AppRenderPipeline::NotifyOverlayFrameComplete()
    {
        OverlayMailbox.NotifyFrameComplete();
    }

    void AppRenderPipeline::EndOverlayFrame()
    {
        if (ZUICtx)
        {
            ZEngine::UI::ZUIEndFrame(ZUICtx);
        }

        if (Device && Device->CurrentWindow)
        {
            Windows::GLFWRuntime::ApplyZUIOutput(Device->CurrentWindow->GetNativeWindow(), ZUICtx);
        }
    }
} // namespace ZEngine::Applications
