#pragma once
#include <ZEngine/Hardwares/AuxiliarySwapchain.h>
#include <ZEngine/Rendering/Textures/Texture.h>
#include <vulkan/vulkan.h>

namespace ZEngine::Rendering
{
    class RenderResourceManager;
}
namespace ZEngine::Hardwares
{
    struct VulkanDevice;
}

/// Test-only setup of the resource manager's render owner.
void ConfigureAuxiliaryZUITestResources(ZEngine::Rendering::RenderResourceManager& resources, ZEngine::Hardwares::VulkanDevice* device);
/// Test fixture calls this only after its graphics upload fence has signaled.
void MarkAuxiliaryZUITestUploadComplete(ZEngine::Rendering::RenderResourceManager& resources, ZEngine::Rendering::Textures::TextureHandle texture, uint32_t family);

/// Exercises the production ZUI shaders and draw payload on two swapchains.
void ValidateAuxiliaryZUIDraw(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, VkQueue queue, uint32_t graphics_family, VkFormat format, bool readback, bool dynamic_rendering, ZEngine::Hardwares::AuxiliarySwapchain& first, ZEngine::Hardwares::AuxiliarySwapchain& second);
