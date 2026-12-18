#pragma once
#include <ZEngine/Rendering/ResourceTypes.h>
#include <ZEngine/ZEngineDef.h>
#include <vulkan/vulkan.h>
#include <deque>

namespace ZEngine::Hardwares
{
    struct VulkanDevice;
}

namespace ZEngine::Rendering::Pools
{
    struct CommandPool
    {
        Hardwares::VulkanDevice* Device = nullptr;

        CommandPool()                   = default;
        CommandPool(Hardwares::VulkanDevice* device, Rendering::QueueType type);
        ~CommandPool();
        CommandPool(const CommandPool&)                      = delete;
        CommandPool&           operator=(const CommandPool&) = delete;

        // Standalone pools are released after the caller retires their command buffers.
        [[nodiscard]] VkResult Initialize(VkDevice device, uint32_t family);
        void                   Release();

        VkCommandPool          Handle{VK_NULL_HANDLE};
        Rendering::QueueType   QueueType = Rendering::QueueType::GRAPHIC_QUEUE;

    private:
        VkDevice m_device = VK_NULL_HANDLE;
    };
} // namespace ZEngine::Rendering::Pools