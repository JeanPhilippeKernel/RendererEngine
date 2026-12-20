#pragma once
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <vulkan/vulkan.h>

namespace ZEngine::Hardwares
{
    struct VulkanDevice;
}

namespace ZEngine::Rendering::Primitives
{
    enum class SemaphoreState
    {
        Idle,
        Submitted,
        Undefined,
    };

    struct Semaphore
    {
        Semaphore() = default;
        Semaphore(Hardwares::VulkanDevice* const device, bool is_timeline = false);
        ~Semaphore();
        Semaphore(const Semaphore&)                          = delete;
        Semaphore&               operator=(const Semaphore&) = delete;

        // Used by subsystems that retire their own GPU work before releasing the semaphore.
        [[nodiscard]] VkResult   Initialize(VkDevice device, bool is_timeline = false);
        void                     Release();

        Hardwares::VulkanDevice* Device     = nullptr;
        bool                     IsTimeline = false;
        void                     Wait(const uint64_t value, const uint64_t timeout = UINT64_MAX);
        void                     Signal(const uint64_t value);
        VkSemaphore              GetHandle() const;

        void                     SetState(SemaphoreState state);
        SemaphoreState           GetState() const;

    private:
        SemaphoreState m_semaphore_state{SemaphoreState::Idle};
        VkDevice       m_device = VK_NULL_HANDLE;
        VkSemaphore    m_handle{VK_NULL_HANDLE};
        uint64_t       m_retirement_reservation = 0;
    };
} // namespace ZEngine::Rendering::Primitives
