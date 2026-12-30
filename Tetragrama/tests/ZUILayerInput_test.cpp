#include <Tetragrama/Components/ZUI/ZUIComponent.h>
#include <Tetragrama/EditorDockLayout.h>
#include <Tetragrama/Layers/ZUILayer.h>
#include <Tetragrama/Layers/ZUIWindowHost.h>
#include <Tetragrama/Panels/ZUIPanelManagerComponent.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/Helpers/IntrusivePtr.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIInput.h>
#include <ZEngine/Windows/Events/KeyEvent.h>
#include <ZEngine/Windows/Events/MouseEvent.h>
#include <ZEngine/Windows/Events/TextInputEvent.h>
#include <ZEngine/Windows/Events/WindowEvent.h>
#include <ZEngine/Windows/Inputs/KeyCodeDefinition.h>
#include <gtest/gtest.h>
#include <cstdlib>
#include <vector>

using ZEngine::Core::Containers::FixedArray;

namespace Tetragrama::Layers
{
    struct ZUILayerInputTestAccess
    {
        static void Bind(ZUILayer& layer, ZEngine::UI::ZUIContext& ctx)
        {
            layer.m_ctx = &ctx;
        }
    };
} // namespace Tetragrama::Layers

struct RegisteredDockTestView : ZEngine::UI::ZUIPanelView
{
    void BuildContent(ZEngine::UI::ZUIContext*, float[4]) override {}
};

TEST(ZUILayerWindowTest, PanelRegistryKeepsBuiltInKeysAndDistinguishesDuplicateExtensionTitles)
{
    using ZEngine::UI::ZUIDockHashName;
    RegisteredDockTestView first     = {};
    RegisteredDockTestView second    = {};
    RegisteredDockTestView duplicate = {};
    first.Title = second.Title = duplicate.Title = "Quest Editor";
    auto  storage                                = ZEngine::Helpers::CreateScope<Tetragrama::Panels::ZUIPanelManagerComponent>();
    auto& panels                                 = *storage;
    EXPECT_EQ(panels.importer.Key, ZUIDockHashName("Importer"));
    EXPECT_EQ(panels.profiler.Key, ZUIDockHashName("Profiler"));
    EXPECT_EQ(panels.viewport.Key, ZUIDockHashName("Viewport"));
    EXPECT_EQ(panels.settings.Key, ZUIDockHashName("Engine Settings"));
    EXPECT_TRUE(panels.settings.Detachable);
    const auto built_ins = panels.RegisteredPanels().size();
    ASSERT_TRUE(panels.RegisterPanel(first, "studio.quest.first", true));
    ASSERT_TRUE(panels.RegisterPanel(second, "studio.quest.second", false));
    EXPECT_FALSE(panels.RegisterPanel(duplicate, "studio.quest.first", true));
    EXPECT_FALSE(panels.RegisterPanel(first, "studio.quest.other", true));
    EXPECT_NE(first.Key, second.Key);
    EXPECT_TRUE(first.Detachable);
    EXPECT_FALSE(second.Detachable);
    ASSERT_EQ(panels.RegisteredPanels().size(), built_ins + 2);
    EXPECT_EQ(panels.RegisteredPanels()[built_ins], &first);
    EXPECT_EQ(panels.RegisteredPanels()[built_ins + 1], &second);

    ZEngine::Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(8), {});
    panels.Manager.Init(&memory.MainArena);
    panels.RestoreDefaultLayout();
    EXPECT_FALSE(panels.Manager.IsViewVisible(panels.settings));
    EXPECT_FALSE(panels.RegisterPanel(duplicate, "studio.quest.late", true));
    EXPECT_TRUE(panels.Manager.IsViewVisible(first));
    EXPECT_TRUE(panels.Manager.IsViewVisible(second));
    panels.Manager.SetViewVisible(second, false);
    EXPECT_TRUE(panels.Manager.IsViewVisible(first));
    EXPECT_FALSE(panels.Manager.IsViewVisible(second));
    panels.RestoreDefaultLayout();
    EXPECT_TRUE(panels.Manager.IsViewVisible(second));
    const auto first_key = first.Key;
    first.Title          = "Renamed Quest Editor";
    EXPECT_EQ(ZEngine::UI::ZUIDockWorkspace::ViewKey(&first), first_key);
    panels.Manager.Shutdown();
    memory.Shutdown();
}

TEST(ZUILayerWindowTest, SettingsPanelCanMoveToAnIndependentHostAndBack)
{
    using namespace ZEngine::UI;
    ZEngine::Core::Memory::MemoryManager memory            = {};
    constexpr size_t                     DockTestMemoryMiB = 16;
    memory.Initialize(ZMega(DockTestMemoryMiB), {});
    auto panels = ZEngine::Helpers::CreateScope<Tetragrama::Panels::ZUIPanelManagerComponent>();
    panels->Manager.Init(&memory.MainArena);
    panels->RestoreDefaultLayout();
    panels->Manager.SetViewVisible(panels->settings, true, true);
    ZUIPanelManager detached = {};
    detached.Init(&memory.MainArena);
    ZUIDockWorkspace   workspace = {};
    ZUIWorkspaceHostId main_host = {}, detached_host = {};
    ASSERT_TRUE(workspace.AddHost(&panels->Manager, &main_host));
    ASSERT_TRUE(workspace.AddHost(&detached, &detached_host));
    ZUIWorkspaceViewLocation location = {};
    ASSERT_TRUE(workspace.FindView(panels->settings.Key, &location));
    ZUIWorkspacePanelId source = {};
    ZUIWorkspaceTarget  target = {};
    ASSERT_TRUE(workspace.CapturePanel(main_host, location.DockKey, &source));
    ASSERT_TRUE(workspace.CaptureEmptyHost(detached_host, &target.Panel));
    ASSERT_EQ(workspace.Move(source, panels->settings.Key, false, target), ZUIWorkspaceMoveResult::Success);
    ASSERT_TRUE(workspace.FindView(panels->settings.Key, &location));
    EXPECT_EQ(location.Host.Slot, detached_host.Slot);
    ASSERT_TRUE(workspace.CapturePanel(detached_host, location.DockKey, &source));
    ASSERT_TRUE(workspace.CapturePanel(main_host, ZUIDockHashName("Viewport"), &target.Panel));
    ASSERT_EQ(workspace.Move(source, panels->settings.Key, false, target), ZUIWorkspaceMoveResult::Success);
    ASSERT_TRUE(workspace.FindView(panels->settings.Key, &location));
    EXPECT_EQ(location.Host.Slot, main_host.Slot);
    EXPECT_TRUE(panels->Manager.IsViewVisible(panels->settings));
    detached.Shutdown();
    panels->Manager.Shutdown();
    memory.Shutdown();
}

TEST(ZUILayerWindowTest, OlderWorkspaceKeepsItsLayoutWhenSettingsPanelIsAdded)
{
    using namespace ZEngine::UI;
    using namespace ZEngine::Core::VFS;
    ZEngine::Core::Memory::MemoryManager     memory              = {};
    constexpr size_t                         LayoutTestMemoryMiB = 32;
    constexpr uint32_t                       SavedHostCount      = 2;
    constexpr Tetragrama::DockWindowGeometry FloatingGeometry    = {40, 80, 900, 650};
    constexpr float                          ReturnSplitShare    = 0.5f;
    memory.Initialize(ZMega(LayoutTestMemoryMiB), {});
    {
        VFSMemoryBackend backend = {};
        backend.Initialize(&memory.MainArena);
        ASSERT_TRUE(backend.CreateDir(VFSPath::Parse("/ZodiacEngine").Value()).Succeeded());
        ASSERT_TRUE(backend.CreateDir(VFSPath::Parse("/ZodiacEngine/Settings").Value()).Succeeded());
        VFSContext vfs = {};
        vfs.Initialize(&memory.MainArena);
        ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
        RegisteredDockTestView viewport             = {};
        viewport.Title                              = "Viewport";
        viewport.Key                                = ZUIDockHashName(viewport.Title);
        RegisteredDockTestView console              = {};
        console.Title                               = "Console";
        console.Key                                 = ZUIDockHashName(console.Title);
        Tetragrama::Panels::SettingsPanel settings  = {};
        settings.Key                                = ZUIDockHashName(settings.Title);
        const FixedArray<ZUIPanelView*, 3> views    = {&viewport, &console, &settings};
        Tetragrama::EditorDockLayout       original = {};
        original.HostCount                          = SavedHostCount;
        auto& host                                  = original.Hosts[0];
        host.NodeCount = host.PanelCount = 1;
        host.Nodes[0].Dock               = viewport.Key;
        host.Panels[0].Dock              = viewport.Key;
        host.Panels[0].TabCount          = 1;
        host.Panels[0].Tabs[0]           = {viewport.Key, true};
        auto& floating                   = original.Hosts[1];
        floating.Geometry                = FloatingGeometry;
        floating.NodeCount = floating.PanelCount = 1;
        floating.Nodes[0].Dock                   = console.Key;
        floating.Panels[0].Dock                  = console.Key;
        floating.Panels[0].TabCount              = 1;
        floating.Panels[0].Tabs[0]               = {console.Key, true};
        original.ReturnPlacements[0]             = {console.Key, viewport.Key, 0, 0, ReturnSplitShare, ZUIDropZone::Left, true, 0};
        ASSERT_TRUE(original.Write(vfs));
        Tetragrama::EditorDockLayout strict = {};
        EXPECT_FALSE(strict.Read(vfs, views));
        Tetragrama::EditorDockLayout migrated = {};
        ASSERT_TRUE(migrated.Read(vfs, views, settings.Key));
        ASSERT_EQ(migrated.HostCount, SavedHostCount);
        EXPECT_EQ(migrated.Hosts[1].Geometry, floating.Geometry);
        EXPECT_EQ(migrated.Hosts[1].Panels[0].Tabs[0].View, console.Key);
        EXPECT_EQ(migrated.ReturnPlacements[0].ViewKey, console.Key);
        ASSERT_EQ(migrated.Hosts[0].Panels[0].TabCount, 2u);
        EXPECT_EQ(migrated.Hosts[0].Panels[0].Tabs[0].View, viewport.Key);
        EXPECT_TRUE(migrated.Hosts[0].Panels[0].Tabs[0].Visible);
        EXPECT_EQ(migrated.Hosts[0].Panels[0].Tabs[1].View, settings.Key);
        EXPECT_FALSE(migrated.Hosts[0].Panels[0].Tabs[1].Visible);
        vfs.Shutdown();
    }
    memory.Shutdown();
}

TEST(ZUILayerWindowTest, OlderFullWorkspaceKeepsItsLayoutAndAddsHiddenSettingsPanel)
{
    using namespace ZEngine::UI;
    using namespace ZEngine::Core::VFS;
    constexpr size_t                     MemoryMiB = 32;
    constexpr uint64_t                   FirstKey  = 100;
    ZEngine::Core::Memory::MemoryManager memory    = {};
    memory.Initialize(ZMega(MemoryMiB), {});
    {
        VFSMemoryBackend backend = {};
        backend.Initialize(&memory.MainArena);
        ASSERT_TRUE(backend.CreateDir(VFSPath::Parse("/ZodiacEngine").Value()).Succeeded());
        ASSERT_TRUE(backend.CreateDir(VFSPath::Parse("/ZodiacEngine/Settings").Value()).Succeeded());
        VFSContext vfs = {};
        vfs.Initialize(&memory.MainArena);
        ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
        FixedArray<RegisteredDockTestView, kMaxTabsPerPanel> saved_views = {};
        FixedArray<ZUIPanelView*, kMaxTabsPerPanel + 1>      views       = {};
        Tetragrama::Panels::SettingsPanel                    settings    = {};
        settings.Key                                                     = ZUIDockHashName(settings.Title);
        Tetragrama::EditorDockLayout original                            = {};
        original.HostCount                                               = 1;
        auto& host                                                       = original.Hosts[0];
        host.NodeCount = host.PanelCount = 1;
        host.Nodes[0].Dock               = FirstKey;
        host.Panels[0].Dock              = FirstKey;
        host.Panels[0].TabCount          = kMaxTabsPerPanel;
        for (uint32_t i = 0; i < kMaxTabsPerPanel; ++i)
        {
            saved_views[i].Key     = FirstKey + i;
            views[i]               = &saved_views[i];
            host.Panels[0].Tabs[i] = {saved_views[i].Key, true};
        }
        views[kMaxTabsPerPanel] = &settings;
        ASSERT_TRUE(original.Write(vfs));
        Tetragrama::EditorDockLayout migrated = {};
        ASSERT_TRUE(migrated.Read(vfs, views, settings.Key));
        ASSERT_EQ(migrated.Hosts[0].PanelCount, 2u);
        EXPECT_EQ(migrated.Hosts[0].NodeCount, 1u);
        EXPECT_EQ(migrated.Hosts[0].Panels[0].TabCount, kMaxTabsPerPanel);
        EXPECT_TRUE(migrated.Hosts[0].Panels[1].Hidden);
        EXPECT_EQ(migrated.Hosts[0].Panels[1].Tabs[0].View, settings.Key);
        ASSERT_TRUE(migrated.Write(vfs));
        Tetragrama::EditorDockLayout reread = {};
        EXPECT_TRUE(reread.Read(vfs, views));
        vfs.Shutdown();
    }
    memory.Shutdown();
}

TEST(ZUILayerWindowTest, ExplicitContextsKeepInputAndRetirementIndependent)
{
    ZEngine::Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(16), {});
    ZEngine::UI::ZUIContext first_context  = {};
    ZEngine::UI::ZUIContext second_context = {};
    first_context.InputScale[0] = first_context.InputScale[1] = 1.f;
    second_context.InputScale[0] = second_context.InputScale[1] = 0.5f;
    Tetragrama::Layers::ZUILayer first                          = {};
    Tetragrama::Layers::ZUILayer second                         = {};
    EXPECT_FALSE(first.InitializeForContext(nullptr, nullptr, &first_context));
    EXPECT_FALSE(first.InitializeForContext(&memory.MainArena, nullptr, nullptr));
    ASSERT_TRUE(first.InitializeForContext(&memory.MainArena, nullptr, &first_context));
    ASSERT_TRUE(second.InitializeForContext(&memory.MainArena, nullptr, &second_context));
    EXPECT_FALSE(first.InitializeForContext(&memory.MainArena, nullptr, &second_context));

    ZEngine::Windows::Events::KeyPressedEvent control{ZENGINE_KEY_LEFT_CONTROL, 0};
    first.OnEvent(control);
    EXPECT_TRUE(first_context.CtrlDown);
    EXPECT_FALSE(second_context.CtrlDown);
    ZEngine::Windows::Events::MouseButtonMovedEvent move{200., 80., 0., 0.};
    second.OnEvent(move);
    EXPECT_FLOAT_EQ(second_context.MousePos[0], 100.f);
    EXPECT_FLOAT_EQ(second_context.MousePos[1], 40.f);
    EXPECT_FLOAT_EQ(first_context.MousePos[0], 0.f);
    ZEngine::Windows::Events::MouseButtonPressedEvent press{ZENGINE_KEY_MOUSE_LEFT};
    second.OnEvent(press);
    ZEngine::Windows::Events::WindowFocusLostEvent lost = {};
    first.OnEvent(lost);
    EXPECT_FALSE(first_context.CtrlDown);
    EXPECT_TRUE(second_context.MouseDown[0]);

    Tetragrama::Components::ZUIComponent component = {};
    first.AddComponent(&component);
    first.AddComponent(&component);
    EXPECT_FALSE(first.TryDeinitialize());
    EXPECT_TRUE(first.RemoveComponent(&component));
    EXPECT_FALSE(first.RemoveComponent(&component));
    EXPECT_TRUE(first.TryDeinitialize());
    first.OnEvent(control);
    EXPECT_FALSE(first_context.CtrlDown);
    EXPECT_TRUE(second_context.MouseDown[0]);
    EXPECT_TRUE(second.TryDeinitialize());
    EXPECT_FALSE(second_context.MouseDown[0]);
    memory.Shutdown();
}

struct ZUIWindowHostTestView : ZEngine::UI::ZUIPanelView
{
    uint32_t                 Builds      = 0;
    ZEngine::UI::ZUIContext* LastContext = nullptr;
    void                     BuildContent(ZEngine::UI::ZUIContext* context, float[4]) override
    {
        ++Builds;
        LastContext = context;
    }
};

struct ZUIWindowHostTestState
{
    ZEngine::Core::Memory::MemoryManager Memory              = {};
    ZEngine::UI::ZUIContext              Contexts[2]         = {};
    ZEngine::UI::ZUIFontAtlas            Atlases[2]          = {};
    Tetragrama::Layers::ZUIWindowHost    Hosts[2]            = {};
    Tetragrama::Components::ZUIComponent Component           = {};
    ZEngine::UI::ZUIDockWorkspace        Workspace           = {};
    ZEngine::UI::ZUIPanelManager         MainDock            = {};
    ZUIWindowHostTestView                Views[2]            = {};
    bool                                 ContextsInitialized = false;
    bool                                 ReadActive          = false;
    uint32_t                             ReadSlot            = 0;
    VkInstance                           Instance            = VK_NULL_HANDLE;

    ~ZUIWindowHostTestState()
    {
        if (ReadActive)
        {
            EXPECT_TRUE(Hosts[0].EndOverlayRead(ReadSlot));
        }
        for (auto& host : Hosts)
        {
            host.RetireSurface();
            if (auto* dock = host.DockManager())
            {
                for (uint32_t i = 0; i < dock->PanelCount; ++i)
                {
                    dock->Panels[i].ViewCount = 0;
                }
                EXPECT_TRUE(host.DetachWorkspace());
            }
            if (auto* layer = host.Layer())
            {
                (void) layer->RemoveComponent(&Component);
            }
            EXPECT_TRUE(host.TryShutdown());
        }
        if (Instance)
        {
            vkDestroyInstance(Instance, nullptr);
        }
        if (ContextsInitialized)
        {
            for (auto& context : Contexts)
            {
                ZEngine::UI::ZUIContextDestroy(&context);
            }
        }
        Memory.Shutdown();
    }
};

TEST(ZUILayerWindowTest, MonitorChangeKeepsAnAccessibleTitleBarInPlace)
{
    const FixedArray areas = {
        Tetragrama::DockWindowGeometry{-1920, 40, 1920, 1040}
    };
    const Tetragrama::DockWindowGeometry window = {-1720, 68, 900, 650};
    const Tetragrama::DockWindowInsets   frame  = {8, 28, 8, 8};
    EXPECT_EQ(Tetragrama::FitDockWindowToWorkAreas(window, frame, areas, true), window);
}

TEST(ZUILayerWindowTest, MonitorChangeFitsTheFrameInsideTheRemainingWorkArea)
{
    const FixedArray areas = {
        Tetragrama::DockWindowGeometry{0, 32, 1280, 720}
    };
    const Tetragrama::DockWindowGeometry window   = {-2000, 100, 1800, 900};
    const Tetragrama::DockWindowInsets   frame    = {8, 30, 8, 8};
    const Tetragrama::DockWindowGeometry expected = {8, 62, 1264, 682};
    EXPECT_EQ(Tetragrama::FitDockWindowToWorkAreas(window, frame, areas, true), expected);
}

TEST(ZUILayerWindowTest, WorkAreaChangeRecoversTheTitleEvenWhenTheClientIsVisible)
{
    const FixedArray areas = {
        Tetragrama::DockWindowGeometry{0, 120, 1280, 700}
    };
    const Tetragrama::DockWindowGeometry window   = {780, 60, 600, 480};
    const Tetragrama::DockWindowInsets   frame    = {8, 30, 8, 8};
    const Tetragrama::DockWindowGeometry expected = {672, 150, 600, 480};
    EXPECT_EQ(Tetragrama::FitDockWindowToWorkAreas(window, frame, areas, true), expected);
}

TEST(ZUILayerWindowTest, NativeHostsRouteEventsAndProtectSurfaceLifetime)
{
    if (!std::getenv("ZENGINE_NATIVE_WINDOW_TEST"))
    {
        GTEST_SKIP() << "Requires a desktop Vulkan session";
    }
    ZUIWindowHostTestState state = {};
    state.Memory.Initialize(ZMega(64), {});
    for (auto& context : state.Contexts)
    {
        ZEngine::UI::ZUIContextInit(&context, &state.Memory.MainArena, ZMega(2), ZMega(1), 128, 128);
        context.ScreenW = 128;
        context.ScreenH = 96;
    }
    state.ContextsInitialized                    = true;
    state.Atlases[0].Handle                      = {.Index = 3, .Generation = 7};
    state.Contexts[0].Atlas                      = &state.Atlases[0];
    ZEngine::Windows::WindowConfiguration config = {};
    ASSERT_TRUE(config.Title.try_init(&state.Memory.MainArena, "ZUI host test"));
    config.Width  = 128;
    config.Height = 96;
    ASSERT_TRUE(state.Hosts[0].Initialize(&state.Memory.MainArena, nullptr, &state.Contexts[0], config));
    ASSERT_TRUE(state.Hosts[1].Initialize(&state.Memory.MainArena, nullptr, &state.Contexts[1], config));
    EXPECT_FALSE(state.Hosts[0].ConfigureOverlayStorage(&state.Memory.MainArena, ZMega(1)));
    ASSERT_TRUE(state.Hosts[0].ConfigureOverlayStorage(&state.Memory.MainArena, ZMega(9)));
    EXPECT_FALSE(state.Hosts[0].ConfigureOverlayStorage(&state.Memory.MainArena, ZMega(9)));
    auto* first  = state.Hosts[0].Window()->GetNativeWindow();
    auto* second = state.Hosts[1].Window()->GetNativeWindow();
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(glfwGetWindowAttrib(first, GLFW_VISIBLE), GLFW_FALSE);
    EXPECT_EQ(glfwGetWindowAttrib(second, GLFW_VISIBLE), GLFW_FALSE);

    auto scroll = glfwSetScrollCallback(first, nullptr);
    ASSERT_NE(scroll, nullptr);
    glfwSetScrollCallback(first, scroll);
    scroll(first, 0.0, 2.0);
    EXPECT_FLOAT_EQ(state.Contexts[0].ScrollDelta, 1.f);
    EXPECT_FLOAT_EQ(state.Contexts[1].ScrollDelta, 0.f);
    auto close = glfwSetWindowCloseCallback(first, nullptr);
    ASSERT_NE(close, nullptr);
    glfwSetWindowCloseCallback(first, close);
    glfwSetWindowShouldClose(first, GLFW_TRUE);
    close(first);
    EXPECT_TRUE(state.Hosts[0].CloseRequested());
    EXPECT_FALSE(state.Hosts[1].CloseRequested());
    EXPECT_EQ(glfwWindowShouldClose(first), GLFW_FALSE);
    state.Hosts[0].ClearCloseRequest();
    EXPECT_FALSE(state.Hosts[0].CloseRequested());

    state.Hosts[0].Layer()->AddComponent(&state.Component);
    EXPECT_FALSE(state.Hosts[0].TryShutdown());
    ASSERT_TRUE(state.Hosts[0].Layer()->RemoveComponent(&state.Component));
    state.MainDock.Init(&state.Memory.MainArena);
    ASSERT_NE(state.MainDock.DockTree, nullptr);
    state.MainDock.DockTree->Root->ContentKey = 10;
    state.Views[0].Title                      = "Main";
    state.Views[0].Key                        = 101;
    state.Views[1].Title                      = "Detached";
    state.Views[1].Key                        = 102;
    auto* main_panel                          = state.MainDock.AddPanel(10);
    state.MainDock.AddView(main_panel, &state.Views[0]);
    state.MainDock.AddView(main_panel, &state.Views[1]);
    ZEngine::UI::ZUIWorkspaceHostId main_host     = {};
    ZEngine::UI::ZUIWorkspaceHostId detached_host = {};
    ASSERT_TRUE(state.Workspace.AddHost(&state.MainDock, &main_host));
    ASSERT_TRUE(state.Hosts[0].AttachWorkspace(&state.Workspace, &detached_host));
    ZEngine::UI::ZUIWorkspacePanelId source = {};
    ZEngine::UI::ZUIWorkspaceTarget  target = {};
    ASSERT_TRUE(state.Workspace.CapturePanel(main_host, 10, &source));
    ASSERT_TRUE(state.Workspace.CaptureEmptyHost(detached_host, &target.Panel));
    ASSERT_EQ(state.Workspace.Move(source, 102, false, target), ZEngine::UI::ZUIWorkspaceMoveResult::Success);
    EXPECT_FALSE(state.Hosts[0].DetachWorkspace());
    EXPECT_FALSE(state.Hosts[0].TryShutdown());
    ASSERT_TRUE(state.Hosts[0].ProduceOverlay(1.f / 60.f));
    EXPECT_FALSE(state.Hosts[0].ProduceOverlay(1.f / 60.f));
    EXPECT_GT(state.Views[1].Builds, 0u);
    EXPECT_EQ(state.Views[1].LastContext, &state.Contexts[0]);
    const auto                                             source_adapter = state.Hosts[0].OverlaySource();
    ZEngine::Rendering::Renderers::AuxiliaryZUIOverlayRead read           = {};
    ASSERT_TRUE(source_adapter.Begin(source_adapter.Context, &read));
    state.ReadSlot   = read.Slot;
    state.ReadActive = true;
    ASSERT_NE(read.Payload, nullptr);
    EXPECT_GT(read.Payload->VtxCount, 0u);
    EXPECT_GT(read.Payload->IdxCount, 0u);
    EXPECT_GT(read.FramebufferWidth, 0u);
    EXPECT_GT(read.FramebufferHeight, 0u);
    bool atlas_found = false;
    for (uint32_t i = 0; i < read.Payload->CmdCount; ++i)
    {
        const auto& command = read.Payload->Cmds[i];
        if (command.ElemCount && command.TexIdx == 3)
        {
            EXPECT_TRUE(command.TextureIdentityKnown);
            EXPECT_EQ(command.TextureGeneration, 7u);
            atlas_found = true;
        }
    }
    EXPECT_TRUE(atlas_found);
    ASSERT_TRUE(source_adapter.End(source_adapter.Context, state.ReadSlot));
    state.ReadActive = false;
    ASSERT_TRUE(state.Hosts[0].ProduceOverlay(1.f / 60.f));
    ASSERT_TRUE(source_adapter.Begin(source_adapter.Context, &read));
    state.ReadSlot                                 = read.Slot;
    state.ReadActive                               = true;
    ZEngine::UI::ZUIWorkspaceViewLocation location = {};
    ASSERT_TRUE(state.Workspace.FindView(102, &location));
    ASSERT_TRUE(state.Workspace.CapturePanel(detached_host, location.DockKey, &source));
    ASSERT_TRUE(state.Workspace.CapturePanel(main_host, 10, &target.Panel));
    ASSERT_EQ(state.Workspace.Move(source, 102, false, target), ZEngine::UI::ZUIWorkspaceMoveResult::Success);
    ASSERT_TRUE(state.Hosts[0].DetachWorkspace());
    EXPECT_FALSE(state.Hosts[0].TryShutdown());
    ASSERT_TRUE(state.Hosts[0].EndOverlayRead(state.ReadSlot));
    state.ReadActive = false;
    ASSERT_TRUE(state.Hosts[0].AttachWorkspace(&state.Workspace, &detached_host));
    ASSERT_TRUE(state.Hosts[0].DetachWorkspace());
    ASSERT_TRUE(glfwVulkanSupported());
    uint32_t     count    = 0;
    const char** required = glfwGetRequiredInstanceExtensions(&count);
    ASSERT_NE(required, nullptr);
    std::vector<cstring> extensions(required, required + count);
    VkInstanceCreateInfo create = {};
    create.sType                = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
#if defined(__APPLE__)
    extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
    create.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
#endif
    create.enabledExtensionCount   = static_cast<uint32_t>(extensions.size());
    create.ppEnabledExtensionNames = extensions.data();
    ASSERT_EQ(vkCreateInstance(&create, nullptr, &state.Instance), VK_SUCCESS);
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    ASSERT_EQ(state.Hosts[0].CreateSurface(state.Instance, &surface), VK_SUCCESS);
    ASSERT_NE(surface, VK_NULL_HANDLE);
    EXPECT_FALSE(state.Hosts[0].TryShutdown());
    state.Hosts[0].RetireSurface();
    EXPECT_TRUE(state.Hosts[0].TryShutdown());
    EXPECT_TRUE(state.Hosts[1].Show());
    EXPECT_EQ(glfwGetWindowAttrib(second, GLFW_VISIBLE), GLFW_TRUE);
}

class ZUILayerInputTest : public testing::Test
{
protected:
    ZEngine::UI::ZUIContext      ctx   = {};
    Tetragrama::Layers::ZUILayer layer = {};

    void                         SetUp() override
    {
        Tetragrama::Layers::ZUILayerInputTestAccess::Bind(layer, ctx);
    }
    void Press(ZENGINE_KEYCODE key)
    {
        ZEngine::Windows::Events::KeyPressedEvent event{key, 0};
        layer.OnKeyPressed(event);
    }
    void Release(ZENGINE_KEYCODE key)
    {
        ZEngine::Windows::Events::KeyReleasedEvent event{key};
        layer.OnKeyReleased(event);
    }
    void Text(std::string_view text)
    {
        ZEngine::Windows::Events::TextInputEvent event{text};
        layer.OnTextInputRaised(event);
    }
};

TEST_F(ZUILayerInputTest, ControlUndoRedoAndSelectAllReachTheUI)
{
    Press(ZENGINE_KEY_LEFT_CONTROL);
    Press(ZENGINE_KEY_Z);
    EXPECT_TRUE(ctx.CtrlZPressed);
    Press(ZENGINE_KEY_Y);
    EXPECT_TRUE(ctx.CtrlYPressed);
    Press(ZENGINE_KEY_A);
    EXPECT_TRUE(ctx.CtrlAPressed);
    Release(ZENGINE_KEY_LEFT_CONTROL);
    EXPECT_FALSE(ctx.CtrlDown);
}

TEST_F(ZUILayerInputTest, ScrollEventsReachOnlyTheirOwningContext)
{
    ZEngine::UI::ZUIContext      other_context = {};
    Tetragrama::Layers::ZUILayer other_layer   = {};
    Tetragrama::Layers::ZUILayerInputTestAccess::Bind(other_layer, other_context);
    ZEngine::Windows::Events::MouseButtonWheelEvent first{0.0, 2.0};
    layer.OnEvent(first);
    EXPECT_FLOAT_EQ(ctx.ScrollDelta, 1.f);
    EXPECT_FLOAT_EQ(other_context.ScrollDelta, 0.f);
    ZEngine::Windows::Events::MouseButtonWheelEvent second{0.0, -0.25};
    other_layer.OnEvent(second);
    EXPECT_FLOAT_EQ(ctx.ScrollDelta, 1.f);
    EXPECT_FLOAT_EQ(other_context.ScrollDelta, -0.25f);
}

TEST_F(ZUILayerInputTest, ShortcutEnterActivationAndPressTimeSelectionModifiersReachTheUI)
{
    using namespace ZEngine::Windows::Events;
#if defined(__APPLE__)
    constexpr auto shortcut = ZENGINE_KEY_LEFT_SUPER;
#else
    constexpr auto shortcut = ZENGINE_KEY_LEFT_CONTROL;
#endif
    Press(shortcut);
    Press(ZENGINE_KEY_ENTER);
    EXPECT_TRUE(ctx.CtrlDown);
    EXPECT_TRUE(ctx.EnterPressed);
    Press(ZENGINE_KEY_LEFT_SHIFT);
    MouseButtonPressedEvent press{ZENGINE_KEY_MOUSE_LEFT};
    layer.OnMouseButtonPressed(press);
    Release(shortcut);
    Release(ZENGINE_KEY_LEFT_SHIFT);
    MouseButtonReleasedEvent release{ZENGINE_KEY_MOUSE_LEFT};
    layer.OnMouseButtonReleased(release);
    EXPECT_FALSE(ctx.CtrlDown);
    EXPECT_FALSE(ctx.ShiftDown);
    EXPECT_TRUE(ctx.MousePressCtrl[0]);
    EXPECT_TRUE(ctx.MousePressShift[0]);
}

TEST_F(ZUILayerInputTest, ReleaseModifiersUseThePlatformShortcutAndSurviveLaterNativeKeyEvents)
{
    using namespace ZEngine::Windows::Events;
#if defined(__APPLE__)
    constexpr auto shortcut = ZENGINE_KEY_LEFT_SUPER;
#else
    constexpr auto shortcut = ZENGINE_KEY_LEFT_CONTROL;
#endif
    for (uint32_t modifiers = 0; modifiers < 4; ++modifiers)
    {
        SCOPED_TRACE(modifiers);
        const bool               control = (modifiers & 1) != 0;
        const bool               shift   = (modifiers & 2) != 0;
        MouseButtonPressedEvent  press{ZENGINE_KEY_MOUSE_LEFT};
        MouseButtonReleasedEvent release{ZENGINE_KEY_MOUSE_LEFT};
        layer.OnMouseButtonPressed(press);
        if (control)
        {
            Press(shortcut);
        }
        if (shift)
        {
            Press(ZENGINE_KEY_LEFT_SHIFT);
        }
        layer.OnMouseButtonReleased(release);
        if (control)
        {
            Release(shortcut);
        }
        else
        {
            Press(shortcut);
        }
        if (shift)
        {
            Release(ZENGINE_KEY_LEFT_SHIFT);
        }
        else
        {
            Press(ZENGINE_KEY_LEFT_SHIFT);
        }
        ZEngine::UI::ZUIFeedBeginFrame(&ctx);
        layer.OnMouseButtonReleased(release);
        EXPECT_EQ(ctx.CtrlDown, !control);
        EXPECT_EQ(ctx.ShiftDown, !shift);
        EXPECT_EQ(ctx.MouseReleaseCtrl[0], control);
        EXPECT_EQ(ctx.MouseReleaseShift[0], shift);
        layer.OnMouseButtonPressed(press);
        EXPECT_EQ(ctx.MouseReleaseCtrl[0], control);
        EXPECT_EQ(ctx.MouseReleaseShift[0], shift);
        Release(shortcut);
        Release(ZENGINE_KEY_LEFT_SHIFT);
        layer.OnMouseButtonReleased(release);
    }
}

TEST_F(ZUILayerInputTest, PointerPressPositionIsLatchedInLogicalCoordinatesUntilTheNextPhysicalPress)
{
    using namespace ZEngine::Windows::Events;
    ctx.InputScale[0] = .5f;
    ctx.InputScale[1] = .25f;
    MouseButtonMovedEvent start{200., 80., 0., 0.};
    layer.OnMouseButtonMoved(start);
    MouseButtonPressedEvent press{ZENGINE_KEY_MOUSE_LEFT};
    layer.OnMouseButtonPressed(press);
    EXPECT_FLOAT_EQ(ctx.MousePressPos[0][0], 100.f);
    EXPECT_FLOAT_EQ(ctx.MousePressPos[0][1], 20.f);
    EXPECT_EQ(ctx.MousePressSerial[0], 1u);
    MouseButtonMovedEvent moved{400., 240., 0., 0.};
    layer.OnMouseButtonMoved(moved);
    layer.OnMouseButtonPressed(press); // duplicate event must not reset the base
    EXPECT_FLOAT_EQ(ctx.MousePos[0], 200.f);
    EXPECT_FLOAT_EQ(ctx.MousePressPos[0][0], 100.f);
    EXPECT_FLOAT_EQ(ctx.MousePressPos[0][1], 20.f);
    MouseButtonPressedEvent right{ZENGINE_KEY_MOUSE_RIGHT};
    layer.OnMouseButtonPressed(right);
    EXPECT_FLOAT_EQ(ctx.MousePressPos[1][0], 200.f);
    EXPECT_FLOAT_EQ(ctx.MousePressPos[0][0], 100.f);
    MouseButtonReleasedEvent release{ZENGINE_KEY_MOUSE_LEFT};
    layer.OnMouseButtonReleased(release);
    EXPECT_FLOAT_EQ(ctx.MouseReleasePos[0][0], 200.f);
    EXPECT_FLOAT_EQ(ctx.MouseReleasePos[0][1], 60.f);
    EXPECT_EQ(ctx.MouseReleaseSerial[0], 1u);
    layer.OnMouseButtonPressed(press);
    EXPECT_EQ(ctx.MousePressSerial[0], 2u);
    EXPECT_FLOAT_EQ(ctx.MousePressPos[0][0], 200.f);
    EXPECT_FLOAT_EQ(ctx.MousePressPos[0][1], 60.f);
}

TEST_F(ZUILayerInputTest, RenameAndForwardDeleteReachTheEditorUI)
{
    EXPECT_FALSE(ctx.F2Pressed);
    Press(ZENGINE_KEY_F2);
    EXPECT_TRUE(ctx.F2Pressed);
    Press(ZENGINE_KEY_DELETE);
    EXPECT_TRUE(ctx.DeletePressed);
    EXPECT_TRUE(ctx.DeleteHeld);
    Release(ZENGINE_KEY_DELETE);
    EXPECT_FALSE(ctx.DeleteHeld);
}

TEST_F(ZUILayerInputTest, ReleasingOneSideKeepsTheOtherModifierHeld)
{
    const ZENGINE_KEYCODE pairs[][2] = {
        {ZENGINE_KEY_LEFT_CONTROL, ZENGINE_KEY_RIGHT_CONTROL},
        {  ZENGINE_KEY_LEFT_SHIFT,   ZENGINE_KEY_RIGHT_SHIFT},
        {    ZENGINE_KEY_LEFT_ALT,     ZENGINE_KEY_RIGHT_ALT}
    };
    bool* states[] = {&ctx.CtrlDown, &ctx.ShiftDown, &ctx.AltDown};
    for (int i = 0; i < 3; ++i)
    {
        Press(pairs[i][0]);
        Press(pairs[i][1]);
        Release(pairs[i][0]);
        EXPECT_TRUE(*states[i]);
        Release(pairs[i][1]);
        EXPECT_FALSE(*states[i]);
    }
}

TEST_F(ZUILayerInputTest, NativeFocusLossRetiresBothModifierSidesWithoutWaitingForKeyReleases)
{
    Press(ZENGINE_KEY_LEFT_CONTROL);
    Press(ZENGINE_KEY_RIGHT_CONTROL);
    Press(ZENGINE_KEY_LEFT_SHIFT);
    Press(ZENGINE_KEY_RIGHT_ALT);
    Press(ZENGINE_KEY_LEFT_SUPER);
    ZEngine::Windows::Events::WindowFocusLostEvent lost = {};
    layer.OnEvent(lost);
    EXPECT_FALSE(ctx.CtrlDown);
    EXPECT_FALSE(ctx.ShiftDown);
    EXPECT_FALSE(ctx.AltDown);
    ZEngine::Windows::Events::WindowFocusGainedEvent gained = {};
    layer.OnEvent(gained);
    Press(ZENGINE_KEY_RIGHT_SHIFT);
    EXPECT_TRUE(ctx.ShiftDown);
    EXPECT_FALSE(ctx.CtrlDown);
    EXPECT_FALSE(ctx.AltDown);
    Release(ZENGINE_KEY_RIGHT_SHIFT);
    Text("a");
    EXPECT_STREQ(ctx.TextInput, "a");
}

TEST_F(ZUILayerInputTest, NativeFocusLossRetiresRepeatAndActivationEdgesButPreservesTextOwnership)
{
    ctx.FocusKey        = 42;
    ctx.TextInputActive = true;
    ctx.UndoFieldKey    = 42;
    ctx.UndoTop         = 1;
    Press(ZENGINE_KEY_BACKSPACE);
    Press(ZENGINE_KEY_LEFT);
    Press(ZENGINE_KEY_DELETE);
    Press(ZENGINE_KEY_ENTER);
    Press(ZENGINE_KEY_F2);
    Text("a");
    ZEngine::Windows::Events::WindowFocusLostEvent lost = {};
    layer.OnEvent(lost);
    EXPECT_FALSE(ctx.BackspaceHeld);
    EXPECT_FALSE(ctx.BackspacePressed);
    EXPECT_FALSE(ctx.ArrowLeftHeld);
    EXPECT_FALSE(ctx.ArrowLeftPressed);
    EXPECT_FALSE(ctx.DeleteHeld);
    EXPECT_FALSE(ctx.DeletePressed);
    EXPECT_FALSE(ctx.EnterPressed);
    EXPECT_FALSE(ctx.F2Pressed);
    EXPECT_EQ(ctx.TextInputLen, 0u);
    EXPECT_EQ(ctx.FocusKey, 42u);
    EXPECT_TRUE(ctx.TextInputActive);
    EXPECT_EQ(ctx.UndoFieldKey, 42u);
    EXPECT_EQ(ctx.UndoTop, 1);
}

TEST_F(ZUILayerInputTest, MinimizeRetiresTheDragWithoutPublishingASyntheticDrop)
{
    ZEngine::Windows::Events::MouseButtonPressedEvent press{ZENGINE_KEY_MOUSE_LEFT};
    layer.OnMouseButtonPressed(press);
    ctx.ActiveKey = ctx.DragSourceKey                        = 42;
    ctx.DragPayloadLen                                       = 4;
    ctx.DragDropFired                                        = true;
    ctx.DragTargetKey                                        = 99;
    const auto                                     serial    = ctx.MousePressSerial[0];
    ZEngine::Windows::Events::WindowMinimizedEvent minimized = {};
    layer.OnEvent(minimized);
    EXPECT_FALSE(ctx.MouseDown[0]);
    EXPECT_FALSE(ctx.MousePressed[0]);
    EXPECT_FALSE(ctx.MouseReleased[0]);
    EXPECT_EQ(ctx.ActiveKey, 0u);
    EXPECT_EQ(ctx.DragSourceKey, 0u);
    EXPECT_EQ(ctx.DragPayloadLen, 0u);
    EXPECT_FALSE(ctx.DragDropFired);
    EXPECT_EQ(ctx.DragTargetKey, 0u);
    EXPECT_EQ(ctx.MousePressSerial[0], serial);
    ZEngine::Windows::Events::MouseButtonReleasedEvent release{ZENGINE_KEY_MOUSE_LEFT};
    layer.OnMouseButtonReleased(release);
    EXPECT_FALSE(ctx.MouseReleased[0]);
    layer.OnMouseButtonPressed(press);
    EXPECT_EQ(ctx.MousePressSerial[0], serial + 1);
}

TEST_F(ZUILayerInputTest, CommandIsAShortcutModifierOnlyOnMacOS)
{
    Press(ZENGINE_KEY_LEFT_SUPER);
    Press(ZENGINE_KEY_Z);
    Press(ZENGINE_KEY_A);
    Text("a");
#if defined(__APPLE__)
    EXPECT_TRUE(ctx.CtrlDown);
    EXPECT_TRUE(ctx.CtrlZPressed);
    EXPECT_TRUE(ctx.CtrlAPressed);
    EXPECT_EQ(ctx.TextInputLen, 0u);
    ctx.CtrlZPressed = ctx.CtrlYPressed = false;
    Press(ZENGINE_KEY_RIGHT_SHIFT);
    Press(ZENGINE_KEY_Z);
    EXPECT_TRUE(ctx.CtrlYPressed);
    EXPECT_FALSE(ctx.CtrlZPressed);
    Release(ZENGINE_KEY_RIGHT_SHIFT);
#else
    EXPECT_FALSE(ctx.CtrlDown);
    EXPECT_FALSE(ctx.CtrlZPressed);
    EXPECT_FALSE(ctx.CtrlAPressed);
    EXPECT_STREQ(ctx.TextInput, "a");
#endif
    Press(ZENGINE_KEY_RIGHT_CONTROL);
    Release(ZENGINE_KEY_LEFT_SUPER);
    EXPECT_TRUE(ctx.CtrlDown);
    Release(ZENGINE_KEY_RIGHT_CONTROL);
    EXPECT_FALSE(ctx.CtrlDown);
}

TEST_F(ZUILayerInputTest, ShortcutCharactersAreNotInsertedAndReleaseRestoresTyping)
{
    Press(ZENGINE_KEY_LEFT_CONTROL);
    Press(ZENGINE_KEY_A);
    Text("a");
    EXPECT_TRUE(ctx.CtrlAPressed);
    EXPECT_EQ(ctx.TextInputLen, 0u);
    EXPECT_STREQ(ctx.TextInput, "");
    Release(ZENGINE_KEY_LEFT_CONTROL);
    Text("a");
    EXPECT_EQ(ctx.TextInputLen, 1u);
    EXPECT_STREQ(ctx.TextInput, "a");
}

TEST_F(ZUILayerInputTest, ShiftAndAltTextRemainAvailable)
{
    Press(ZENGINE_KEY_LEFT_SHIFT);
    Text("A");
    Release(ZENGINE_KEY_LEFT_SHIFT);
    Press(ZENGINE_KEY_LEFT_ALT);
    Text("@");
    EXPECT_EQ(ctx.TextInputLen, 2u);
    EXPECT_STREQ(ctx.TextInput, "A@");
}

TEST_F(ZUILayerInputTest, AltGrTextRemainsAvailableOnWindowsAndLinux)
{
    Press(ZENGINE_KEY_LEFT_CONTROL);
    Press(ZENGINE_KEY_RIGHT_ALT);
    Press(ZENGINE_KEY_A);
    EXPECT_FALSE(ctx.CtrlAPressed);
    Text("@");
#if defined(__APPLE__)
    EXPECT_EQ(ctx.TextInputLen, 0u);
#else
    EXPECT_EQ(ctx.TextInputLen, 1u);
    EXPECT_STREQ(ctx.TextInput, "@");
#endif
}
