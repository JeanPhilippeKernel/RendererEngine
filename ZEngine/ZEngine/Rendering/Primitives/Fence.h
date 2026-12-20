#pragma once
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <vulkan/vulkan.h>

namespace ZEngine::Hardwares
{
    struct VulkanDevice;
}

namespace ZEngine::Rendering::Primitives
{
    enum class FenceState
    {
        Idle,
        Submitted,
        Undefined,
    };

    struct Fence
    {
        Fence() = default;
        Fence(Hardwares::VulkanDevice* const device, bool as_signaled = false);
        ~Fence();
        Fence(const Fence&)                              = delete;
        Fence&                   operator=(const Fence&) = delete;

        // Used by subsystems that retire their own GPU work before releasing the fence.
        [[nodiscard]] VkResult   Initialize(VkDevice device, bool as_signaled = false);
        [[nodiscard]] VkResult   GetStatus() const;
        [[nodiscard]] VkResult   WaitResult(uint64_t timeout) const;
        [[nodiscard]] VkResult   TryReset();
        void                     Release();

        Hardwares::VulkanDevice* Device = nullptr;
        bool                     IsSignaled();

        bool                     Wait(uint64_t timeout = 1000000000);
        void                     Reset();

        void                     SetState(FenceState state);
        FenceState               GetState() const;

        VkFence                  GetHandle() const;

    private:
        VkDevice   m_device = VK_NULL_HANDLE;
        FenceState m_fence_state{FenceState::Idle};
        VkFence    m_handle{VK_NULL_HANDLE};
        uint64_t   m_retirement_reservation = 0;
    };
} // namespace ZEngine::Rendering::Primitives
