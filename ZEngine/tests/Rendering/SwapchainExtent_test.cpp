#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/Applications/TemporalRenderState.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Hardwares/DeviceSwapchain.h>
#include <ZEngine/Logging/Logger.h>
#include <ZEngine/UI/ZUIContext.h>
#include <gtest/gtest.h>
#include <filesystem>
#include <limits>
#include <memory>
#include <thread>

using namespace ZEngine::Hardwares;

namespace ZEngine::Hardwares
{
    struct DeviceSwapchainTestAccess
    {
        static inline uint32_t                Calls             = 0;
        static inline bool                    AcquireWaitSeen   = false;
        static inline VkResult                IdleResult        = VK_SUCCESS;
        static inline uint32_t                IdleCalls         = 0;
        static inline uint64_t                SignalValue       = 0;
        static inline uint64_t                LastWaitTimeout   = 0;
        static inline std::atomic<bool>*      SubmitEntered     = nullptr;
        static inline std::atomic<bool>*      RetirementStamped = nullptr;
        static VKAPI_ATTR VkResult VKAPI_CALL FailSubmit(VkQueue, uint32_t, const VkSubmitInfo2* submission, VkFence)
        {
            ++Calls;
            if (Calls == 1)
            {
                if (SubmitEntered && RetirementStamped)
                {
                    SubmitEntered->store(true, std::memory_order_release);
                    while (!RetirementStamped->load(std::memory_order_acquire))
                        std::this_thread::yield();
                }
                return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            AcquireWaitSeen = submission && submission->waitSemaphoreInfoCount == 1 && submission->commandBufferInfoCount == 0;
            SignalValue     = submission && submission->signalSemaphoreInfoCount == 1 ? submission->pSignalSemaphoreInfos[0].value : 0;
            return VK_SUCCESS;
        }
        static VKAPI_ATTR VkResult VKAPI_CALL WaitIdle(VkDevice)
        {
            ++IdleCalls;
            return IdleResult;
        }
        static VkResult FailRenderSubmission(DeviceSwapchain& swapchain, bool no_image = false)
        {
            Calls                            = 0;
            AcquireWaitSeen                  = false;
            SignalValue                      = 0;
            IdleResult                       = VK_SUCCESS;
            swapchain.m_submit_render_work   = &FailSubmit;
            swapchain.m_wait_device_idle     = &WaitIdle;
            swapchain.m_render_without_image = no_image;
            swapchain.m_acquire_wait_pending = !no_image;
            return swapchain.SubmitRenderWork(VK_NULL_HANDLE, {}, VK_NULL_HANDLE);
        }
        static VKAPI_ATTR VkResult VKAPI_CALL TimeoutWait(VkDevice, const VkSemaphoreWaitInfo*, uint64_t timeout)
        {
            LastWaitTimeout = timeout;
            return VK_TIMEOUT;
        }
        static void SetTimeoutWait(DeviceSwapchain& swapchain)
        {
            swapchain.m_wait_semaphores = &TimeoutWait;
        }
        static bool AcquireWaitPending(const DeviceSwapchain& swapchain)
        {
            return swapchain.m_acquire_wait_pending;
        }
        static void ConfigureRecovery(DeviceSwapchain& swapchain)
        {
            Calls                          = 1;
            AcquireWaitSeen                = false;
            IdleResult                     = VK_SUCCESS;
            swapchain.m_submit_render_work = &FailSubmit;
            swapchain.m_wait_device_idle   = &WaitIdle;
        }
        static void ForceAbandoned(DeviceSwapchain& swapchain)
        {
            swapchain.m_abandoned_frame  = true;
            swapchain.m_wait_device_idle = &WaitIdle;
        }
        static void InitializeQueue(VulkanDevice& device, ZEngine::Core::Memory::ArenaAllocator& arena)
        {
            device.m_queue_map.init(&arena, 2);
            device.m_queue_map.insert(ZEngine::Rendering::QueueType::GRAPHIC_QUEUE, VK_NULL_HANDLE);
        }
    };
} // namespace ZEngine::Hardwares

struct TemporalSubmissionTestAccess
{
    using Pipeline = ZEngine::Applications::AppRenderPipeline;
    static void SetState(Pipeline& pipeline, ZEngine::Applications::TemporalRenderState& state)
    {
        pipeline.m_temporal_state = &state;
    }
    static void ClearState(Pipeline& pipeline)
    {
        pipeline.m_temporal_state = nullptr;
    }
    static void Queue(Pipeline& pipeline, DeviceSwapchain& swapchain, uint64_t ticket)
    {
        swapchain.EnqueueRenderWorkSubmittedTicketCallback(&Pipeline::OnTemporalFrameSubmitted, &pipeline, ticket, &Pipeline::OnTemporalFrameCancelled);
    }
    static void Submitted(Pipeline& pipeline, uint64_t ticket)
    {
        Pipeline::OnTemporalFrameSubmitted(&pipeline, ticket, nullptr, 1);
    }
    static void Cancelled(Pipeline& pipeline, uint64_t ticket)
    {
        Pipeline::OnTemporalFrameCancelled(&pipeline, ticket);
    }
    static void SetReused(Pipeline& pipeline)
    {
        pipeline.m_temporal_pending_history_reuse = true;
    }
};

namespace
{
    VkSurfaceCapabilitiesKHR VariableExtentCapabilities()
    {
        VkSurfaceCapabilitiesKHR caps{};
        caps.currentExtent  = {std::numeric_limits<uint32_t>::max(), std::numeric_limits<uint32_t>::max()};
        caps.minImageExtent = {64, 64};
        caps.maxImageExtent = {4096, 4096};
        return caps;
    }
} // namespace

TEST(SwapchainExtentTest, WaylandUsesPhysicalFramebufferWithinSurfaceLimits)
{
    const auto caps   = VariableExtentCapabilities();
    auto       extent = DeviceSwapchain::ResolveExtent(caps, {2478, 1514});
    EXPECT_EQ(extent.width, 2478u);
    EXPECT_EQ(extent.height, 1514u);

    extent = DeviceSwapchain::ResolveExtent(caps, {32, 8192});
    EXPECT_EQ(extent.width, 64u);
    EXPECT_EQ(extent.height, 4096u);
}

TEST(SwapchainExtentTest, FixedSurfaceExtentRemainsAuthoritative)
{
    auto caps          = VariableExtentCapabilities();
    caps.currentExtent = {1920, 1080};
    const auto extent  = DeviceSwapchain::ResolveExtent(caps, {2478, 1514});
    EXPECT_EQ(extent.width, 1920u);
    EXPECT_EQ(extent.height, 1080u);
}

TEST(SwapchainExtentTest, ZeroSizeIsDeferredRatherThanClampedToMinimum)
{
    auto caps = VariableExtentCapabilities();
    for (const VkExtent2D framebuffer : {
         VkExtent2D{   0,    0},
         VkExtent2D{   0, 1514},
         VkExtent2D{2478,    0}
    })
    {
        const auto extent = DeviceSwapchain::ResolveExtent(caps, framebuffer);
        EXPECT_EQ(extent.width, 0u);
        EXPECT_EQ(extent.height, 0u);
    }
    caps.currentExtent = {0, 0};
    const auto extent  = DeviceSwapchain::ResolveExtent(caps, {2478, 1514});
    EXPECT_EQ(extent.width, 0u);
    EXPECT_EQ(extent.height, 0u);
}

TEST(SwapchainExtentTest, ResizeSchedulesRecreationWithoutVulkanError)
{
    DeviceSwapchain swapchain{};
    swapchain.FramebufferExtent = {1500, 800};
    swapchain.UpdateFramebufferExtent(2478, 1514);
    EXPECT_EQ(swapchain.Recreation, RecreationState::Pending);
    EXPECT_EQ(swapchain.FramebufferExtent.width, 2478u);
    EXPECT_EQ(swapchain.FramebufferExtent.height, 1514u);

    swapchain.Recreation = RecreationState::None;
    swapchain.UpdateFramebufferExtent(2478, 1514);
    EXPECT_EQ(swapchain.Recreation, RecreationState::None);

    swapchain.UpdateFramebufferExtent(2480, 1514);
    EXPECT_EQ(swapchain.Recreation, RecreationState::Pending);
    swapchain.Recreation = RecreationState::None;
    swapchain.UpdateFramebufferExtent(2480, 1516);
    EXPECT_EQ(swapchain.Recreation, RecreationState::Pending);

    // A DPI-only framebuffer change still requests recreation.
    swapchain.UpdateFramebufferExtent(3098, 1893);
    EXPECT_EQ(swapchain.Recreation, RecreationState::Pending);
}

TEST(SwapchainExtentTest, ZeroSizeSkipsAcquisitionAndRestoreSchedulesRecreation)
{
    DeviceSwapchain swapchain{};
    swapchain.FramebufferExtent = {2478, 1514};
    swapchain.UpdateFramebufferExtent(0, 0);
    // No device or GPU objects are needed: zero size must not touch Vulkan/fences.
    swapchain.AcquireNextImage(0);
    EXPECT_FALSE(swapchain.IsFrameValid());
    EXPECT_EQ(swapchain.Recreation, RecreationState::Pending);

    swapchain.UpdateFramebufferExtent(2478, 1514);
    EXPECT_EQ(swapchain.Recreation, RecreationState::Pending);
    EXPECT_EQ(swapchain.FramebufferExtent.width, 2478u);
    EXPECT_EQ(swapchain.FramebufferExtent.height, 1514u);
}

TEST(SwapchainExtentTest, UnchangedExtentDoesNotClearAnAbortedAcquire)
{
    DeviceSwapchain swapchain{};
    swapchain.FramebufferExtent = {2478, 1514};
    swapchain.Recreation        = RecreationState::FrameAborted;
    swapchain.UpdateFramebufferExtent(2478, 1514);
    EXPECT_EQ(swapchain.Recreation, RecreationState::FrameAborted);
}

TEST(SwapchainExtentTest, InvalidFrameSkipsRecordingAndPresentation)
{
    // Device-owned queues exceed the default 1 MB Windows stack.
    auto                                     device = std::make_unique<VulkanDevice>();
    CommandBufferManager                     command_buffers{};
    DeviceSwapchain                          swapchain{};
    ZEngine::Applications::AppRenderPipeline pipeline{};
    device->CommandBufferMgr = &command_buffers;
    device->SwapchainPtr     = &swapchain;
    swapchain.Device         = device.get();
    pipeline.Device          = device.get();

    // A zero-size framebuffer must not dereference GPU resources, including
    // command pools, the render timeline, or CurrentCmdBuf.
    EXPECT_FALSE(pipeline.BeginFrame());
    command_buffers.EnqueuedCommandBufferIndex = 1;
    pipeline.EndFrame();
    EXPECT_EQ(command_buffers.EnqueuedCommandBufferIndex, 0u);
    EXPECT_EQ(pipeline.CurrentCmdBuf, nullptr);

    // A concrete surface can also report zero size during recreation. In that
    // case CurrentFrame exists, but ImageIndex is invalid and state is Pending.
    FrameContext frame{};
    swapchain.CurrentFrame                     = &frame;
    swapchain.Recreation                       = RecreationState::Pending;
    command_buffers.EnqueuedCommandBufferIndex = 1;
    pipeline.EndFrame();
    EXPECT_EQ(command_buffers.EnqueuedCommandBufferIndex, 0u);
}

TEST(SwapchainExtentTest, AcquisitionWaitIsBounded)
{
    EXPECT_GT(DeviceSwapchain::ImageAcquireTimeoutNs, 0u);
    EXPECT_LE(DeviceSwapchain::ImageAcquireTimeoutNs, 100'000'000u);
}

TEST(SwapchainExtentTest, TimeoutAndNotReadyInvalidateTheOldImageWithoutRecreation)
{
    for (VkResult result : {VK_TIMEOUT, VK_NOT_READY})
    {
        DeviceSwapchain swapchain{};
        FrameContext    frame{};
        frame.ImageIndex                  = 2;
        swapchain.RenderTimelineNextValue = 17;
        EXPECT_FALSE(swapchain.ApplyAcquireResult(frame, result, 0));
        EXPECT_FALSE(swapchain.IsFrameValid());
        EXPECT_EQ(frame.ImageIndex, std::numeric_limits<uint32_t>::max());
        EXPECT_EQ(swapchain.Recreation, RecreationState::None);
        EXPECT_EQ(swapchain.RenderTimelineNextValue, 17u);

        EXPECT_TRUE(swapchain.ApplyAcquireResult(frame, VK_SUCCESS, 1));
        EXPECT_TRUE(swapchain.IsFrameValid());
        EXPECT_EQ(frame.ImageIndex, 1u);
        EXPECT_EQ(swapchain.Recreation, RecreationState::None);
    }
}

TEST(SwapchainExtentTest, SuboptimalAcquisitionHasAnImageAndSchedulesRecreation)
{
    DeviceSwapchain swapchain{};
    FrameContext    frame{};
    EXPECT_TRUE(swapchain.ApplyAcquireResult(frame, VK_SUBOPTIMAL_KHR, 2));
    EXPECT_TRUE(swapchain.IsFrameValid());
    EXPECT_EQ(frame.ImageIndex, 2u);
    EXPECT_EQ(swapchain.Recreation, RecreationState::Pending);
}

TEST(SwapchainExtentTest, FailedAcquisitionNeverExposesAnImage)
{
    for (VkResult result : {VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_DEVICE_LOST, VK_ERROR_SURFACE_LOST_KHR, VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY})
    {
        DeviceSwapchain swapchain{};
        FrameContext    frame{};
        frame.ImageIndex = 2;
        EXPECT_FALSE(swapchain.ApplyAcquireResult(frame, result, 0));
        EXPECT_FALSE(swapchain.IsFrameValid());
        EXPECT_EQ(frame.ImageIndex, std::numeric_limits<uint32_t>::max());
        EXPECT_EQ(swapchain.Recreation, RecreationState::FrameAborted);
    }
}

TEST(SwapchainExtentTest, SuccessWithAnInvalidImageIndexIsRejected)
{
    DeviceSwapchain swapchain{};
    FrameContext    frame{};
    EXPECT_FALSE(swapchain.ApplyAcquireResult(frame, VK_SUCCESS, swapchain.SwapchainImageCount));
    EXPECT_FALSE(swapchain.IsFrameValid());
}

TEST(SwapchainExtentTest, TimeoutSkipsGpuSubmissionAndCancelsPendingCallbacks)
{
    ZEngine::Core::Memory::MemoryManager memory{};
    memory.Initialize(ZMega(4ULL), {});
    auto                                     device = std::make_unique<VulkanDevice>();
    CommandBufferManager                     command_buffers{};
    DeviceSwapchain                          swapchain{};
    ZEngine::Applications::AppRenderPipeline pipeline{};
    device->CommandBufferMgr = &command_buffers;
    device->SwapchainPtr     = &swapchain;
    swapchain.Device         = device.get();
    pipeline.Device          = device.get();
    swapchain.RenderWorkSubmittedCallbacks.init(&memory.MainArena, 1);
    uint32_t cancelled = 0;
    swapchain.EnqueueRenderWorkSubmittedCallback([](void*, ZEngine::Rendering::Primitives::Semaphore*, uint64_t) { ADD_FAILURE() << "A timeout must not submit GPU work"; }, &cancelled, [](void* context) { ++*static_cast<uint32_t*>(context); });

    FrameContext frame{};
    frame.ImageIndex = 2;
    EXPECT_FALSE(swapchain.ApplyAcquireResult(frame, VK_TIMEOUT, 0));
    command_buffers.EnqueuedCommandBufferIndex = 1;
    pipeline.EndFrame(); // No command buffer, semaphore, fence or GPU is needed.
    EXPECT_EQ(command_buffers.EnqueuedCommandBufferIndex, 0u);
    EXPECT_EQ(cancelled, 1u);
    EXPECT_EQ(swapchain.RenderWorkSubmittedCallbacks.size(), 0u);
    EXPECT_EQ(swapchain.RenderTimelineNextValue, 0u);
    memory.Shutdown();
}

TEST(SwapchainExtentTest, AbandonedAndStaleTemporalCallbacksCannotResolveNewTickets)
{
    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(8), {});
    auto                              device    = std::make_unique<VulkanDevice>();
    DeviceSwapchain                   swapchain = {};
    Applications::AppRenderPipeline   pipeline  = {};
    Applications::TemporalRenderState state     = {};
    device->SwapchainPtr                        = &swapchain;
    device->IsDeviceLost.store(true);
    swapchain.Device = device.get();
    swapchain.RenderWorkSubmittedCallbacks.init(&memory.MainArena, 2);
    pipeline.Device = device.get();
    TemporalSubmissionTestAccess::SetState(pipeline, state);
    ASSERT_TRUE(state.Initialize(memory.MainArena, 1));
    Rendering::Cameras::CameraFrameData camera = {};
    Rendering::TemporalViewFrame        frame  = {};
    constexpr uint32_t                  Width = 640, Height = 480;
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    const uint64_t abandoned = frame.Temporal.Ticket;
    TemporalSubmissionTestAccess::Queue(pipeline, swapchain, abandoned);
    const auto scene = std::make_unique<Applications::RenderFrameState>();
    pipeline.RenderScene(*scene, nullptr); // A second record must not replace the pending ticket.
    EXPECT_EQ(state.PendingTicket(), abandoned);
    EXPECT_EQ(swapchain.RenderWorkSubmittedCallbacks.size(), 1u);
    ASSERT_TRUE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(state.PendingTicket(), 0u);
    EXPECT_TRUE(swapchain.RenderWorkSubmittedCallbacks.empty());

    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    const uint64_t current = frame.Temporal.Ticket;
    ASSERT_NE(current, abandoned);
    TemporalSubmissionTestAccess::SetReused(pipeline);
    TemporalSubmissionTestAccess::Submitted(pipeline, abandoned);
    TemporalSubmissionTestAccess::Cancelled(pipeline, abandoned);
    EXPECT_EQ(state.PendingTicket(), current);
    TemporalSubmissionTestAccess::Queue(pipeline, swapchain, current);
    swapchain.DispatchRenderWorkSubmittedCallbacks(nullptr, 1);
    EXPECT_EQ(state.PendingTicket(), 0u);
    EXPECT_EQ(pipeline.TemporalCommittedFrames(), 1u);
    EXPECT_EQ(pipeline.TemporalReusedHistoryFrames(), 1u);

    // A lost callback with no queue entry is recovered too.
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    ASSERT_TRUE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(pipeline.RecoverAbandonedFrame());
    ASSERT_TRUE(state.Prepare(1, 1, Width, Height, camera, {}, &frame, Rendering::TaaSettings{}));
    EXPECT_FALSE(frame.Temporal.HistoryValid);
    ASSERT_TRUE(state.Cancel(frame.Temporal.Ticket));
    state.Shutdown();
    TemporalSubmissionTestAccess::ClearState(pipeline);
    memory.Shutdown();
}

TEST(SwapchainExtentTest, FailedQueueSubmitWithoutCallbacksStillRecoversFrame)
{
    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(4), {});
    auto device = std::make_unique<VulkanDevice>();
    DeviceSwapchainTestAccess::InitializeQueue(*device, memory.MainArena);
    CommandBufferManager             commands  = {};
    DeviceSwapchain                  swapchain = {};
    Applications::AppRenderPipeline  pipeline  = {};
    Rendering::Primitives::Semaphore acquired  = {};
    Rendering::Primitives::Semaphore timeline  = {};
    FrameContext                     frame     = {};
    device->CommandBufferMgr                   = &commands;
    device->SwapchainPtr                       = &swapchain;
    swapchain.Device                           = device.get();
    swapchain.RenderTimeline                   = &timeline;
    pipeline.Device                            = device.get();
    frame.Acquired                             = &acquired;
    frame.ImageIndex                           = 1;
    swapchain.CurrentFrame                     = &frame;
    acquired.SetState(Rendering::Primitives::SemaphoreState::Submitted);
    commands.EnqueuedCommandBufferIndex = 1;
    swapchain.RenderTimelineNextValue.store(6);
    std::atomic<bool> entered = false, stamped = false;
    DeviceSwapchainTestAccess::SubmitEntered     = &entered;
    DeviceSwapchainTestAccess::RetirementStamped = &stamped;
    std::thread retire([&] {
        while (!entered.load(std::memory_order_acquire))
            std::this_thread::yield();
        device->DeferFree({});
        stamped.store(true, std::memory_order_release);
    });
    EXPECT_EQ(DeviceSwapchainTestAccess::FailRenderSubmission(swapchain), VK_ERROR_OUT_OF_HOST_MEMORY);
    retire.join();
    DeviceSwapchainTestAccess::SubmitEntered     = nullptr;
    DeviceSwapchainTestAccess::RetirementStamped = nullptr;
    EXPECT_TRUE(swapchain.HasAbandonedFrame());
    EXPECT_TRUE(DeviceSwapchainTestAccess::AcquireWaitPending(swapchain));
    EXPECT_EQ(commands.EnqueuedCommandBufferIndex, 0u);
    EXPECT_EQ(swapchain.RenderTimelineNextValue.load(), 6u);
    device->PendingFree.Drain(&device->GpuMem, VK_NULL_HANDLE, 5);
    EXPECT_EQ(device->PendingFree.GetStatistics().Queued, 1u);
    EXPECT_FALSE(swapchain.IsFrameValid());

    DeviceSwapchainTestAccess::IdleResult = VK_ERROR_OUT_OF_HOST_MEMORY;
    EXPECT_FALSE(pipeline.BeginFrame(false));
    EXPECT_TRUE(swapchain.HasAbandonedFrame());
    EXPECT_FALSE(DeviceSwapchainTestAccess::AcquireWaitPending(swapchain));
    pipeline.EndFrame(); // Recovery failure must not submit the abandoned commands.
    DeviceSwapchainTestAccess::IdleResult = VK_SUCCESS;
    ASSERT_TRUE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(DeviceSwapchainTestAccess::Calls, 2u);
    EXPECT_TRUE(DeviceSwapchainTestAccess::AcquireWaitSeen);
    EXPECT_EQ(DeviceSwapchainTestAccess::SignalValue, 6u);
    EXPECT_FALSE(swapchain.HasAbandonedFrame());
    EXPECT_FALSE(DeviceSwapchainTestAccess::AcquireWaitPending(swapchain));
    EXPECT_EQ(frame.ImageIndex, std::numeric_limits<uint32_t>::max());
    EXPECT_EQ(acquired.GetState(), Rendering::Primitives::SemaphoreState::Idle);
    EXPECT_EQ(swapchain.Recreation, RecreationState::Pending);
    memory.Shutdown();
}

TEST(SwapchainExtentTest, AbortedAcquiredFrameKeepsCallbacksUntilIdle)
{
    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(4), {});
    auto device = std::make_unique<VulkanDevice>();
    DeviceSwapchainTestAccess::InitializeQueue(*device, memory.MainArena);
    CommandBufferManager             commands  = {};
    DeviceSwapchain                  swapchain = {};
    Applications::AppRenderPipeline  pipeline  = {};
    Rendering::Primitives::Semaphore acquired  = {};
    FrameContext                     frame     = {};
    device->CommandBufferMgr                   = &commands;
    device->SwapchainPtr                       = &swapchain;
    swapchain.Device                           = device.get();
    pipeline.Device                            = device.get();
    frame.Acquired                             = &acquired;
    swapchain.RenderWorkSubmittedCallbacks.init(&memory.MainArena, 1);
    uint32_t cancelled = 0;
    swapchain.EnqueueRenderWorkSubmittedCallback([](void*, Rendering::Primitives::Semaphore*, uint64_t) {}, &cancelled, [](void* context) { ++*static_cast<uint32_t*>(context); });
    ASSERT_TRUE(swapchain.ApplyAcquireResult(frame, VK_SUCCESS, 0));
    swapchain.Recreation = RecreationState::FrameAborted;
    pipeline.EndFrame();
    EXPECT_EQ(cancelled, 0u);
    EXPECT_EQ(swapchain.RenderWorkSubmittedCallbacks.size(), 1u);
    EXPECT_TRUE(swapchain.HasAbandonedFrame());
    DeviceSwapchainTestAccess::ConfigureRecovery(swapchain);
    ASSERT_TRUE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(cancelled, 1u);
    EXPECT_TRUE(DeviceSwapchainTestAccess::AcquireWaitSeen);
    memory.Shutdown();
}

TEST(SwapchainExtentTest, FailedNoImageSubmitDoesNotForceSwapchainRecreation)
{
    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(4), {});
    auto device = std::make_unique<VulkanDevice>();
    DeviceSwapchainTestAccess::InitializeQueue(*device, memory.MainArena);
    CommandBufferManager             commands  = {};
    DeviceSwapchain                  swapchain = {};
    Applications::AppRenderPipeline  pipeline  = {};
    Rendering::Primitives::Semaphore timeline  = {};
    FrameContext                     frame     = {};
    device->CommandBufferMgr                   = &commands;
    device->SwapchainPtr                       = &swapchain;
    swapchain.Device                           = device.get();
    swapchain.RenderTimeline                   = &timeline;
    swapchain.CurrentFrame                     = &frame;
    pipeline.Device                            = device.get();
    swapchain.RenderTimelineNextValue.store(3);
    EXPECT_EQ(DeviceSwapchainTestAccess::FailRenderSubmission(swapchain, true), VK_ERROR_OUT_OF_HOST_MEMORY);
    EXPECT_EQ(swapchain.Recreation, RecreationState::None);
    ASSERT_TRUE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(swapchain.Recreation, RecreationState::None);
    EXPECT_FALSE(swapchain.HasAbandonedFrame());
    memory.Shutdown();
}

TEST(SwapchainExtentTest, RecoveryUsesBoundedTimelineWait)
{
    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(4), {});
    const bool own_logger = !Logging::Logger::IsInitialized();
    if (own_logger)
    {
        Logging::LoggerConfiguration config = {};
        config.OutputDirectory              = (std::filesystem::temp_directory_path() / "zengine_recovery_timeout_test").string();
        config.RingBufferSize               = 32;
        Logging::Logger::Initialize(&memory.MainArena, config);
    }
    uint32_t errors = 0;
    const auto cookie = Logging::Logger::AddEventHandler({[](void* context, const Logging::LogMessage& message) {
        if (message.Level == Logging::LogLevel::ERR && message.Message && std::string_view(message.Message).find("abandoned frame recovery") != std::string_view::npos)
            ++*static_cast<uint32_t*>(context);
    }, &errors});
    auto                             device    = std::make_unique<VulkanDevice>();
    CommandBufferManager             commands  = {};
    DeviceSwapchain                  swapchain = {};
    Applications::AppRenderPipeline  pipeline  = {};
    Rendering::Primitives::Semaphore timeline  = {};
    FrameContext                     frame     = {};
    device->CommandBufferMgr                   = &commands;
    device->SwapchainPtr                       = &swapchain;
    swapchain.Device                           = device.get();
    swapchain.RenderTimeline                   = &timeline;
    swapchain.CurrentFrame                     = &frame;
    pipeline.Device                            = device.get();
    swapchain.FrameAsyncOperations.init(&memory.MainArena, 1);
    swapchain.FrameAsyncOperations.push({VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 4, &timeline});
    swapchain.RenderTimelineNextValue.store(5);
    EXPECT_EQ(DeviceSwapchainTestAccess::FailRenderSubmission(swapchain, true), VK_ERROR_OUT_OF_HOST_MEMORY);
    DeviceSwapchainTestAccess::SetTimeoutWait(swapchain);
    EXPECT_FALSE(pipeline.RecoverAbandonedFrame());
    EXPECT_FALSE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(errors, 0u);
    EXPECT_GT(DeviceSwapchainTestAccess::LastWaitTimeout, 0u);
    EXPECT_LE(DeviceSwapchainTestAccess::LastWaitTimeout, 100000000u);
    EXPECT_TRUE(swapchain.HasAbandonedFrame());
    EXPECT_EQ(swapchain.FrameAsyncOperations.size(), 1u);
    Logging::Logger::RemoveEventHandler(cookie);
    if (own_logger)
        Logging::Logger::Dispose();
    memory.Shutdown();
}

TEST(SwapchainExtentTest, FailedRecoveryStillTearsDownCpuState)
{
    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(8), {});
    auto                            device    = std::make_unique<VulkanDevice>();
    DeviceSwapchain                 swapchain = {};
    Applications::AppRenderPipeline pipeline  = {};
    auto                            state     = std::make_unique<Applications::TemporalRenderState>();
    ASSERT_TRUE(state->Initialize(memory.MainArena, 1));
    TemporalSubmissionTestAccess::SetState(pipeline, *state);
    auto ui = std::make_unique<UI::ZUIContext>();
    UI::ZUIContextInit(ui.get(), &memory.MainArena, ZMega(1), ZMega(1), 128, 128);
    pipeline.ZUICtx      = ui.get();
    pipeline.Device      = device.get();
    device->SwapchainPtr = &swapchain;
    swapchain.Device     = device.get();
    swapchain.RenderWorkSubmittedCallbacks.init(&memory.MainArena, 1);
    uint32_t cancelled = 0;
    swapchain.EnqueueRenderWorkSubmittedCallback([](void*, Rendering::Primitives::Semaphore*, uint64_t) {}, &cancelled, [](void* context) { ++*static_cast<uint32_t*>(context); });
    DeviceSwapchainTestAccess::ForceAbandoned(swapchain);
    DeviceSwapchainTestAccess::IdleCalls  = 0;
    DeviceSwapchainTestAccess::IdleResult = VK_ERROR_OUT_OF_HOST_MEMORY;
    const bool recovered                  = pipeline.RecoverAbandonedFrame();
    ASSERT_FALSE(recovered);
    DeviceSwapchainTestAccess::IdleResult = VK_SUCCESS; // A second attempt would succeed.
    pipeline.Shutdown(recovered);
    EXPECT_EQ(DeviceSwapchainTestAccess::IdleCalls, 1u);
    EXPECT_EQ(pipeline.ZUICtx, nullptr);
    EXPECT_EQ(ui->FrameArena.m_memory, nullptr);
    EXPECT_EQ(ui->PersistentArena.m_memory, nullptr);
    EXPECT_TRUE(swapchain.RenderWorkSubmittedCallbacks.empty());
    EXPECT_EQ(cancelled, 0u); // GPU retirement callbacks must not run without idle.
    state.reset();
    DeviceSwapchainTestAccess::IdleResult = VK_SUCCESS;
    memory.Shutdown();
}

TEST(SwapchainExtentTest, CallbackOnlyRecoveryDoesNotRecreateTheSwapchainEvenAfterRetry)
{
    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(4), {});
    auto                             device    = std::make_unique<VulkanDevice>();
    DeviceSwapchain                  swapchain = {};
    Applications::AppRenderPipeline  pipeline  = {};
    Rendering::Primitives::Semaphore acquired  = {};
    FrameContext                     frame     = {};
    frame.Acquired                             = &acquired;
    frame.ImageIndex                           = 1;
    acquired.SetState(Rendering::Primitives::SemaphoreState::Submitted);
    swapchain.CurrentFrame = &frame;
    device->SwapchainPtr   = &swapchain;
    swapchain.Device       = device.get();
    pipeline.Device        = device.get();
    swapchain.RenderWorkSubmittedCallbacks.init(&memory.MainArena, 1);
    uint32_t cancelled = 0;
    swapchain.EnqueueRenderWorkSubmittedCallback([](void*, Rendering::Primitives::Semaphore*, uint64_t) {}, &cancelled, [](void* context) { ++*static_cast<uint32_t*>(context); });
    DeviceSwapchainTestAccess::ConfigureRecovery(swapchain);
    const auto recreation                 = swapchain.Recreation;
    DeviceSwapchainTestAccess::IdleResult = VK_ERROR_OUT_OF_HOST_MEMORY;
    EXPECT_FALSE(pipeline.RecoverAbandonedFrame());
    DeviceSwapchainTestAccess::IdleResult = VK_SUCCESS;
    EXPECT_TRUE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(cancelled, 1u);
    EXPECT_EQ(swapchain.Recreation, recreation);
    EXPECT_EQ(swapchain.CurrentFrame, &frame);
    EXPECT_EQ(frame.ImageIndex, 1u);
    EXPECT_EQ(acquired.GetState(), Rendering::Primitives::SemaphoreState::Submitted);
    memory.Shutdown();
}

TEST(SwapchainExtentTest, RecoveryLogsOnlyNewFailuresAndResetsAfterSuccess)
{
    using namespace ZEngine;
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(4), {});
    const bool own_logger = !Logging::Logger::IsInitialized();
    if (own_logger)
    {
        Logging::LoggerConfiguration config = {};
        config.OutputDirectory              = (std::filesystem::temp_directory_path() / "zengine_recovery_log_test").string();
        config.RingBufferSize               = 32;
        Logging::Logger::Initialize(&memory.MainArena, config);
    }
    uint32_t errors = 0;
    const auto cookie = Logging::Logger::AddEventHandler({[](void* context, const Logging::LogMessage& message) {
                                                             if (message.Level == Logging::LogLevel::ERR && message.Message && std::string_view(message.Message).find("Cannot recover abandoned frame") != std::string_view::npos)
        {
            ++*static_cast<uint32_t*>(context);
        }
    }, &errors});
    auto                            device    = std::make_unique<VulkanDevice>();
    DeviceSwapchain                 swapchain = {};
    Applications::AppRenderPipeline pipeline  = {};
    device->SwapchainPtr                      = &swapchain;
    swapchain.Device                          = device.get();
    pipeline.Device                           = device.get();
    DeviceSwapchainTestAccess::ForceAbandoned(swapchain);
    DeviceSwapchainTestAccess::IdleResult = VK_ERROR_OUT_OF_HOST_MEMORY;
    EXPECT_FALSE(pipeline.RecoverAbandonedFrame());
    EXPECT_FALSE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(errors, 1u);
    DeviceSwapchainTestAccess::IdleResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    EXPECT_FALSE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(errors, 2u);
    DeviceSwapchainTestAccess::IdleResult = VK_SUCCESS;
    EXPECT_TRUE(pipeline.RecoverAbandonedFrame());
    DeviceSwapchainTestAccess::ForceAbandoned(swapchain);
    DeviceSwapchainTestAccess::IdleResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    EXPECT_FALSE(pipeline.RecoverAbandonedFrame());
    EXPECT_EQ(errors, 3u);
    DeviceSwapchainTestAccess::IdleResult = VK_SUCCESS;
    Logging::Logger::RemoveEventHandler(cookie);
    if (own_logger)
        Logging::Logger::Dispose();
    memory.Shutdown();
}
