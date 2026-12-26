#include <Tetragrama/Components/ZUI/ZUIChrome.h>
#include <Tetragrama/Editor.h>
#include <Tetragrama/Panels/ZUIPanelManagerComponent.h>
#include <ZEngine/Core/VFS/VFSPath.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/UI/ZUIDockspace.h>
#include <ZEngine/UI/ZUIWidgets.h>
#include <algorithm>
#include <cstdio>
#include <iterator>

using namespace ZEngine::UI;

namespace Tetragrama::Panels
{
    namespace Chrome = Tetragrama::Components::Chrome;

    ZUIPanelManagerComponent::ZUIPanelManagerComponent()
    {
        // Keep the exact keys already written by workspace snapshots, including the importer's alias.
        ZUIPanelView* const built_ins[BuiltInCount] = {&viewport, &hierarchy, &output, &inspector, &project, &profiler, &importer, &settings};
        profiler.MenuTitle                          = "Memory Profiler";
        for (auto* view : built_ins)
        {
            (void) RegisterPanelByKey(*view, ZUIDockWorkspace::ViewKey(view), true);
        }
    }

    bool ZUIPanelManagerComponent::RegisterPanelByKey(ZUIPanelView& view, uint64_t key, bool detachable)
    {
        const auto panels = RegisteredPanels();
        if (!key || !view.Title || !view.Title[0] || m_registered_count == std::size(m_registered_panels) || std::any_of(panels.begin(), panels.end(), [&](const auto* registered) { return registered == &view || registered->Key == key; }))
        {
            return false;
        }
        view.Key                                  = key;
        view.Detachable                           = detachable;
        m_registered_panels[m_registered_count++] = &view;
        return true;
    }

    bool ZUIPanelManagerComponent::RegisterPanel(ZUIPanelView& view, cstring stable_id, bool detachable)
    {
        if (Manager.DockTree || !stable_id || !stable_id[0] || !RegisterPanelByKey(view, ZUIDockHashName(stable_id), detachable))
        {
            return false;
        }
        m_extension_default_visibility[m_registered_count - BuiltInCount - 1] = view.Visible;
        return true;
    }

    std::span<ZUIPanelView* const> ZUIPanelManagerComponent::RegisteredPanels() const
    {
        return {m_registered_panels, m_registered_count};
    }

    bool ZUIPanelManagerComponent::HasExtensionPanels() const
    {
        return m_registered_count > BuiltInCount;
    }

    void ZUIPanelManagerComponent::Initialize(Tetragrama::Layers::ZUILayer* parent, cstring name, bool visibility)
    {
        ParentLayer = parent;
        Name        = name;
        Visible     = visibility;

        auto* arena = parent ? &parent->LocalArena : nullptr;
        if (!arena)
        {
            return;
        }

        Manager.Init(arena);
        output.Subscribe();
        Manager.DrawMenuBar          = false; // ZUIDockspaceComponent (shell) owns the menu bar
        Manager.DrawBuiltinStatusBar = false; // ZUIStatusBarComponent owns the status bar
        hierarchy.m_layer            = parent;
        inspector.m_layer            = parent;
        project.m_layer              = parent;
        settings.ParentLayer         = parent;
        settings.ShellPanelManager   = &Manager;
        if (auto* engine = ZEngine::Engine::GetContext())
        {
            if (auto* assets = ZEngine::Managers::AssetManager::Instance())
            {
                auto* editor   = reinterpret_cast<Tetragrama::Editor*>(parent->CurrentApp);
                auto* previews = editor && editor->RenderPipeline && editor->RenderPipeline->SceneRenderer ? editor->RenderPipeline->SceneRenderer->GetAssetPreviews() : nullptr;
                thumbnails.Initialize(assets->Registry, engine->RenderResourceManager, assets->CurrentWorkingSpacePath, previews, engine->VFS);
                project.SetThumbnailService(&thumbnails);
            }
        }
        viewport.Initialize(parent);

        RestoreDefaultLayout();

        importer.Initialize(parent, &project); // allocate importers from ImportPipeline budget

        // EngineAssetsBackend is rooted at the packaged ZodiacEngine directory
        // beside the executable (mounted at /ZodiacEngine).
        // Settings/ is created by the engine build. Verify it exists via the backend,
        // then use VFSPath::ResolveNative to produce the correct native path — no
        // manual string concatenation. A missing settings directory uses the local
        // layout filename so the editor can still start with its default layout.
        char  layout_path[512] = {};
        bool  settings_ok      = false;
        auto* eng              = ZEngine::Engine::GetContext();
        if (eng)
        {
            auto settings_check = ZEngine::Core::VFS::VFSPath::Parse("/Settings");
            auto layout_vpath   = ZEngine::Core::VFS::VFSPath::Parse("/Settings/zui_layout.ini");
            if (settings_check.Succeeded() && layout_vpath.Succeeded() && eng->EngineAssetsBackend.Exists(settings_check.Value()))
            {
                layout_vpath.Value().ResolveNative(eng->EngineAssetsBackend.NativeRoot(), layout_path, sizeof(layout_path));
                settings_ok = true;
            }
        }
        if (!settings_ok)
        {
            snprintf(layout_path, sizeof(layout_path), "zui_layout.ini");
        }

        Manager.SetLayoutPath(layout_path);
        // Legacy title-based layouts cannot disambiguate extension views with equal titles.
        ZUIDockLoad(&Manager, layout_path, m_registered_panels, BuiltInCount);
        Manager.LayoutDirty = false;
        if (!Workspace.AddHost(&Manager, &MainHost))
        {
            ZENGINE_CORE_ERROR("Failed to register the main dock workspace")
        }
    }

    void ZUIPanelManagerComponent::RestoreDefaultLayout()
    {
        auto* tree = Manager.DockTree;
        if (!tree || !tree->Root)
        {
            return;
        }
        ZUIDockReleaseSubtree(tree, tree->Root);
        tree->Root              = ZUIDockAllocNode(tree);
        tree->Root->PctOfParent = 1.f;
        tree->Focused           = nullptr;
        ++tree->Revision;
        std::fill_n(Manager.Panels, ZEngine::UI::kMaxPanels, ZUIPanel{});
        Manager.PanelCount        = 0;
        Manager.PendingCloseCount = 0;
        Manager.FocusedPanelIdx   = 0;
        Manager.Drag              = {};
        Manager.LayoutDirty       = true;
        hierarchy.Visible = viewport.Visible = inspector.Visible = project.Visible = output.Visible = true;

        // Default layout follows the Figma editor frame (3:2503, 1600x1000):
        //   right dock 380 px wide: Outliner (300 px + 4 px gap) over Details;
        //   remaining area: Viewport over Content Browser (286 px of 874).
        constexpr float kRight                                                                      = 380.f / 1600.f;
        constexpr float kOutliner                                                                   = 304.f / 874.f;
        constexpr float kBottom                                                                     = 286.f / 874.f;

        ZUIDockSplitH(Manager.DockTree, Manager.DockTree->Root, 1.f - kRight, 0, 0);
        ZUIDockSplitV(Manager.DockTree, Manager.DockTree->Root->First, 1.f - kBottom, ZUIDockHashName("Viewport"), ZUIDockHashName("Content Browser"));
        ZUIDockSplitV(Manager.DockTree, Manager.DockTree->Root->Last, kOutliner, ZUIDockHashName("Outliner"), ZUIDockHashName("Details"));

        auto* p_hier = Manager.AddPanel(ZUIDockHashName("Outliner"));
        Manager.AddView(p_hier, &hierarchy);

        viewport.Chromeless = true;
        viewport.Closeable  = false; // Main viewport is permanent — no close button
        profiler.Visible    = false; // Hidden by default; opened from status bar
        importer.Visible    = false; // Hidden by default; opened from status bar
        settings.Visible    = false; // Opened from the toolbar or Tools menu
        auto* p_vp          = Manager.AddPanel(ZUIDockHashName("Viewport"));
        Manager.AddView(p_vp, &viewport);
        Manager.AddView(p_vp, &profiler); // Tabs on the Viewport dock slot
        Manager.AddView(p_vp, &importer);
        Manager.AddView(p_vp, &settings);

        auto* p_insp = Manager.AddPanel(ZUIDockHashName("Details"));
        Manager.AddView(p_insp, &inspector);

        auto* p_proj = Manager.AddPanel(ZUIDockHashName("Content Browser"));
        Manager.AddView(p_proj, &project);
        Manager.AddView(p_proj, &output); // Console shares the bottom dock as a tab
        for (uint32_t i = BuiltInCount; i < m_registered_count; ++i)
        {
            auto* view    = m_registered_panels[i];
            view->Visible = m_extension_default_visibility[i - BuiltInCount];
            Manager.AddView(p_proj, view);
        }
    }

    void ZUIPanelManagerComponent::BuildUI(ZUIContext* ctx)
    {
        if (!Visible)
        {
            return;
        }
        thumbnails.Update();
        // Import entry points (Content Browser, File menu, viewport drop) raise ShowImporter; surface the
        // Importer tab here so the request is actually honoured.
        if (ParentLayer && ParentLayer->CurrentApp)
        {
            auto* app = reinterpret_cast<Tetragrama::EditorPtr>(ParentLayer->CurrentApp);
            if (app && app->Configuration && app->Configuration->ShowImporter)
            {
                const bool focus                  = app->Configuration->FocusImporter;
                app->Configuration->ShowImporter  = false;
                app->Configuration->FocusImporter = false;
                if (!app->RevealAssetImporter(focus))
                {
                    Manager.SetPanelVisible(importer.Title, true, true);
                }
            }
        }
        float menu_h   = Chrome::kTopH;       // menu bar + scene tabs + main toolbar
        float status_h = Chrome::kStatusBarH; // matches ZUIStatusBarComponent::kBarH
        Manager.BuildUI(ctx, menu_h, status_h);
    }

} // namespace Tetragrama::Panels
