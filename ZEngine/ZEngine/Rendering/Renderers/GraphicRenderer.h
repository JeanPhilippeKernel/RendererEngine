#pragma once
#include <ZEngine/Hardwares/VulkanDevice.h>
#include <ZEngine/Rendering/Cameras/Camera.h>
#include <ZEngine/Rendering/RenderResourceManager.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <ZEngine/Rendering/Renderers/IRenderer.h>
#include <ZEngine/Rendering/SceneViewMode.h>
#include <ZEngine/Rendering/Scenes/RenderScene.h>
#include <ZEngine/Rendering/Scenes/SkyEnvironment.h>
#include <ZEngine/Rendering/Shadows/CascadeShadowData.h>
#include <ZEngine/Rendering/TemporalJitter.h>
#include <array>

struct RRMTestHelper;
struct GraphicRendererSettingsTestAccess;

namespace ZEngine::Rendering::Renderers
{
    struct LightingPass;
    struct CascadeShadowPass;
    struct TransparentPass;
    struct GbufferPass;
    struct ObjectIdPass;
    struct ObjectIdPickRequest;
    struct GridPass;
    struct DepthPrePass;
    struct GridLabelPass;
    struct GridLabelFrameData;
    struct GizmoPass;
    struct AssetPreviewPass;
    struct GizmoFrameData;
    struct EnvironmentBackgroundPass;
    struct SkySpherePass;
    struct SkyViewLutPass;
    struct AerialPerspectivePass;
    struct SkyCompositePass;
    struct ToneMappingPass;
    struct FxaaPass;
    struct TemporalMotionPass;
    struct TemporalResolvePass;
    struct TemporalReactivePass;
    struct TemporalHistoryImages;
    struct SelectionOutlinePass;
    struct SkyAtmosphereTransmittancePass;
    struct SkyAtmosphereMultiscatteringPass;
    struct SkyAtmosphereSourceRadiancePass;
    struct SkyEnvironmentMipGenerationPass;
    struct SkyEnvironmentDiffuseIrradiancePass;
    struct SkyEnvironmentSpecularPrefilterPass;
} // namespace ZEngine::Rendering::Renderers

namespace ZEngine::Rendering::Renderers
{
    // Render-thread snapshot published for the editor. Its fields remain separate
    // because CPU arenas, VMA/driver accounting, environment policy, and graph
    // transients do not share an enforced capacity.
    struct RendererMemoryStatistics
    {
        Core::Memory::GpuMemoryStatistics Vma                          = {};
        uint64_t                          EnvironmentReservedBytes     = 0;
        uint64_t                          EnvironmentBudgetBytes       = 0;
        VkDeviceSize                      TransientVirtualImageBytes   = 0;
        VkDeviceSize                      TransientPhysicalImageBytes  = 0;
        VkDeviceSize                      TransientVirtualBufferBytes  = 0;
        VkDeviceSize                      TransientPhysicalBufferBytes = 0;
        uint32_t                          TransientImageBackingCount   = 0;
        uint32_t                          TransientBufferBackingCount  = 0;

        [[nodiscard]] VkDeviceSize        TransientVirtualBytes() const
        {
            return TransientVirtualImageBytes + TransientVirtualBufferBytes;
        }

        [[nodiscard]] VkDeviceSize TransientPhysicalBytes() const
        {
            return TransientPhysicalImageBytes + TransientPhysicalBufferBytes;
        }

        [[nodiscard]] VkDeviceSize TransientAliasingSavings() const
        {
            const VkDeviceSize virtual_bytes  = TransientVirtualBytes();
            const VkDeviceSize physical_bytes = TransientPhysicalBytes();
            return virtual_bytes > physical_bytes ? virtual_bytes - physical_bytes : 0;
        }
    };

    struct GraphicRenderer : public IRenderer
    {
        GraphicRenderer();
        ~GraphicRenderer();

        void                                                           Initialize(Hardwares::VulkanDevicePtr device) override;
        void                                                           Deinitialize() override;
        /// Release explicit CPU binding owners before RRM shutdown, after the
        /// render thread has joined. Does not discard accepted GPU use gates.
        void                                                           ReleaseSceneResourceBindingsAfterReadersJoined();
        Hardwares::CommandBuffer*                                      DrawScene(uint8_t frame_index, uint8_t thread_index, Hardwares::CommandBufferPtr const cb, const Cameras::CameraFrameData& camera, const Cameras::CameraFrameData& overlay_camera, const Scenes::PreparedSceneFrame* initial_frame = nullptr);
        /// @brief Accepts an immutable main-thread sky snapshot carried by the frame mailbox.
        bool                                                           HasPreparedSceneTargets(RenderResourceManager::SceneResourcePreparationId resources, uint32_t width, uint32_t height);
        bool                                                           ApplySkyConfig(const Scenes::SkyConfig& sky, const Scenes::SkyCelestialLight& celestial_light, uint64_t revision, uint64_t scene_generation = 0, RenderResourceManager::SceneResourcePreparationId resources = {});
        /// @brief Nonblocking render-owner pump, including skipped/minimized frames.
        void                                                           PollSceneEnvironmentPreparations();
        /// Render-owner refresh of an unpublished retained return bank.
        [[nodiscard]] RenderResourceManager::SceneViewRefreshAdmission BeginSharedSceneViewRefresh(RenderResourceManager::SceneResourcePreparationId, const Scenes::SceneInitialView&);
        /// @brief Pins the published environment and selects it for this immutable camera frame.
        void                                                           BeginSkyFrame(const Cameras::CameraFrameData& camera);
        void                                                           SetViewMode(SceneViewMode mode);
        void                                                           SetRendererSettings(const RendererSettings& settings);
        [[nodiscard]] const Shadows::CascadeShadowData&                ShadowData() const noexcept
        {
            return m_shadow_data;
        }
        /// @brief Prepare history using the current minus previous accepted jitter in render pixels.
        [[nodiscard]] bool        PrepareTemporalFrame(uint32_t frame_index, uint32_t width, uint32_t height, Core::Containers::ArrayView<const Core::Maths::Mat4f> previous_transforms, Core::Containers::ArrayView<const uint32_t> previous_validity, const Core::Maths::Mat4f& previous_view_projection, bool history_valid, TemporalJitter jitter_delta, TemporalJitter current_jitter, const Core::Maths::Mat4f& projection);
        [[nodiscard]] static bool SupportsTemporalProjection(const Core::Maths::Mat4f& projection) noexcept;
        void                      DisableTemporalFrame();
        void                      AbandonTemporalFrameAfterDeviceIdle();
        [[nodiscard]] bool        TemporalSubmissionPending() const noexcept;
        [[nodiscard]] bool        TemporalFrameRecorded() const noexcept
        {
            return m_temporal_frame_recorded;
        }
        [[nodiscard]] bool TemporalFrameReusesHistory() const noexcept
        {
            return m_temporal_history_reused;
        }
        [[nodiscard]] bool                     PrepareCascadeShadows(uint32_t frame_index, const Cameras::CameraFrameData& camera, const Scenes::LightArrayUBO& lights, const ShadowSettings& settings);
        void                                   ApplyGridConfig(const Scenes::SceneGridRenderSnapshot& cfg);
        void                                   ApplyGridLabels(const GridLabelFrameData& frame);
        void                                   ApplyGizmo(const GizmoFrameData& frame);
        /// @brief Enables the outline only for the immutable mailbox frame that owns its token states.
        void                                   ApplySelectionOutline(bool enabled);
        /// @brief Configures an optional one-pixel object-ID readback for the next frame.
        void                                   RequestObjectIdPick(const ObjectIdPickRequest& request);
        void                                   RequestSceneColorCapture(RGReadbackFn complete, RGReadbackCancelFn cancelled, void* context);
        /// @brief Returns the stable frame-color texture used by UI viewport widgets.
        Textures::TextureHandle                GetFrameOutput();
        /// @brief Returns a coherent renderer-memory snapshot for a non-render-thread UI reader.
        [[nodiscard]] RendererMemoryStatistics GetMemoryStatistics() const;
        AssetPreviewPass*                      GetAssetPreviews() const
        {
            return m_asset_preview_pass;
        }

    private:
        friend struct ::RRMTestHelper;
        friend struct ::GraphicRendererSettingsTestAccess;
        bool SubmitSkySnapshot(const Scenes::SkyConfig& sky, const Scenes::SkyCelestialLight& celestial_light, uint64_t revision, Scenes::SkyEnvironmentPublication publication, const RenderResourceManager::SceneEnvironmentPreparation* preparation = nullptr);
        void ReleaseSceneEnvironmentPreparation();
        void EndScenePipelinePreparation();
        void PollSharedSceneEnvironmentPreparation(RenderResourceManager&);
        void ReleaseSharedSceneEnvironmentPreparation();
        enum class SceneTextureSourceState : uint8_t
        {
            Pending,
            Ready,
            Failed,
        };
        SceneTextureSourceState                                                                         PrepareSceneGridLabelFont(const Scenes::PreparedSceneFrame& frame, bool* enabled, RenderResourceManager::TextureVersionPin& retained);
        SceneTextureSourceState                                                                         PrepareSceneTextureSources(const Scenes::SkyEnvironmentSnapshot& snapshot, const Scenes::SkyConfig& config);
        void                                                                                            FinishSkyFrameRecording(bool recorded);
        void                                                                                            PublishFrameOutput(Textures::TextureHandle output);
        void                                                                                            StartPendingSkyBake();
        void                                                                                            PollSkyBake();
        void                                                                                            CollectRetiredSkySnapshots();
        void                                                                                            DiscardSkyTexture(Textures::TextureHandle texture);
        void                                                                                            DiscardSkyResources(const Scenes::SkyEnvironmentResources& resources);
        void                                                                                            PublishMemoryStatistics();
        /// @brief Verifies the shared RGBA16F cubemap contract used by IBL.
        [[nodiscard]] bool                                                                              SupportsEnvironmentLightingResources(const EnvironmentLightingBakeSettings& bake_settings, cstring* out_reason = nullptr) const;
        /// @brief Verifies the additional LUT and source-radiance requirements of atmosphere baking.
        [[nodiscard]] bool                                                                              SupportsAtmosphereBakeResources(const EnvironmentLightingBakeSettings& bake_settings, cstring* out_reason = nullptr) const;
        /// @brief Verifies the transient 2D/3D atmosphere-view resource contract.
        [[nodiscard]] bool                                                                              SupportsAtmosphereViewResources(cstring* out_reason = nullptr) const;
        /// @brief Verifies that one cooked RGBA32F HDRI can be mip-generated on this device.
        [[nodiscard]] bool                                                                              SupportsHDRISourceResources(uint32_t face_resolution, cstring* out_reason = nullptr) const;
        [[nodiscard]] Scenes::AtmosphereStaticResources                                                 CreateAtmosphereStaticResources();
        [[nodiscard]] Textures::TextureHandle                                                           CreateAtmosphereSourceRadiance(const EnvironmentLightingBakeSettings& bake_settings);
        EnvironmentLightingResources                                                                    CreateSkyLightingResources(const EnvironmentLightingBakeSettings& bake_settings);
        static void                                                                                     OnSkyFrameSubmitted(void* context, Rendering::Primitives::Semaphore* timeline, uint64_t timeline_value);
        static void                                                                                     OnSkyFrameCancelled(void* context);
        static void                                                                                     OnSkyBakeStageSubmitted(void* context, Rendering::Primitives::Semaphore* timeline, uint64_t timeline_value);

        // The main thread reads this handle to build the next UI payload while
        // the render thread publishes it after compiling the current graph.
        // Sequence-guard the two 64-bit handle fields so readers never observe
        // a mixed index/generation pair.
        PaddedAtomic<uint64_t>                                                                          m_frame_output_sequence                    = {};
        PaddedAtomic<uint64_t>                                                                          m_frame_output_index                       = {.value = UINT64_MAX};
        PaddedAtomic<uint64_t>                                                                          m_frame_output_generation                  = {};
        PaddedAtomic<uint64_t>                                                                          m_memory_statistics_sequence               = {};
        PaddedAtomic<uint64_t>                                                                          m_vma_allocation_bytes                     = {};
        PaddedAtomic<uint64_t>                                                                          m_vma_block_bytes                          = {};
        PaddedAtomic<uint64_t>                                                                          m_vma_heap_usage_bytes                     = {};
        PaddedAtomic<uint64_t>                                                                          m_vma_heap_budget_bytes                    = {};
        PaddedAtomic<uint64_t>                                                                          m_vma_heap_count                           = {};
        PaddedAtomic<uint64_t>                                                                          m_vma_uses_driver_budget                   = {};
        PaddedAtomic<uint64_t>                                                                          m_environment_reserved_bytes               = {};
        PaddedAtomic<uint64_t>                                                                          m_environment_budget_bytes                 = {};
        PaddedAtomic<uint64_t>                                                                          m_transient_virtual_image_bytes            = {};
        PaddedAtomic<uint64_t>                                                                          m_transient_physical_image_bytes           = {};
        PaddedAtomic<uint64_t>                                                                          m_transient_virtual_buffer_bytes           = {};
        PaddedAtomic<uint64_t>                                                                          m_transient_physical_buffer_bytes          = {};
        PaddedAtomic<uint64_t>                                                                          m_transient_image_backing_count            = {};
        PaddedAtomic<uint64_t>                                                                          m_transient_buffer_backing_count           = {};
        Scenes::SkyEnvironment                                                                          m_sky_environment                          = {};
        IScenePipelinePreparation*                                                                      m_scene_pipeline_preparation               = nullptr;
        RGScenePipelinePreparationState                                                                 m_scene_pipeline_state                     = RGScenePipelinePreparationState::Idle;
        uint64_t                                                                                        m_scene_pipeline_generation                = 0;
        bool                                                                                            m_scene_pipeline_active                    = false;
        uint32_t                                                                                        m_active_scene_preparation_bank            = 0;
        std::array<RenderResourceManager::TextureVersionPin, 6>                                         m_scene_texture_sources                    = {};
        bool                                                                                            m_scene_texture_sources_ready              = false;
        RenderResourceManager::TextureVersionPin                                                        m_scene_grid_font_source                   = {};
        RenderResourceManager::SceneResourceLease                                                       m_scene_sky_lease                          = {};
        RenderResourceManager::SceneResourcePreparationId                                               m_scene_sky_id                             = {};
        RenderResourceManager::SceneResourceLease                                                       m_shared_scene_sky_lease                   = {};
        RenderResourceManager::SceneResourcePreparationId                                               m_shared_scene_sky_id                      = {};
        RenderResourceManager::SceneResourcePreparationId                                               m_shared_scene_source_id                   = {};
        Scenes::SkyEnvironment::SnapshotPin                                                             m_shared_scene_sky_pin                     = {};
        std::array<RenderResourceManager::TextureVersionPin, 6>                                         m_shared_scene_texture_sources             = {};
        RenderResourceManager::TextureVersionPin                                                        m_shared_scene_grid_font_source            = {};
        RGScenePipelinePreparationState                                                                 m_shared_scene_pipeline_state              = RGScenePipelinePreparationState::Idle;
        bool                                                                                            m_shared_scene_pipeline_active             = false;
        bool                                                                                            m_shared_scene_source_activated            = false;
        bool                                                                                            m_shared_scene_refreshing                  = false;
        bool                                                                                            m_shared_scene_refresh_failed              = false;
        uint64_t                                                                                        m_scene_sky_revision                       = 0;
        uint64_t                                                                                        m_sky_revision_sequence                    = 0;
        uint64_t                                                                                        m_presented_scene_generation               = 0;
        uint64_t                                                                                        m_presented_sky_revision                   = 0;
        uint64_t                                                                                        m_presented_render_sky_revision            = 0;
        bool                                                                                            m_scene_sky_cancelled                      = false;
        bool                                                                                            m_sky_frame_acquired                       = false;
        bool                                                                                            m_shadow_build_failed                      = false;
        ObjectIdPass*                                                                                   m_object_id_pass                           = nullptr;
        LightingPass*                                                                                   m_lighting_pass                            = nullptr;
        Shadows::CascadeShadowData                                                                      m_shadow_data                              = {};
        TransparentPass*                                                                                m_transparent_pass                         = nullptr;
        DepthPrePass*                                                                                   m_overlay_depth_pass                       = nullptr;
        GridPass*                                                                                       m_grid_pass                                = nullptr;
        GridLabelPass*                                                                                  m_grid_label_pass                          = nullptr;
        GizmoPass*                                                                                      m_gizmo_pass                               = nullptr;
        AssetPreviewPass*                                                                               m_asset_preview_pass                       = nullptr;
        EnvironmentBackgroundPass*                                                                      m_environment_background_pass              = nullptr;
        SkySpherePass*                                                                                  m_sky_sphere_pass                          = nullptr;
        SkyViewLutPass*                                                                                 m_sky_view_lut_pass                        = nullptr;
        AerialPerspectivePass*                                                                          m_aerial_perspective_pass                  = nullptr;
        SkyCompositePass*                                                                               m_sky_composite_pass                       = nullptr;
        FxaaPass*                                                                                       m_fxaa_pass                                = nullptr;
        TemporalMotionPass*                                                                             m_temporal_motion_pass                     = nullptr;
        TemporalResolvePass*                                                                            m_temporal_resolve_pass                    = nullptr;
        TemporalReactivePass*                                                                           m_temporal_reactive_pass                   = nullptr;
        TemporalHistoryImages*                                                                          m_temporal_history_images                  = nullptr;
        Core::Containers::FixedArray<Core::Memory::BufferView, Scenes::SceneData::MAX_FRAMES_IN_FLIGHT> m_temporal_transform_buffers               = {};
        Core::Containers::FixedArray<Core::Memory::BufferView, Scenes::SceneData::MAX_FRAMES_IN_FLIGHT> m_temporal_validity_buffers                = {};
        float                                                                                           m_temporal_history_weight                  = TaaSettings::DefaultHistoryWeight;
        RendererSettings                                                                                m_applied_renderer_settings                = {};
        bool                                                                                            m_renderer_settings_applied                = false;
        bool                                                                                            m_renderer_settings_need_apply             = false;
        bool                                                                                            m_temporal_frame_active                    = false;
        bool                                                                                            m_temporal_frame_recorded                  = false;
        bool                                                                                            m_temporal_history_reused                  = false;
        bool                                                                                            m_temporal_projection_warning              = false;
        ToneMappingPass*                                                                                m_tone_mapping_pass                        = nullptr;
        ToneMappingPass*                                                                                m_direct_tone_mapping_pass                 = nullptr;
        SelectionOutlinePass*                                                                           m_selection_outline_pass                   = nullptr;
        SkyAtmosphereTransmittancePass*                                                                 m_sky_atmosphere_transmittance_pass        = nullptr;
        SkyAtmosphereMultiscatteringPass*                                                               m_sky_atmosphere_multiscattering_pass      = nullptr;
        SkyAtmosphereSourceRadiancePass*                                                                m_sky_atmosphere_source_radiance_pass      = nullptr;
        SkyEnvironmentMipGenerationPass*                                                                m_sky_hdri_mip_generation_pass             = nullptr;
        SkyEnvironmentMipGenerationPass*                                                                m_sky_atmosphere_mip_generation_pass       = nullptr;
        SkyEnvironmentDiffuseIrradiancePass*                                                            m_sky_diffuse_irradiance_pass              = nullptr;
        SkyEnvironmentSpecularPrefilterPass*                                                            m_sky_specular_prefilter_pass              = nullptr;
        bool                                                                                            m_environment_lighting_resources_supported = false;
        bool                                                                                            m_atmosphere_bake_resources_supported      = false;
        bool                                                                                            m_atmosphere_view_resources_supported      = false;
        cstring                                                                                         m_environment_lighting_unavailable_reason  = "not evaluated";
        cstring                                                                                         m_atmosphere_bake_unavailable_reason       = "not evaluated";
        cstring                                                                                         m_atmosphere_view_unavailable_reason       = "not evaluated";
        Scenes::AtmosphereViewClass                                                                     m_last_atmosphere_view_class               = Scenes::AtmosphereViewClass::Invalid;
    };
    ZDEFINE_PTR(GraphicRenderer);
} // namespace ZEngine::Rendering::Renderers
