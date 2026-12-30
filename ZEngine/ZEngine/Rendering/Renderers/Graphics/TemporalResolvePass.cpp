#include <ZEngine/Rendering/Renderers/Graphics/TemporalResolvePass.h>
#include <ZEngine/Rendering/Renderers/RendererContracts.h>
#include <ZEngine/Rendering/Renderers/SceneRenderTargets.h>
#include <cmath>
#include <utility>

namespace ZEngine::Rendering::Renderers
{
    namespace
    {
        constexpr size_t DepthA = 0, DepthB = 1, DepthC = 2, DepthD = 3;
    }
    void TemporalResolvePass::SetInputs(Textures::TextureHandle history_color, Textures::TextureHandle history_depth, bool history_initialized, bool history_valid, bool composited, float history_weight, float depth_tolerance, TemporalJitter jitter_delta, TemporalJitter current_jitter, Core::Maths::Vec4f depth_projection) noexcept
    {
        // A new frame must not inherit the preceding recording result even if
        // graph registration or execution is skipped before this pass runs.
        m_recorded.store(false, std::memory_order_relaxed);
        m_registered          = false;
        m_history_color       = history_color;
        m_history_depth       = history_depth;
        m_history_initialized = history_initialized;
        m_history_valid       = history_valid;
        m_composited          = composited;
        m_history_weight      = history_weight;
        m_depth_tolerance     = depth_tolerance;
        m_jitter_delta        = jitter_delta;
        m_current_jitter      = current_jitter;
        m_depth_projection    = {
            {depth_projection.x, depth_projection.y, depth_projection.z, depth_projection.w}
        };
    }

    bool TemporalResolvePass::Register(Hardwares::VulkanDevicePtr device, cstring, const RenderGraphFrameContext& frame, RenderGraphResourceBuilderPtr builder, RenderGraphResourceInspectorPtr)
    {
        m_recorded.store(false, std::memory_order_relaxed);
        m_registered = false;
        for (auto& input : m_inputs)
        {
            input = {};
        }
        if (!m_enabled || !device || !device->SwapchainPtr || !builder || !m_history_color.Valid() || !m_history_depth.Valid() || m_history_color == m_history_depth || (m_history_valid && !m_history_initialized) || !std::isfinite(m_history_weight) || !std::isfinite(m_depth_tolerance) || !std::isfinite(m_jitter_delta.X) || !std::isfinite(m_jitter_delta.Y) || !std::isfinite(m_current_jitter.X) || !std::isfinite(m_current_jitter.Y) || !std::isfinite(m_depth_projection[DepthA]) || !std::isfinite(m_depth_projection[DepthB]) ||
            !std::isfinite(m_depth_projection[DepthC]) || !std::isfinite(m_depth_projection[DepthD]) || m_history_weight < 0.f || m_history_weight > 1.f || m_depth_tolerance < 0.f)
        {
            return false;
        }
        const uint32_t width  = frame.RenderWidth ? frame.RenderWidth : device->SwapchainPtr->SwapchainImageWidth;
        const uint32_t height = frame.RenderHeight ? frame.RenderHeight : device->SwapchainPtr->SwapchainImageHeight;
        if (!width || !height)
        {
            return false;
        }
        m_inputs[CurrentColorIndex] = builder->ReadTexture(m_composited ? RendererResourceName::FrameHdrCompositedRenderTargetName : RendererResourceName::FrameHdrColorRenderTargetName, "CurrentColor");
        m_inputs[CurrentDepthIndex] = builder->ReadTexture(RendererResourceName::FrameDepthRenderTargetName, "CurrentDepth");
        m_inputs[MotionIndex]       = builder->ReadTexture(RendererResourceName::FrameMotionRenderTargetName, "MotionVectors");
        m_inputs[ReactiveIndex]     = builder->ReadTexture(RendererResourceName::FrameReactiveRenderTargetName, "ReactiveMask");
        const auto layout           = m_history_initialized ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        m_inputs[HistoryColorIndex] = builder->ReadTexture(builder->ImportTexture("Temporal History Color", m_history_color, layout), "HistoryColor");
        m_inputs[HistoryDepthIndex] = builder->ReadTexture(builder->ImportTexture("Temporal History Depth", m_history_depth, layout), "HistoryDepth");
        for (const auto input : m_inputs)
        {
            if (!input.Valid())
            {
                return false;
            }
        }
        const auto color = DescribeSceneTarget(SceneRenderTarget::TemporalColor, width, height);
        const auto depth = DescribeSceneTarget(SceneRenderTarget::TemporalDepth, width, height);
        m_registered     = builder->WriteColorAttachment(color.Name, color.Spec).Valid() && builder->WriteColorAttachment(depth.Name, depth.Spec).Valid();
        return m_registered;
    }

    bool TemporalResolvePass::TryBuildGraphicsPipelineDescription(Core::Memory::ArenaAllocator*, Specifications::GraphicsPipelineDesc* output) const
    {
        if (!output)
        {
            return false;
        }
        Specifications::GraphicsPipelineDesc description = {};
        description.DebugName                            = "Temporal-Resolve-Pipeline";
        description.EnableDepthTest                      = false;
        description.EnableDepthWrite                     = false;
        description.ShaderSpecificationValue.Name        = "temporal_resolve";
        *output                                          = std::move(description);
        return true;
    }

    void TemporalResolvePass::Prepare(Hardwares::VulkanDevicePtr device, Scenes::SceneDataPtr, RenderGraphResourceInspectorPtr inspector, RenderPasses::RenderPass* pass)
    {
        if (!device || !inspector || !pass)
        {
            return;
        }
        auto*                                                           graphics = static_cast<RenderPasses::GraphicPass*>(pass);
        constexpr Core::Containers::FixedArray<const char*, InputCount> names    = {"CurrentColor", "CurrentDepth", "MotionVectors", "ReactiveMask", "HistoryColor", "HistoryDepth"};
        for (size_t index = 0; index < InputCount; ++index)
        {
            graphics->SetTexture(names[index], inspector->GetTextureHandle(m_inputs[index]));
        }
        graphics->SetSampler("LinearClampToEdgeSampler", device->GlobalLinearClampToEdgeSamplerImageInfo);
    }

    void TemporalResolvePass::Execute(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr inspector, Scenes::SceneDataPtr scene, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext* framebuffer, Hardwares::CommandBufferPtr commands)
    {
        if (!pass || !commands || !framebuffer || framebuffer->Handle == VK_NULL_HANDLE)
        {
            return;
        }
        auto* graphics = static_cast<RenderPasses::GraphicPass*>(pass);
        if (commands->BeginRenderPass(graphics, framebuffer->Handle, false))
        {
            RecordDraw(device, inspector, scene, pass, framebuffer, commands);
            commands->EndRenderPass();
        }
    }

    bool TemporalResolvePass::RecordDraw(Hardwares::VulkanDevicePtr device, RenderGraphResourceInspectorPtr, Scenes::SceneDataPtr, RenderPasses::RenderPass* pass, Buffers::FramebufferVNext*, Hardwares::CommandBufferPtr commands)
    {
        if (!m_enabled || !device || !device->SwapchainPtr || !device->SwapchainPtr->CurrentFrame || !pass || !commands)
        {
            return false;
        }
        auto* graphics = static_cast<RenderPasses::GraphicPass*>(pass);
        commands->SetViewport(graphics->GetRenderAreaWidth(), graphics->GetRenderAreaHeight());
        commands->SetScissor(graphics->GetRenderAreaWidth(), graphics->GetRenderAreaHeight());
        commands->BindPipeline(graphics->Pipeline);
        commands->BindDescriptorSets(device->SwapchainPtr->CurrentFrame->Index);
        struct PushConstants
        {
            float    HistoryWeight;
            float    DepthTolerance;
            uint32_t HistoryValid;
            float    JitterDeltaX;
            float    JitterDeltaY;
            float    CurrentJitterX;
            float    CurrentJitterY;
            float    DepthA;
            float    DepthB;
            float    DepthC;
            float    DepthD;
        };
        constexpr size_t PushConstantWordCount = 11;
        static_assert(sizeof(PushConstants) == PushConstantWordCount * sizeof(uint32_t));
        const PushConstants constants = {m_history_weight, m_depth_tolerance, m_history_valid ? 1u : 0u, m_jitter_delta.X, m_jitter_delta.Y, m_current_jitter.X, m_current_jitter.Y, m_depth_projection[DepthA], m_depth_projection[DepthB], m_depth_projection[DepthC], m_depth_projection[DepthD]};
        commands->PushConstants(VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
        constexpr uint32_t FullscreenTriangleVertices = 3;
        commands->Draw(FullscreenTriangleVertices, 1, 0, 0);
        m_recorded.store(true, std::memory_order_release);
        return true;
    }
} // namespace ZEngine::Rendering::Renderers
