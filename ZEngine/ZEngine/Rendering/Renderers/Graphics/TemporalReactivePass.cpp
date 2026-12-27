#include <ZEngine/Rendering/Renderers/Graphics/TemporalReactivePass.h>
#include <ZEngine/Rendering/Renderers/RendererContracts.h>
#include <ZEngine/Rendering/Renderers/SceneRenderTargets.h>
#include <utility>

namespace ZEngine::Rendering::Renderers
{
    bool TemporalReactivePass::Register(Hardwares::VulkanDevicePtr device, cstring, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr)
    {
        if (!m_enabled || !device || !device->SwapchainPtr || !builder)
        {
            return false;
        }
        const uint32_t width  = frame.RenderWidth ? frame.RenderWidth : device->SwapchainPtr->SwapchainImageWidth;
        const uint32_t height = frame.RenderHeight ? frame.RenderHeight : device->SwapchainPtr->SwapchainImageHeight;
        if (!width || !height || !builder->ReadBuffer(RendererBufferName::GlobalVertex, "VertexSB").Valid() || !builder->ReadBuffer(RendererBufferName::GlobalIndex, "IndexSB").Valid() || !builder->ReadBuffer(RendererBufferName::Transform, "TransformSB").Valid() || !builder->ReadBuffer(RendererBufferName::RenderData, "DrawDataSB").Valid() || !builder->ReadBuffer(RendererBufferName::Material, "MatSB").Valid() || !builder->ReadIndirectBuffer(RendererBufferName::CulledIndirect).Valid())
        {
            return false;
        }
        builder->ReadBindless();
        builder->ReadDepth(RendererResourceName::FrameDepthRenderTargetName);
        const auto target = DescribeSceneTarget(SceneRenderTarget::Reactive, width, height);
        return builder->WriteColorAttachment(target.Name, target.Spec).Valid();
    }

    bool TemporalReactivePass::TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator*, Specifications::GraphicsPipelineDesc* output) const
    {
        if (!output)
        {
            return false;
        }
        Specifications::GraphicsPipelineDesc description = {};
        description.DebugName                            = "Temporal-Reactive-Pipeline";
        description.EnableDepthTest                      = true;
        description.EnableDepthWrite                     = false;
        description.CullMode                             = VK_CULL_MODE_NONE;
        description.ShaderSpecificationValue.Name        = "temporal_reactive";
        *output                                          = std::move(description);
        return true;
    }

    bool TemporalReactivePass::RecordDraw(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext*, Hardwares::CommandBufferPtr commands)
    {
        if (!m_enabled || !device || !device->SwapchainPtr || !device->SwapchainPtr->CurrentFrame || !scene || !pass || !commands)
        {
            return false;
        }
        if (!scene->TransparentIndirectCommandCount || !scene->RMMVertexHandle.IsValid())
        {
            return true;
        }
        auto* graphics = static_cast<RenderPasses::GraphicPass*>(pass);
        commands->SetViewport(graphics->GetRenderAreaWidth(), graphics->GetRenderAreaHeight());
        commands->SetScissor(graphics->GetRenderAreaWidth(), graphics->GetRenderAreaHeight());
        commands->BindPipeline(graphics->Pipeline);
        commands->BindDescriptorSets(device->SwapchainPtr->CurrentFrame->Index, &scene->CameraHeapOffset, 1u);
        commands->DrawIndirect(scene->GetCulledIndirectBuffer(device->SwapchainPtr->CurrentFrame->Index).Handle, scene->OpaqueIndirectCommandCount * sizeof(VkDrawIndirectCommand), scene->TransparentIndirectCommandCount);
        return true;
    }
} // namespace ZEngine::Rendering::Renderers
