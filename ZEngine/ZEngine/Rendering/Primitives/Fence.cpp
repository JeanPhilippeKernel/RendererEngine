#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Rendering/Primitives/Fence.h>

namespace ZEngine::Rendering::Primitives
{
    Fence::Fence(Hardwares::VulkanDevice* const device, bool as_signaled)
    {
        Device          = device;
        auto retirement = Device->PendingFree.Reserve();
        ZENGINE_VALIDATE_ASSERT(retirement, "No retirement capacity for fence")
        ZENGINE_VALIDATE_ASSERT(Initialize(device->LogicalDevice, as_signaled) == VK_SUCCESS, "Failed to create Fence")
        m_retirement_reservation = retirement.Detach();
    }

    Fence::~Fence()
    {
        Release();
    }

    VkResult Fence::Initialize(VkDevice device, bool as_signaled)
    {
        if (!device || m_handle)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        VkFenceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (as_signaled)
        {
            info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        }
        VkFence        handle = VK_NULL_HANDLE;
        const VkResult result = vkCreateFence(device, &info, nullptr, &handle);
        if (result == VK_SUCCESS)
        {
            m_device = device;
            m_handle = handle;
        }
        return result;
    }

    void Fence::Release()
    {
        if (!m_handle)
        {
            return;
        }
        if (!Device)
        {
            vkDestroyFence(m_device, m_handle, nullptr);
            m_device      = VK_NULL_HANDLE;
            m_handle      = VK_NULL_HANDLE;
            m_fence_state = FenceState::Idle;
            return;
        }

        Hardwares::DeferredFreeEntry e = {};
        e.EntryKind                    = Hardwares::DeferredFreeEntry::Kind::VkHandle;
        e.Reservation                  = m_retirement_reservation;
        e.Data.Vk                      = {m_handle, Rendering::DeviceResourceType::FENCE, nullptr};
        Device->DeferFree(e);
        m_handle                 = VK_NULL_HANDLE;
        m_retirement_reservation = 0;
        m_fence_state            = FenceState::Idle;
    }

    bool Fence::IsSignaled()
    {
        return GetStatus() == VK_SUCCESS;
    }

    bool Fence::Wait(uint64_t timeout)
    {
        return WaitResult(timeout) == VK_SUCCESS;
    }

    void Fence::Reset(){ZENGINE_VALIDATE_ASSERT(TryReset() == VK_SUCCESS, "Failed to reset Fence")}

    VkResult Fence::GetStatus() const
    {
        return vkGetFenceStatus(m_device, m_handle);
    }

    VkResult Fence::WaitResult(uint64_t timeout) const
    {
        return vkWaitForFences(m_device, 1, &m_handle, VK_TRUE, timeout);
    }

    VkResult Fence::TryReset()
    {
        const VkResult result = vkResetFences(m_device, 1, &m_handle);
        if (result == VK_SUCCESS)
        {
            m_fence_state = FenceState::Idle;
        }
        return result;
    }

    void Fence::SetState(FenceState state)
    {
        m_fence_state = state;
    }

    FenceState Fence::GetState() const
    {
        return m_fence_state;
    }

    VkFence Fence::GetHandle() const
    {
        return m_handle;
    }
} // namespace ZEngine::Rendering::Primitives
