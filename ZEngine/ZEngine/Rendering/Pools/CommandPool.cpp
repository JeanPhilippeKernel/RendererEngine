#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Rendering/Pools/CommandPool.h>
#include <ZEngine/ZEngineDef.h>

using namespace ZEngine::Helpers;
namespace ZEngine::Rendering::Pools
{
    CommandPool::CommandPool(Hardwares::VulkanDevice* device, Rendering::QueueType type)
        : Device(device), QueueType(type){ZENGINE_VALIDATE_ASSERT(Initialize(device->LogicalDevice, device->GetQueue(type).FamilyIndex) == VK_SUCCESS, "Failed to create Command Pool")}

          CommandPool::~CommandPool()
    {
        Release();
    }

    VkResult CommandPool::Initialize(VkDevice device, uint32_t family)
    {
        if (!device || Handle)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const VkCommandPoolCreateInfo info = {
            .sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
            .queueFamilyIndex = family,
        };
        VkCommandPool  handle = VK_NULL_HANDLE;
        const VkResult result = vkCreateCommandPool(device, &info, nullptr, &handle);
        if (result == VK_SUCCESS)
        {
            m_device = device;
            Handle   = handle;
        }
        return result;
    }

    void CommandPool::Release()
    {
        if (!Handle)
        {
            return;
        }
        if (Device)
        {
            Device->QueueWait(QueueType);
        }
        vkDestroyCommandPool(m_device, Handle, nullptr);
        Handle   = VK_NULL_HANDLE;
        m_device = VK_NULL_HANDLE;
    }
} // namespace ZEngine::Rendering::Pools
