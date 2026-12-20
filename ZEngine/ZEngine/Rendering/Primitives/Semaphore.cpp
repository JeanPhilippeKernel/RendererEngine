#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Rendering/Primitives/Semaphore.h>

namespace ZEngine::Rendering::Primitives
{
    Semaphore::Semaphore(Hardwares::VulkanDevice* const device, bool is_timeline)
    {
        Device          = device;
        auto retirement = Device->PendingFree.Reserve();
        ZENGINE_VALIDATE_ASSERT(retirement, "No retirement capacity for semaphore")
        ZENGINE_VALIDATE_ASSERT(Initialize(device->LogicalDevice, is_timeline) == VK_SUCCESS, "Failed to create Semaphore")
        m_retirement_reservation = retirement.Detach();
    }

    Semaphore::~Semaphore()
    {
        Release();
    }

    VkResult Semaphore::Initialize(VkDevice device, bool is_timeline)
    {
        if (!device || m_handle)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const VkSemaphoreTypeCreateInfo timeline = {
            .sType         = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
            .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
        };
        const VkSemaphoreCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
            .pNext = is_timeline ? &timeline : nullptr,
        };
        VkSemaphore    handle = VK_NULL_HANDLE;
        const VkResult result = vkCreateSemaphore(device, &info, nullptr, &handle);
        if (result == VK_SUCCESS)
        {
            m_device   = device;
            m_handle   = handle;
            IsTimeline = is_timeline;
        }
        return result;
    }

    void Semaphore::Release()
    {
        if (!m_handle)
        {
            return;
        }
        if (!Device)
        {
            vkDestroySemaphore(m_device, m_handle, nullptr);
            m_device          = VK_NULL_HANDLE;
            m_handle          = VK_NULL_HANDLE;
            m_semaphore_state = SemaphoreState::Idle;
            IsTimeline        = false;
            return;
        }

        Hardwares::DeferredFreeEntry e = {};
        e.EntryKind                    = Hardwares::DeferredFreeEntry::Kind::VkHandle;
        e.Reservation                  = m_retirement_reservation;
        e.Data.Vk                      = {m_handle, Rendering::DeviceResourceType::SEMAPHORE, nullptr};
        Device->DeferFree(e);
        m_handle                 = VK_NULL_HANDLE;
        m_retirement_reservation = 0;
        m_semaphore_state        = SemaphoreState::Idle;
    }

    void Semaphore::Wait(const uint64_t value, const uint64_t timeout)
    {
        if (!IsTimeline)
        {
            return;
        }

        VkSemaphoreWaitInfo wait_info = {};
        wait_info.sType               = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wait_info.semaphoreCount      = 1;
        wait_info.pSemaphores         = &m_handle;
        wait_info.pValues             = &value;

        ZENGINE_VALIDATE_ASSERT(vkWaitSemaphores(m_device, &wait_info, timeout) == VK_SUCCESS, "Failed to wait on Semaphore");
    }

    void Semaphore::Signal(const uint64_t value)
    {
        if (!IsTimeline)
        {
            return;
        }

        VkSemaphoreSignalInfo signal_info = {};
        signal_info.sType                 = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
        signal_info.semaphore             = m_handle;
        signal_info.value                 = value;

        ZENGINE_VALIDATE_ASSERT(vkSignalSemaphore(m_device, &signal_info) == VK_SUCCESS, "Failed to signal Semaphore");
    }

    VkSemaphore Semaphore::GetHandle() const
    {
        return m_handle;
    }

    void Semaphore::SetState(SemaphoreState state)
    {
        m_semaphore_state = state;
    }

    SemaphoreState Semaphore::GetState() const
    {
        return m_semaphore_state;
    }
} // namespace ZEngine::Rendering::Primitives
