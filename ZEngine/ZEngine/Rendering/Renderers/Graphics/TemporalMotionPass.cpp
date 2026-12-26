#include <ZEngine/Rendering/Renderers/Graphics/TemporalMotionPass.h>
#include <ZEngine/Rendering/Renderers/RendererContracts.h>
#include <ZEngine/Rendering/Renderers/SceneRenderTargets.h>

namespace ZEngine::Rendering::Renderers
{
    bool TemporalMotionPass::Register(Hardwares::VulkanDevicePtr device, cstring, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr)
    {
        if (!m_enabled || !device || !device->SwapchainPtr || !builder)
        {
            return false;
        }
        const uint32_t width  = frame.RenderWidth ? frame.RenderWidth : device->SwapchainPtr->SwapchainImageWidth;
        const uint32_t height = frame.RenderHeight ? frame.RenderHeight : device->SwapchainPtr->SwapchainImageHeight;
        if (!width || !height)
        {
            return false;
        }
        if (!builder->ReadBuffer(RendererBufferName::GlobalVertex, "VertexSB").Valid() || !builder->ReadBuffer(RendererBufferName::GlobalIndex, "IndexSB").Valid() || !builder->ReadBuffer(RendererBufferName::Transform, "TransformSB").Valid() || !builder->ReadBuffer(RendererBufferName::RenderData, "DrawDataSB").Valid() || !builder->ReadBuffer(RendererBufferName::Material, "MatSB").Valid() || !builder->ReadBuffer(RendererBufferName::PreviousTransform, "TemporalPreviousTransformSB").Valid() ||
            !builder->ReadBuffer(RendererBufferName::PreviousValidity, "TemporalTransformValiditySB").Valid() || !builder->ReadIndirectBuffer(RendererBufferName::CulledIndirect).Valid())
        {
            return false;
        }
        builder->ReadBindless();
        builder->ReadDepth(RendererResourceName::FrameDepthRenderTargetName);
        const auto target = DescribeSceneTarget(SceneRenderTarget::Motion, width, height);
        return builder->WriteColorAttachment(target.Name, target.Spec).Valid();
    }

    bool TemporalMotionPass::TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator*, Specifications::GraphicsPipelineDesc* output) const
    {
        if (!output)
        {
            return false;
        }
        Specifications::GraphicsPipelineDesc description = {};
        description.DebugName                            = "Temporal-Motion-Pipeline";
        description.EnableDepthTest                      = true;
        description.EnableDepthWrite                     = false;
        description.ShaderSpecificationValue.Name        = "temporal_motion";
        *output                                          = std::move(description);
        return true;
    }

    bool TemporalMotionPass::RecordDraw(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext*, Hardwares::CommandBufferPtr commands)
    {
        if (!m_enabled || !device || !device->SwapchainPtr || !device->SwapchainPtr->CurrentFrame || !scene || !pass || !commands)
        {
            return false;
        }
        if (!scene->OpaqueIndirectCommandCount || !scene->RMMVertexHandle.IsValid())
        {
            return true;
        }
        auto* graphics = static_cast<RenderPasses::GraphicPass*>(pass);
        commands->SetViewport(graphics->GetRenderAreaWidth(), graphics->GetRenderAreaHeight());
        commands->SetScissor(graphics->GetRenderAreaWidth(), graphics->GetRenderAreaHeight());
        commands->BindPipeline(graphics->Pipeline);
        commands->BindDescriptorSets(device->SwapchainPtr->CurrentFrame->Index, &scene->CameraHeapOffset, 1u);
        commands->PushConstants(VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(m_previous_view_projection), &m_previous_view_projection);
        commands->DrawIndirect(scene->GetCulledIndirectBuffer(device->SwapchainPtr->CurrentFrame->Index).Handle, 0, scene->OpaqueIndirectCommandCount);
        return true;
    }
} // namespace ZEngine::Rendering::Renderers
