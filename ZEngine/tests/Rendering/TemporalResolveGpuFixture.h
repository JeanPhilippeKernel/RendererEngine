#pragma once
#include <ZEngine/Rendering/TemporalJitter.h>
#include "TemporalResolveShaderSources.h"

// Exercise the production resolve shader with controlled history and motion.
// The end-to-end scene fixture covers the render graph and real mesh motion.
namespace
{
    struct TemporalResolveGpuFixture : ::testing::Test
    {
        static constexpr uint32_t     Width                      = 16;
        static constexpr uint32_t     InputCount                 = 6;
        static constexpr uint32_t     OutputCount                = 2;
        static constexpr uint32_t     Channels                   = 4;
        static constexpr uint32_t     SetLayoutCount             = 3;
        static constexpr uint32_t     PopulatedSet               = 2;
        static constexpr uint32_t     ShaderStageCount           = 2;
        static constexpr uint32_t     BlueChannel                = 2;
        static constexpr uint32_t     AlphaChannel               = 3;
        static constexpr uint32_t     CheckerPeriod              = 2;
        static constexpr uint32_t     FullscreenTriangleVertices = 3;
        static constexpr float        HistorySample              = .75f;
        static constexpr float        DefaultHistoryWeight       = .9f;
        static constexpr VkDeviceSize ImageBytes                 = Width * Width * Channels * sizeof(float);
        enum InputIndex : uint32_t
        {
            CurrentColor,
            CurrentDepth,
            MotionVectors,
            HistoryColor,
            HistoryDepth,
            ReactiveMask,
        };
        struct PushConstants
        {
            float    HistoryWeight  = DefaultHistoryWeight;
            float    DepthTolerance = .001f;
            uint32_t HistoryValid   = 1;
            float    JitterDeltaX   = 0.f;
            float    JitterDeltaY   = 0.f;
            float    CurrentJitterX = 0.f;
            float    CurrentJitterY = 0.f;
            float    DepthA         = 1.f;
            float    DepthB         = 0.f;
            float    DepthC         = 0.f;
            float    DepthD         = 1.f;
        };
        struct Inputs
        {
            float MotionX              = 0.f; // pixels, including jitter
            float MotionY              = 0.f;
            float JitterX              = 0.f;
            float JitterY              = 0.f;
            float Depth                = .4f;
            float HistoryDepth         = .4f;
            float HistoryRed           = HistorySample;
            float HistoryGreen         = HistorySample;
            float HistoryBlue          = HistorySample;
            float CurrentJitterX       = 0.f;
            float CurrentJitterY       = 0.f;
            float HistoryWeight        = DefaultHistoryWeight;
            float DepthA               = 1.f;
            float DepthB               = 0.f;
            float DepthC               = 0.f;
            float DepthD               = 1.f;
            bool  MotionValid          = true;
            bool  HistoryValid         = true;
            bool  Reactive             = false;
            bool  ReactiveNeighbor     = false;
            bool  SparseNeighborhood   = false;
            bool  InvalidNeighbor      = false;
            bool  InvalidCenter        = false;
            bool  HistoryStep          = false;
            bool  HistoryDepthStep     = false;
            float DepthSlopeX          = 0.f;
            float HistorySlopePhase    = 0.f;
            float CurrentDepthStep     = 0.f;
            bool  ManyReactive         = false;
            bool  CenterReactive       = false;
            bool  ChromaticRed         = false;
            bool  ChromaticBlue        = false;
            bool  ShiftedLinearFeature = false;
        };

        HeadlessVulkan        Vulkan                                = {};
        GpuAllocator          Allocator                             = {};
        bool                  AllocatorReady                        = false;
        VkImage               Images[InputCount + OutputCount]      = {};
        VmaAllocation         Allocations[InputCount + OutputCount] = {};
        VkImageView           Views[InputCount + OutputCount]       = {};
        BufferView            Upload                                = {};
        BufferView            Readback                              = {};
        VkSampler             Sampler                               = {};
        VkDescriptorSetLayout SetLayouts[SetLayoutCount]            = {};
        VkDescriptorPool      DescriptorPool                        = {};
        VkDescriptorSet       DescriptorSet                         = {};
        VkRenderPass          RenderPass                            = {};
        VkFramebuffer         Framebuffer                           = {};
        VkShaderModule        Modules[ShaderStageCount]             = {};
        VkPipelineLayout      Layout                                = {};
        VkPipeline            Pipeline                              = {};
        VkCommandPool         Pool                                  = {};
        VkCommandBuffer       Commands                              = {};
        VkQueue               Queue                                 = {};

        void                  SetUp() override
        {
            // Driver discovery can report an unrelated missing ICD even when
            // a usable GPU exists. Keep validation and performance messages.
            if (!Vulkan.Create(true, false, true, false))
            {
                GTEST_SKIP() << "No headless Vulkan device";
            }
            VkFormatProperties properties = {};
            vkGetPhysicalDeviceFormatProperties(Vulkan.PhysicalDevice, VK_FORMAT_R32G32B32A32_SFLOAT, &properties);
            constexpr VkFormatFeatureFlags Required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
            if ((properties.optimalTilingFeatures & Required) != Required)
            {
                GTEST_SKIP() << "RGBA32 float sampling and attachments are unavailable";
            }
            Allocator.Initialize(Vulkan.PhysicalDevice, Vulkan.Device, Vulkan.Instance, false, false);
            AllocatorReady = true;
            Upload         = Allocator.AllocateBuffer(InputCount * ImageBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, GpuMemoryDomain::HostStaging, "temporal_fixture_upload");
            Readback       = Allocator.AllocateBuffer(OutputCount * ImageBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, GpuMemoryDomain::HostReadback, "temporal_fixture_readback");
            ASSERT_TRUE(Upload && Readback);
            for (uint32_t index = 0; index < InputCount + OutputCount; ++index)
            {
                const auto              usage = index < InputCount ? VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                const VkImageCreateInfo image = {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R32G32B32A32_SFLOAT, .extent = {Width, Width, 1},
                               .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = static_cast<VkImageUsageFlags>(usage)
                };
                const VmaAllocationCreateInfo allocation = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
                ASSERT_EQ(vmaCreateImage(Allocator.Allocator, &image, &allocation, &Images[index], &Allocations[index], nullptr), VK_SUCCESS);
                const VkImageViewCreateInfo view = {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = Images[index], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = image.format, .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}
                };
                ASSERT_EQ(vkCreateImageView(Vulkan.Device, &view, nullptr, &Views[index]), VK_SUCCESS);
            }
            const VkSamplerCreateInfo sampler = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
            ASSERT_EQ(vkCreateSampler(Vulkan.Device, &sampler, nullptr, &Sampler), VK_SUCCESS);
            VkDescriptorSetLayoutBinding bindings[InputCount + 1] = {};
            for (uint32_t index = 0; index < InputCount + 1; ++index)
            {
                bindings[index] = {.binding = index, .descriptorType = index == InputCount ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
            }
            const VkDescriptorSetLayoutCreateInfo empty = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            ASSERT_EQ(vkCreateDescriptorSetLayout(Vulkan.Device, &empty, nullptr, &SetLayouts[0]), VK_SUCCESS);
            ASSERT_EQ(vkCreateDescriptorSetLayout(Vulkan.Device, &empty, nullptr, &SetLayouts[1]), VK_SUCCESS);
            const VkDescriptorSetLayoutCreateInfo populated = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = InputCount + 1, .pBindings = bindings};
            ASSERT_EQ(vkCreateDescriptorSetLayout(Vulkan.Device, &populated, nullptr, &SetLayouts[2]), VK_SUCCESS);
            const VkDescriptorPoolSize pool_sizes[] = {
                {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, InputCount},
                {      VK_DESCRIPTOR_TYPE_SAMPLER,          1}
            };
            const VkDescriptorPoolCreateInfo descriptor_pool = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = pool_sizes};
            ASSERT_EQ(vkCreateDescriptorPool(Vulkan.Device, &descriptor_pool, nullptr, &DescriptorPool), VK_SUCCESS);
            const VkDescriptorSetAllocateInfo descriptor = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = DescriptorPool, .descriptorSetCount = 1, .pSetLayouts = &SetLayouts[2]};
            ASSERT_EQ(vkAllocateDescriptorSets(Vulkan.Device, &descriptor, &DescriptorSet), VK_SUCCESS);
            VkDescriptorImageInfo images[InputCount + 1] = {};
            VkWriteDescriptorSet  writes[InputCount + 1] = {};
            for (uint32_t index = 0; index < InputCount + 1; ++index)
            {
                images[index] = index == InputCount ? VkDescriptorImageInfo{.sampler = Sampler} : VkDescriptorImageInfo{.imageView = Views[index], .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
                writes[index] = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = DescriptorSet, .dstBinding = index, .descriptorCount = 1, .descriptorType = bindings[index].descriptorType, .pImageInfo = &images[index]};
            }
            vkUpdateDescriptorSets(Vulkan.Device, InputCount + 1, writes, 0, nullptr);

            VkAttachmentDescription attachments[OutputCount] = {};
            VkAttachmentReference   references[OutputCount]  = {};
            for (uint32_t index = 0; index < OutputCount; ++index)
            {
                attachments[index] = {.format = VK_FORMAT_R32G32B32A32_SFLOAT, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
                references[index]  = {index, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            }
            const VkSubpassDescription subpass        = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = OutputCount, .pColorAttachments = references};
            const VkSubpassDependency  dependencies[] = {
                {.srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0, .srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT},
                {.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL, .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT}
            };
            const VkRenderPassCreateInfo pass = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = OutputCount, .pAttachments = attachments, .subpassCount = 1, .pSubpasses = &subpass, .dependencyCount = 2, .pDependencies = dependencies};
            ASSERT_EQ(vkCreateRenderPass(Vulkan.Device, &pass, nullptr, &RenderPass), VK_SUCCESS);
            const VkFramebufferCreateInfo framebuffer = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = RenderPass, .attachmentCount = OutputCount, .pAttachments = &Views[InputCount], .width = Width, .height = Width, .layers = 1};
            ASSERT_EQ(vkCreateFramebuffer(Vulkan.Device, &framebuffer, nullptr, &Framebuffer), VK_SUCCESS);
            GlslangLifetime glslang = {};
            ASSERT_TRUE(glslang.Ready);
            std::vector<uint32_t> binaries[ShaderStageCount] = {};
            ASSERT_TRUE(CompileGizmoStage(ZEngine::Tests::TemporalResolveVertex, sizeof(ZEngine::Tests::TemporalResolveVertex) - 1, EShLangVertex, binaries[0]));
            ASSERT_TRUE(CompileGizmoStage(ZEngine::Tests::TemporalResolveFragment, sizeof(ZEngine::Tests::TemporalResolveFragment) - 1, EShLangFragment, binaries[1]));
            VkPipelineShaderStageCreateInfo stages[ShaderStageCount] = {};
            for (uint32_t index = 0; index < ShaderStageCount; ++index)
            {
                const VkShaderModuleCreateInfo module = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = binaries[index].size() * sizeof(uint32_t), .pCode = binaries[index].data()};
                ASSERT_EQ(vkCreateShaderModule(Vulkan.Device, &module, nullptr, &Modules[index]), VK_SUCCESS);
                stages[index] = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = index ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, .module = Modules[index], .pName = "main"};
            }
            const VkPushConstantRange        push   = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushConstants)};
            const VkPipelineLayoutCreateInfo layout = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 3, .pSetLayouts = SetLayouts, .pushConstantRangeCount = 1, .pPushConstantRanges = &push};
            ASSERT_EQ(vkCreatePipelineLayout(Vulkan.Device, &layout, nullptr, &Layout), VK_SUCCESS);
            const VkPipelineVertexInputStateCreateInfo   vertex   = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            const VkPipelineInputAssemblyStateCreateInfo assembly = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
            const VkViewport                             viewport = {0, 0, Width, Width, 0, 1};
            const VkRect2D                               scissor  = {
                {    0,     0},
                {Width, Width}
            };
            const VkPipelineViewportStateCreateInfo      viewport_state      = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &scissor};
            const VkPipelineRasterizationStateCreateInfo raster              = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1};
            const VkPipelineMultisampleStateCreateInfo   multisample         = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
            const VkPipelineColorBlendAttachmentState    blends[OutputCount] = {{.colorWriteMask = 15}, {.colorWriteMask = 15}};
            const VkPipelineColorBlendStateCreateInfo    blending            = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = OutputCount, .pAttachments = blends};
            const VkGraphicsPipelineCreateInfo           pipeline            = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = stages, .pVertexInputState = &vertex, .pInputAssemblyState = &assembly, .pViewportState = &viewport_state, .pRasterizationState = &raster, .pMultisampleState = &multisample, .pColorBlendState = &blending, .layout = Layout, .renderPass = RenderPass};
            ASSERT_EQ(vkCreateGraphicsPipelines(Vulkan.Device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &Pipeline), VK_SUCCESS);
            const VkCommandPoolCreateInfo command_pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = Vulkan.QueueFamily};
            ASSERT_EQ(vkCreateCommandPool(Vulkan.Device, &command_pool, nullptr, &Pool), VK_SUCCESS);
            const VkCommandBufferAllocateInfo commands = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = Pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
            ASSERT_EQ(vkAllocateCommandBuffers(Vulkan.Device, &commands, &Commands), VK_SUCCESS);
            vkGetDeviceQueue(Vulkan.Device, Vulkan.QueueFamily, 0, &Queue);
        }

        std::array<float, Channels> Render(const Inputs& input)
        {
            auto*            pixels         = static_cast<float*>(Upload.MappedData);
            constexpr size_t PixelsPerImage = Width * Width;
            for (size_t pixel = 0; pixel < PixelsPerImage; ++pixel)
            {
                const auto set = [&](size_t image, float r, float g, float b, float a) {
                    const auto offset             = (image * PixelsPerImage + pixel) * Channels;
                    pixels[offset]                = r;
                    pixels[offset + 1]            = g;
                    pixels[offset + BlueChannel]  = b;
                    pixels[offset + AlphaChannel] = a;
                };
                // The center is 0.25. A sparse neighborhood has one dark and
                // one bright outlier; the broad one has four of each.
                const auto      x = pixel % Width, y = pixel / Width;
                const bool      in_neighborhood = x >= Width / 2 - 1 && x <= Width / 2 + 1 && y >= Width / 2 - 1 && y <= Width / 2 + 1;
                const bool      center          = x == Width / 2 && y == Width / 2;
                const float     sparse          = y == Width / 2 && x == Width / 2 - 1 ? 0.f : y == Width / 2 && x == Width / 2 + 1 ? 1.f : .25f;
                const float     normal_color    = input.SparseNeighborhood ? sparse : in_neighborhood && !center ? float((x + y) % CheckerPeriod) : .25f;
                // A fixed linear feature sampled after the projection has
                // shifted the image by the supplied framebuffer jitter.
                constexpr float FeatureCenter = .5f, FeatureSlopeX = .05f, FeatureSlopeY = .025f;
                const float     shifted_feature = FeatureCenter + FeatureSlopeX * (static_cast<float>(x) - static_cast<float>(Width / 2) - input.CurrentJitterX) + FeatureSlopeY * (static_cast<float>(y) - static_cast<float>(Width / 2) - input.CurrentJitterY);
                const float     sampled_color   = input.ShiftedLinearFeature ? shifted_feature : normal_color;
                const float     color           = ((input.InvalidNeighbor && x == Width / 2 - 1 && y == Width / 2 - 1) || (input.InvalidCenter && x == Width / 2 && y == Width / 2)) ? std::numeric_limits<float>::quiet_NaN() : sampled_color;
                const bool      chromatic       = (input.ChromaticRed || input.ChromaticBlue) && x == Width / 2 + 1 && y == Width / 2;
                set(CurrentColor, chromatic ? (input.ChromaticRed ? 1.f : 0.f) : color, chromatic ? 0.f : color, chromatic ? (input.ChromaticBlue ? 1.f : 0.f) : color, 1.f);
                const float     slope_offset  = input.DepthSlopeX * (static_cast<float>(x) - static_cast<float>(Width / 2));
                const float     current_depth = input.Depth + slope_offset + (x > Width / 2 ? input.CurrentDepthStep : 0.f);
                set(CurrentDepth, current_depth, 0.f, 0.f, 0.f);
                set(MotionVectors, input.MotionX / Width, input.MotionY / Width, input.MotionValid ? 1.f : 0.f, input.Depth);
                const float history_scale = input.HistoryStep && x < Width / 2 ? 1.f / 3.f : 1.f;
                set(HistoryColor, input.HistoryRed * history_scale, input.HistoryGreen * history_scale, input.HistoryBlue * history_scale, 1.f);
                // The step extends through the probe column so the 3x3 depth neighbourhood of the
                // jittered texel is entirely mismatched while the stable-grid texel's is not.
                const float history_depth   = input.HistoryDepthStep && x <= Width / 2 ? 1.f - input.Depth : input.HistoryDepth + input.DepthSlopeX * (static_cast<float>(x) - static_cast<float>(Width / 2) + input.HistorySlopePhase);
                const bool  bright_neighbor = x == Width / 2 + 1 && y == Width / 2;
                const bool  reactive        = input.Reactive || (input.CenterReactive && center) || (input.ReactiveNeighbor && bright_neighbor) || (input.ManyReactive && in_neighborhood && !center && !bright_neighbor);
                set(HistoryDepth, history_depth, 0.f, 0.f, 0.f);
                set(ReactiveMask, reactive ? 1.f : 0.f, 0.f, 0.f, 0.f);
            }
            EXPECT_EQ(vmaFlushAllocation(Allocator.Allocator, Upload.Allocation, 0, VK_WHOLE_SIZE), VK_SUCCESS);
            EXPECT_EQ(vkResetCommandBuffer(Commands, 0), VK_SUCCESS);
            const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            EXPECT_EQ(vkBeginCommandBuffer(Commands, &begin), VK_SUCCESS);
            VkImageMemoryBarrier barriers[InputCount] = {};
            for (uint32_t index = 0; index < InputCount; ++index)
            {
                barriers[index] = {
                    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = Images[index], .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1}
                };
            }
            vkCmdPipelineBarrier(Commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, InputCount, barriers);
            for (uint32_t index = 0; index < InputCount; ++index)
            {
                const VkBufferImageCopy copy = {
                    .bufferOffset = index * ImageBytes, .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
                           .imageExtent = {Width, Width, 1}
                };
                vkCmdCopyBufferToImage(Commands, Upload.Handle, Images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                barriers[index].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barriers[index].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                barriers[index].oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barriers[index].newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            vkCmdPipelineBarrier(Commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, InputCount, barriers);
            const VkRenderPassBeginInfo pass = {
                .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = RenderPass, .framebuffer = Framebuffer, .renderArea = {{0, 0}, {Width, Width}}
            };
            vkCmdBeginRenderPass(Commands, &pass, VK_SUBPASS_CONTENTS_INLINE);
            vkCmdBindPipeline(Commands, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipeline);
            vkCmdBindDescriptorSets(Commands, VK_PIPELINE_BIND_POINT_GRAPHICS, Layout, PopulatedSet, 1, &DescriptorSet, 0, nullptr);
            const PushConstants push = {.HistoryWeight = input.HistoryWeight, .HistoryValid = input.HistoryValid ? 1u : 0u, .JitterDeltaX = input.JitterX, .JitterDeltaY = input.JitterY, .CurrentJitterX = input.CurrentJitterX, .CurrentJitterY = input.CurrentJitterY, .DepthA = input.DepthA, .DepthB = input.DepthB, .DepthC = input.DepthC, .DepthD = input.DepthD};
            vkCmdPushConstants(Commands, Layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
            vkCmdDraw(Commands, FullscreenTriangleVertices, 1, 0, 0);
            vkCmdEndRenderPass(Commands);
            for (uint32_t index = 0; index < OutputCount; ++index)
            {
                const VkBufferImageCopy copy = {
                    .bufferOffset = index * ImageBytes, .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
                           .imageExtent = {Width, Width, 1}
                };
                vkCmdCopyImageToBuffer(Commands, Images[InputCount + index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, Readback.Handle, 1, &copy);
            }
            const VkMemoryBarrier host = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
            vkCmdPipelineBarrier(Commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr, 0, nullptr);
            EXPECT_EQ(vkEndCommandBuffer(Commands), VK_SUCCESS);
            const VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &Commands};
            EXPECT_EQ(vkQueueSubmit(Queue, 1, &submit, VK_NULL_HANDLE), VK_SUCCESS);
            EXPECT_EQ(vkQueueWaitIdle(Queue), VK_SUCCESS);
            EXPECT_EQ(vmaInvalidateAllocation(Allocator.Allocator, Readback.Allocation, 0, VK_WHOLE_SIZE), VK_SUCCESS);
            const auto* output = static_cast<const float*>(Readback.MappedData);
            const auto  center = (Width / 2 * Width + Width / 2) * Channels;
            return {output[center], output[PixelsPerImage * Channels + center], output[center + 1], output[center + BlueChannel]};
        }

        void TearDown() override
        {
            const bool device_created = Vulkan.Device != VK_NULL_HANDLE;
            if (Vulkan.Device)
            {
                vkDeviceWaitIdle(Vulkan.Device);
            }
            if (Pool)
            {
                vkDestroyCommandPool(Vulkan.Device, Pool, nullptr);
            }
            if (Pipeline)
            {
                vkDestroyPipeline(Vulkan.Device, Pipeline, nullptr);
            }
            if (Layout)
            {
                vkDestroyPipelineLayout(Vulkan.Device, Layout, nullptr);
            }
            for (auto module : Modules)
            {
                if (module)
                {
                    vkDestroyShaderModule(Vulkan.Device, module, nullptr);
                }
            }
            if (Framebuffer)
            {
                vkDestroyFramebuffer(Vulkan.Device, Framebuffer, nullptr);
            }
            if (RenderPass)
            {
                vkDestroyRenderPass(Vulkan.Device, RenderPass, nullptr);
            }
            if (DescriptorPool)
            {
                vkDestroyDescriptorPool(Vulkan.Device, DescriptorPool, nullptr);
            }
            for (auto layout : SetLayouts)
            {
                if (layout)
                {
                    vkDestroyDescriptorSetLayout(Vulkan.Device, layout, nullptr);
                }
            }
            if (Sampler)
            {
                vkDestroySampler(Vulkan.Device, Sampler, nullptr);
            }
            for (uint32_t index = 0; index < InputCount + OutputCount; ++index)
            {
                if (Views[index])
                {
                    vkDestroyImageView(Vulkan.Device, Views[index], nullptr);
                }
                if (Images[index])
                {
                    vmaDestroyImage(Allocator.Allocator, Images[index], Allocations[index]);
                }
            }
            if (Upload)
            {
                Allocator.FreeBuffer(Upload);
            }
            if (Readback)
            {
                Allocator.FreeBuffer(Readback);
            }
            if (AllocatorReady)
            {
                Allocator.Shutdown();
            }
            RecordProperty("validation_enabled", Vulkan.ValidationEnabled ? 1 : 0);
            if (device_created)
            {
                EXPECT_EQ(Vulkan.ValidationErrors.load(), 0u);
            }
            Vulkan.Destroy();
        }
    };

    TEST_F(TemporalResolveGpuFixture, HistoryWeightControlsAccumulation)
    {
        constexpr float Tolerance = 0.0001f;
        const auto      current   = Render({.HistoryWeight = 0.f});
        const auto      mixed     = Render({.HistoryWeight = .5f});
        const auto      history   = Render({.HistoryWeight = .9f});
        EXPECT_NEAR(current[0], .25f, Tolerance);
        EXPECT_NEAR(mixed[0], .5f, Tolerance);
        EXPECT_NEAR(history[0], .7f, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, MotionReducesHistoryButJitterAloneDoesNot)
    {
        constexpr float Tolerance  = 0.0001f;
        const auto      stationary = Render({});
        EXPECT_NEAR(stationary[0], .7f, Tolerance);
        const auto jittered = Render({.MotionX = .4f, .MotionY = -.3f, .JitterX = .4f, .JitterY = -.3f});
        EXPECT_NEAR(jittered[0], stationary[0], Tolerance);
        const auto moving = Render({.MotionX = 4.4f, .MotionY = -.3f, .JitterX = .4f, .JitterY = -.3f});
        EXPECT_NEAR(moving[0], .565f, Tolerance);
        const auto partial = Render({.MotionX = 2.25f});
        EXPECT_LT(partial[0], stationary[0]);
        EXPECT_GT(partial[0], moving[0]);
        const auto opposite = Render({.MotionX = -3.6f, .MotionY = -.3f, .JitterX = .4f, .JitterY = -.3f});
        EXPECT_NEAR(opposite[0], moving[0], Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, ColorHistoryUsesStableGridAndDepthUsesJitteredGrid)
    {
        constexpr float Tolerance  = 0.0001f;
        const auto      stationary = Render({.HistoryStep = true});
        const auto      jittered   = Render({.MotionX = .5f, .JitterX = .5f, .HistoryStep = true});
        EXPECT_NEAR(stationary[0], .7f, Tolerance);
        EXPECT_NEAR(jittered[0], stationary[0], Tolerance);
        const auto moving = Render({.MotionX = 1.f, .JitterX = .5f, .HistoryStep = true});
        EXPECT_NEAR(moving[0], .475f, Tolerance);
        for (const float depth : {.2f, .8f})
        {
            EXPECT_NEAR(Render({.MotionX = .75f, .JitterX = .75f, .Depth = depth, .HistoryDepth = depth, .HistoryDepthStep = true})[0], .25f, Tolerance);
            EXPECT_NEAR(Render({.MotionX = -.75f, .JitterX = -.75f, .Depth = depth, .HistoryDepth = depth, .HistoryDepthStep = true})[0], .7f, Tolerance);
        }
    }

    TEST_F(TemporalResolveGpuFixture, GrazingSurfaceKeepsHistoryWhenNearestPreviousTexelIsHalfAStepAway)
    {
        constexpr float Tolerance = 0.0001f;
        // Depth changes by 2% per texel, and the nearest previous texel is half a step from the predicted
        // depth. That is above the 0.1% base tolerance but within the local-gradient allowance, so history
        // must be kept; otherwise a jittered grazing surface flickers between reconstructed and accumulated.
        EXPECT_NEAR(Render({.Depth = .5f, .HistoryDepth = .5f, .DepthSlopeX = .01f, .HistorySlopePhase = .5f})[0], .7f, Tolerance);
        EXPECT_NEAR(Render({.Depth = .5f, .HistoryDepth = .5f, .DepthSlopeX = .01f, .HistorySlopePhase = -.5f})[0], .7f, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, SilhouetteDepthStepDoesNotWidenTheToleranceAndStillRejectsHistory)
    {
        constexpr float Tolerance = 0.0001f;
        // The probe sits on the near side of a depth edge and history shows the far side. The smaller
        // one-sided gradient is zero, so a real disocclusion is rejected instead of accepted by a
        // tolerance widened by the step itself.
        EXPECT_NEAR(Render({.Depth = .5f, .HistoryDepth = .8f, .CurrentDepthStep = .3f})[0], .25f, Tolerance);
        EXPECT_NEAR(Render({.Depth = .5f, .HistoryDepth = .8f})[0], .25f, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, ViewportEdgesRejectEitherOutOfBoundsHistoryCoordinate)
    {
        constexpr float Tolerance              = 0.0001f;
        constexpr float LeftMotion             = 8.f;
        constexpr float RightMotion            = -7.f;
        constexpr float JitterBeyondEdge       = .75f;
        constexpr float OutOfBoundsLeftMotion  = 9.f;
        constexpr float OutOfBoundsRightMotion = -8.f;
        constexpr float Accepted               = .565f;
        constexpr float Current                = .25f;
        // Previous depth remains in bounds while jitter moves color out.
        EXPECT_NEAR(Render({.MotionX = LeftMotion, .JitterX = -JitterBeyondEdge})[0], Current, Tolerance);
        EXPECT_NEAR(Render({.MotionX = RightMotion, .JitterX = JitterBeyondEdge})[0], Current, Tolerance);
        EXPECT_NEAR(Render({.MotionY = LeftMotion, .JitterY = -JitterBeyondEdge})[0], Current, Tolerance);
        EXPECT_NEAR(Render({.MotionY = RightMotion, .JitterY = JitterBeyondEdge})[0], Current, Tolerance);
        // Moving color inside cannot rescue an out-of-bounds depth coordinate.
        EXPECT_NEAR(Render({.MotionX = OutOfBoundsLeftMotion, .JitterX = 1.f})[0], Current, Tolerance);
        EXPECT_NEAR(Render({.MotionX = OutOfBoundsRightMotion, .JitterX = -1.f})[0], Current, Tolerance);
        EXPECT_NEAR(Render({.MotionX = LeftMotion})[0], Accepted, Tolerance);
        EXPECT_NEAR(Render({.MotionX = RightMotion})[0], Accepted, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, CurrentJitterReconstructsWithoutSamplingReactiveNeighbors)
    {
        constexpr float Tolerance = 0.0001f;
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .MotionValid = false})[0], .625f, Tolerance);
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .CurrentJitterY = .5f, .MotionValid = false})[0], .5625f, Tolerance);
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .MotionValid = false, .ReactiveNeighbor = true})[0], .25f, Tolerance);
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .MotionValid = false, .Reactive = true})[0], .625f, Tolerance);
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .MotionValid = false, .HistoryValid = false})[0], .625f, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, ProjectedSubpixelShiftReconstructsTheStableFeatureCenter)
    {
        using namespace ZEngine::Core::Maths;
        using namespace ZEngine::Rendering;
        constexpr float FeatureCenter = .5f;
        constexpr float Tolerance     = .0001f;
        const auto      projection    = Identity<Mat4f>();
        const Vec4f     point         = {0.f, 0.f, 0.f, 1.f};
        for (const TemporalJitter jitter : {
             TemporalJitter{ .25f, -.25f},
             TemporalJitter{-.25f,  .25f},
             TemporalJitter{.375f, .125f}
        })
        {
            Mat4f shifted = {};
            ASSERT_TRUE(ApplyTemporalJitter(projection, Width, Width, jitter, &shifted));
            const auto  clip    = shifted * point;
            // The engine uses a positive-height Vulkan viewport; NDC and
            // framebuffer coordinates therefore increase in the same direction.
            const float shift_x = clip.x / clip.w * .5f * Width;
            const float shift_y = clip.y / clip.w * .5f * Width;
            ASSERT_NEAR(shift_x, jitter.X, Tolerance);
            ASSERT_NEAR(shift_y, jitter.Y, Tolerance);
            const auto result = Render({.CurrentJitterX = shift_x, .CurrentJitterY = shift_y, .HistoryValid = false, .ShiftedLinearFeature = true});
            EXPECT_NEAR(result[0], FeatureCenter, Tolerance);
        }
    }

    TEST_F(TemporalResolveGpuFixture, RejectionsReturnCurrentColorAndPreserveDepth)
    {
        constexpr float Tolerance = 0.0001f;
        for (const float depth : {.2f, .8f})
        {
            const auto invalid_history = Render({.Depth = depth, .HistoryDepth = depth, .HistoryValid = false});
            EXPECT_NEAR(invalid_history[0], .25f, Tolerance);
            EXPECT_NEAR(invalid_history[1], depth, Tolerance);
            EXPECT_NEAR(Render({.Depth = depth, .HistoryDepth = depth, .MotionValid = false})[0], .25f, Tolerance);
            EXPECT_NEAR(Render({.Depth = depth, .HistoryDepth = depth, .Reactive = true})[0], .25f, Tolerance);
            EXPECT_NEAR(Render({.Depth = depth, .HistoryDepth = 1.f - depth})[0], .25f, Tolerance);
            EXPECT_NEAR(Render({.MotionX = Width, .Depth = depth, .HistoryDepth = depth})[0], .25f, Tolerance);
            EXPECT_NEAR(Render({.Depth = depth, .HistoryDepth = depth, .HistoryRed = std::numeric_limits<float>::quiet_NaN()})[0], .25f, Tolerance);
            const auto accepted = Render({.Depth = depth, .HistoryDepth = depth});
            EXPECT_NEAR(accepted[0], .7f, Tolerance);
            EXPECT_NEAR(accepted[1], depth, Tolerance);
        }
    }

    TEST_F(TemporalResolveGpuFixture, PerspectiveDepthRejectsFarDisocclusion)
    {
        constexpr float Near = .1f, Far = 1000.f, NearObject = 100.f, FarObject = 200.f;
        constexpr float A = Far / (Far - Near), B = -(Far * Near) / (Far - Near);
        constexpr float ForegroundDepth = A + B / NearObject;
        constexpr float BackgroundDepth = A + B / FarObject;
        constexpr float Tolerance       = .0001f;
        ASSERT_LT(BackgroundDepth - ForegroundDepth, .001f);
        EXPECT_NEAR(Render({.Depth = ForegroundDepth, .HistoryDepth = ForegroundDepth, .DepthA = A, .DepthB = B, .DepthC = 1.f, .DepthD = 0.f})[0], .7f, Tolerance);
        EXPECT_NEAR(Render({.Depth = ForegroundDepth, .HistoryDepth = BackgroundDepth, .DepthA = A, .DepthB = B, .DepthC = 1.f, .DepthD = 0.f})[0], .25f, Tolerance);
        // Infinite reverse-Z uses z_ndc = Near / z_view.
        constexpr float ReverseForeground = Near / NearObject, ReverseBackground = Near / FarObject;
        EXPECT_NEAR(Render({.Depth = ReverseForeground, .HistoryDepth = ReverseForeground, .DepthA = 0.f, .DepthB = Near, .DepthC = 1.f, .DepthD = 0.f})[0], .7f, Tolerance);
        EXPECT_NEAR(Render({.Depth = ReverseForeground, .HistoryDepth = ReverseBackground, .DepthA = 0.f, .DepthB = Near, .DepthC = 1.f, .DepthD = 0.f})[0], .25f, Tolerance);
        EXPECT_NEAR(Render({.Depth = ReverseForeground, .HistoryDepth = 0.f, .DepthA = 0.f, .DepthB = Near, .DepthC = 1.f, .DepthD = 0.f})[0], .25f, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, ReactiveNeighborsAreExcludedFromBoundsAndVariance)
    {
        constexpr float Tolerance       = 0.0001f;
        const auto      ignored_outlier = Render({.ReactiveNeighbor = true, .SparseNeighborhood = true});
        EXPECT_NEAR(ignored_outlier[0], .25f, Tolerance);
        const auto sparse_valid = Render({.MotionX = 4.f, .SparseNeighborhood = true, .ManyReactive = true});
        EXPECT_NEAR(sparse_valid[0], .565f, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, SparseValidNeighborhoodUsesRgbBoundsWithoutVarianceClip)
    {
        constexpr float Tolerance     = 0.0001f;
        constexpr float Motion        = 4.f;
        constexpr float ExpectedRed   = .565f;
        constexpr float ExpectedGreen = .25f;
        // Two valid samples: gray center and a red neighbor. A variance clip
        // would suppress the valid red history even inside the RGB bounds.
        const auto      pair          = Render({.MotionX = Motion, .SparseNeighborhood = true, .ManyReactive = true, .ChromaticRed = true});
        EXPECT_NEAR(pair[0], ExpectedRed, Tolerance);
        EXPECT_NEAR(pair[2], ExpectedGreen, Tolerance);
        // With only the center, RGB bounds deliberately reject unknown history.
        const auto isolated = Render({.MotionX = Motion, .ReactiveNeighbor = true, .SparseNeighborhood = true, .ManyReactive = true});
        EXPECT_NEAR(isolated[0], ExpectedGreen, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, RejectedHistoryUsesTheReconstructedCurrentImage)
    {
        constexpr float Tolerance     = 0.0001f;
        constexpr float Reconstructed = .625f;
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .HistoryValid = false})[0], Reconstructed, Tolerance);
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .MotionValid = false})[0], Reconstructed, Tolerance);
        EXPECT_NEAR(Render({.MotionX = Width, .CurrentJitterX = .5f})[0], Reconstructed, Tolerance);
        EXPECT_NEAR(Render({.HistoryDepth = .8f, .CurrentJitterX = .5f})[0], Reconstructed, Tolerance);
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .Reactive = true})[0], Reconstructed, Tolerance);
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .CurrentJitterY = .5f, .CenterReactive = true})[0], .25f, Tolerance);
        EXPECT_NEAR(Render({.CurrentJitterX = .5f, .CurrentJitterY = .5f, .ReactiveNeighbor = true, .ManyReactive = true})[0], .25f, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, SaturatedNeighborsUseRec709Luminance)
    {
        constexpr float Tolerance    = 0.0001f;
        constexpr float HistoryBlend = .9f * .7f;
        constexpr float CurrentColor = .25f;
        const auto      expected     = [](float coefficient) {
            const float mean              = (7.f * .25f + coefficient) / 9.f;
            const float sigma             = std::sqrt((7.f * .25f * .25f + coefficient * coefficient) / 9.f - mean * mean);
            const float clipped_luminance = std::min(.25f + .5f * coefficient, mean + 1.25f * sigma);
            const float dominant          = .75f * clipped_luminance / (.25f + .5f * coefficient);
            return CurrentColor * (1.f - HistoryBlend) + dominant * HistoryBlend;
        };
        const auto red  = Render({.MotionX = 4.f, .SparseNeighborhood = true, .ChromaticRed = true});
        const auto blue = Render({.MotionX = 4.f, .SparseNeighborhood = true, .ChromaticBlue = true});
        EXPECT_NEAR(red[0], expected(.2126f), Tolerance);
        EXPECT_NEAR(blue[3], expected(.0722f), Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, MovingHistoryIsClippedAgainstNeighborhoodVariation)
    {
        constexpr float Tolerance  = 0.0001f;
        const auto      stationary = Render({.SparseNeighborhood = true});
        EXPECT_NEAR(stationary[0], .7f, Tolerance);
        const auto moving = Render({.MotionX = 4.f, .SparseNeighborhood = true});
        // A lone bright neighbor must not permit the same 0.75 history value
        // as a high-contrast neighborhood when the surface is moving.
        EXPECT_GT(moving[0], .25f);
        EXPECT_LT(moving[0], .55f);
    }

    TEST_F(TemporalResolveGpuFixture, LuminanceClippingPreservesHistoryHue)
    {
        constexpr float Tolerance           = 0.0001f;
        constexpr float CurrentContribution = .25f * (1.f - .9f * .7f);
        const auto      result              = Render({.MotionX = 4.f, .HistoryRed = 1.f, .HistoryGreen = .9f, .HistoryBlue = .8f, .SparseNeighborhood = true});
        const float     red                 = result[0] - CurrentContribution;
        EXPECT_NEAR(result[2] - CurrentContribution, red * .9f, Tolerance);
        EXPECT_NEAR(result[3] - CurrentContribution, red * .8f, Tolerance);
    }

    TEST_F(TemporalResolveGpuFixture, NonFiniteCenterProducesFiniteOutput)
    {
        const auto result = Render({.InvalidCenter = true});
        EXPECT_FLOAT_EQ(result[0], 0.f);
        EXPECT_FLOAT_EQ(result[2], 0.f);
        EXPECT_FLOAT_EQ(result[3], 0.f);
        EXPECT_TRUE(std::isfinite(result[1]));
    }

    TEST_F(TemporalResolveGpuFixture, NonFiniteNeighborhoodCannotPoisonOutput)
    {
        const auto result = Render({.MotionX = 4.f, .InvalidNeighbor = true});
        EXPECT_TRUE(std::isfinite(result[0]));
        EXPECT_GE(result[0], .25f);
        EXPECT_LE(result[0], .7f);
    }
} // namespace
