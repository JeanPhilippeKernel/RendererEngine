#include "AuxiliaryZUITestSupport.h"
#include <GLFW/glfw3.h>
#include <ZEngine/Applications/ZUIOverlayMailbox.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <ZEngine/Rendering/Renderers/AuxiliaryZUIRenderSession.h>
#include <ZEngine/Rendering/Renderers/AuxiliaryZUIRenderer.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIFont.h>
#include <ZEngine/UI/ZUIWidgets.h>
#include <gtest/gtest.h>
#include <stb/stb_image_write.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <thread>
#include <vector>
#include "../Rendering/TestShaderCompiler.h"
#include "ZUIShaderSources.h"

using ZEngine::Core::Containers::FixedArray;

using ZEngine::Core::Memory::BufferImage;
using ZEngine::Core::Memory::BufferView;
using ZEngine::Core::Memory::GpuAllocator;
using ZEngine::Core::Memory::GpuMemoryDomain;
using ZEngine::Hardwares::AuxiliaryFrame;
using ZEngine::Hardwares::AuxiliarySwapchain;
using ZEngine::Rendering::Renderers::AuxiliaryZUIDescriptorSnapshot;
using ZEngine::Rendering::Renderers::AuxiliaryZUIFramePreparation;
using ZEngine::Rendering::Renderers::AuxiliaryZUIOverlayRead;
using ZEngine::Rendering::Renderers::AuxiliaryZUIOverlaySource;
using ZEngine::Rendering::Renderers::AuxiliaryZUIRenderer;
using ZEngine::Rendering::Renderers::AuxiliaryZUIRenderSession;
using ZEngine::Rendering::Renderers::AuxiliaryZUIRenderSessionConfig;
using ZEngine::Rendering::Renderers::AuxiliaryZUITextureDescriptor;
using ZEngine::Rendering::Renderers::AuxiliaryZUITextureLease;
using ZEngine::Rendering::Renderers::ZUIDrawPushConstant;
using ZEngine::Rendering::Renderers::ZUIPass;
using ZEngine::Rendering::Renderers::ZUIRenderPayload;

struct AuxiliaryZUITestState
{
    VkDevice                                                           Device             = VK_NULL_HANDLE;
    ZEngine::Helpers::Scope<GpuAllocator>                              Allocator          = {};
    FixedArray<AuxiliaryZUIRenderer, 2>                                Renderers          = {};
    FixedArray<AuxiliaryZUIDescriptorSnapshot, 2>                      Snapshots          = {};
    ZEngine::Helpers::Scope<AuxiliaryZUIRenderSession>                 Session            = {};
    FixedArray<ZEngine::Applications::ZUIOverlayMailbox, 2>            Mailboxes          = {};
    FixedArray<AuxiliaryFrame, 2>                                      Frames             = {};
    FixedArray<bool, 2>                                                Acquired           = {};
    FixedArray<uint32_t, 2>                                            LeaseReleases      = {};
    VkCommandPool                                                      CommandPool        = VK_NULL_HANDLE;
    VkRenderPass                                                       RenderPass         = VK_NULL_HANDLE;
    VkPipeline                                                         Pipeline           = VK_NULL_HANDLE;
    VkPipeline                                                         DynamicPipeline    = VK_NULL_HANDLE;
    bool                                                               UseDynamicPipeline = false;
    VkPipelineLayout                                                   PipelineLayout     = VK_NULL_HANDLE;
    VkDescriptorPool                                                   DescriptorPool     = VK_NULL_HANDLE;
    FixedArray<VkDescriptorSetLayout, 2>                               DescriptorLayouts  = {};
    FixedArray<VkDescriptorSet, 2>                                     DescriptorSets     = {};
    FixedArray<VkShaderModule, 2>                                      Shaders            = {};
    FixedArray<VkFramebuffer, 2>                                       Framebuffers       = {};
    VkFramebuffer                                                      CancelFramebuffer  = VK_NULL_HANDLE;
    VkSampler                                                          Sampler            = VK_NULL_HANDLE;
    VkFence                                                            UploadFence        = VK_NULL_HANDLE;
    BufferView                                                         Staging            = {};
    FixedArray<BufferView, 2>                                          Readbacks          = {};
    FixedArray<BufferImage, 2>                                         Atlases            = {};
    ZEngine::Core::Memory::MemoryManager                               Memory             = {};
    ZEngine::Helpers::Scope<ZEngine::Hardwares::VulkanDevice>          ResourceDevice     = {};
    ZEngine::Helpers::Scope<ZEngine::Rendering::RenderResourceManager> Resources          = {};
    FixedArray<ZEngine::Rendering::Textures::TextureHandle, 2>         Textures           = {};
    FixedArray<ZEngine::UI::ZUIFontAtlas, 2>                           Fonts              = {};
    FixedArray<FixedArray<AuxiliaryZUITextureLease::Pin, 2>, 2>        Pins               = {};
    FixedArray<FixedArray<AuxiliaryZUITextureLease::Pin, 2>, 3>        SessionPins        = {};
    FixedArray<FixedArray<uint32_t, 2>, 2>                             Slots              = {};
    FixedArray<FixedArray<AuxiliaryZUITextureDescriptor, 2>, 2>        Descriptors        = {};

    ~AuxiliaryZUITestState()
    {
        if (!Device)
        {
            return;
        }
        if (Session)
        {
            VkResult   result   = VK_NOT_READY;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (result == VK_NOT_READY && std::chrono::steady_clock::now() < deadline)
            {
                result = Session->TryShutdown();
                if (result == VK_NOT_READY)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            EXPECT_EQ(result, VK_SUCCESS);
            if (result == VK_SUCCESS)
            {
                Session.reset();
            }
        }
        for (uint32_t index = 0; index < Renderers.size(); ++index)
        {
            if (Acquired[index])
            {
                EXPECT_EQ(Renderers[index].Cancel(Frames[index]), VK_SUCCESS);
            }
            VkResult   result   = VK_NOT_READY;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (result == VK_NOT_READY && std::chrono::steady_clock::now() < deadline)
            {
                result = Renderers[index].TryShutdown();
                if (result == VK_NOT_READY)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            EXPECT_EQ(result, VK_SUCCESS);
            EXPECT_EQ(Snapshots[index].TryShutdown(), VK_SUCCESS);
        }
        // Test cleanup also handles an assertion during the initial upload.
        vkDeviceWaitIdle(Device);
        for (const auto framebuffer : Framebuffers)
        {
            if (framebuffer)
            {
                vkDestroyFramebuffer(Device, framebuffer, nullptr);
            }
        }
        if (CancelFramebuffer)
        {
            vkDestroyFramebuffer(Device, CancelFramebuffer, nullptr);
        }
        if (Pipeline)
        {
            vkDestroyPipeline(Device, Pipeline, nullptr);
        }
        if (DynamicPipeline)
        {
            vkDestroyPipeline(Device, DynamicPipeline, nullptr);
        }
        if (RenderPass)
        {
            vkDestroyRenderPass(Device, RenderPass, nullptr);
        }
        if (PipelineLayout)
        {
            vkDestroyPipelineLayout(Device, PipelineLayout, nullptr);
        }
        if (DescriptorPool)
        {
            vkDestroyDescriptorPool(Device, DescriptorPool, nullptr);
        }
        for (const auto layout : DescriptorLayouts)
        {
            if (layout)
            {
                vkDestroyDescriptorSetLayout(Device, layout, nullptr);
            }
        }
        for (const auto shader : Shaders)
        {
            if (shader)
            {
                vkDestroyShaderModule(Device, shader, nullptr);
            }
        }
        if (Sampler)
        {
            vkDestroySampler(Device, Sampler, nullptr);
        }
        if (UploadFence)
        {
            vkDestroyFence(Device, UploadFence, nullptr);
        }
        if (CommandPool)
        {
            vkDestroyCommandPool(Device, CommandPool, nullptr);
        }
        if (Allocator && Allocator->Allocator)
        {
            if (ResourceDevice)
            {
                for (const auto texture_handle : Textures)
                {
                    const auto* texture = ResourceDevice->GlobalTextures.Access(texture_handle);
                    auto*       image   = texture ? ResourceDevice->ImageBufferManager.Access(texture->BufferHandle) : nullptr;
                    if (image)
                    {
                        image->GetBuffer() = {};
                    }
                }
            }
            Resources.reset();
            ResourceDevice.reset();
            Allocator->FreeBuffer(Staging);
            for (auto& readback : Readbacks)
            {
                Allocator->FreeBuffer(readback);
            }
            for (auto& atlas : Atlases)
            {
                Allocator->FreeImage(atlas, Device);
            }
            Allocator->Shutdown();
        }
        Memory.Shutdown();
    }

    static void ReleaseLease(void* context)
    {
        ++*static_cast<uint32_t*>(context);
    }

    static VkResult ResolveNotReady(const ZEngine::Rendering::RenderResourceManager::TextureVersionSnapshot&, VkDescriptorImageInfo*, void*)
    {
        return VK_NOT_READY;
    }

    static bool BeginOverlay(void* context, AuxiliaryZUIOverlayRead* out)
    {
        auto*                                    mailbox = static_cast<ZEngine::Applications::ZUIOverlayMailbox*>(context);
        ZEngine::Applications::OverlayPayloadPtr payload = nullptr;
        uint32_t                                 slot    = 0;
        if (!out || !mailbox || !mailbox->BeginRead(payload, slot))
        {
            return false;
        }
        *out = {.Payload = &payload->ZUIOverlay, .FramebufferWidth = payload->FramebufferWidth, .FramebufferHeight = payload->FramebufferHeight, .Slot = slot};
        return true;
    }

    static bool EndOverlay(void* context, uint32_t slot)
    {
        auto* mailbox = static_cast<ZEngine::Applications::ZUIOverlayMailbox*>(context);
        if (!mailbox || !mailbox->EndRead(slot))
        {
            return false;
        }
        mailbox->NotifyFrameComplete();
        return true;
    }

    bool PublishOverlay(uint32_t index, const ZUIRenderPayload& payload, VkExtent2D extent)
    {
        ZEngine::Applications::OverlayPayloadPtr target = nullptr;
        uint32_t                                 slot   = 0;
        if (!Mailboxes[index].BeginWrite(target, slot))
        {
            return false;
        }
        target->ZUIOverlay        = payload;
        target->FramebufferWidth  = extent.width;
        target->FramebufferHeight = extent.height;
        return Mailboxes[index].Publish(slot);
    }

    static VkResult PrepareSession(void* context, uint32_t slot, AuxiliaryZUIFramePreparation* output)
    {
        auto& state = *static_cast<AuxiliaryZUITestState*>(context);
        if (!output || slot >= state.SessionPins.size())
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        *output = {.Resources = state.Resources.get(), .Pins = state.SessionPins[slot], .ScratchSlots = state.Slots[0], .ScratchDescriptors = state.Descriptors[0], .MutableSampler = state.Sampler, .Pipeline = state.UseDynamicPipeline ? state.DynamicPipeline : state.Pipeline, .Layout = state.PipelineLayout, .EmptySet = state.DescriptorSets[0], .Release = &ReleaseLease, .ReleaseContext = &state.LeaseReleases[0]};
        return VK_SUCCESS;
    }

    static VkResult PrepareSessionNotReady(void* context, uint32_t slot, AuxiliaryZUIFramePreparation* output)
    {
        const VkResult result = PrepareSession(context, slot, output);
        if (result == VK_SUCCESS)
        {
            output->Resolve = &ResolveNotReady;
        }
        return result;
    }
};

void ValidateAuxiliaryZUIDraw(VkInstance instance, VkPhysicalDevice physical_device, VkDevice device, VkQueue queue, uint32_t graphics_family, VkFormat format, bool readback, bool dynamic_rendering, AuxiliarySwapchain& first, AuxiliarySwapchain& second)
{
    AuxiliaryZUITestState state = {};
    state.Device                = device;
    state.Memory.Initialize(ZMega(24), {});
    state.Allocator = ZEngine::Helpers::CreateScope<GpuAllocator>();
    state.Allocator->Initialize(physical_device, device, instance, false, false);
    ASSERT_NE(state.Allocator->Allocator, nullptr);

    VkCommandPoolCreateInfo pool = {};
    pool.sType                   = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.queueFamilyIndex        = graphics_family;
    ASSERT_EQ(vkCreateCommandPool(device, &pool, nullptr, &state.CommandPool), VK_SUCCESS);
    VkCommandBufferAllocateInfo allocation = {};
    allocation.sType                       = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocation.commandPool                 = state.CommandPool;
    allocation.level                       = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocation.commandBufferCount          = 4;
    VkCommandBuffer commands[4]            = {};
    ASSERT_EQ(vkAllocateCommandBuffers(device, &allocation, commands), VK_SUCCESS);

    VkImageCreateInfo image = {};
    image.sType             = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType         = VK_IMAGE_TYPE_2D;
    image.format            = VK_FORMAT_R8G8B8A8_UNORM;
    image.extent            = {1, 1, 1};
    image.mipLevels         = 1;
    image.arrayLayers       = 1;
    image.samples           = VK_SAMPLE_COUNT_1_BIT;
    image.tiling            = VK_IMAGE_TILING_OPTIMAL;
    image.usage             = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    image.sharingMode       = VK_SHARING_MODE_EXCLUSIVE;
    image.initialLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult status         = VK_SUCCESS;
    for (auto& atlas : state.Atlases)
    {
        atlas = state.Allocator->TryAllocateImage(image, GpuMemoryDomain::DeviceTexture, device, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_VIEW_TYPE_2D, 1, "AuxiliaryZUITestAtlas", &status);
        ASSERT_TRUE(atlas);
    }
    state.Staging = state.Allocator->TryAllocateBuffer(8, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, GpuMemoryDomain::HostStaging, "AuxiliaryZUITestAtlasUpload", &status);
    ASSERT_TRUE(state.Staging);
    const uint8_t pixels[] = {255, 255, 255, 255, 255, 255, 0, 255};
    ASSERT_TRUE(state.Allocator->WriteHostBuffer(state.Staging, pixels, sizeof(pixels)));
    VkCommandBufferBeginInfo begin = {};
    begin.sType                    = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags                    = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    ASSERT_EQ(vkBeginCommandBuffer(commands[0], &begin), VK_SUCCESS);
    VkImageMemoryBarrier barrier        = {};
    barrier.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout                   = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.layerCount = 1;
    barrier.dstAccessMask               = VK_ACCESS_TRANSFER_WRITE_BIT;
    VkBufferImageCopy copy              = {};
    copy.imageSubresource.aspectMask    = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount    = 1;
    copy.imageExtent                    = {1, 1, 1};
    for (uint32_t index = 0; index < state.Atlases.size(); ++index)
    {
        barrier.image         = state.Atlases[index].Handle;
        barrier.oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(commands[0], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        copy.bufferOffset = index * 4;
        vkCmdCopyBufferToImage(commands[0], state.Staging.Handle, state.Atlases[index].Handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(commands[0], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    }
    ASSERT_EQ(vkEndCommandBuffer(commands[0]), VK_SUCCESS);
    VkFenceCreateInfo fence = {};
    fence.sType             = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    ASSERT_EQ(vkCreateFence(device, &fence, nullptr, &state.UploadFence), VK_SUCCESS);
    VkSubmitInfo upload       = {};
    upload.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    upload.commandBufferCount = 1;
    upload.pCommandBuffers    = &commands[0];
    ASSERT_EQ(vkQueueSubmit(queue, 1, &upload, state.UploadFence), VK_SUCCESS);
    ASSERT_EQ(vkWaitForFences(device, 1, &state.UploadFence, VK_TRUE, 5'000'000'000), VK_SUCCESS);

    state.ResourceDevice                     = ZEngine::Helpers::CreateScope<ZEngine::Hardwares::VulkanDevice>();
    state.Resources                          = ZEngine::Helpers::CreateScope<ZEngine::Rendering::RenderResourceManager>();
    state.ResourceDevice->Arena              = &state.Memory.MainArena;
    state.ResourceDevice->LogicalDevice      = device;
    state.ResourceDevice->GraphicFamilyIndex = graphics_family;
    state.ResourceDevice->MaxGlobalTexture   = 2;
    state.ResourceDevice->GlobalTextures.Initialize(&state.Memory.MainArena, 2);
    state.ResourceDevice->ImageBufferManager.Initialize(&state.Memory.MainArena, 2);
    ConfigureAuxiliaryZUITestResources(*state.Resources, state.ResourceDevice.get());
    for (uint32_t index = 0; index < state.Textures.size(); ++index)
    {
        state.Textures[index] = state.ResourceDevice->GlobalTextures.Create();
        auto* texture         = state.ResourceDevice->GlobalTextures.Access(state.Textures[index]);
        ASSERT_NE(texture, nullptr);
        texture->Width = texture->Height = 1;
        texture->BufferHandle            = state.ResourceDevice->ImageBufferManager.Create();
        auto* buffer                     = state.ResourceDevice->ImageBufferManager.Access(texture->BufferHandle);
        ASSERT_NE(buffer, nullptr);
        buffer->GetBuffer()       = state.Atlases[index];
        buffer->Layout            = ZEngine::Rendering::Specifications::ImageLayout::SHADER_READ_ONLY_OPTIMAL;
        state.Fonts[index].Handle = state.Textures[index];
        auto pin                  = state.Resources->PinTextureVersion(state.Textures[index]);
        ASSERT_TRUE(pin);
        VkDescriptorImageInfo info = {};
        EXPECT_EQ(state.Resources->ResolveAuxiliaryTexture(pin, &info), VK_ERROR_INITIALIZATION_FAILED);
        MarkAuxiliaryZUITestUploadComplete(*state.Resources, state.Textures[index], graphics_family);
        EXPECT_EQ(state.Resources->ResolveAuxiliaryTexture(pin, &info), VK_SUCCESS);
    }

    VkSamplerCreateInfo sampler = {};
    sampler.sType               = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter           = VK_FILTER_LINEAR;
    sampler.minFilter           = VK_FILTER_LINEAR;
    sampler.mipmapMode          = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler.addressModeU        = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeV        = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.addressModeW        = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler.maxLod              = 1.f;
    ASSERT_EQ(vkCreateSampler(device, &sampler, nullptr, &state.Sampler), VK_SUCCESS);
    VkDescriptorSetLayoutCreateInfo empty_layout = {};
    empty_layout.sType                           = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    ASSERT_EQ(vkCreateDescriptorSetLayout(device, &empty_layout, nullptr, &state.DescriptorLayouts[0]), VK_SUCCESS);
    VkDescriptorSetLayoutBinding bindings[2]       = {};
    bindings[0].binding                            = 0;
    bindings[0].descriptorType                     = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[0].descriptorCount                    = 2;
    bindings[0].stageFlags                         = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding                            = 2;
    bindings[1].descriptorType                     = VK_DESCRIPTOR_TYPE_SAMPLER;
    bindings[1].descriptorCount                    = 1;
    bindings[1].stageFlags                         = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo texture_layout = {};
    texture_layout.sType                           = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    texture_layout.bindingCount                    = 2;
    texture_layout.pBindings                       = bindings;
    ASSERT_EQ(vkCreateDescriptorSetLayout(device, &texture_layout, nullptr, &state.DescriptorLayouts[1]), VK_SUCCESS);
    const VkDescriptorPoolSize pool_sizes[] = {
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2},
        {      VK_DESCRIPTOR_TYPE_SAMPLER, 1}
    };
    VkDescriptorPoolCreateInfo pool_info = {};
    pool_info.sType                      = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.maxSets                    = 2;
    pool_info.poolSizeCount              = 2;
    pool_info.pPoolSizes                 = pool_sizes;
    ASSERT_EQ(vkCreateDescriptorPool(device, &pool_info, nullptr, &state.DescriptorPool), VK_SUCCESS);
    VkDescriptorSetAllocateInfo descriptor_allocation = {};
    descriptor_allocation.sType                       = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    descriptor_allocation.descriptorPool              = state.DescriptorPool;
    descriptor_allocation.descriptorSetCount          = 2;
    descriptor_allocation.pSetLayouts                 = state.DescriptorLayouts.data();
    ASSERT_EQ(vkAllocateDescriptorSets(device, &descriptor_allocation, state.DescriptorSets.data()), VK_SUCCESS);
    VkDescriptorImageInfo sampled  = {};
    sampled.imageView              = state.Atlases[0].ViewHandle;
    sampled.imageLayout            = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkDescriptorImageInfo sampling = {};
    sampling.sampler               = state.Sampler;
    VkWriteDescriptorSet writes[2] = {};
    writes[0].sType                = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet               = state.DescriptorSets[1];
    writes[0].dstBinding           = 0;
    writes[0].descriptorCount      = 1;
    writes[0].descriptorType       = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[0].pImageInfo           = &sampled;
    writes[1].sType                = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet               = state.DescriptorSets[1];
    writes[1].dstBinding           = 2;
    writes[1].descriptorCount      = 1;
    writes[1].descriptorType       = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[1].pImageInfo           = &sampling;
    vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);

    FixedArray<AuxiliaryZUITextureDescriptor, 2> textures = {};
    for (uint32_t index = 0; index < state.Snapshots.size(); ++index)
    {
        auto& snapshot                  = state.Snapshots[index];
        textures[index]                 = {.Index = 0, .Image = sampled};
        textures[index].Image.imageView = state.Atlases[index].ViewHandle;
        ASSERT_EQ(snapshot.Initialize(device, state.DescriptorLayouts[1], 2, 1, false, false), VK_SUCCESS);
        EXPECT_EQ(snapshot.Prepare({}, state.Sampler), VK_ERROR_INITIALIZATION_FAILED);
        auto invalid_texture            = textures[index];
        invalid_texture.Image.imageView = VK_NULL_HANDLE;
        EXPECT_EQ(snapshot.Prepare(std::span(&invalid_texture, 1), state.Sampler), VK_ERROR_INITIALIZATION_FAILED);
        const AuxiliaryZUITextureDescriptor complete[] = {
            textures[index], {.Index = 1, .Image = textures[index].Image}
        };
        ASSERT_EQ(snapshot.Prepare(complete, state.Sampler), VK_SUCCESS);
        EXPECT_EQ(snapshot.Prepare(complete, state.Sampler), VK_ERROR_INITIALIZATION_FAILED);
        ASSERT_EQ(snapshot.Discard(), VK_SUCCESS);
    }
    ASSERT_NE(state.Snapshots[0].DescriptorSet(), state.Snapshots[1].DescriptorSet());

    ZEngine::Tests::GlslangLifetime compiler = {};
    ASSERT_TRUE(compiler.Ready);
    std::vector<uint32_t> binaries[2]{};
    ASSERT_TRUE(ZEngine::Tests::CompileShaderStage(ZEngine::Tests::ZUIShaders::Vertex, sizeof(ZEngine::Tests::ZUIShaders::Vertex) - 1, EShLangVertex, binaries[0]));
    ASSERT_TRUE(ZEngine::Tests::CompileShaderStage(ZEngine::Tests::ZUIShaders::Fragment, sizeof(ZEngine::Tests::ZUIShaders::Fragment) - 1, EShLangFragment, binaries[1]));
    VkPipelineShaderStageCreateInfo stages[2] = {};
    for (uint32_t index = 0; index < 2; ++index)
    {
        VkShaderModuleCreateInfo shader = {};
        shader.sType                    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        shader.codeSize                 = binaries[index].size() * sizeof(uint32_t);
        shader.pCode                    = binaries[index].data();
        ASSERT_EQ(vkCreateShaderModule(device, &shader, nullptr, &state.Shaders[index]), VK_SUCCESS);
        stages[index].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[index].stage  = index == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[index].module = state.Shaders[index];
        stages[index].pName  = "main";
    }
    const VkPushConstantRange  push_range      = {VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(ZUIDrawPushConstant)};
    VkPipelineLayoutCreateInfo pipeline_layout = {};
    pipeline_layout.sType                      = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipeline_layout.setLayoutCount             = 2;
    pipeline_layout.pSetLayouts                = state.DescriptorLayouts.data();
    pipeline_layout.pushConstantRangeCount     = 1;
    pipeline_layout.pPushConstantRanges        = &push_range;
    ASSERT_EQ(vkCreatePipelineLayout(device, &pipeline_layout, nullptr, &state.PipelineLayout), VK_SUCCESS);

    VkAttachmentDescription attachment          = {};
    attachment.format                           = format;
    attachment.samples                          = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp                           = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp                          = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp                    = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp                   = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout                    = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout                      = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    const VkAttachmentReference color_reference = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription        subpass         = {};
    subpass.pipelineBindPoint                   = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount                = 1;
    subpass.pColorAttachments                   = &color_reference;
    VkRenderPassCreateInfo render_pass          = {};
    render_pass.sType                           = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    render_pass.attachmentCount                 = 1;
    render_pass.pAttachments                    = &attachment;
    render_pass.subpassCount                    = 1;
    render_pass.pSubpasses                      = &subpass;
    ASSERT_EQ(vkCreateRenderPass(device, &render_pass, nullptr, &state.RenderPass), VK_SUCCESS);

    const VkVertexInputBindingDescription   vertex_binding = {0, sizeof(ZEngine::UI::ZUIDrawVtx), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attributes[]   = {
        {0, 0,  VK_FORMAT_R32G32_SFLOAT, offsetof(ZEngine::UI::ZUIDrawVtx,   x)},
        {1, 0,  VK_FORMAT_R32G32_SFLOAT, offsetof(ZEngine::UI::ZUIDrawVtx,   u)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ZEngine::UI::ZUIDrawVtx, col)},
    };
    VkPipelineVertexInputStateCreateInfo vertex       = {};
    vertex.sType                                      = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex.vertexBindingDescriptionCount              = 1;
    vertex.pVertexBindingDescriptions                 = &vertex_binding;
    vertex.vertexAttributeDescriptionCount            = 3;
    vertex.pVertexAttributeDescriptions               = attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly   = {};
    assembly.sType                                    = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology                                 = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport        = {};
    viewport.sType                                    = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount                            = 1;
    viewport.scissorCount                             = 1;
    VkPipelineRasterizationStateCreateInfo raster     = {};
    raster.sType                                      = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode                                = VK_POLYGON_MODE_FILL;
    raster.cullMode                                   = VK_CULL_MODE_NONE;
    raster.frontFace                                  = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth                                  = 1.f;
    VkPipelineMultisampleStateCreateInfo multisample  = {};
    multisample.sType                                 = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    multisample.rasterizationSamples                  = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend         = {};
    blend.blendEnable                                 = VK_TRUE;
    blend.srcColorBlendFactor                         = VK_BLEND_FACTOR_SRC_ALPHA;
    blend.dstColorBlendFactor                         = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.colorBlendOp                                = VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor                         = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor                         = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alphaBlendOp                                = VK_BLEND_OP_ADD;
    blend.colorWriteMask                              = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo color         = {};
    color.sType                                       = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    color.attachmentCount                             = 1;
    color.pAttachments                                = &blend;
    const VkDynamicState             dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic          = {};
    dynamic.sType                                     = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount                         = 2;
    dynamic.pDynamicStates                            = dynamic_states;
    VkGraphicsPipelineCreateInfo pipeline             = {};
    pipeline.sType                                    = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipeline.stageCount                               = 2;
    pipeline.pStages                                  = stages;
    pipeline.pVertexInputState                        = &vertex;
    pipeline.pInputAssemblyState                      = &assembly;
    pipeline.pViewportState                           = &viewport;
    pipeline.pRasterizationState                      = &raster;
    pipeline.pMultisampleState                        = &multisample;
    pipeline.pColorBlendState                         = &color;
    pipeline.pDynamicState                            = &dynamic;
    pipeline.layout                                   = state.PipelineLayout;
    pipeline.renderPass                               = state.RenderPass;
    ASSERT_EQ(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &state.Pipeline), VK_SUCCESS);
    if (dynamic_rendering)
    {
        VkPipelineRenderingCreateInfo rendering = {};
        rendering.sType                         = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        rendering.colorAttachmentCount          = 1;
        rendering.pColorAttachmentFormats       = &format;
        pipeline.pNext                          = &rendering;
        pipeline.renderPass                     = VK_NULL_HANDLE;
        ASSERT_EQ(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &state.DynamicPipeline), VK_SUCCESS);
    }

    auto&                                  memory   = state.Memory;
    auto                                   contexts = ZEngine::Helpers::CreateScope<FixedArray<ZEngine::UI::ZUIContext, 2>>();
    ZEngine::Core::Memory::ArenaAllocator  payload_arena0;
    ZEngine::Core::Memory::ArenaAllocator  payload_arena1;
    ZEngine::Core::Memory::ArenaAllocator* payload_arenas[] = {&payload_arena0, &payload_arena1};
    ZUIRenderPayload                       payloads[2]      = {};
    ZUIPass                                payload_builder  = {};
    for (uint32_t index = 0; index < 2; ++index)
    {
        auto& context = (*contexts)[index];
        ZEngine::UI::ZUIContextInit(&context, &memory.MainArena, ZMega(2), ZMega(1), 128, 128);
        memory.MainArena.CreateSubArena(ZMega(3), payload_arenas[index], "AuxiliaryZUITestPayload");
        context.ScreenW = 128;
        context.ScreenH = 96;
        context.Atlas   = &state.Fonts[index];
        ZEngine::UI::ZUIBeginFrame(&context, 1.f / 60.f);
        auto* root  = ZEngine::UI::ZUIBeginColumn(&context, "root", ZEngine::UI::ZPx(128.f), ZEngine::UI::ZPx(96.f));
        root->Flags = root->Flags | ZEngine::UI::ZUI_DrawBackground;
        ZEngine::UI::ZUIBoxSetColor(root, 0.08f, 0.08f, 0.1f, 1.f);
        auto* card  = ZEngine::UI::ZUIBeginColumn(&context, "card", ZEngine::UI::ZPx(90.f), ZEngine::UI::ZPx(60.f));
        card->Flags = card->Flags | ZEngine::UI::ZUI_DrawBackground;
        ZEngine::UI::ZUIBoxSetColor(card, index == 0 ? 0.9f : 0.1f, index == 0 ? 0.15f : 0.75f, 0.2f, 1.f);
        ZEngine::UI::ZUIEndColumn(&context);
        ZEngine::UI::ZUIEndColumn(&context);
        ZEngine::UI::ZUIEndFrame(&context);
        payload_builder.PreparePayload(&context, &payloads[index], payload_arenas[index]);
        ASSERT_GT(payloads[index].VtxCount, 0u);
        ASSERT_GT(payloads[index].IdxCount, 0u);
        EXPECT_EQ(state.Snapshots[index].PrepareRetained(*state.Resources, payloads[index], state.Pins[index], state.Slots[index], state.Descriptors[index], &AuxiliaryZUITestState::ResolveNotReady, nullptr, state.Sampler), VK_NOT_READY);
        EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
        ASSERT_EQ(state.Snapshots[index].PrepareRetained(*state.Resources, payloads[index], state.Pins[index], state.Slots[index], state.Descriptors[index], nullptr, nullptr, state.Sampler), VK_SUCCESS);
        ASSERT_EQ(state.Snapshots[index].Discard(), VK_SUCCESS);
        EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
        ASSERT_EQ(state.Snapshots[index].PrepareRetained(*state.Resources, payloads[index], state.Pins[index], state.Slots[index], state.Descriptors[index], nullptr, nullptr, state.Sampler), VK_SUCCESS);
        EXPECT_TRUE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
    }
    AuxiliarySwapchain* swapchains[] = {&first, &second};
    for (uint32_t index = 0; index < 2; ++index)
    {
        ASSERT_EQ(state.Renderers[index].Initialize(state.Allocator.get(), device, queue, swapchains[index], true), VK_SUCCESS);
        VkResult   acquired = VK_NOT_READY;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (acquired == VK_NOT_READY && std::chrono::steady_clock::now() < deadline)
        {
            acquired = state.Renderers[index].TryAcquire(&state.Frames[index]);
            if (acquired == VK_NOT_READY)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        ASSERT_TRUE(acquired == VK_SUCCESS || acquired == VK_SUBOPTIMAL_KHR);
        state.Acquired[index]    = true;
        const VkImageView view   = swapchains[index]->ImageView(state.Frames[index].ImageIndex);
        const auto        extent = swapchains[index]->Extent();
        if (readback)
        {
            const VkDeviceSize bytes = static_cast<VkDeviceSize>(extent.width) * extent.height * 4;
            ASSERT_GT(bytes, 0u);
            ASSERT_LE(bytes, ZMega(32));
            state.Readbacks[index] = state.Allocator->TryAllocateBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, GpuMemoryDomain::HostReadback, "AuxiliaryZUITestReadback", &status);
            ASSERT_TRUE(state.Readbacks[index]);
        }
        VkFramebufferCreateInfo framebuffer = {};
        framebuffer.sType                   = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        framebuffer.renderPass              = state.RenderPass;
        framebuffer.attachmentCount         = 1;
        framebuffer.pAttachments            = &view;
        framebuffer.width                   = extent.width;
        framebuffer.height                  = extent.height;
        framebuffer.layers                  = 1;
        ASSERT_EQ(vkCreateFramebuffer(device, &framebuffer, nullptr, &state.Framebuffers[index]), VK_SUCCESS);
        ASSERT_EQ(vkBeginCommandBuffer(commands[index + 1], &begin), VK_SUCCESS);
        VkClearValue clear                 = {};
        clear.color.float32[3]             = 1.f;
        VkRenderPassBeginInfo render_begin = {};
        render_begin.sType                 = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        render_begin.renderPass            = state.RenderPass;
        render_begin.framebuffer           = state.Framebuffers[index];
        render_begin.renderArea.extent     = extent;
        render_begin.clearValueCount       = 1;
        render_begin.pClearValues          = &clear;
        vkCmdBeginRenderPass(commands[index + 1], &render_begin, VK_SUBPASS_CONTENTS_INLINE);
        ZEngine::Hardwares::CommandBuffer recording(commands[index + 1]);
        auto                              stale_payload = payloads[index];
        auto                              stale_command = payloads[index].Cmds[0];
        stale_command.ElemCount                         = 6;
        ++stale_command.TextureGeneration;
        stale_payload.Cmds     = &stale_command;
        stale_payload.CmdCount = 1;
        EXPECT_EQ(state.Snapshots[index].Record(state.Renderers[index], state.Frames[index], recording, stale_payload, state.Pipeline, state.PipelineLayout, state.DescriptorSets[0], &AuxiliaryZUITestState::ReleaseLease, &state.LeaseReleases[index]), VK_ERROR_INITIALIZATION_FAILED);
        auto missing_descriptor     = payloads[index];
        auto missing_command        = payloads[index].Cmds[0];
        missing_command.TexIdx      = 2;
        missing_command.ElemCount   = 6;
        missing_descriptor.Cmds     = &missing_command;
        missing_descriptor.CmdCount = 1;
        EXPECT_EQ(state.Snapshots[index].Record(state.Renderers[index], state.Frames[index], recording, missing_descriptor, state.Pipeline, state.PipelineLayout, state.DescriptorSets[0], &AuxiliaryZUITestState::ReleaseLease, &state.LeaseReleases[index]), VK_ERROR_INITIALIZATION_FAILED);
        auto     invalid   = payloads[index];
        uint16_t bad_index = UINT16_MAX;
        invalid.Idx        = &bad_index;
        invalid.IdxCount   = 1;
        EXPECT_EQ(state.Snapshots[index].Record(state.Renderers[index], state.Frames[index], recording, invalid, state.Pipeline, state.PipelineLayout, state.DescriptorSets[0], &AuxiliaryZUITestState::ReleaseLease, &state.LeaseReleases[index]), VK_ERROR_INITIALIZATION_FAILED);
        EXPECT_EQ(state.LeaseReleases[index], 0u);
        ASSERT_EQ(state.Snapshots[index].Discard(), VK_SUCCESS);
        const AuxiliaryZUIOverlaySource source      = {.Context = &state.Mailboxes[index], .Begin = &AuxiliaryZUITestState::BeginOverlay, .End = &AuxiliaryZUITestState::EndOverlay};
        AuxiliaryZUIFramePreparation    preparation = {.Resources = state.Resources.get(), .Pins = state.Pins[index], .ScratchSlots = state.Slots[index], .ScratchDescriptors = state.Descriptors[index], .MutableSampler = state.Sampler, .Pipeline = state.Pipeline, .Layout = state.PipelineLayout, .EmptySet = state.DescriptorSets[0], .Release = &AuxiliaryZUITestState::ReleaseLease, .ReleaseContext = &state.LeaseReleases[index]};
        bool                            recorded    = true;
        EXPECT_EQ(state.Snapshots[index].RecordNext(source, state.Renderers[index], state.Frames[index], recording, extent, preparation, &recorded), VK_NOT_READY);
        EXPECT_FALSE(recorded);
        ASSERT_TRUE(state.PublishOverlay(index, payloads[index], {extent.width + 1, extent.height}));
        EXPECT_EQ(state.Snapshots[index].RecordNext(source, state.Renderers[index], state.Frames[index], recording, extent, preparation, &recorded), VK_ERROR_OUT_OF_DATE_KHR);
        EXPECT_FALSE(recorded);
        ASSERT_TRUE(state.PublishOverlay(index, payloads[index], extent));
        preparation.Resolve = &AuxiliaryZUITestState::ResolveNotReady;
        EXPECT_EQ(state.Snapshots[index].RecordNext(source, state.Renderers[index], state.Frames[index], recording, extent, preparation, &recorded), VK_NOT_READY);
        EXPECT_FALSE(recorded);
        EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
        ASSERT_TRUE(state.PublishOverlay(index, payloads[index], extent));
        preparation.Resolve = nullptr;
        ASSERT_EQ(state.Snapshots[index].RecordNext(source, state.Renderers[index], state.Frames[index], recording, extent, preparation, &recorded), VK_SUCCESS);
        EXPECT_TRUE(recorded);
        EXPECT_TRUE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
        EXPECT_EQ(state.Snapshots[index].Prepare(std::span(&textures[index], 1), state.Sampler), VK_ERROR_INITIALIZATION_FAILED);
        EXPECT_EQ(state.Snapshots[index].TryShutdown(), VK_NOT_READY);
        // GPU geometry owns a copy, so the producer can reuse its CPU arena.
        payload_arenas[index]->Clear();
        vkCmdEndRenderPass(commands[index + 1]);
        if (readback)
        {
            VkImageMemoryBarrier to_copy        = {};
            to_copy.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            to_copy.srcAccessMask               = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            to_copy.dstAccessMask               = VK_ACCESS_TRANSFER_READ_BIT;
            to_copy.oldLayout                   = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            to_copy.newLayout                   = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            to_copy.srcQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
            to_copy.dstQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
            to_copy.image                       = swapchains[index]->Image(state.Frames[index].ImageIndex);
            to_copy.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            to_copy.subresourceRange.levelCount = 1;
            to_copy.subresourceRange.layerCount = 1;
            vkCmdPipelineBarrier(commands[index + 1], VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_copy);
            VkBufferImageCopy read           = {};
            read.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            read.imageSubresource.layerCount = 1;
            read.imageExtent                 = {extent.width, extent.height, 1};
            vkCmdCopyImageToBuffer(commands[index + 1], to_copy.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, state.Readbacks[index].Handle, 1, &read);
            VkImageMemoryBarrier to_present = to_copy;
            to_present.srcAccessMask        = VK_ACCESS_TRANSFER_READ_BIT;
            to_present.dstAccessMask        = 0;
            to_present.oldLayout            = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            to_present.newLayout            = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
            VkBufferMemoryBarrier to_host   = {};
            to_host.sType                   = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            to_host.srcAccessMask           = VK_ACCESS_TRANSFER_WRITE_BIT;
            to_host.dstAccessMask           = VK_ACCESS_HOST_READ_BIT;
            to_host.srcQueueFamilyIndex     = VK_QUEUE_FAMILY_IGNORED;
            to_host.dstQueueFamilyIndex     = VK_QUEUE_FAMILY_IGNORED;
            to_host.buffer                  = state.Readbacks[index].Handle;
            to_host.size                    = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(commands[index + 1], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 1, &to_host, 1, &to_present);
        }
        ASSERT_EQ(vkEndCommandBuffer(commands[index + 1]), VK_SUCCESS);
        bool           submitted = false;
        const VkResult presented = state.Renderers[index].SubmitAndPresent(state.Frames[index], recording, &submitted);
        state.Acquired[index]    = !submitted;
        ASSERT_TRUE(presented == VK_SUCCESS || presented == VK_SUBOPTIMAL_KHR);
        ASSERT_TRUE(submitted);
        EXPECT_EQ(state.LeaseReleases[index], 0u);
    }
    if (std::getenv("ZENGINE_AUXILIARY_ZUI_VISUAL_TEST"))
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(50);
        while (std::chrono::steady_clock::now() < deadline)
        {
            glfwPollEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    for (uint32_t index = 0; index < 2; ++index)
    {
        VkResult   retired  = VK_NOT_READY;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (retired == VK_NOT_READY && std::chrono::steady_clock::now() < deadline)
        {
            retired = state.Renderers[index].PollFrame(state.Frames[index]);
            if (retired == VK_NOT_READY)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        ASSERT_EQ(retired, VK_SUCCESS);
        EXPECT_EQ(state.LeaseReleases[index], 1u);
        EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
        if (index == 0)
        {
            EXPECT_EQ(state.LeaseReleases[1], 0u);
        }
        if (readback)
        {
            const auto extent = swapchains[index]->Extent();
            ASSERT_TRUE(state.Allocator->InvalidateAllocation(state.Readbacks[index].Allocation, 0, VK_WHOLE_SIZE));
            const auto* pixels = static_cast<const uint8_t*>(state.Readbacks[index].MappedData);
            ASSERT_NE(pixels, nullptr);
            const bool     bgra  = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
            const uint32_t x     = extent.width * 30 / 128;
            const uint32_t y     = extent.height * 30 / 96;
            const size_t   pixel = (static_cast<size_t>(y) * extent.width + x) * 4;
            const uint8_t  red   = pixels[pixel + (bgra ? 2 : 0)];
            const uint8_t  green = pixels[pixel + 1];
            const uint8_t  blue  = pixels[pixel + (bgra ? 0 : 2)];
            if (index == 0)
            {
                EXPECT_GT(red, green + 50);
                EXPECT_GT(red, blue + 50);
                EXPECT_GT(blue, 20);
            }
            else
            {
                EXPECT_GT(green, red + 50);
                EXPECT_GT(green, blue + 50);
                EXPECT_LT(blue, 10);
            }
            if (cstring evidence = std::getenv("ZENGINE_AUXILIARY_ZUI_EVIDENCE_DIR"))
            {
                std::vector<uint8_t> rgba(static_cast<size_t>(extent.width) * extent.height * 4);
                for (size_t offset = 0; offset < rgba.size(); offset += 4)
                {
                    rgba[offset]     = pixels[offset + (bgra ? 2 : 0)];
                    rgba[offset + 1] = pixels[offset + 1];
                    rgba[offset + 2] = pixels[offset + (bgra ? 0 : 2)];
                    rgba[offset + 3] = pixels[offset + 3];
                }
                std::error_code error = {};
                std::filesystem::create_directories(evidence, error);
                ASSERT_FALSE(error);
                const auto path = std::filesystem::path(evidence) / (index == 0 ? "first.png" : "second.png");
                EXPECT_NE(stbi_write_png(path.string().c_str(), static_cast<int>(extent.width), static_cast<int>(extent.height), 4, rgba.data(), static_cast<int>(extent.width * 4)), 0);
            }
        }
        if (index == 0)
        {
            payload_builder.PreparePayload(&(*contexts)[index], &payloads[index], payload_arenas[index]);
            const auto previous         = state.Frames[index];
            VkResult   acquired         = VK_NOT_READY;
            const auto acquire_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (acquired == VK_NOT_READY && std::chrono::steady_clock::now() < acquire_deadline)
            {
                acquired = state.Renderers[index].TryAcquire(&state.Frames[index]);
                if (acquired == VK_NOT_READY)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            ASSERT_TRUE(acquired == VK_SUCCESS || acquired == VK_SUBOPTIMAL_KHR);
            state.Acquired[index] = true;
            EXPECT_EQ(state.Renderers[index].Cancel(previous), VK_ERROR_INITIALIZATION_FAILED);
            const auto              extent      = swapchains[index]->Extent();
            const VkImageView       view        = swapchains[index]->ImageView(state.Frames[index].ImageIndex);
            VkFramebufferCreateInfo framebuffer = {};
            framebuffer.sType                   = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
            framebuffer.renderPass              = state.RenderPass;
            framebuffer.attachmentCount         = 1;
            framebuffer.pAttachments            = &view;
            framebuffer.width                   = extent.width;
            framebuffer.height                  = extent.height;
            framebuffer.layers                  = 1;
            ASSERT_EQ(vkCreateFramebuffer(device, &framebuffer, nullptr, &state.CancelFramebuffer), VK_SUCCESS);
            ASSERT_EQ(vkBeginCommandBuffer(commands[3], &begin), VK_SUCCESS);
            VkClearValue clear                 = {};
            clear.color.float32[3]             = 1.f;
            VkRenderPassBeginInfo render_begin = {};
            render_begin.sType                 = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
            render_begin.renderPass            = state.RenderPass;
            render_begin.framebuffer           = state.CancelFramebuffer;
            render_begin.renderArea.extent     = extent;
            render_begin.clearValueCount       = 1;
            render_begin.pClearValues          = &clear;
            vkCmdBeginRenderPass(commands[3], &render_begin, VK_SUBPASS_CONTENTS_INLINE);
            ASSERT_EQ(state.Snapshots[index].PrepareRetained(*state.Resources, payloads[index], state.Pins[index], state.Slots[index], state.Descriptors[index], nullptr, nullptr, state.Sampler), VK_SUCCESS);
            EXPECT_TRUE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
            ZEngine::Hardwares::CommandBuffer recording(commands[3]);
            ASSERT_EQ(state.Snapshots[index].Record(state.Renderers[index], state.Frames[index], recording, payloads[index], state.Pipeline, state.PipelineLayout, state.DescriptorSets[0], &AuxiliaryZUITestState::ReleaseLease, &state.LeaseReleases[index]), VK_SUCCESS);
            vkCmdEndRenderPass(commands[3]);
            ASSERT_EQ(vkEndCommandBuffer(commands[3]), VK_SUCCESS);
            EXPECT_EQ(state.Renderers[index].TryShutdown(), VK_NOT_READY);
            ASSERT_EQ(state.Renderers[index].Cancel(state.Frames[index]), VK_SUCCESS);
            state.Acquired[index] = false;
            EXPECT_EQ(state.LeaseReleases[index], 1u);
            retired                    = VK_NOT_READY;
            const auto cancel_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (retired == VK_NOT_READY && std::chrono::steady_clock::now() < cancel_deadline)
            {
                retired = state.Renderers[index].PollFrame(state.Frames[index]);
                if (retired == VK_NOT_READY)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            ASSERT_EQ(retired, VK_SUCCESS);
            EXPECT_EQ(state.LeaseReleases[index], 2u);
            EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));

            ASSERT_EQ(state.Renderers[index].TryShutdown(), VK_SUCCESS);
            state.Session                                        = ZEngine::Helpers::CreateScope<AuxiliaryZUIRenderSession>();
            const AuxiliaryZUIRenderSessionConfig session_config = {.Allocator = state.Allocator.get(), .Swapchain = swapchains[index], .Device = device, .Queue = queue, .RenderPass = state.RenderPass, .TextureLayout = state.DescriptorLayouts[1], .QueueFamily = graphics_family, .TextureCapacity = 2, .SamplerDescriptors = 1, .MaintenanceEnabled = true};
            ASSERT_EQ(state.Session->Initialize(session_config), VK_SUCCESS);
            const AuxiliaryZUIOverlaySource session_source    = {.Context = &state.Mailboxes[index], .Begin = &AuxiliaryZUITestState::BeginOverlay, .End = &AuxiliaryZUITestState::EndOverlay};
            bool                            session_submitted = true;
            EXPECT_EQ(state.Session->RenderNext(session_source, &AuxiliaryZUITestState::PrepareSession, &state, &session_submitted), VK_NOT_READY);
            EXPECT_FALSE(session_submitted);
            ASSERT_TRUE(state.PublishOverlay(index, payloads[index], {extent.width + 1, extent.height}));
            EXPECT_EQ(state.Session->RenderNext(session_source, &AuxiliaryZUITestState::PrepareSession, &state, &session_submitted), VK_NOT_READY);
            EXPECT_FALSE(session_submitted);
            ASSERT_TRUE(state.PublishOverlay(index, payloads[index], extent));
            EXPECT_EQ(state.Session->RenderNext(session_source, &AuxiliaryZUITestState::PrepareSessionNotReady, &state, &session_submitted), VK_NOT_READY);
            EXPECT_FALSE(session_submitted);
            EXPECT_EQ(state.LeaseReleases[index], 3u);
            EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
            VkResult   session_result   = VK_NOT_READY;
            const auto session_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (session_result == VK_NOT_READY && std::chrono::steady_clock::now() < session_deadline)
            {
                ASSERT_TRUE(state.PublishOverlay(index, payloads[index], extent));
                session_result = state.Session->RenderNext(session_source, &AuxiliaryZUITestState::PrepareSession, &state, &session_submitted);
                if (session_result == VK_NOT_READY)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            ASSERT_TRUE(session_result == VK_SUCCESS || session_result == VK_SUBOPTIMAL_KHR);
            EXPECT_TRUE(session_submitted);
            EXPECT_TRUE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
            while (state.LeaseReleases[index] < 4u && std::chrono::steady_clock::now() < session_deadline)
            {
                ASSERT_EQ(state.Session->Poll(), VK_SUCCESS);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            EXPECT_EQ(state.LeaseReleases[index], 4u);
            EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
            VkResult session_retired = VK_NOT_READY;
            while (session_retired == VK_NOT_READY && std::chrono::steady_clock::now() < session_deadline)
            {
                session_retired = state.Session->TryShutdown();
                if (session_retired == VK_NOT_READY)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            ASSERT_EQ(session_retired, VK_SUCCESS);
            EXPECT_EQ(state.LeaseReleases[index], 4u);
            EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
            state.Session.reset();
            if (dynamic_rendering)
            {
                state.UseDynamicPipeline        = true;
                state.Session                   = ZEngine::Helpers::CreateScope<AuxiliaryZUIRenderSession>();
                auto dynamic_config             = session_config;
                dynamic_config.RenderPass       = VK_NULL_HANDLE;
                dynamic_config.DynamicRendering = true;
                ASSERT_EQ(state.Session->Initialize(dynamic_config), VK_SUCCESS);
                session_result              = VK_NOT_READY;
                const auto dynamic_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (session_result == VK_NOT_READY && std::chrono::steady_clock::now() < dynamic_deadline)
                {
                    ASSERT_TRUE(state.PublishOverlay(index, payloads[index], extent));
                    session_result = state.Session->RenderNext(session_source, &AuxiliaryZUITestState::PrepareSession, &state, &session_submitted);
                    if (session_result == VK_NOT_READY)
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                }
                ASSERT_TRUE(session_result == VK_SUCCESS || session_result == VK_SUBOPTIMAL_KHR);
                EXPECT_TRUE(session_submitted);
                while (state.LeaseReleases[index] < 5u && std::chrono::steady_clock::now() < dynamic_deadline)
                {
                    ASSERT_EQ(state.Session->Poll(), VK_SUCCESS);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                EXPECT_EQ(state.LeaseReleases[index], 5u);
                EXPECT_FALSE(state.Resources->IsTextureVersionPinned(state.Textures[index]));
                ASSERT_EQ(state.Session->TryShutdown(), VK_SUCCESS);
                state.Session.reset();
                state.UseDynamicPipeline = false;
            }
        }
        ZEngine::UI::ZUIContextDestroy(&(*contexts)[index]);
        payload_arenas[index]->Shutdown();
    }
}
