#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Rendering/Renderers/AuxiliaryZUIRenderer.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <utility>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Rendering::Renderers
{
    AuxiliaryZUITextureLease::~AuxiliaryZUITextureLease()
    {
        Reset();
    }

    bool AuxiliaryZUITextureLease::Acquire(RenderResourceManager& manager, const ZUIRenderPayload& payload, std::span<Pin> pins, std::span<uint32_t> scratch_slots)
    {
        if (m_acquired || (payload.CmdCount && !payload.Cmds) || scratch_slots.size() > RenderResourceManager::TextureVersionCapacity)
        {
            return false;
        }
        for (const auto& pin : pins)
        {
            if (pin)
            {
                return false;
            }
        }
        std::fill(scratch_slots.begin(), scratch_slots.end(), UINT32_MAX);
        uint32_t count    = 0;
        bool     accepted = true;
        for (uint32_t i = 0; i < payload.CmdCount; ++i)
        {
            const auto& command = payload.Cmds[i];
            if (!command.ElemCount)
            {
                continue;
            }
            if (!command.TextureIdentityKnown || command.TexIdx >= scratch_slots.size())
            {
                accepted = false;
                break;
            }
            const uint32_t existing = scratch_slots[command.TexIdx];
            if (existing != UINT32_MAX)
            {
                const auto* retained = pins[existing].Get();
                if (!retained || retained->Handle.Generation != command.TextureGeneration)
                {
                    accepted = false;
                    break;
                }
                continue;
            }
            if (count >= pins.size())
            {
                accepted = false;
                break;
            }
            const Textures::TextureHandle handle = {.Index = command.TexIdx, .Generation = command.TextureGeneration};
            auto                          pin    = manager.PinTextureVersion(handle);
            if (!pin)
            {
                pin = manager.PinGraphTextureVersion(handle);
            }
            if (!pin)
            {
                accepted = false;
                break;
            }
            pins[count]                   = std::move(pin);
            scratch_slots[command.TexIdx] = count++;
        }
        if (!accepted)
        {
            for (uint32_t i = 0; i < count; ++i)
            {
                pins[i].Reset();
            }
            return false;
        }
        m_pins     = pins.first(count);
        m_count    = count;
        m_acquired = true;
        return true;
    }

    void AuxiliaryZUITextureLease::Reset()
    {
        for (auto& pin : m_pins)
        {
            pin.Reset();
        }
        m_pins     = {};
        m_count    = 0;
        m_acquired = false;
    }

    void AuxiliaryZUITextureLease::Release(void* context)
    {
        if (context)
        {
            static_cast<AuxiliaryZUITextureLease*>(context)->Reset();
        }
    }

    uint32_t AuxiliaryZUITextureLease::Count() const
    {
        return m_count;
    }

    const RenderResourceManager::TextureVersionSnapshot* AuxiliaryZUITextureLease::Get(uint32_t index) const
    {
        return index < m_count ? m_pins[index].Get() : nullptr;
    }

    AuxiliaryZUIDescriptorSnapshot::~AuxiliaryZUIDescriptorSnapshot()
    {
        assert(m_device == VK_NULL_HANDLE && "Descriptor snapshot must retire before destruction");
    }

    VkResult AuxiliaryZUIDescriptorSnapshot::Initialize(VkDevice device, VkDescriptorSetLayout layout, uint32_t capacity, uint32_t sampler_descriptors, bool update_after_bind, bool partially_bound)
    {
        if (m_device || !device || !layout || !capacity || capacity > MaxTextures || !sampler_descriptors)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,            capacity},
            {      VK_DESCRIPTOR_TYPE_SAMPLER, sampler_descriptors}
        };
        VkDescriptorPoolCreateInfo pool_info = {};
        pool_info.sType                      = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_info.flags                      = update_after_bind ? VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT : 0;
        pool_info.maxSets                    = 1;
        pool_info.poolSizeCount              = 2;
        pool_info.pPoolSizes                 = sizes;
        VkDescriptorPool pool                = VK_NULL_HANDLE;
        VkResult         result              = vkCreateDescriptorPool(device, &pool_info, nullptr, &pool);
        if (result != VK_SUCCESS)
        {
            return result;
        }
        VkDescriptorSetAllocateInfo allocation = {};
        allocation.sType                       = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocation.descriptorPool              = pool;
        allocation.descriptorSetCount          = 1;
        allocation.pSetLayouts                 = &layout;
        VkDescriptorSet set                    = VK_NULL_HANDLE;
        result                                 = vkAllocateDescriptorSets(device, &allocation, &set);
        if (result != VK_SUCCESS)
        {
            vkDestroyDescriptorPool(device, pool, nullptr);
            return result;
        }
        m_device          = device;
        m_pool            = pool;
        m_set             = set;
        m_capacity        = capacity;
        m_partially_bound = partially_bound;
        return VK_SUCCESS;
    }

    VkResult AuxiliaryZUIDescriptorSnapshot::Prepare(std::span<const AuxiliaryZUITextureDescriptor> textures, VkSampler mutable_sampler)
    {
        if (!m_device || m_state != State::Idle || textures.size() > m_capacity || (!m_partially_bound && textures.size() != m_capacity))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        FixedArray<uint64_t, MaxTextures / 64> written = {};
        for (const auto& texture : textures)
        {
            if (texture.Index >= m_capacity || !texture.Image.imageView || texture.Image.imageLayout == VK_IMAGE_LAYOUT_UNDEFINED)
            {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            auto&          word = written[texture.Index / 64];
            const uint64_t mask = uint64_t{1} << (texture.Index % 64);
            if (word & mask)
            {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            word |= mask;
        }
        constexpr uint32_t   BatchSize         = 64;
        VkWriteDescriptorSet writes[BatchSize] = {};
        for (size_t offset = 0; offset < textures.size(); offset += BatchSize)
        {
            const uint32_t count = static_cast<uint32_t>(std::min<size_t>(BatchSize, textures.size() - offset));
            for (uint32_t i = 0; i < count; ++i)
            {
                const auto& texture = textures[offset + i];
                writes[i]           = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = m_set, .dstBinding = 0, .dstArrayElement = texture.Index, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &texture.Image};
            }
            vkUpdateDescriptorSets(m_device, count, writes, 0, nullptr);
        }
        if (mutable_sampler)
        {
            const VkDescriptorImageInfo info    = {.sampler = mutable_sampler};
            const VkWriteDescriptorSet  sampler = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = m_set, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &info};
            vkUpdateDescriptorSets(m_device, 1, &sampler, 0, nullptr);
        }
        m_written = written;
        m_state   = State::Prepared;
        return VK_SUCCESS;
    }

    VkResult AuxiliaryZUIDescriptorSnapshot::PrepareRetained(RenderResourceManager& manager, const ZUIRenderPayload& payload, std::span<AuxiliaryZUITextureLease::Pin> pins, std::span<uint32_t> scratch_slots, std::span<AuxiliaryZUITextureDescriptor> scratch_descriptors, AuxiliaryZUIResolveTextureFn resolve, void* resolve_context, VkSampler mutable_sampler)
    {
        if (!m_device || m_state != State::Idle || scratch_slots.size() < m_capacity || !m_textures.Acquire(manager, payload, pins, scratch_slots.first(m_capacity)))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const uint32_t count    = m_textures.Count();
        const uint32_t required = m_partially_bound ? count : m_capacity;
        if (scratch_descriptors.size() < required || (!m_partially_bound && !count))
        {
            m_textures.Reset();
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        std::fill(m_retained_slots.begin(), m_retained_slots.begin() + m_capacity, UINT16_MAX);
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto* texture = m_textures.Get(i);
            if (!texture || texture->Handle.Index >= m_capacity)
            {
                m_textures.Reset();
                return VK_ERROR_INITIALIZATION_FAILED;
            }
            auto& descriptor      = scratch_descriptors[i];
            descriptor            = {};
            descriptor.Index      = static_cast<uint32_t>(texture->Handle.Index);
            const VkResult result = resolve ? resolve(*texture, &descriptor.Image, resolve_context) : manager.ResolveAuxiliaryTexture(pins[i], &descriptor.Image);
            if (result != VK_SUCCESS)
            {
                m_textures.Reset();
                return result;
            }
            m_retained_slots[descriptor.Index] = static_cast<uint16_t>(i);
        }
        if (!m_partially_bound)
        {
            uint32_t next = count;
            for (uint32_t index = 0; index < m_capacity; ++index)
            {
                if (m_retained_slots[index] == UINT16_MAX)
                {
                    scratch_descriptors[next++] = {.Index = index, .Image = scratch_descriptors[0].Image};
                }
            }
        }
        const VkResult result = Prepare(scratch_descriptors.first(required), mutable_sampler);
        if (result != VK_SUCCESS)
        {
            m_textures.Reset();
            return result;
        }
        m_retained = true;
        return VK_SUCCESS;
    }

    bool AuxiliaryZUIDescriptorSnapshot::BuildBindings(const ZUIRenderPayload& payload, VkPipeline pipeline, VkPipelineLayout layout, VkDescriptorSet empty_set, FixedArray<VkDescriptorSet, 2>& sets, AuxiliaryZUIBindings& bindings)
    {
        if (m_state != State::Prepared || !empty_set || (payload.CmdCount && !payload.Cmds))
        {
            return false;
        }
        for (uint32_t i = 0; i < payload.CmdCount; ++i)
        {
            const auto& cmd = payload.Cmds[i];
            if (cmd.ElemCount && (cmd.TexIdx >= m_capacity || !(m_written[cmd.TexIdx / 64] & (uint64_t{1} << (cmd.TexIdx % 64)))))
            {
                return false;
            }
            if (cmd.ElemCount && m_retained)
            {
                const uint16_t slot    = m_retained_slots[cmd.TexIdx];
                const auto*    texture = slot == UINT16_MAX ? nullptr : m_textures.Get(slot);
                if (!cmd.TextureIdentityKnown || !texture || texture->Handle.Generation != cmd.TextureGeneration)
                {
                    return false;
                }
            }
        }
        sets     = {empty_set, m_set};
        bindings = {.Pipeline = pipeline, .Layout = layout, .DescriptorSets = sets.data(), .DescriptorSetCount = 2, .TextureCapacity = m_capacity, .Release = &OnRetired, .ReleaseContext = this};
        return true;
    }

    void AuxiliaryZUIDescriptorSnapshot::Transfer(Hardwares::AuxiliaryFrameReleaseFn release, void* context)
    {
        assert(m_state == State::Prepared && release);
        m_release         = release;
        m_release_context = context;
        m_state           = State::Transferred;
    }

    VkResult AuxiliaryZUIDescriptorSnapshot::Record(AuxiliaryZUIRenderer& renderer, Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, const ZUIRenderPayload& payload, VkPipeline pipeline, VkPipelineLayout layout, VkDescriptorSet empty_set, Hardwares::AuxiliaryFrameReleaseFn release, void* release_context)
    {
        FixedArray<VkDescriptorSet, 2> sets     = {};
        AuxiliaryZUIBindings           bindings = {};
        if (!release || !BuildBindings(payload, pipeline, layout, empty_set, sets, bindings))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const VkResult result = renderer.Record(frame, commands, payload, bindings);
        if (result == VK_SUCCESS)
        {
            Transfer(release, release_context);
        }
        return result;
    }

    VkResult AuxiliaryZUIDescriptorSnapshot::RecordNext(const AuxiliaryZUIOverlaySource& source, AuxiliaryZUIRenderer& renderer, Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, VkExtent2D extent, const AuxiliaryZUIFramePreparation& preparation, bool* recorded)
    {
        if (recorded)
        {
            *recorded = false;
        }
        if (!recorded || !source.Begin || !source.End || !commands.GetHandle() || !extent.width || !extent.height || !preparation.Resources || !preparation.Pipeline || !preparation.Layout || !preparation.EmptySet || !preparation.Release)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        AuxiliaryZUIOverlayRead read = {};
        if (!source.Begin(source.Context, &read))
        {
            return VK_NOT_READY;
        }
        const VkResult result = RecordRead(read, renderer, frame, commands, extent, preparation, recorded);
        if (!source.End(source.Context, read.Slot))
        {
            return VK_ERROR_UNKNOWN;
        }
        return result;
    }

    VkResult AuxiliaryZUIDescriptorSnapshot::RecordRead(const AuxiliaryZUIOverlayRead& read, AuxiliaryZUIRenderer& renderer, Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, VkExtent2D extent, const AuxiliaryZUIFramePreparation& preparation, bool* recorded)
    {
        if (recorded)
        {
            *recorded = false;
        }
        if (!recorded || !read.Payload || !commands.GetHandle() || !extent.width || !extent.height || !preparation.Resources || !preparation.Pipeline || !preparation.Layout || !preparation.EmptySet || !preparation.Release)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        if (read.FramebufferWidth != extent.width || read.FramebufferHeight != extent.height)
        {
            return VK_ERROR_OUT_OF_DATE_KHR;
        }
        VkResult result = PrepareRetained(*preparation.Resources, *read.Payload, preparation.Pins, preparation.ScratchSlots, preparation.ScratchDescriptors, preparation.Resolve, preparation.ResolveContext, preparation.MutableSampler);
        if (result != VK_SUCCESS)
        {
            return result;
        }
        result = Record(renderer, frame, commands, *read.Payload, preparation.Pipeline, preparation.Layout, preparation.EmptySet, preparation.Release, preparation.ReleaseContext);
        if (result == VK_SUCCESS)
        {
            *recorded = true;
        }
        else
        {
            const VkResult discarded = Discard();
            assert(discarded == VK_SUCCESS);
            (void) discarded;
        }
        return result;
    }

    void AuxiliaryZUIDescriptorSnapshot::OnRetired(void* context)
    {
        auto*       snapshot        = static_cast<AuxiliaryZUIDescriptorSnapshot*>(context);
        const auto  release         = snapshot->m_release;
        void* const release_context = snapshot->m_release_context;
        snapshot->m_release         = nullptr;
        snapshot->m_release_context = nullptr;
        snapshot->m_textures.Reset();
        snapshot->m_retained = false;
        snapshot->m_state    = State::Idle;
        release(release_context);
    }

    VkResult AuxiliaryZUIDescriptorSnapshot::Discard()
    {
        if (m_state == State::Transferred)
        {
            return VK_NOT_READY;
        }
        m_textures.Reset();
        m_retained = false;
        m_state    = State::Idle;
        return VK_SUCCESS;
    }

    VkResult AuxiliaryZUIDescriptorSnapshot::TryShutdown()
    {
        if (m_state == State::Transferred)
        {
            return VK_NOT_READY;
        }
        if (m_pool)
        {
            vkDestroyDescriptorPool(m_device, m_pool, nullptr);
        }
        m_textures.Reset();
        m_retained        = false;
        m_device          = VK_NULL_HANDLE;
        m_pool            = VK_NULL_HANDLE;
        m_set             = VK_NULL_HANDLE;
        m_capacity        = 0;
        m_partially_bound = false;
        m_state           = State::Idle;
        return VK_SUCCESS;
    }

    VkDescriptorSet AuxiliaryZUIDescriptorSnapshot::DescriptorSet() const
    {
        return m_set;
    }

    AuxiliaryZUIDrawCommands::~AuxiliaryZUIDrawCommands()
    {
        assert(!m_allocator && "Auxiliary ZUI draw buffers must retire before destruction");
    }

    VkResult AuxiliaryZUIDrawCommands::Initialize(Core::Memory::GpuAllocator* allocator, VkDevice device)
    {
        if (m_allocator || !allocator || !allocator->Allocator || !device)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        VmaAllocatorInfo info = {};
        vmaGetAllocatorInfo(allocator->Allocator, &info);
        if (info.device != device || !info.physicalDevice)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        VkPhysicalDeviceProperties properties = {};
        vkGetPhysicalDeviceProperties(info.physicalDevice, &properties);
        m_allocator           = allocator;
        m_max_descriptor_sets = properties.limits.maxBoundDescriptorSets;
        VkResult result       = VK_SUCCESS;
        for (auto& slot : m_slots)
        {
            slot.Vertices = allocator->TryAllocateBuffer(sizeof(UI::ZUIDrawVtx) * ZUIPass::VertexCapacity, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, Core::Memory::GpuMemoryDomain::HostUniform, "AuxiliaryZUIVertices", &result);
            if (slot.Vertices)
            {
                slot.Indices = allocator->TryAllocateBuffer(sizeof(uint16_t) * ZUIPass::IndexCapacity, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, Core::Memory::GpuMemoryDomain::HostUniform, "AuxiliaryZUIIndices", &result);
            }
            if (!slot.Vertices || !slot.Indices)
            {
                Shutdown();
                return result == VK_SUCCESS ? VK_ERROR_OUT_OF_DEVICE_MEMORY : result;
            }
        }
        return VK_SUCCESS;
    }

    VkResult AuxiliaryZUIDrawCommands::Prepare(uint32_t slot_index, const ZUIRenderPayload& payload, const AuxiliaryZUIBindings& bindings)
    {
        if (!m_allocator || slot_index >= m_slots.size() || !bindings.Pipeline || !bindings.Layout || !bindings.TextureCapacity || bindings.DescriptorSetCount > m_max_descriptor_sets || (bindings.DescriptorSetCount && !bindings.DescriptorSets))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        auto& slot = m_slots[slot_index];
        if (payload.VtxCount > ZUIPass::VertexCapacity || payload.IdxCount > ZUIPass::IndexCapacity || payload.CmdCount > ZUIPass::IndexCapacity + 1 || (payload.VtxCount && !payload.Vtx) || (payload.IdxCount && !payload.Idx) || (payload.CmdCount && !payload.Cmds) || !std::isfinite(payload.Scale[0]) || !std::isfinite(payload.Scale[1]) || !(payload.Scale[0] > 0.f) || !(payload.Scale[1] > 0.f) || !std::isfinite(payload.Translate[0]) || !std::isfinite(payload.Translate[1]))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        for (uint32_t index = 0; index < payload.IdxCount; ++index)
        {
            if (payload.Idx[index] >= payload.VtxCount)
            {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
        for (uint32_t index = 0; index < payload.CmdCount; ++index)
        {
            if (payload.Cmds[index].ElemCount && payload.Cmds[index].TexIdx >= bindings.TextureCapacity)
            {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
        for (uint32_t index = 0; index < bindings.DescriptorSetCount; ++index)
        {
            if (!bindings.DescriptorSets[index])
            {
                return VK_ERROR_INITIALIZATION_FAILED;
            }
        }
        VkResult status = VK_SUCCESS;
        if ((payload.VtxCount && !m_allocator->WriteHostBuffer(slot.Vertices, payload.Vtx, sizeof(UI::ZUIDrawVtx) * payload.VtxCount, 0, &status)) || (payload.IdxCount && !m_allocator->WriteHostBuffer(slot.Indices, payload.Idx, sizeof(uint16_t) * payload.IdxCount, 0, &status)))
        {
            return status == VK_SUCCESS ? VK_ERROR_MEMORY_MAP_FAILED : status;
        }
        return VK_SUCCESS;
    }

    void AuxiliaryZUIDrawCommands::Record(uint32_t slot_index, Hardwares::CommandBuffer& commands, VkExtent2D extent, const ZUIRenderPayload& payload, const AuxiliaryZUIBindings& bindings) const
    {
        const auto& slot = m_slots[slot_index];
        commands.SetViewport(extent.width, extent.height);
        commands.BindGraphicsPipeline(bindings.Pipeline, bindings.Layout);
        commands.BindVertexBuffer(slot.Vertices);
        commands.BindIndexBuffer(slot.Indices, VK_INDEX_TYPE_UINT16);
        commands.BindGraphicsDescriptorSets(bindings.DescriptorSetCount, bindings.DescriptorSets);
        payload.VisitDrawBatches(
            extent,
            payload.IdxCount,
            [](void* context, const ZUIDrawBatch& batch) {
                auto& command_buffer = *static_cast<Hardwares::CommandBuffer*>(context);
                command_buffer.SetScissor(batch.Scissor.extent.width, batch.Scissor.extent.height, batch.Scissor.offset.x, batch.Scissor.offset.y);
                command_buffer.PushConstants(VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(batch.Push), &batch.Push);
                command_buffer.DrawIndexed(batch.IndexCount, 1, batch.IndexOffset, 0, 0);
            },
            &commands);
    }

    void AuxiliaryZUIDrawCommands::Shutdown()
    {
        if (!m_allocator)
        {
            return;
        }
        for (auto& slot : m_slots)
        {
            m_allocator->FreeBuffer(slot.Vertices);
            m_allocator->FreeBuffer(slot.Indices);
        }
        m_allocator           = nullptr;
        m_max_descriptor_sets = 0;
    }

    AuxiliaryZUIRenderer::~AuxiliaryZUIRenderer()
    {
        assert(!m_swapchain && "Auxiliary ZUI renderer requires presentation-safe shutdown");
    }

    VkResult AuxiliaryZUIRenderer::Initialize(Core::Memory::GpuAllocator* allocator, VkDevice device, VkQueue queue, Hardwares::AuxiliarySwapchain* swapchain, bool maintenance_enabled)
    {
        if (m_swapchain || !queue || !swapchain || !swapchain->Handle())
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        VkResult result = m_draw.Initialize(allocator, device);
        if (result != VK_SUCCESS)
        {
            return result;
        }
        result = m_presenter.Initialize(device, queue, swapchain, maintenance_enabled);
        if (result != VK_SUCCESS)
        {
            m_draw.Shutdown();
            return result;
        }
        m_swapchain = swapchain;
        return VK_SUCCESS;
    }

    VkResult AuxiliaryZUIRenderer::TryAcquire(Hardwares::AuxiliaryFrame* out)
    {
        return m_presenter.TryAcquire(out);
    }

    VkResult AuxiliaryZUIRenderer::Record(Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, const ZUIRenderPayload& payload, const AuxiliaryZUIBindings& bindings)
    {
        if (!m_swapchain || !m_presenter.IsAcquired(frame) || !commands.GetHandle() || !bindings.Release)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        auto& slot = m_slots[frame.Slot];
        if (slot.RecordedGeneration == frame.Generation)
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        const VkResult result = m_draw.Prepare(frame.Slot, payload, bindings);
        if (result != VK_SUCCESS)
        {
            return result;
        }
        if (!m_presenter.AttachFrameLease(frame, bindings.Release, bindings.ReleaseContext))
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        m_draw.Record(frame.Slot, commands, m_swapchain->Extent(), payload, bindings);
        slot.RecordedGeneration = frame.Generation;
        slot.RecordedCommands   = commands.GetHandle();
        return VK_SUCCESS;
    }

    VkResult AuxiliaryZUIRenderer::SubmitAndPresent(Hardwares::AuxiliaryFrame frame, Hardwares::CommandBuffer& commands, bool* submitted)
    {
        if (submitted)
        {
            *submitted = false;
        }
        if (!m_swapchain || !submitted || !m_presenter.IsAcquired(frame) || m_slots[frame.Slot].RecordedGeneration != frame.Generation || m_slots[frame.Slot].RecordedCommands != commands.GetHandle())
        {
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        return m_presenter.SubmitAndPresent(frame, commands.GetHandle(), submitted);
    }

    VkResult AuxiliaryZUIRenderer::Cancel(Hardwares::AuxiliaryFrame frame)
    {
        return m_presenter.Cancel(frame);
    }

    VkResult AuxiliaryZUIRenderer::PollFrame(Hardwares::AuxiliaryFrame frame)
    {
        return m_presenter.PollFrame(frame);
    }

    VkResult AuxiliaryZUIRenderer::TryShutdown(bool device_lost_and_drained)
    {
        const VkResult result = m_presenter.TryShutdown(device_lost_and_drained);
        if (result != VK_SUCCESS)
        {
            return result;
        }
        m_draw.Shutdown();
        m_slots     = {};
        m_swapchain = nullptr;
        return VK_SUCCESS;
    }
} // namespace ZEngine::Rendering::Renderers
