#include <ZEngine/Rendering/Renderers/Graphics/CascadeShadowPass.h>
#include <ZEngine/Rendering/Renderers/RendererContracts.h>
#include <cstddef>

namespace ZEngine::Rendering::Renderers
{
    bool CascadeShadowPass::Register(Hardwares::VulkanDevicePtr, cstring, const RenderGraphFrameContext&, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr)
    {
        if (!builder || !m_data || m_index >= Shadows::CascadeCount || m_index >= m_data->Count)
        {
            return false;
        }
        builder->ReadBuffer(RendererBufferName::GlobalVertex, "VertexSB");
        builder->ReadBuffer(RendererBufferName::GlobalIndex, "IndexSB");
        builder->ReadBuffer(RendererBufferName::Transform, "TransformSB");
        builder->ReadBuffer(RendererBufferName::RenderData, "DrawDataSB");
        builder->ReadBuffer(RendererBufferName::Material, "MatSB");
        builder->ReadBindless();
        // Use the unculled candidates: objects outside the camera may cast into it.
        builder->ReadIndirectBuffer(RendererBufferName::CullingInput);
        builder->ReadIndirectBuffer(RendererBufferName::ShadowIndirect);
        const auto target = DescribeSceneTarget(static_cast<SceneRenderTarget>(static_cast<uint32_t>(SceneRenderTarget::Shadow0) + m_index), Shadows::CascadeResolution, Shadows::CascadeResolution);
        builder->WriteDepthAttachment(target.Name, target.Spec);
        return true;
    }

    bool CascadeShadowPass::TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator*, Specifications::GraphicsPipelineDesc* output) const
    {
        if (!output)
        {
            return false;
        }
        Specifications::GraphicsPipelineDesc description = {};
        description.DebugName                            = "Cascade-Shadow-Depth";
        description.EnableDepthTest                      = true;
        description.CullMode                             = VK_CULL_MODE_NONE;
        description.ShaderSpecificationValue.Name        = "cascade_shadow";
        *output                                          = std::move(description);
        return true;
    }

    void CascadeShadowPass::Prepare(Hardwares::VulkanDevicePtr device, Scenes::SceneDataPtr scene, RenderGraphResourceInspectorPtr, RenderPasses::RenderPass* pass)
    {
        if (!device || !scene || !pass)
        {
            return;
        }
        auto* graphics = static_cast<RenderPasses::GraphicPass*>(pass);
        graphics->UseTextureArray("TextureArray");
        graphics->SetSampler("LinearWrapSampler", device->GlobalLinearWrapSamplerImageInfo);
    }

    void CascadeShadowPass::Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands)
    {
        if (!pass || !commands || !framebuffer || framebuffer->Handle == VK_NULL_HANDLE)
        {
            return;
        }
        auto* graphics = static_cast<RenderPasses::GraphicPass*>(pass);
        if (!commands->BeginRenderPass(graphics, framebuffer->Handle, false))
        {
            return;
        }
        RecordDraw(device, inspector, scene, pass, framebuffer, commands);
        commands->EndRenderPass();
    }

    bool CascadeShadowPass::RecordDraw(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext*, Hardwares::CommandBufferPtr commands)
    {
        if (!scene || !m_data || m_index >= m_data->Count || !scene->OpaqueIndirectCommandCount || !scene->RMMVertexHandle.IsValid() || !scene->ActiveCullingInputBuffer)
        {
            return true;
        }
        auto* graphics = static_cast<RenderPasses::GraphicPass*>(pass);
        commands->SetViewport(graphics->GetRenderAreaWidth(), graphics->GetRenderAreaHeight());
        commands->SetScissor(graphics->GetRenderAreaWidth(), graphics->GetRenderAreaHeight());
        commands->BindPipeline(graphics->Pipeline);
        commands->BindDescriptorSets(device->SwapchainPtr->CurrentFrame->Index);
        commands->PushConstants(VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(Core::Maths::Mat4f), &m_data->LightViewProjection[m_index]);
        if (scene->ShadowIndirectValid)
        {
            if (scene->ShadowIndirectCounts[m_index])
            {
                const auto offset = VkDeviceSize(m_index) * Scenes::SceneData::MAX_DRAW_COMMANDS * sizeof(VkDrawIndirectCommand);
                commands->DrawIndirect(scene->ShadowIndirectBuffers[device->SwapchainPtr->CurrentFrame->Index].Handle, offset, scene->ShadowIndirectCounts[m_index], sizeof(VkDrawIndirectCommand));
            }
        }
        else
        {
            commands->DrawIndirect(scene->ActiveCullingInputBuffer->Handle, offsetof(Scenes::FrustumCullingInput, Command), scene->OpaqueIndirectCommandCount, sizeof(Scenes::FrustumCullingInput));
        }
        return true;
    }
} // namespace ZEngine::Rendering::Renderers
