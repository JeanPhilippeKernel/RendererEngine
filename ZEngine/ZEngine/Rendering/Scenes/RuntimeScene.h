#pragma once
#include <ZEngine/ECS/SceneInstance.h>
#include <ZEngine/Gameplay/LuaSource.h>
#include <ZEngine/Gameplay/LuaWorldBindings.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <ZEngine/Rendering/Scenes/SceneMeshBindings.h>
#include <ZEngine/Rendering/Scenes/SceneResourcePreparation.h>
#include <string_view>

namespace ZEngine::Managers
{
    class CookedCpuAssetSet;
}

namespace ZEngine::Rendering::Scenes
{
    /// @brief Owns an unpublished or active renderer-only scene and its bindings.
    /// @details Scene storage outlives the render adapter and retained resources.
    /// Retire this owner before the resource manager and cache dependencies shut down.
    class RuntimeScene final
    {
    public:
        ~RuntimeScene()                                                           = default;
        RuntimeScene(const RuntimeScene&)                                         = delete;
        RuntimeScene&                              operator=(const RuntimeScene&) = delete;

        /// @brief Build render bindings from a verified cooked asset closure.
        /// @details Success consumes the instance. Validation failure preserves it;
        /// failures after binding starts consume and discard it.
        [[nodiscard]] static bool                  PrepareFromCooked(Helpers::Scope<ECS::SceneInstance>&&, const Managers::CookedCpuAssetSet&, Helpers::Scope<RuntimeScene>*, ECS::SceneDiagnostics*, const SceneMeshBindingLimits& = {});
        /// @brief Return the owned scene instance.
        [[nodiscard]] ECS::SceneInstance&          Instance() noexcept;
        /// @brief Return the scene's render adapter.
        [[nodiscard]] RenderScene&                 Render() noexcept;
        /// @brief Return the owner of the scene's prepared render resources.
        [[nodiscard]] SceneResourcePreparation&    Resources() noexcept;
        /// @brief Return the mesh identities needed by the render bindings.
        [[nodiscard]] std::span<const uuids::uuid> RequiredMeshes() const noexcept;
        /// @brief Return the number of prepared draw instances.
        [[nodiscard]] uint32_t                     DrawCount() const noexcept;
        void                                       SetRendererSettings(const Rendering::RendererSettings& settings) noexcept
        {
            m_renderer_settings = settings;
        }
        [[nodiscard]] const Rendering::RendererSettings& RendererSettings() const noexcept
        {
            return m_renderer_settings;
        }
        [[nodiscard]] ECS::RuntimeBehaviorResources BehaviorResources() const noexcept
        {
            return Gameplay::LuaResources({m_lua_sources.data(), m_lua_source_count});
        }

    private:
        RuntimeScene()                                                                                        = default;
        Helpers::Scope<ECS::SceneInstance>                                                m_instance          = {};
        Core::Containers::FixedArray<Gameplay::LuaWorldSource, Gameplay::MaxLuaInstances> m_lua_sources       = {}; // Source bytes live in m_instance's arena.
        size_t                                                                            m_lua_source_count  = 0;
        RenderScene                                                                       m_render            = {};
        Core::Containers::Array<uuids::uuid>                                              m_meshes            = {};
        uint32_t                                                                          m_draw_count        = 0;
        Rendering::RendererSettings                                                       m_renderer_settings = {};
        SceneResourcePreparation                                                          m_resources         = {};
    };
} // namespace ZEngine::Rendering::Scenes
