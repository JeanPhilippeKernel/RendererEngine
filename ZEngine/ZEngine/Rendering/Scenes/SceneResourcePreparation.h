#pragma once
#include <ZEngine/Rendering/RenderResourceManager.h>

namespace ZEngine::ECS
{
    class SceneInstance;
}
namespace ZEngine::Managers
{
    class CookedCpuAssetSet;
}

namespace ZEngine::Rendering::Scenes
{
    /// Owns one scene's retained GPU-resource preparation. The scene instance,
    /// render adapter and resource manager must outlive this owner.
    class SceneResourcePreparation final
    {
    public:
        ~SceneResourcePreparation();
        SceneResourcePreparation()                                                                                 = default;
        SceneResourcePreparation(const SceneResourcePreparation&)                                                  = delete;
        SceneResourcePreparation&                                       operator=(const SceneResourcePreparation&) = delete;

        [[nodiscard]] bool                                              Prepare(ECS::SceneInstance&, RenderScene&, std::span<const uuids::uuid>, RenderResourceManager&, ECS::SceneRequestId, uint64_t, const SceneInitialView&, const Managers::CookedCpuAssetSet*, bool* terminal_failure, bool retain_until_retirement = false, std::span<const uint64_t> expected_cpu_versions = {}, std::span<const Meshes::RetainedMaterialBinding> expected_materials = {}, bool check_expected_materials = false);
        [[nodiscard]] bool                                              Poll(RenderResourceManager::SceneResourcePreparationResult*) const;
        [[nodiscard]] RenderResourceManager::SceneResourcePreparationId InitialResources();
        /// Begin nonblocking retirement while the scene owner remains alive.
        /// No new frame may be published using this preparation afterward.
        [[nodiscard]] bool                                              BeginRetirement();
        /// Finish only once the resource manager has drained its readers and GPU work.
        [[nodiscard]] bool                                              FinishRetirement();
        /// @brief Report whether all expected instances have been collected.
        [[nodiscard]] bool                                              InstancesCollected(size_t count) const noexcept;
        /// @brief Report whether a resource preparation is active.
        [[nodiscard]] bool                                              HasPreparation() const noexcept;

    private:
        RenderResourceManager*                            m_resources               = nullptr;
        RenderResourceManager::SceneResourcePreparationId m_preparation             = {};
        uint32_t                                          m_instances_copied        = 0;
        bool                                              m_cooked                  = false;
        bool                                              m_retain_until_retirement = false;
        bool                                              m_retiring                = false;
    };
} // namespace ZEngine::Rendering::Scenes
