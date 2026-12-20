#pragma once
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/Controllers/ICameraController.h>
#include <ZEngine/Core/Containers/MPSCQueue.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/TimeStep.h>
#include <ZEngine/Core/VFS/IVFSBackend.h>
#include <ZEngine/Gameplay/GameplaySchedule.h>
#include <ZEngine/Rendering/Scenes/RenderScene.h>
#include <ZEngine/Windows/CoreWindow.h>
#include <ZEngine/Windows/WindowConfiguration.h>
#include <ZEngine/ZEngineDef.h>

namespace ZEngine
{
    struct EngineContext;
}

namespace ZEngine::ECS
{
    class SceneComponentSchemaRegistry;
    struct SceneDiagnostics;
} // namespace ZEngine::ECS

namespace ZEngine::Applications
{
    struct RenderTargetResizeRequest
    {
        uint32_t Width  = 0;
        uint32_t Height = 0;
    };

    struct ApplicationState
    {
        Core::Containers::MPSCQueue<RenderTargetResizeRequest, 128> RenderTargetResizeRequests = {};
    };

    ZDEFINE_PTR(ApplicationState);

    struct GameApplication
    {
        using GameplaySchemaRegistrar = bool (*)(ECS::SceneComponentSchemaRegistry&, ECS::SceneDiagnostics*);

        /// Copy the project's fixed-step dispatch list before or during OnInitializing.
        /// The optional registrar installs project schemas before either host opens a scene.
        [[nodiscard]] Gameplay::ScheduleInstallResult ConfigureGameplay(std::span<const Gameplay::FixedPhaseDefinition>, uint32_t max_commands = ECS::WorldCommands::DEFAULT_COMMAND_CAPACITY, ECS::RuntimeWorldBehavior behavior = {}, GameplaySchemaRegistrar schemas = nullptr) noexcept;

        virtual ~GameApplication()                                     = default;

        bool                                       EnableRenderOverlay = false;
        cstring                                    ConfigFile          = nullptr;
        cstring                                    WorkingSpacePath    = nullptr;
        Core::VFS::IVFSBackend*                    VFSBackend          = nullptr;
        Windows::WindowConfiguration               WindowCfg           = {};

        Core::Memory::MemoryManager*               Memory              = nullptr;
        Windows::CoreWindowPtr                     CurrentWindow       = nullptr;
        ApplicationStatePtr                        State               = nullptr;
        AppRenderPipelinePtr                       RenderPipeline      = nullptr;
        Controllers::ICameraControllerPtr          CameraController    = nullptr;
        Rendering::Scenes::RenderScenePtr          CurrentScene        = nullptr;

        void                                       Initialize(Core::Memory::MemoryManager* memory);
        void                                       Update(Core::TimeStep dt);
        /// Sample physical input before the simulation wave; Update reuses it.
        void                                       PollFrameInput();
        [[nodiscard]] virtual Windows::CoreWindow* FrameInputWindow() const;
        virtual void                               ProcessEvent(Core::CoreEvent&);
        void                                       Run();
        virtual void                               PrepareScene(RenderFrameState&);
        /// Main thread, after the scene generation is assigned and before the
        /// immutable frame is published to the render mailbox.
        virtual void                               PrepareScenePublication(RenderFrameState&);
        /// Capture only the editor/runtime view. Does not drain resize requests,
        /// traverse the active scene, or prepare outgoing selection/pick callbacks.
        [[nodiscard]] bool                         CaptureRenderView(RenderFrameState&) const;
        void                                       Shutdown();

        virtual void                               OverrideWindowConfiguration() = 0;

        /// Request denial of project-source services as soon as they are created.
        [[nodiscard]] virtual bool                 WantsSourceIndependenceAudit() const
        {
            return false;
        }

        virtual void               OnInitializing()          = 0;
        virtual void               OnInitialized()           = 0;

        virtual void               OnEvent(Core::CoreEvent&) = 0;
        virtual void               OnUpdate(float dt)        = 0;
        /// Main thread, after input polling and before fixed simulation steps.
        virtual void               OnSimulationInput(EngineContext&);
        /// An application may retain an already synchronized render scene while
        /// an exclusive read-only snapshot worker observes its source world.
        [[nodiscard]] virtual bool ShouldSynchronizeScene() const;

        virtual void               OnPreRender()  = 0;
        virtual void               OnPostRender() = 0;
        virtual void               OnRenderUI()   = 0;

        virtual void               OnClosing()    = 0;
        virtual void               OnClosed()     = 0;

        /// Main-thread user close intent, not teardown. Return false to defer or
        /// cancel (for example, while awaiting unsaved-document consent).
        virtual bool               OnCloseRequested()
        {
            return true;
        }

        /// Main-thread simulation policy, evaluated before any runtime ECS wave,
        /// deferred command flush or Actor::OnTick. Update/UI/render synchronization
        /// remain active while false. Applications run simulation by default.
        [[nodiscard]] virtual bool ShouldSimulate() const
        {
            return true;
        }

        /// Request one fixed simulation step while continuous simulation is off.
        /// The application must retain the request until the completion callback;
        /// an unavailable world or publication guard does not consume it.
        [[nodiscard]] virtual bool ShouldStepSimulation() const;
        virtual void               OnSingleSimulationStepCompleted();

        /// Called after render/pool workers and queued main-thread callbacks stop,
        /// before ECS and asset/device services shut down. Applications owning a
        /// replacement world retire it here and restore engine-owned ECS pointers.
        virtual void               OnWorldShutdown(EngineContext&) {}

        /// Main-thread policy for continuing scene frames without the primary surface.
        [[nodiscard]] virtual bool HasVisibleDetachedViewport() const;

        /// Render-thread hooks for application-owned auxiliary surfaces.
        virtual void               RenderAuxiliaryWindows();
        /// Called after the render loop stops, until all submitted window work retires.
        [[nodiscard]] virtual bool ShutdownAuxiliaryWindows();

    private:
        uint32_t                  m_render_target_width           = 0;
        uint32_t                  m_render_target_height          = 0;
        uint64_t                  m_render_target_resize_sequence = 0;
        bool                      m_input_polled                  = false;
        bool                      m_gameplay_configuration_closed = false;
        ECS::RuntimeSystemCatalog m_gameplay_systems              = {};
        GameplaySchemaRegistrar   m_gameplay_schemas              = nullptr;
    };
    ZDEFINE_PTR(GameApplication);

} // namespace ZEngine::Applications
