#include <ZEngine/Hardwares/AuxiliaryPresenter.h>
#include <cassert>

namespace ZEngine::Hardwares
{
    AuxiliaryPresenter::~AuxiliaryPresenter()
    {
        assert(m_device == VK_NULL_HANDLE && "Auxiliary presenter must retire before destruction");
    }

    VkResult AuxiliaryPresenter::Initialize(VkDevice device, VkQueue queue, AuxiliarySwapchain* swapchain, bool maintenance_enabled)
    {
        if (m_device || !device || !queue || !swapchain || !swapchain->Handle())
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        PFN_vkReleaseSwapchainImagesEXT release = nullptr;
        if (maintenance_enabled)
        {
            release = reinterpret_cast<PFN_vkReleaseSwapchainImagesEXT>(vkGetDeviceProcAddr(device, "vkReleaseSwapchainImagesKHR"));
            if (!release)
            {
                release = reinterpret_cast<PFN_vkReleaseSwapchainImagesEXT>(vkGetDeviceProcAddr(device, "vkReleaseSwapchainImagesEXT"));
            }
            if (!release)
            {
                return VK_ERROR_EXTENSION_NOT_PRESENT;
            }
        }
        m_device    = device;
        m_queue     = queue;
        m_swapchain = swapchain;
        m_release   = release;
        for (auto& slot : m_slots)
        {
            VkResult result = slot.Acquired.Initialize(device);
            if (result == VK_SUCCESS && m_release)
            {
                result = slot.Rendered.Initialize(device);
            }
            if (result == VK_SUCCESS)
            {
                result = slot.RenderFence.Initialize(device);
            }
            if (result == VK_SUCCESS)
            {
                result = slot.PresentFence.Initialize(device);
            }
            if (result != VK_SUCCESS)
            {
                DestroyUnsubmitted();
                return result;
            }
        }
        if (!m_release)
        {
            for (uint32_t index = 0; index < m_swapchain->ImageCount(); ++index)
            {
                const VkResult result = m_image_rendered[index].Initialize(device);
                if (result != VK_SUCCESS)
                {
                    DestroyUnsubmitted();
                    return result;
                }
            }
        }
        return VK_SUCCESS;
    }

    AuxiliaryPresenter::Slot* AuxiliaryPresenter::FindAcquired(AuxiliaryFrame frame)
    {
        if (!m_device || frame.Slot >= FrameCount)
        {
            return nullptr;
        }
        Slot& slot = m_slots[frame.Slot];
        return slot.Current == State::Acquired && slot.Generation == frame.Generation && slot.ImageIndex == frame.ImageIndex ? &slot : nullptr;
    }

    bool AuxiliaryPresenter::IsAcquired(AuxiliaryFrame frame) const
    {
        if (!m_device || frame.Slot >= FrameCount)
        {
            return false;
        }
        const Slot& slot = m_slots[frame.Slot];
        return slot.Current == State::Acquired && slot.Generation == frame.Generation && slot.ImageIndex == frame.ImageIndex;
    }

    bool AuxiliaryPresenter::AttachFrameLease(AuxiliaryFrame frame, AuxiliaryFrameReleaseFn release, void* context)
    {
        Slot* slot = FindAcquired(frame);
        if (!slot || !release || slot->Release)
        {
            return false;
        }
        slot->Release        = release;
        slot->ReleaseContext = context;
        return true;
    }

    VkResult AuxiliaryPresenter::Poll(Slot& slot)
    {
        if (slot.Current == State::Idle || slot.Current == State::Reusable)
        {
            return VK_SUCCESS;
        }
        if (slot.Current == State::Acquired)
        {
            return VK_NOT_READY;
        }
        if (slot.Current == State::PresentRejected)
        {
            // An allocation failure left the present wait untouched. Consume
            // the graphics signal before releasing the still-acquired image.
            const VkResult wait = SubmitSemaphoreWait(PresentSemaphore(slot), slot.PresentFence);
            if (wait == VK_SUCCESS)
            {
                slot.Current = State::PresentWaitPending;
                return VK_NOT_READY;
            }
            return wait;
        }
        VkResult result = slot.RenderFence.GetStatus();
        if (result != VK_SUCCESS)
        {
            return result;
        }
        if (slot.Current == State::PresentWaitPending || (slot.Current == State::Presented && m_release))
        {
            result = slot.PresentFence.GetStatus();
            if (result != VK_SUCCESS)
            {
                return result;
            }
        }
        if (slot.Current != State::Presented && m_release)
        {
            VkReleaseSwapchainImagesInfoEXT release = {};
            release.sType                           = VK_STRUCTURE_TYPE_RELEASE_SWAPCHAIN_IMAGES_INFO_EXT;
            release.swapchain                       = m_swapchain->Handle();
            release.imageIndexCount                 = 1;
            release.pImageIndices                   = &slot.ImageIndex;
            result                                  = m_release(m_device, &release);
            if (result == VK_ERROR_SURFACE_LOST_KHR)
            {
                // The image is still acquired, but all uses have completed.
                // The owner can destroy the swapchain with the image acquired.
                ReleaseSlot(slot);
                return result;
            }
            if (result != VK_SUCCESS)
            {
                return result;
            }
        }
        ReleaseSlot(slot, !m_release && slot.Current != State::Presented ? State::Reusable : State::Idle);
        return VK_SUCCESS;
    }

    VkSemaphore AuxiliaryPresenter::PresentSemaphore(const Slot& slot) const
    {
        return m_release ? slot.Rendered.GetHandle() : m_image_rendered[slot.ImageIndex].GetHandle();
    }

    void AuxiliaryPresenter::ReleaseSlot(Slot& slot, State next)
    {
        const auto  release = slot.Release;
        void* const context = slot.ReleaseContext;
        slot.Release        = nullptr;
        slot.ReleaseContext = nullptr;
        slot.Current        = next;
        if (release)
        {
            release(context);
        }
    }

    VkResult AuxiliaryPresenter::TryAcquire(AuxiliaryFrame* out)
    {
        if (!m_device || !out)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        Slot* candidate = nullptr;
        for (auto& slot : m_slots)
        {
            const VkResult poll = Poll(slot);
            if (poll == VK_NOT_READY)
            {
                continue;
            }
            if (poll != VK_SUCCESS)
            {
                return poll;
            }
            if (slot.Current == State::Reusable)
            {
                candidate = &slot;
                break;
            }
            if (!candidate)
            {
                candidate = &slot;
            }
        }
        if (!candidate)
        {
            return VK_NOT_READY;
        }

        auto&          slot    = *candidate;
        const bool     acquire = slot.Current == State::Idle;
        const VkResult result  = acquire ? m_swapchain->TryAcquire(slot.Acquired.GetHandle(), &slot.ImageIndex) : VK_SUCCESS;
        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
        {
            return result;
        }
        ++m_generation;
        if (m_generation == 0)
        {
            ++m_generation;
        }
        slot.Generation       = m_generation;
        slot.Current          = State::Acquired;
        slot.NeedsAcquireWait = acquire;
        *out                  = {.Generation = slot.Generation, .Slot = static_cast<uint32_t>(candidate - m_slots.data()), .ImageIndex = slot.ImageIndex};
        return result;
    }

    VkResult AuxiliaryPresenter::SubmitAndPresent(AuxiliaryFrame frame, VkCommandBuffer commands, bool* submitted, VkSemaphore source_ready)
    {
        if (submitted)
        {
            *submitted = false;
        }
        Slot* slot = FindAcquired(frame);
        if (!slot || !commands || !submitted)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        VkResult result = slot->RenderFence.TryReset();
        if (result == VK_SUCCESS)
        {
            result = slot->PresentFence.TryReset();
        }
        if (result != VK_SUCCESS)
        {
            return result;
        }
        // Core WSI reuses this semaphore only after reacquiring its image.
        // Waiting on Acquired orders the previous present wait before the signal.
        const VkSemaphore          rendered  = PresentSemaphore(*slot);
        VkSemaphore                waits[2]  = {};
        const VkPipelineStageFlags stages[2] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
        VkSubmitInfo               submit    = {};
        submit.sType                         = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        if (slot->NeedsAcquireWait)
        {
            waits[submit.waitSemaphoreCount++] = slot->Acquired.GetHandle();
        }
        if (source_ready)
        {
            waits[submit.waitSemaphoreCount++] = source_ready;
        }
        submit.pWaitSemaphores      = waits;
        submit.pWaitDstStageMask    = stages;
        submit.commandBufferCount   = 1;
        submit.pCommandBuffers      = &commands;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores    = &rendered;
        result                      = vkQueueSubmit(m_queue, 1, &submit, slot->RenderFence.GetHandle());
        if (result != VK_SUCCESS)
        {
            return result;
        }
        *submitted                                = true;
        VkSwapchainPresentFenceInfoEXT fence_info = {};
        fence_info.sType                          = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
        fence_info.swapchainCount                 = 1;
        const VkFence present_fence               = slot->PresentFence.GetHandle();
        fence_info.pFences                        = &present_fence;
        const VkSwapchainKHR swapchain            = m_swapchain->Handle();
        VkPresentInfoKHR     present              = {};
        present.sType                             = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        present.pNext                             = m_release ? &fence_info : nullptr;
        present.waitSemaphoreCount                = 1;
        present.pWaitSemaphores                   = &rendered;
        present.swapchainCount                    = 1;
        present.pSwapchains                       = &swapchain;
        present.pImageIndices                     = &slot->ImageIndex;
        // OUT_OF_DATE and SURFACE_LOST still enqueue presentation queue
        // operations. Allocation failure leaves the wait and fence untouched.
        result                                    = vkQueuePresentKHR(m_queue, &present);
        const bool rejected                       = result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
        slot->Current                             = rejected ? State::PresentRejected : State::Presented;
        if (!m_release)
        {
            m_core_present_queued |= !rejected;
        }
        return result;
    }

    VkResult AuxiliaryPresenter::Cancel(AuxiliaryFrame frame)
    {
        Slot* slot = FindAcquired(frame);
        if (!slot)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        if (!slot->NeedsAcquireWait)
        {
            ReleaseSlot(*slot, State::Reusable);
            return VK_SUCCESS;
        }
        VkResult result = slot->RenderFence.TryReset();
        if (result != VK_SUCCESS)
        {
            return result;
        }
        result = SubmitSemaphoreWait(slot->Acquired.GetHandle(), slot->RenderFence);
        if (result == VK_SUCCESS)
        {
            slot->Current = State::CancelPending;
        }
        return result;
    }

    VkResult AuxiliaryPresenter::SubmitSemaphoreWait(VkSemaphore semaphore, const Rendering::Primitives::Fence& fence) const
    {
        const VkPipelineStageFlags stage  = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        VkSubmitInfo               submit = {};
        submit.sType                      = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.waitSemaphoreCount         = 1;
        submit.pWaitSemaphores            = &semaphore;
        submit.pWaitDstStageMask          = &stage;
        return vkQueueSubmit(m_queue, 1, &submit, fence.GetHandle());
    }

    VkResult AuxiliaryPresenter::TryShutdown(bool device_lost_and_drained)
    {
        if (!m_device)
        {
            return VK_SUCCESS;
        }
        for (auto& slot : m_slots)
        {
            if (device_lost_and_drained)
            {
                ReleaseSlot(slot);
            }
            else
            {
                const VkResult result = Poll(slot);
                if (result != VK_SUCCESS)
                {
                    return result;
                }
            }
        }
        if (!device_lost_and_drained && m_core_present_queued)
        {
            // Core WSI's implicit present fence is covered by queue idle.
            // Poll graphics first so this wait is only needed for retirement.
            const VkResult idle = vkQueueWaitIdle(m_queue);
            if (idle != VK_SUCCESS)
            {
                return idle;
            }
        }
        DestroyUnsubmitted();
        return VK_SUCCESS;
    }

    VkResult AuxiliaryPresenter::PollFrame(AuxiliaryFrame frame)
    {
        if (!m_device || frame.Slot >= FrameCount || frame.Generation == 0)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        Slot& slot = m_slots[frame.Slot];
        if (slot.Generation != frame.Generation || slot.ImageIndex != frame.ImageIndex)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        return Poll(slot);
    }

    void AuxiliaryPresenter::DestroyUnsubmitted()
    {
        for (auto& slot : m_slots)
        {
            slot.Acquired.Release();
            slot.Rendered.Release();
            slot.RenderFence.Release();
            slot.PresentFence.Release();
            slot.Generation       = 0;
            slot.ImageIndex       = 0;
            slot.Current          = State::Idle;
            slot.NeedsAcquireWait = false;
            slot.Release          = nullptr;
            slot.ReleaseContext   = nullptr;
        }
        for (auto& semaphore : m_image_rendered)
        {
            semaphore.Release();
        }
        m_core_present_queued = false;
        m_device              = VK_NULL_HANDLE;
        m_queue               = VK_NULL_HANDLE;
        m_swapchain           = nullptr;
        m_release             = nullptr;
    }
} // namespace ZEngine::Hardwares
