// New panel-manager-based UI (replaces old per-component system)
#include <GLFW/glfw3.h>
#include <Tetragrama/Components/ZUI/ZUIDockspaceComponent.h>
#include <Tetragrama/Components/ZUI/ZUIStatusBarComponent.h>
#include <Tetragrama/Controllers/EditorCameraController.h>
#include <Tetragrama/Editor.h>
#include <Tetragrama/EditorLuaAuthoring.h>
#include <Tetragrama/EditorPlayCamera.h>
#include <Tetragrama/EditorSceneIO.h>
#include <Tetragrama/Gizmo/GizmoDebugFrame.h>
#include <Tetragrama/Layers/ZUIWindowHost.h>
#include <Tetragrama/Panels/PanelHelpers.h>
#include <Tetragrama/Panels/ProjectViewPanel.h>
#include <Tetragrama/Panels/ZUIPanelManagerComponent.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/CoreEvent.h>
#include <ZEngine/Core/MainThreadScheduler.h>
#include <ZEngine/Core/VFS/Registry/AssetRecord.h>
#include <ZEngine/ECS/SceneRuntimeCamera.h>
#include <ZEngine/ECS/Systems/LightSyncSystem.h>
#include <ZEngine/ECS/Systems/TransformSyncSystem.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Gameplay/LuaWorldBindings.h>
#if defined(ZENGINE_EDITOR_LUA)
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Gameplay/LuaWorldBehavior.h>
#endif
#include <ZEngine/Helpers/Filesystem.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Importers/ImportCoordinator.h>
#include <ZEngine/Input/InputManager.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/Profiling/Profiling.h>
#include <ZEngine/Rendering/RendererSettingsFile.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIFont.h>
#include <ZEngine/UI/ZUIIcons.h>
#include <ZEngine/UI/ZUIInput.h>
#include <ZEngine/UI/ZUIInteraction.h>
#include <ZEngine/UI/ZUIKey.h>
#include <ZEngine/Windows/Events/KeyEvent.h>
#include <ZEngine/Windows/Events/WindowEvent.h>
#include <ZEngine/Windows/GLFWRuntime.h>
#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <span>
#include <utility>

using ZEngine::Core::Containers::FixedArray;

using namespace ZEngine;
using namespace ZEngine::Core::Containers;
using namespace ZEngine::Core::Memory;
using namespace ZEngine::Helpers;
using namespace Tetragrama::Layers;
using ZEngine::UI::ZUIDragPayloadKind;
using PlayAdmissionOutcome = Tetragrama::EditorPlayAdmissionReport::Outcome;

namespace Tetragrama
{
    struct EditorFloatingDockHost
    {
        ZEngine::Core::Memory::ArenaAllocator Arena                    = {};
        Editor*                               Owner                    = nullptr;
        cstring                               PendingTitle             = nullptr;
        uint64_t                              ObservedWorkAreaRevision = 0;
        DockWindowGeometry                    RequestedGeometry        = {};
        DockWindowGeometry                    SavedGeometry            = {};
        uint32_t                              SourceTab                = ZEngine::UI::kWholePanel;
        Layers::ZUIWindowHost                 Host                     = {};
        ZEngine::UI::ZUIContext               Context                  = {};
        ZEngine::UI::ZUIWorkspaceHostId       HostId                   = {};
        ZEngine::UI::ZUIWorkspacePanelId      Source                   = {};
        bool                                  Active                   = false;
        bool                                  ContextInitialized       = false;
        bool                                  Shown                    = false;
        bool                                  Closing                  = false;
        bool                                  HasRequestedPosition     = false;
    };

    static ZEngine::UI::ZUIDockNode* FindDockAt(ZEngine::UI::ZUIDockNode* node, float x, float y)
    {
        if (!node || x < node->RectMin[0] || y < node->RectMin[1] || x >= node->RectMax[0] || y >= node->RectMax[1])
        {
            return nullptr;
        }
        if (!node->First)
        {
            return node->ContentKey ? node : nullptr;
        }
        for (auto* child = node->First; child; child = child->Next)
        {
            if (auto* result = FindDockAt(child, x, y))
            {
                return result;
            }
        }
        return nullptr;
    }

    static bool SameDockHost(ZEngine::UI::ZUIWorkspaceHostId first, ZEngine::UI::ZUIWorkspaceHostId second)
    {
        return first.Slot == second.Slot && first.Generation == second.Generation;
    }

    static std::span<const uint64_t> DockSelection(const ZEngine::UI::ZUIWorkspacePanelId& panel, uint32_t tab)
    {
        if (tab == ZEngine::UI::kWholePanel)
        {
            return {panel.ViewKeys, panel.ViewCount};
        }
        if (tab < panel.ViewCount)
        {
            return {panel.ViewKeys + tab, 1};
        }
        return {};
    }

    static bool HasDockViews(const ZEngine::UI::ZUIPanelManager* manager)
    {
        if (manager)
        {
            for (uint32_t i = 0; i < manager->PanelCount; ++i)
            {
                if (manager->Panels[i].ViewCount)
                {
                    return true;
                }
            }
        }
        return false;
    }

    void Editor::ProcessDockWindowDrag()
    {
        if (!m_panel_manager || !RenderPipeline || !RenderPipeline->ZUICtx || !CurrentWindow)
        {
            return;
        }
        m_panel_manager->Manager.ExternalDropPreview = {};
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (auto* manager = floating_host && floating_host->Active ? floating_host->Host.DockManager() : nullptr)
            {
                manager->ExternalDropPreview = {};
            }
        }
        if (SceneChangePromptState().Visible())
        {
            return;
        }
#if defined(__linux__)
        if (glfwGetPlatform() == GLFW_PLATFORM_WAYLAND)
        {
            return;
        }
#endif
        ProcessWindowDockDrag(m_panel_manager->MainHost, *RenderPipeline->ZUICtx, CurrentWindow->GetNativeWindow());
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (floating_host && floating_host->Shown && !floating_host->Closing)
            {
                ProcessWindowDockDrag(floating_host->HostId, floating_host->Context, floating_host->Host.Window()->GetNativeWindow());
            }
        }
    }

    void Editor::ProcessWindowDockDrag(ZEngine::UI::ZUIWorkspaceHostId host, ZEngine::UI::ZUIContext& context, GLFWwindow* native)
    {
        auto&      workspace = m_panel_manager->Workspace;
        auto*      manager   = workspace.FindHost(host);
        const bool released  = context.MouseReleased[0];
        if (!manager || !native || !manager->Drag.Active || !manager->Drag.SrcPanel)
        {
            return;
        }
        if (context.EscapePressed || (!released && !context.MouseDown[0]))
        {
            manager->Drag = {};
            return;
        }
        int    origin_x = 0, origin_y = 0, width = 0, height = 0;
        double cursor_x = 0, cursor_y = 0;
        glfwGetWindowSize(native, &width, &height);
        glfwGetCursorPos(native, &cursor_x, &cursor_y);
        if (cursor_x >= 0 && cursor_y >= 0 && cursor_x < width && cursor_y < height)
        {
            return;
        }
        glfwGetWindowPos(native, &origin_x, &origin_y);
        const double                     screen_x = origin_x + cursor_x;
        const double                     screen_y = origin_y + cursor_y;

        ZEngine::UI::ZUIWorkspacePanelId source   = {};
        if (!workspace.CapturePanel(host, manager->Drag.SrcPanel->DockKey, &source))
        {
            return;
        }
        auto tab = manager->Drag.SrcTabIdx;
        // Keep hidden tabs with the group if its last visible tab leaves.
        if (tab < source.ViewCount && !SameDockHost(host, m_panel_manager->MainHost) && std::count(source.ViewVisibility, source.ViewVisibility + source.ViewCount, true) == 1)
        {
            tab = ZEngine::UI::kWholePanel;
        }
        const auto anchor_tab = tab == ZEngine::UI::kWholePanel ? source.ActiveTab : tab;
        auto*      view       = anchor_tab < source.ViewCount ? manager->Drag.SrcPanel->Views[anchor_tab] : nullptr;
        if (released)
        {
            manager->Drag = {};
        }
        if (!view)
        {
            return;
        }

        struct Destination
        {
            ZEngine::UI::ZUIWorkspaceHostId Host    = {};
            ZEngine::UI::ZUIContext*        Context = nullptr;
            GLFWwindow*                     Native  = nullptr;
        };
        FixedArray<Destination, MaxFloatingDockHosts + 1> destinations = {};
        size_t                                            count        = 0;
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (floating_host && floating_host->Shown && !floating_host->Closing && !SameDockHost(host, floating_host->HostId))
            {
                destinations[count++] = {floating_host->HostId, &floating_host->Context, floating_host->Host.Window()->GetNativeWindow()};
            }
        }
        if (!SameDockHost(host, m_panel_manager->MainHost))
        {
            destinations[count++] = {m_panel_manager->MainHost, RenderPipeline->ZUICtx, CurrentWindow->GetNativeWindow()};
        }
        // Prefer the window the platform reports under the pointer. Some platforms
        // keep hover on the drag owner during capture, so fall back to bounds.
        for (const bool hovered : {true, false})
        {
            for (size_t i = 0; i < count; ++i)
            {
                const auto& destination = destinations[i];
                if (!destination.Native || glfwGetWindowAttrib(destination.Native, GLFW_ICONIFIED) || (glfwGetWindowAttrib(destination.Native, GLFW_HOVERED) == GLFW_TRUE) != hovered)
                {
                    continue;
                }
                int x = 0, y = 0, w = 0, h = 0;
                glfwGetWindowPos(destination.Native, &x, &y);
                glfwGetWindowSize(destination.Native, &w, &h);
                const auto local_x = static_cast<float>(screen_x - x);
                const auto local_y = static_cast<float>(screen_y - y);
                if (local_x < 0.f || local_y < 0.f || local_x >= w || local_y >= h)
                {
                    continue;
                }
                const float ui_x           = local_x * destination.Context->InputScale[0];
                const float ui_y           = local_y * destination.Context->InputScale[1];
                auto*       target_manager = workspace.FindHost(destination.Host);
                if (!target_manager || !target_manager->DockTree || destination.Context->Disabled || destination.Context->ActiveModalKey || destination.Context->PopupStackSize)
                {
                    return;
                }
                const auto*                     leaf   = FindDockAt(target_manager->DockTree->Root, ui_x, ui_y);
                ZEngine::UI::ZUIWorkspaceTarget target = {};
                if (leaf && workspace.CapturePanel(destination.Host, leaf->ContentKey, &target.Panel))
                {
                    const float edge_x = std::min((leaf->RectMax[0] - leaf->RectMin[0]) * 0.25f, 80.f);
                    const float edge_y = std::min((leaf->RectMax[1] - leaf->RectMin[1]) * 0.25f, 80.f);
                    if (ui_y < leaf->RectMin[1] + 30.f && !target.Panel.IsCentral)
                    {
                        target.Zone = ZEngine::UI::ZUIDropZone::Center;
                    }
                    else if (ui_x < leaf->RectMin[0] + edge_x)
                    {
                        target.Zone = ZEngine::UI::ZUIDropZone::Left;
                    }
                    else if (ui_x > leaf->RectMax[0] - edge_x)
                    {
                        target.Zone = ZEngine::UI::ZUIDropZone::Right;
                    }
                    else if (ui_y < leaf->RectMin[1] + edge_y)
                    {
                        target.Zone = ZEngine::UI::ZUIDropZone::Top;
                    }
                    else if (ui_y > leaf->RectMax[1] - edge_y)
                    {
                        target.Zone = ZEngine::UI::ZUIDropZone::Bottom;
                    }
                }
                else
                {
                    const auto* root = target_manager->DockTree->Root;
                    if (!root || ui_x < root->RectMin[0] || ui_x >= root->RectMax[0] || ui_y < root->RectMin[1] || ui_y >= root->RectMax[1] || !workspace.CaptureEmptyHost(destination.Host, &target.Panel))
                    {
                        return;
                    }
                }
                if (released)
                {
                    (void) MoveDockSelection(source, tab, target);
                }
                else if (workspace.CanMove(source, ZEngine::UI::ZUIDockWorkspace::ViewKey(view), tab == ZEngine::UI::kWholePanel, target) == ZEngine::UI::ZUIWorkspaceMoveResult::Success)
                {
                    target_manager->ExternalDropPreview = {target.Panel.DockKey, target.Panel.NodeGeneration, target.Zone};
                }
                return;
            }
        }
        if (released)
        {
            const int position[] = {static_cast<int>(screen_x), static_cast<int>(screen_y)};
            (void) QueuePanelDetach(source, tab, view->Title, position);
        }
    }

    EditorFloatingDockHost* Editor::FindFreeFloatingDockHost() const
    {
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (floating_host && !floating_host->Active && !floating_host->PendingTitle)
            {
                return floating_host;
            }
        }
        return nullptr;
    }

    bool Editor::QueuePanelDetach(const ZEngine::UI::ZUIWorkspacePanelId& source, uint32_t tab, cstring title, const int* position)
    {
        auto*      floating_host = FindFreeFloatingDockHost();
        const auto keys          = DockSelection(source, tab);
        if (!floating_host || !title || keys.empty())
        {
            return false;
        }
        auto*       manager   = m_panel_manager->Workspace.FindHost(source.Host);
        const auto* panel     = manager ? manager->FindPanel(source.DockKey) : nullptr;
        const auto  first_tab = tab == ZEngine::UI::kWholePanel ? 0u : tab;
        if (!panel || panel->ViewCount != source.ViewCount || std::any_of(panel->Views + first_tab, panel->Views + first_tab + keys.size(), [](const auto* view) { return !view || !view->Detachable; }))
        {
            return false;
        }
        for (const auto* window : m_floating_dock_hosts)
        {
            if (!window || window->Shown || window->Closing || (!window->PendingTitle && !window->Active))
            {
                continue;
            }
            const auto queued = DockSelection(window->Source, window->SourceTab);
            if (std::any_of(keys.begin(), keys.end(), [&](uint64_t key) { return std::find(queued.begin(), queued.end(), key) != queued.end(); }))
            {
                return false;
            }
        }
        floating_host->Source       = source;
        floating_host->SourceTab    = tab;
        floating_host->PendingTitle = title;
        if (position)
        {
            floating_host->RequestedGeometry.X  = position[0];
            floating_host->RequestedGeometry.Y  = position[1];
            floating_host->HasRequestedPosition = true;
        }
        return true;
    }

    std::span<ZEngine::UI::ZUIPanelView* const> Editor::RegisteredPanels() const
    {
        return m_panel_manager ? m_panel_manager->RegisteredPanels() : std::span<ZEngine::UI::ZUIPanelView* const>{};
    }

    bool Editor::CanDetachPanel(uint64_t view_key) const
    {
        if (!view_key || !m_panel_manager || !FindFreeFloatingDockHost())
        {
            return false;
        }
        ZEngine::UI::ZUIWorkspaceViewLocation location = {};
        if (!m_panel_manager->Workspace.FindView(view_key, &location) || !SameDockHost(location.Host, m_panel_manager->MainHost) || location.PanelHidden)
        {
            return false;
        }
        const auto* panel = m_panel_manager->Manager.FindPanel(location.DockKey);
        return panel && panel->Views[location.TabIndex]->Visible && panel->Views[location.TabIndex]->Detachable;
    }

    void Editor::RequestDetachPanel(uint64_t view_key)
    {
        if (!CanDetachPanel(view_key))
        {
            return;
        }
        ZEngine::UI::ZUIWorkspaceViewLocation location  = {};
        ZEngine::UI::ZUIWorkspacePanelId      source    = {};
        auto&                                 workspace = m_panel_manager->Workspace;
        if (workspace.FindView(view_key, &location) && workspace.CapturePanel(location.Host, location.DockKey, &source))
        {
            const auto* panel = m_panel_manager->Manager.FindPanel(location.DockKey);
            (void) QueuePanelDetach(source, location.TabIndex, panel->Views[location.TabIndex]->Title);
        }
    }

    bool Editor::IsPanelDetached(uint64_t view_key) const
    {
        ZEngine::UI::ZUIWorkspaceViewLocation location = {};
        return view_key && m_panel_manager && m_panel_manager->Workspace.FindView(view_key, &location) && !SameDockHost(location.Host, m_panel_manager->MainHost);
    }

    bool Editor::FindPanelWindowMove(uint64_t source_key, uint64_t destination_key, ZEngine::UI::ZUIWorkspaceViewLocation& source, ZEngine::UI::ZUIWorkspaceViewLocation& target) const
    {
        if (!m_panel_manager || !source_key || !destination_key)
        {
            return false;
        }
        const auto& workspace = m_panel_manager->Workspace;
        if (!workspace.FindView(source_key, &source) || !workspace.FindView(destination_key, &target) || source.PanelHidden || target.PanelHidden || SameDockHost(source.Host, target.Host) || SameDockHost(target.Host, m_panel_manager->MainHost))
        {
            return false;
        }
        const auto* source_panel = workspace.FindHost(source.Host)->FindPanel(source.DockKey);
        const auto* target_panel = workspace.FindHost(target.Host)->FindPanel(target.DockKey);
        return source_panel->Views[source.TabIndex]->Visible && source_panel->Views[source.TabIndex]->Detachable && target_panel->Views[target.TabIndex]->Visible && target_panel->ViewCount < ZEngine::UI::kMaxTabsPerPanel;
    }

    bool Editor::CanMovePanelToWindow(uint64_t source_key, uint64_t destination_key) const
    {
        ZEngine::UI::ZUIWorkspaceViewLocation source = {};
        ZEngine::UI::ZUIWorkspaceViewLocation target = {};
        return FindPanelWindowMove(source_key, destination_key, source, target);
    }

    void Editor::MovePanelToWindow(uint64_t source_key, uint64_t destination_key)
    {
        ZEngine::UI::ZUIWorkspaceViewLocation from = {};
        ZEngine::UI::ZUIWorkspaceViewLocation to   = {};
        if (!FindPanelWindowMove(source_key, destination_key, from, to))
        {
            return;
        }
        auto&                            workspace = m_panel_manager->Workspace;
        ZEngine::UI::ZUIWorkspacePanelId source    = {};
        ZEngine::UI::ZUIWorkspaceTarget  target    = {};
        if (workspace.CapturePanel(from.Host, from.DockKey, &source) && workspace.CapturePanel(to.Host, to.DockKey, &target.Panel))
        {
            target.InsertAt = to.TabIndex + 1;
            (void) MoveDockSelection(source, from.TabIndex, target);
        }
    }

    void Editor::RefreshLayoutSaveState()
    {
        m_panel_manager->Manager.LayoutSaveSuspended = m_persist_workspace || std::any_of(m_dock_return_placements.begin(), m_dock_return_placements.end(), [](const auto& placement) { return placement.ViewKey != 0; });
    }

    bool Editor::MoveDockSelection(const ZEngine::UI::ZUIWorkspacePanelId& source, uint32_t tab, const ZEngine::UI::ZUIWorkspaceTarget& target)
    {
        const auto keys          = DockSelection(source, tab);
        const bool leaving_main  = SameDockHost(source.Host, m_panel_manager->MainHost);
        const bool entering_main = SameDockHost(target.Panel.Host, m_panel_manager->MainHost);
        if (keys.empty())
        {
            return false;
        }
        auto& workspace = m_panel_manager->Workspace;
        auto* manager   = workspace.FindHost(source.Host);
        auto* panel     = manager ? manager->FindPanel(source.DockKey) : nullptr;
        if (!panel || panel->ViewCount != source.ViewCount)
        {
            return false;
        }

        DockReturnPlacement                                                   origin      = {};
        const auto                                                            first_tab   = tab == ZEngine::UI::kWholePanel ? 0u : tab;
        FixedArray<ZEngine::UI::ZUIPanelView*, ZEngine::UI::kMaxTabsPerPanel> moved_views = {};
        std::copy_n(panel->Views + first_tab, keys.size(), moved_views.begin());
        if (leaving_main)
        {
            const auto free_count = std::count_if(m_dock_return_placements.begin(), m_dock_return_placements.end(), [](const auto& placement) { return !placement.ViewKey; });
            if (static_cast<size_t>(free_count) < keys.size())
            {
                return false;
            }
            origin.Dock          = source.DockKey;
            const auto* leaf     = ZEngine::UI::ZUIDockFindLeaf(manager->DockTree, source.DockKey);
            const auto* neighbor = leaf ? (leaf->Next ? leaf->Next : leaf->Prev) : nullptr;
            if (neighbor && leaf->Parent)
            {
                const bool before = leaf->Next != nullptr;
                origin.Zone       = leaf->Parent->SplitAxis == ZEngine::UI::ZUIAxis::X ? (before ? ZEngine::UI::ZUIDropZone::Left : ZEngine::UI::ZUIDropZone::Right) : (before ? ZEngine::UI::ZUIDropZone::Top : ZEngine::UI::ZUIDropZone::Bottom);
                const float total = leaf->SizePx + neighbor->SizePx;
                origin.Share      = std::clamp(total > 0.f ? leaf->SizePx / total : leaf->PctOfParent, 0.05f, 0.95f);
                auto* first       = neighbor;
                auto* last        = neighbor;
                while (first->First)
                {
                    first = first->First;
                }
                while (last->Last)
                {
                    last = last->Last;
                }
                origin.Neighbor     = first->ContentKey;
                origin.NeighborLast = first != last ? last->ContentKey : 0;
            }
        }

        if (workspace.Move(source, keys.front(), tab == ZEngine::UI::kWholePanel, target) != ZEngine::UI::ZUIWorkspaceMoveResult::Success)
        {
            return false;
        }
        for (size_t i = 0; i < keys.size(); ++i)
        {
            auto* view = moved_views[i];
            if (leaving_main)
            {
                auto free       = std::find_if(m_dock_return_placements.begin(), m_dock_return_placements.end(), [](const auto& placement) { return !placement.ViewKey; });
                *free           = origin;
                free->ViewKey   = keys[i];
                free->Tab       = first_tab + static_cast<uint32_t>(i);
                free->Closeable = view->Closeable;
                view->Closeable = false;
            }
            else if (entering_main)
            {
                auto placement = std::find_if(m_dock_return_placements.begin(), m_dock_return_placements.end(), [key = keys[i]](const auto& entry) { return entry.ViewKey == key; });
                if (placement != m_dock_return_placements.end())
                {
                    view->Closeable = placement->Closeable;
                    *placement      = {};
                }
            }
        }
        RefreshViewportOwner();
        RefreshLayoutSaveState();
        RetireEmptyFloatingDockHosts();
        return true;
    }

    ZEngine::Windows::CoreWindow* Editor::FrameInputWindow() const
    {
        return m_viewport_window ? m_viewport_window->Host.Window() : CurrentWindow;
    }

    ZEngine::Windows::CoreWindow* Editor::WindowForUIContext(const ZEngine::UI::ZUIContext* context) const
    {
        if (!context)
        {
            return nullptr;
        }
        for (auto* window : m_floating_dock_hosts)
        {
            if (window && window->Active && window->Shown && !window->Closing && context == &window->Context)
            {
                return window->Host.Window();
            }
        }
        return !RenderPipeline || context == RenderPipeline->ZUICtx ? CurrentWindow : nullptr;
    }

    ZEngine::UI::ZUIContext* Editor::ViewportContext() const
    {
        return m_viewport_window ? &m_viewport_window->Context : RenderPipeline ? RenderPipeline->ZUICtx : nullptr;
    }

    bool Editor::IsDetachedViewportContext(const ZEngine::UI::ZUIContext* context) const
    {
        return m_viewport_window && context == &m_viewport_window->Context;
    }

    bool Editor::IsDetachedViewportLiveResize(const ZEngine::UI::ZUIContext* context) const
    {
        return IsDetachedViewportContext(context) && m_viewport_window->Host.IsLiveResizeFrame();
    }

    void Editor::RefreshViewportOwner()
    {
        EditorFloatingDockHost*               next     = nullptr;
        ZEngine::UI::ZUIWorkspaceViewLocation viewport = {};
        if (m_panel_manager->Workspace.FindView(ZEngine::UI::ZUIDockHashName("Viewport"), &viewport) && !SameDockHost(viewport.Host, m_panel_manager->MainHost))
        {
            for (auto* window : m_floating_dock_hosts)
            {
                if (window && window->Active && SameDockHost(window->HostId, viewport.Host))
                {
                    next = window;
                    break;
                }
            }
        }
        m_panel_manager->viewport.Chromeless = next == nullptr;
        if (m_viewport_window == next)
        {
            return;
        }
        m_viewport_window = next;
        GizmoViewport.Unbind();
        CancelObjectPick();
        CancelHoverPick();
        m_focus_lost_pending = true;
        if (CameraController)
        {
            CameraController->SetInputWindow(FrameInputWindow());
        }
        if (auto* engine = Engine::GetContext(); engine && engine->InputManager)
        {
            // Drop held keys and the cursor delta belonging to the previous window.
            engine->InputManager->SetWindowFocused(false);
        }
        if (RenderPipeline)
        {
            RenderPipeline->SetAuxiliaryViewportEnabled(next != nullptr);
        }
    }

    void Editor::RetireEmptyFloatingDockHosts()
    {
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (floating_host && floating_host->Shown && !floating_host->Closing && !HasDockViews(floating_host->Host.DockManager()))
            {
                floating_host->Closing = true;
                floating_host->Host.RequestRenderClose();
            }
        }
    }

    void Editor::RequestDockPanelToMain(uint64_t view_key)
    {
        if (!IsPanelDetached(view_key))
        {
            return;
        }
        ZEngine::UI::ZUIWorkspaceViewLocation location = {};
        if (!m_panel_manager->Workspace.FindView(view_key, &location))
        {
            return;
        }
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (floating_host && floating_host->Shown && SameDockHost(floating_host->HostId, location.Host))
            {
                (void) ReturnFloatingDockPanel(*floating_host, view_key);
                return;
            }
        }
    }

    bool Editor::ReturnFloatingDockPanel(EditorFloatingDockHost& window, uint64_t view_key)
    {
        auto* manager = window.Host.DockManager();
        if (!manager)
        {
            return true;
        }
        auto& workspace = m_panel_manager->Workspace;
        manager->Drag   = {};
        // Preserve each group on native close. A menu command returns the named tab.
        for (uint32_t i = 0; i < manager->PanelCount; ++i)
        {
            const auto& panel = manager->Panels[i];
            if (!panel.ViewCount)
            {
                continue;
            }
            uint32_t tab = ZEngine::UI::kWholePanel;
            if (view_key)
            {
                ZEngine::UI::ZUIWorkspaceViewLocation location = {};
                if (!workspace.FindView(view_key, &location) || location.DockKey != panel.DockKey)
                {
                    continue;
                }
                tab = location.TabIndex;
            }
            ZEngine::UI::ZUIWorkspacePanelId source = {};
            if (!workspace.CapturePanel(window.HostId, panel.DockKey, &source, true))
            {
                return false;
            }
            if (tab < source.ViewCount && source.ViewVisibility[tab] && std::count(source.ViewVisibility, source.ViewVisibility + source.ViewCount, true) == 1)
            {
                tab = ZEngine::UI::kWholePanel;
            }
            const auto                      anchor           = source.ViewKeys[tab == ZEngine::UI::kWholePanel ? source.ActiveTab : tab];
            const bool                      returning_hidden = source.Hidden || (tab < source.ViewCount && !source.ViewVisibility[tab]);
            const auto                      entry            = std::find_if(m_dock_return_placements.begin(), m_dock_return_placements.end(), [anchor](const auto& placement) { return placement.ViewKey == anchor; });
            const DockReturnPlacement       origin           = entry != m_dock_return_placements.end() ? *entry : DockReturnPlacement{};
            ZEngine::UI::ZUIWorkspaceTarget target           = {};
            if (origin.Dock && workspace.CapturePanel(m_panel_manager->MainHost, origin.Dock, &target.Panel) && !target.Panel.Hidden)
            {
                target.InsertAt = origin.Tab;
            }
            else
            {
                const auto capture_visible = [&](uint64_t key) { return key && workspace.CapturePanel(m_panel_manager->MainHost, key, &target.Panel) && !target.Panel.Hidden; };
                const bool found_first     = capture_visible(origin.Neighbor);
                if (found_first && origin.NeighborLast && !returning_hidden && ZEngine::UI::ZUIDockFindLeaf(m_panel_manager->Manager.DockTree, origin.NeighborLast))
                {
                    target.SplitLastDockKey = origin.NeighborLast;
                }
                else if (!found_first && !capture_visible(origin.NeighborLast))
                {
                    target           = {};
                    const auto& main = m_panel_manager->Manager;
                    for (uint32_t index = 0; index < main.PanelCount; ++index)
                    {
                        const auto& candidate = main.Panels[index];
                        if (!candidate.Hidden && candidate.ViewCount && workspace.CapturePanel(m_panel_manager->MainHost, candidate.DockKey, &target.Panel))
                        {
                            break;
                        }
                    }
                }
                if (target.Panel.DockKey)
                {
                    target.Zone       = returning_hidden ? ZEngine::UI::ZUIDropZone::Center : origin.Zone;
                    target.SplitShare = origin.Share;
                }
                else if (!workspace.CaptureEmptyHost(m_panel_manager->MainHost, &target.Panel))
                {
                    return false;
                }
            }
            target.RestoreHiddenTabs = returning_hidden;
            if (!MoveDockSelection(source, tab, target))
            {
                return false;
            }
            if (target.Zone != ZEngine::UI::ZUIDropZone::Center)
            {
                ZEngine::UI::ZUIWorkspaceViewLocation restored = {};
                if (workspace.FindView(anchor, &restored))
                {
                    // Other detached tabs and neighboring splits may still refer
                    // to the old dock key. It now belongs to the restored leaf.
                    for (auto& placement : m_dock_return_placements)
                    {
                        if (!placement.ViewKey || !origin.Dock)
                        {
                            continue;
                        }
                        if (placement.Dock == origin.Dock)
                        {
                            placement.Dock = restored.DockKey;
                        }
                        if (placement.Neighbor == origin.Dock)
                        {
                            placement.Neighbor = restored.DockKey;
                        }
                        if (placement.NeighborLast == origin.Dock)
                        {
                            placement.NeighborLast = restored.DockKey;
                        }
                    }
                }
            }
            if (view_key)
            {
                return true;
            }
        }
        return !HasDockViews(manager);
    }

    static bool SupportsWindowPosition()
    {
#if defined(__linux__)
        return glfwGetPlatform() != GLFW_PLATFORM_WAYLAND;
#else
        return true;
#endif
    }

    bool Editor::RevealAssetImporter(bool focus)
    {
        if (!m_panel_manager)
        {
            return false;
        }
        ZEngine::UI::ZUIWorkspaceViewLocation location  = {};
        auto&                                 workspace = m_panel_manager->Workspace;
        const auto&                           importer  = m_panel_manager->importer;
        if (!workspace.FindView(importer.Key, &location))
        {
            return false;
        }
        auto* manager = workspace.FindHost(location.Host);
        manager->SetViewVisible(importer, true, true);
        if (!focus || !SupportsWindowPosition())
        {
            return true;
        }
        auto* window = SameDockHost(location.Host, m_panel_manager->MainHost) ? CurrentWindow : nullptr;
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (floating_host && floating_host->Shown && !floating_host->Closing && SameDockHost(location.Host, floating_host->HostId))
            {
                window = floating_host->Host.Window();
                break;
            }
        }
        if (auto* native = window ? window->GetNativeWindow() : nullptr; native && !glfwGetWindowAttrib(native, GLFW_FOCUSED))
        {
            glfwFocusWindow(native);
        }
        return true;
    }

    void Editor::OpenEngineSettings()
    {
        if (!m_panel_manager)
        {
            return;
        }
        auto&                                 view      = m_panel_manager->settings;
        auto&                                 workspace = m_panel_manager->Workspace;
        ZEngine::UI::ZUIWorkspaceViewLocation location  = {};
        if (!workspace.FindView(view.Key, &location))
        {
            return;
        }
        auto* manager = workspace.FindHost(location.Host);
        if (!manager)
        {
            return;
        }
        manager->SetViewVisible(view, true, true);
        if (SameDockHost(location.Host, m_panel_manager->MainHost))
        {
            RequestDetachPanel(view.Key);
            return;
        }
        if (SupportsWindowPosition())
        {
            for (auto* floating_host : m_floating_dock_hosts)
            {
                if (floating_host && floating_host->Shown && !floating_host->Closing && SameDockHost(location.Host, floating_host->HostId))
                {
                    if (auto* native = floating_host->Host.Window() ? floating_host->Host.Window()->GetNativeWindow() : nullptr)
                    {
                        glfwFocusWindow(native);
                    }
                    break;
                }
            }
        }
    }

    void Editor::CloseEngineSettings()
    {
        if (m_closing || !m_panel_manager)
        {
            return;
        }
        m_panel_manager->settings.DiscardRendererDraft();
        auto& view = m_panel_manager->settings;
        if (IsPanelDetached(view.Key))
        {
            RequestDockPanelToMain(view.Key);
        }
        if (!IsPanelDetached(view.Key))
        {
            m_panel_manager->Manager.SetViewVisible(view, false);
        }
    }

    void Editor::SetReducedMotion(bool enabled)
    {
        if (RenderPipeline && RenderPipeline->ZUICtx)
        {
            RenderPipeline->ZUICtx->Style.ReducedMotion = enabled;
        }
        for (auto* host : m_floating_dock_hosts)
        {
            if (host && host->Active && host->ContextInitialized)
            {
                host->Context.Style.ReducedMotion = enabled;
            }
        }
    }

    bool Editor::HandleViewportDrop(cstring path, ZEngine::UI::ZUIDragPayloadKind kind)
    {
        if (!path || !path[0] || kind == ZEngine::UI::ZUIDragPayloadKind::Opaque)
        {
            return false;
        }

        ZEngine::Core::VFS::VFSPath logical = {};
        std::string_view            name{};
        if (kind == ZEngine::UI::ZUIDragPayloadKind::VFSPath)
        {
            const auto parsed = ZEngine::Core::VFS::VFSPath::Parse(path);
            if (parsed.Failed())
            {
                return false;
            }
            logical             = parsed.Value();
            const auto filename = logical.Filename();
            name                = {filename.Data, filename.Length};
        }
        else
        {
            const std::string_view native = path;
#if defined(_WIN32)
            const auto separator = native.find_last_of("/\\");
#else
            const auto separator = native.find_last_of('/');
#endif
            name = separator == std::string_view::npos ? native : native.substr(separator + 1);
        }

        const auto dot = name.rfind('.');
        if (dot == std::string_view::npos)
        {
            return false;
        }
        const auto extension     = name.substr(dot);
        char       lowercase[12] = {};
        if (extension.size() >= sizeof(lowercase))
        {
            return false;
        }
        for (size_t i = 0; i < extension.size(); ++i)
        {
            const char c = extension[i];
            lowercase[i] = c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
        }
        if (kind == ZEngine::UI::ZUIDragPayloadKind::VFSPath && secure_strcmp(lowercase, ".zescene") == 0)
        {
            return RequestSceneOpen(logical, Session.SceneEpoch());
        }
        if (kind == ZEngine::UI::ZUIDragPayloadKind::VFSPath && secure_strcmp(lowercase, ".zemesh") == 0)
        {
            return RequestMeshDrop(logical, Session.SceneEpoch());
        }
        if (Configuration && (secure_strcmp(lowercase, ".glb") == 0 || secure_strcmp(lowercase, ".gltf") == 0 || secure_strcmp(lowercase, ".fbx") == 0 || secure_strcmp(lowercase, ".obj") == 0))
        {
            auto* engine = Engine::GetContext();
            auto& cfg    = *Configuration;
            if (Panels::ResolveDroppedFile(path, kind, cfg.WorkingSpacePath.c_str(), engine ? engine->EngineAssetsNativeRoot : nullptr, cfg.PendingImportPath, sizeof(cfg.PendingImportPath)))
            {
                secure_strncpy(cfg.PendingImportName, sizeof(cfg.PendingImportName), name.data(), std::min(name.size(), sizeof(cfg.PendingImportName) - 1));
                cfg.ShowImporter       = true;
                cfg.PendingImportEpoch = Session.SceneEpoch();
                cfg.FocusImporter      = true;
                return true;
            }
        }
        return false;
    }

    void Editor::ProcessNativeViewportDrop(const ZEngine::Core::CoreEvent& event, ZEngine::UI::ZUIContext* context)
    {
        if (event.GetType() != Core::EventType::WindowFilesDropped || !context || context != ViewportContext() || !context->ViewportInputKey || SceneChangePromptState().Visible())
        {
            return;
        }
        const auto& drop      = static_cast<const ZEngine::Windows::Events::WindowFilesDroppedEvent&>(event);
        const float pointer[] = {static_cast<float>(drop.X) * context->InputScale[0], static_cast<float>(drop.Y) * context->InputScale[1]};
        const auto  query     = ZEngine::UI::ZUIQueryPointer(context, pointer);
        if (query.BlocksDrop || !query.HotBox || query.HotBox->Key != context->ViewportInputKey)
        {
            return;
        }
        // The importer presents one confirmation, so accept the first supported file.
        for (cstring path : drop.Paths)
        {
            if (HandleViewportDrop(path, ZEngine::UI::ZUIDragPayloadKind::NativePath))
            {
                break;
            }
        }
    }

    void Editor::ProcessCrossWindowViewportDrop()
    {
        if (!CurrentWindow || !RenderPipeline || !RenderPipeline->ZUICtx || !SupportsWindowPosition() || SceneChangePromptState().Visible())
        {
            return;
        }
        auto* context         = ViewportContext();
        auto* viewport_window = FrameInputWindow();
        auto* destination     = viewport_window ? viewport_window->GetNativeWindow() : nullptr;
        if (!destination || !context || !context->ViewportInputKey || glfwGetWindowAttrib(destination, GLFW_ICONIFIED))
        {
            return;
        }
        const auto deliver = [&](ZEngine::UI::ZUIContext& drag, GLFWwindow* source) {
            if (!source || source == destination || !drag.DragSourceKey || !drag.MouseReleased[0] || drag.DragPayloadKind != ZEngine::UI::ZUIDragPayloadKind::VFSPath || !drag.DragPayloadLen || drag.DragPayloadLen >= sizeof(drag.DragPayload) || drag.DragPayload[drag.DragPayloadLen] != '\0' || drag.InputScale[0] <= 0.f || drag.InputScale[1] <= 0.f)
            {
                return false;
            }
            const float x     = drag.MouseReleasePos[0][0] / drag.InputScale[0];
            const float y     = drag.MouseReleasePos[0][1] / drag.InputScale[1];
            int         width = 0, height = 0;
            glfwGetWindowSize(source, &width, &height);
            if (x >= 0 && y >= 0 && x < width && y < height)
            {
                return false;
            }
            // Screen-coordinate bounds also contain points covered by another window.
            if (glfwGetWindowAttrib(destination, GLFW_HOVERED) == GLFW_TRUE)
            {
                int source_x = 0, source_y = 0, target_x = 0, target_y = 0;
                glfwGetWindowPos(source, &source_x, &source_y);
                glfwGetWindowPos(destination, &target_x, &target_y);
                const float point[] = {
                    (static_cast<float>(source_x) - target_x + x) * context->InputScale[0],
                    (static_cast<float>(source_y) - target_y + y) * context->InputScale[1],
                };
                const auto query = ZEngine::UI::ZUIQueryPointer(context, point);
                if (!query.BlocksDrop && query.HotBox && query.HotBox->Key == context->ViewportInputKey)
                {
                    HandleViewportDrop(drag.DragPayload, drag.DragPayloadKind);
                }
            }
            // The source UI can retain the release while its overlay is backed up.
            // Consume it even if the window under the pointer refused the drop.
            drag.DragSourceKey   = 0;
            drag.DragPayloadLen  = 0;
            drag.DragPayload[0]  = '\0';
            drag.DragPayloadKind = ZEngine::UI::ZUIDragPayloadKind::Opaque;
            return true;
        };
        if (deliver(*RenderPipeline->ZUICtx, CurrentWindow->GetNativeWindow()))
        {
            return;
        }
        for (auto* window : m_floating_dock_hosts)
        {
            if (window && window->Shown && !window->Closing && deliver(window->Context, window->Host.Window()->GetNativeWindow()))
            {
                return;
            }
        }
    }

    void Editor::OnFloatingDockHostEvent(ZEngine::Core::CoreEvent& event, void* context)
    {
        auto& window = *static_cast<EditorFloatingDockHost*>(context);
        auto& editor = *window.Owner;
        if (event.GetType() == Core::EventType::WindowFocusGained && editor.m_project_lua_installed)
        {
            editor.m_script_refresh_pending = true;
        }
        if (!editor.SceneChangePromptState().Visible())
        {
            editor.ProcessEditorKeyEvent(event, &window.Context);
            if (window.Shown && !window.Closing)
            {
                editor.ProcessNativeViewportDrop(event, &window.Context);
            }
        }
        if (editor.m_viewport_window != &window)
        {
            return;
        }
        const auto type = event.GetType();
        if (type == Core::EventType::WindowFocusLost || type == Core::EventType::WindowMinimized)
        {
            editor.m_focus_lost_pending = true;
        }
        if (type == Core::EventType::WindowResized || type == Core::EventType::WindowMinimized)
        {
            editor.GizmoViewport.Unbind();
        }
    }

    void Editor::RefreshDockMonitorWorkAreas()
    {
        if (!SupportsWindowPosition())
        {
            return;
        }
        const auto revision = Windows::GLFWRuntime::MonitorConnectionRevision();
        const auto now      = std::chrono::steady_clock::now();
        if (revision == m_monitor_connection_revision && now < m_next_work_area_check)
        {
            return;
        }
        m_monitor_connection_revision = revision;
        m_next_work_area_check        = now + std::chrono::milliseconds(500);

        // GLFW reports connection changes, but a mode change, rearrangement
        // or taskbar move can change work areas without a monitor callback.
        int    count                  = 0;
        auto** monitors               = glfwGetMonitors(&count);
        m_dock_work_area_scratch.clear();
        for (int i = 0; i < count; ++i)
        {
            DockWindowGeometry area = {};
            glfwGetMonitorWorkarea(monitors[i], &area.X, &area.Y, &area.Width, &area.Height);
            if (area.Width > 0 && area.Height > 0)
            {
                m_dock_work_area_scratch.push_back(area);
            }
        }
        if (m_dock_work_area_scratch != m_dock_work_areas)
        {
            m_dock_work_area_scratch.swap(m_dock_work_areas);
            ++m_dock_work_area_revision;
        }
    }

    static DockWindowGeometry ReadWindowGeometry(EditorFloatingDockHost& window)
    {
        auto* native   = window.Host.Window()->GetNativeWindow();
        auto  geometry = window.RequestedGeometry;
        if (!glfwGetWindowAttrib(native, GLFW_ICONIFIED))
        {
            glfwGetWindowSize(native, &geometry.Width, &geometry.Height);
            if (SupportsWindowPosition())
            {
                glfwGetWindowPos(native, &geometry.X, &geometry.Y);
            }
            if (geometry.Width > 0 && geometry.Height > 0)
            {
                window.RequestedGeometry = geometry;
            }
        }
        return window.RequestedGeometry;
    }

    bool Editor::CreateFloatingDockHost(EditorFloatingDockHost& window, cstring title, DockWindowGeometry geometry, bool set_position)
    {
        geometry.Width  = geometry.Width ? geometry.Width : 900;
        geometry.Height = geometry.Height ? geometry.Height : 650;
        if (set_position)
        {
            RefreshDockMonitorWorkAreas();
            geometry = FitDockWindowToWorkAreas(geometry, {.Top = 36}, m_dock_work_areas, false);
        }
        window.Arena.Initialize(ZMega(56), 0, "Editor/FloatingDockHost");
        if (!window.Arena.m_memory)
        {
            return false;
        }

        ZEngine::UI::ZUIContextInit(&window.Context, &window.Arena, ZMega(16), ZMega(1), 4096, 8192);
        window.ContextInitialized = true;
        if (auto* main = RenderPipeline->ZUICtx)
        {
            window.Context.Atlas = main->Atlas;
            window.Context.Style = main->Style;
            window.Context.Theme = main->Theme;
        }
        ZEngine::Windows::WindowConfiguration config = {};
        config.Width                                 = geometry.Width;
        config.Height                                = geometry.Height;
        config.Maximize                              = false;
        VkSurfaceKHR surface                         = VK_NULL_HANDLE;
        auto&        host                            = window.Host;
        window.Active                                = true;
        if (!config.Title.try_init(&window.Arena, title) || !host.Initialize(&window.Arena, this, &window.Context, config) || !host.AttachWorkspace(&m_panel_manager->Workspace, &window.HostId) || !host.ConfigureOverlayStorage(&window.Arena, ZMega(9)) || host.CreateSurface(RenderPipeline->Device->Instance, &surface) != VK_SUCCESS)
        {
            (void) DestroyFloatingDockHost(window);
            return false;
        }
        window.Owner = this;
        host.SetEventCallback(&OnFloatingDockHostEvent, &window);
        window.RequestedGeometry        = geometry;
        window.SavedGeometry            = {};
        window.ObservedWorkAreaRevision = 0;
        if (set_position && SupportsWindowPosition())
        {
            glfwSetWindowPos(host.Window()->GetNativeWindow(), geometry.X, geometry.Y);
        }
        return true;
    }

    bool Editor::DestroyFloatingDockHost(EditorFloatingDockHost& window)
    {
        auto& host = window.Host;
        if (!host.DetachWorkspace())
        {
            return false;
        }
        host.RetireSurface();
        if (!host.TryShutdown())
        {
            return false;
        }
        if (window.ContextInitialized)
        {
            ZEngine::UI::ZUIContextDestroy(&window.Context);
            std::destroy_at(&window.Context);
            std::construct_at(&window.Context);
            window.ContextInitialized = false;
        }
        window.Arena.Shutdown();
        window.RequestedGeometry = {};
        window.Active            = false;
        window.Shown             = false;
        window.Closing           = false;
        return true;
    }

    void Editor::PumpFloatingDockHost(EditorFloatingDockHost& window)
    {
        auto* floating_host = &window;
        if (!m_panel_manager || !RenderPipeline || !RenderPipeline->Device)
        {
            return;
        }
        auto& host = floating_host->Host;
        if (!floating_host->Active && floating_host->PendingTitle)
        {
            cstring    title              = std::exchange(floating_host->PendingTitle, nullptr);
            const bool position_requested = std::exchange(floating_host->HasRequestedPosition, false);
            if (!CreateFloatingDockHost(window, title, window.RequestedGeometry, position_requested) || !host.StartRendering())
            {
                if (window.Active)
                {
                    (void) DestroyFloatingDockHost(window);
                }
                ZENGINE_CORE_ERROR("[Editor] Could not create the detached window")
                return;
            }
        }
        if (!floating_host->Active)
        {
            return;
        }
        const auto state = host.GetRenderState();
        if (state == Layers::ZUIWindowHost::RenderState::Ready && !floating_host->Shown && !floating_host->Closing)
        {
            ZEngine::UI::ZUIWorkspaceTarget target = {};
            if (!HasDockViews(host.DockManager()) && (!m_panel_manager->Workspace.CaptureEmptyHost(floating_host->HostId, &target.Panel) || !MoveDockSelection(floating_host->Source, floating_host->SourceTab, target)))
            {
                floating_host->Closing = true;
                host.RequestRenderClose();
                return;
            }
            floating_host->Shown = true;
            if (!host.Show())
            {
                (void) ReturnFloatingDockPanel(*floating_host);
                floating_host->Closing = true;
                host.RequestRenderClose();
                return;
            }
        }
        if (floating_host->Shown && !floating_host->Closing && !host.CloseRequested() && SupportsWindowPosition())
        {
            RefreshDockMonitorWorkAreas();
            if (floating_host->ObservedWorkAreaRevision != m_dock_work_area_revision && !m_dock_work_areas.empty() && !host.Window()->IsMinimized())
            {
                floating_host->ObservedWorkAreaRevision = m_dock_work_area_revision;
                auto*            native                 = host.Window()->GetNativeWindow();
                const auto       current                = ReadWindowGeometry(window);
                DockWindowInsets frame                  = {};
                glfwGetWindowFrameSize(native, &frame.Left, &frame.Top, &frame.Right, &frame.Bottom);
                const auto reachable = FitDockWindowToWorkAreas(current, frame, m_dock_work_areas, true);
                if (reachable != current)
                {
                    glfwSetWindowPos(native, reachable.X, reachable.Y);
                    if (reachable.Width != current.Width || reachable.Height != current.Height)
                    {
                        glfwSetWindowSize(native, reachable.Width, reachable.Height);
                    }
                }
            }
        }
        if (host.CloseRequested())
        {
            ZEngine::UI::ZUIWorkspaceViewLocation settings_location = {};
            const bool                            closes_settings   = m_panel_manager && m_panel_manager->Workspace.FindView(m_panel_manager->settings.Key, &settings_location) && SameDockHost(settings_location.Host, floating_host->HostId);
            if (ReturnFloatingDockPanel(*floating_host))
            {
                if (closes_settings)
                {
                    m_panel_manager->settings.DiscardRendererDraft();
                }
                floating_host->Closing = true;
                host.RequestRenderClose();
            }
            host.ClearCloseRequest();
        }
        if (state == Layers::ZUIWindowHost::RenderState::Closed || state == Layers::ZUIWindowHost::RenderState::Failed)
        {
            if (ReturnFloatingDockPanel(window))
            {
                (void) DestroyFloatingDockHost(window);
            }
        }
    }

    bool Editor::HasVisibleDetachedViewport() const
    {
        auto* window = m_viewport_window;
        return window && window->Shown && !window->Closing && window->Host.GetRenderState() == Layers::ZUIWindowHost::RenderState::Ready && !window->Host.Window()->IsMinimized();
    }

    void Editor::RenderAuxiliaryWindows()
    {
        if (!RenderPipeline)
        {
            return;
        }
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (floating_host)
            {
                floating_host->Host.RenderTick(RenderPipeline->Device, RenderPipeline->ZUIRenderPass);
            }
        }
    }

    bool Editor::ShutdownAuxiliaryWindows()
    {
        if (!RenderPipeline)
        {
            return true;
        }
        bool all_retired = true;
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (!floating_host)
            {
                continue;
            }
            auto&      host  = floating_host->Host;
            const auto state = host.GetRenderState();
            if (state == Layers::ZUIWindowHost::RenderState::Idle || state == Layers::ZUIWindowHost::RenderState::Closed || state == Layers::ZUIWindowHost::RenderState::Failed)
            {
                continue;
            }
            host.RequestRenderClose();
            host.RenderTick(RenderPipeline->Device, RenderPipeline->ZUIRenderPass);
            const auto retired  = host.GetRenderState();
            all_retired        &= retired == Layers::ZUIWindowHost::RenderState::Closed || retired == Layers::ZUIWindowHost::RenderState::Failed;
        }
        return all_retired;
    }

    void Editor::RestoreDockWorkspace()
    {
        auto* engine = Engine::GetContext();
        if (!m_panel_manager || !engine || !engine->VFS)
        {
            return;
        }
        if (!EditorDockLayout::Available(*engine->VFS))
        {
            if (m_panel_manager->HasExtensionPanels())
            {
                // Extension identities cannot round-trip through the legacy title-only layout.
                m_persist_workspace                  = true;
                m_panel_manager->Manager.LayoutDirty = true;
                RefreshLayoutSaveState();
            }
            return;
        }
        m_persist_workspace = true;
        RefreshLayoutSaveState();
        auto&            panels = *m_panel_manager;
        const auto       views  = panels.RegisteredPanels();
        EditorDockLayout layout = {};
        if (!layout.Read(*engine->VFS, views, panels.settings.Key))
        {
            return;
        }

        const auto prepared = [&]() {
            // Destroy this array first on failure, while the node pools still live.
            FixedArray<PreparedDockHost, MaxFloatingDockHosts + 1> staging = {};
            if (!staging[0].Prepare(panels.Manager, layout.Hosts[0], views))
            {
                return false;
            }
            for (uint32_t i = 1; i < layout.HostCount; ++i)
            {
                auto*       floating_host = m_floating_dock_hosts[i - 1];
                const auto& host          = layout.Hosts[i];
                const auto  visible_panel = std::find_if(host.Panels.begin(), host.Panels.begin() + host.PanelCount, [](const auto& panel) { return !panel.Hidden; });
                if (visible_panel == host.Panels.begin() + host.PanelCount)
                {
                    return false;
                }
                const auto key    = visible_panel->Tabs[visible_panel->Active].View;
                const auto active = std::find_if(std::begin(views), std::end(views), [key](const auto* view) { return ZEngine::UI::ZUIDockWorkspace::ViewKey(view) == key; });
                if (!floating_host || active == std::end(views) || !RenderPipeline || !RenderPipeline->Device || !CreateFloatingDockHost(*floating_host, (*active)->Title, host.Geometry, true) || !staging[i].Prepare(*floating_host->Host.DockManager(), host, views))
                {
                    return false;
                }
            }
            for (uint32_t i = 0; i < layout.HostCount; ++i)
            {
                staging[i].Apply();
            }
            return true;
        }();
        if (!prepared)
        {
            for (auto* floating_host : m_floating_dock_hosts)
            {
                if (floating_host && floating_host->Active)
                {
                    (void) DestroyFloatingDockHost(*floating_host);
                }
            }
            return;
        }

        m_dock_return_placements = layout.ReturnPlacements;
        for (auto* view : views)
        {
            const auto key = ZEngine::UI::ZUIDockWorkspace::ViewKey(view);
            if (std::any_of(m_dock_return_placements.begin(), m_dock_return_placements.end(), [key](const auto& placement) { return placement.ViewKey == key; }))
            {
                view->Closeable = false;
            }
        }
        for (uint32_t i = 1; i < layout.HostCount; ++i)
        {
            auto& floating_host = *m_floating_dock_hosts[i - 1];
            if (!floating_host.Host.StartRendering())
            {
                if (ReturnFloatingDockPanel(floating_host))
                {
                    (void) DestroyFloatingDockHost(floating_host);
                }
            }
        }
        RefreshViewportOwner();
    }

    void Editor::SaveDockWorkspace(float dt, bool force)
    {
        if (!m_persist_workspace || !m_panel_manager)
        {
            return;
        }
        m_workspace_save_delay = std::max(0.f, m_workspace_save_delay - dt);
        if (!force && m_workspace_save_delay > 0.f)
        {
            return;
        }
        auto& main = m_panel_manager->Manager;
        if (main.PendingCloseCount)
        {
            return;
        }
        bool dirty = main.LayoutDirty;
        for (auto* floating_host : m_floating_dock_hosts)
        {
            auto* manager = floating_host && floating_host->Active ? floating_host->Host.DockManager() : nullptr;
            if (!HasDockViews(manager))
            {
                continue;
            }
            if (manager->PendingCloseCount)
            {
                return;
            }
            const auto geometry  = ReadWindowGeometry(*floating_host);
            dirty               |= manager->LayoutDirty || geometry != floating_host->SavedGeometry;
        }
        if (!dirty)
        {
            return;
        }
        auto* engine = Engine::GetContext();
        if (!engine || !engine->VFS)
        {
            return;
        }
        m_workspace_save_delay  = 0.5f;
        EditorDockLayout layout = {};
        if (!CaptureDockHost(main, layout.Hosts[layout.HostCount++]))
        {
            return;
        }
        for (auto* floating_host : m_floating_dock_hosts)
        {
            auto* manager = floating_host && floating_host->Active ? floating_host->Host.DockManager() : nullptr;
            if (HasDockViews(manager))
            {
                auto& host    = layout.Hosts[layout.HostCount++];
                host.Geometry = floating_host->RequestedGeometry;
                if (!CaptureDockHost(*manager, host))
                {
                    return;
                }
            }
        }
        layout.ReturnPlacements = m_dock_return_placements;
        if (layout.Write(*engine->VFS))
        {
            main.LayoutDirty = false;
            for (auto* floating_host : m_floating_dock_hosts)
            {
                if (auto* manager = floating_host && floating_host->Active ? floating_host->Host.DockManager() : nullptr)
                {
                    manager->LayoutDirty         = false;
                    floating_host->SavedGeometry = floating_host->RequestedGeometry;
                }
            }
        }
        else
        {
            m_workspace_save_delay = 5.f;
            ZENGINE_CORE_WARN("[Editor] Could not save the dock workspace")
        }
    }

    void Editor::RequestResetDockWorkspace(ZEngine::UI::ZUIPanelManager& manager)
    {
        if (!m_panel_manager || &m_panel_manager->Manager != &manager)
        {
            manager.ResetLayout();
            return;
        }
        // Run on the next update, after all panel traversal has finished.
        m_reset_workspace_pending = true;
    }

    void Editor::ResetDockWorkspace(ZEngine::UI::ZUIPanelManager& manager)
    {
        if (!m_panel_manager || &m_panel_manager->Manager != &manager)
        {
            manager.ResetLayout();
            return;
        }
        m_panel_manager->Manager.Drag = {};
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (!floating_host)
            {
                continue;
            }
            floating_host->PendingTitle         = nullptr;
            floating_host->HasRequestedPosition = false;
            if (floating_host->Active)
            {
                if (!ReturnFloatingDockPanel(*floating_host))
                {
                    return;
                }
                floating_host->Closing = true;
                floating_host->Host.RequestRenderClose();
            }
        }
        m_panel_manager->RestoreDefaultLayout();
        SaveDockWorkspace(0.f, true);
    }

    void Editor::FinishFloatingDockHosts()
    {
        SaveDockWorkspace(0.f, true);
        if (m_panel_manager)
        {
            m_panel_manager->Manager.Drag              = {};
            m_panel_manager->Manager.PendingCloseCount = 0;
        }
        for (auto*& floating_host : m_floating_dock_hosts)
        {
            if (!floating_host)
            {
                continue;
            }
            if (floating_host->Active)
            {
                const bool returned = ReturnFloatingDockPanel(*floating_host);
                const bool closed   = returned && DestroyFloatingDockHost(*floating_host);
                ZENGINE_VALIDATE_ASSERT(closed, "Detached windows must retire before editor shutdown")
            }
            delete floating_host;
            floating_host = nullptr;
        }
        if (m_panel_manager && !m_persist_workspace)
        {
            auto& manager = m_panel_manager->Manager;
            if (manager.LayoutDirty && manager.LayoutPath[0] && !manager.LayoutSaveSuspended)
            {
                ZEngine::UI::ZUIDockSave(&manager, manager.LayoutPath);
                manager.LayoutDirty = false;
            }
        }
    }

    bool Editor::BeginObjectPick(void* context)
    {
        if (!context)
        {
            return false;
        }
        auto&    frame    = *static_cast<ObjectPickFrame*>(context);
        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Queued);
        if (!frame.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Recording), std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return false;
        }
        if (frame.Cancelled.value.load(std::memory_order_acquire) != 0)
        {
            frame.Phase.value.store(static_cast<uint32_t>(ObjectPickPhase::Free), std::memory_order_release);
            return false;
        }
        return true;
    }

    void Editor::RecordObjectPickToken(void* context, uint32_t token, ZEngine::ECS::EntityID entity)
    {
        if (!context || token == 0 || token > ZEngine::Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS || !entity.IsValid())
        {
            return;
        }
        auto& frame = *static_cast<ObjectPickFrame*>(context);
        if (frame.Phase.value.load(std::memory_order_relaxed) == static_cast<uint32_t>(ObjectPickPhase::Recording))
        {
            frame.Entities[token] = entity;
        }
    }

    void Editor::SubmitObjectPick(void* context)
    {
        if (!context)
        {
            return;
        }
        auto&    frame    = *static_cast<ObjectPickFrame*>(context);
        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Recording);
        (void) frame.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Submitted), std::memory_order_release, std::memory_order_relaxed);
    }

    void Editor::CompleteObjectPick(const void* data, size_t size, void* context)
    {
        if (!context)
        {
            return;
        }
        auto&    frame    = *static_cast<ObjectPickFrame*>(context);
        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Submitted);
        if (!frame.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Resolving), std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return;
        }
        uint32_t token = 0;
        if (data && size == sizeof(token))
        {
            (void) secure_memcpy(&token, sizeof(token), data, sizeof(token));
        }
        frame.Token = token;
        frame.Phase.value.store(static_cast<uint32_t>(ObjectPickPhase::Complete), std::memory_order_release);
    }

    void Editor::CancelSubmittedObjectPick(void* context)
    {
        if (!context)
        {
            return;
        }
        auto&    frame    = *static_cast<ObjectPickFrame*>(context);
        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Submitted);
        if (!frame.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Free), std::memory_order_acq_rel, std::memory_order_acquire))
        {
            expected = static_cast<uint32_t>(ObjectPickPhase::Recording);
            (void) frame.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Free), std::memory_order_acq_rel, std::memory_order_acquire);
        }
    }

    void Editor::UpdateCameraRevision(const ZEngine::Rendering::Cameras::CameraFrameData& camera)
    {
        const bool changed = !m_pick_camera_valid || std::memcmp(&m_last_pick_camera.View, &camera.View, sizeof(camera.View)) != 0 || std::memcmp(&m_last_pick_camera.Projection, &camera.Projection, sizeof(camera.Projection)) != 0 || std::memcmp(&m_last_pick_camera.Position, &camera.Position, sizeof(camera.Position)) != 0 || m_last_pick_camera.ProjectionType != camera.ProjectionType || m_last_pick_camera.UsesReverseZ != camera.UsesReverseZ;
        if (changed)
        {
            m_last_pick_camera  = camera;
            m_pick_camera_valid = true;
            if (++m_camera_revision == 0)
            {
                ++m_camera_revision;
            }
        }
    }

    void Editor::QueueViewportObjectPick(ZEngine::UI::ZUIContext* ctx, bool focused)
    {
        if (!ctx || !ctx->MouseReleased[0] || ctx->MouseReleaseSerial[0] == 0 || ctx->MouseReleaseSerial[0] == m_last_pick_release)
        {
            return;
        }
        // A serial is consumed even when its sequence is ineligible. Retained
        // ZUI input must never replay a click after its owner changed.
        m_last_pick_release = ctx->MouseReleaseSerial[0];
        if (GizmoViewport.ConsumePassiveSelectionRelease(m_last_pick_release))
        {
            return;
        }
        // ActiveKey is retired by the overlay's release pass. Attribute the
        // click using the immutable press position instead, so a panel-originated
        // release cannot become a viewport selection.
        uint32_t press_x = 0, press_y = 0;
        if (!CanQueueViewportPick(ctx, focused) || ctx->MousePressAlt[0] || !GizmoViewport.ToRenderPixel(ctx->MousePressPos[0], 1, 1, press_x, press_y))
        {
            return;
        }

        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Free);
        if (!m_object_pick.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Resolving), std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return; // one outstanding GPU readback is deliberately bounded
        }
        m_object_pick.SceneEpoch           = Session.SceneEpoch();
        m_object_pick.ViewportRevision     = GizmoViewport.BindingRevision();
        m_object_pick.CameraRevision       = m_camera_revision;
        m_object_pick.RenderTargetRevision = m_render_target_revision;
        m_object_pick.Pointer[0]           = ctx->MouseReleasePos[0][0];
        m_object_pick.Pointer[1]           = ctx->MouseReleasePos[0][1];
        m_object_pick.Mode                 = ctx->MouseReleaseCtrl[0] ? SelectionMode::Toggle : SelectionMode::Replace;
        m_object_pick.Token                = 0;
        m_object_pick.Cancelled.value.store(0, std::memory_order_relaxed);

        m_object_pick.Phase.value.store(static_cast<uint32_t>(ObjectPickPhase::Queued), std::memory_order_release);
    }

    bool Editor::CanQueueViewportPick(const ZEngine::UI::ZUIContext* ctx, bool focused) const
    {
        return ctx && focused && Session.Ready() && !Session.Active() && ctx->ViewportSelectable && ctx->ViewportInputKey && !ctx->TextInputActive && !ctx->ActiveModalKey && !ctx->ModalBox && ctx->PopupStackSize == 0 && ctx->PendingPopupKey == 0 && ctx->DragSourceKey == 0 && !ctx->InteractionCapture.Pointer && GizmoViewport.Bound(ctx);
    }

    void Editor::CancelObjectPick()
    {
        m_object_pick.Cancelled.value.store(1, std::memory_order_release);
        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Queued);
        (void) m_object_pick.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Free), std::memory_order_acq_rel, std::memory_order_acquire);
    }

    void Editor::CancelHoverPick()
    {
        m_hover_pick.Cancelled.value.store(1, std::memory_order_release);
        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Queued);
        (void) m_hover_pick.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Free), std::memory_order_acq_rel, std::memory_order_acquire);
    }

    void Editor::ResolveObjectPick()
    {
        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Complete);
        if (!m_object_pick.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Resolving), std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return;
        }

        const uint32_t               token   = m_object_pick.Token;
        const ZEngine::ECS::EntityID entity  = token <= ZEngine::Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS ? m_object_pick.Entities[token] : ZEngine::ECS::INVALID_ENTITY;
        const bool                   current = m_object_pick.Cancelled.value.load(std::memory_order_acquire) == 0 && m_object_pick.SceneEpoch == Session.SceneEpoch() && m_object_pick.ViewportRevision == GizmoViewport.BindingRevision() && m_object_pick.CameraRevision == m_camera_revision && m_object_pick.RenderTargetRevision == m_render_target_revision;
        if (current)
        {
            if (entity.IsValid() && Session.Scene() && Session.Scene()->IsAlive(entity))
            {
                (void) Session.RequestSelection(entity, m_object_pick.Mode);
            }
            else if (token == 0)
            {
                Session.ClearSelection();
            }
        }
        m_object_pick.Phase.value.store(static_cast<uint32_t>(ObjectPickPhase::Free), std::memory_order_release);
    }

    void Editor::ResolveHoverPick()
    {
        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Complete);
        if (!m_hover_pick.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Resolving), std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return;
        }

        const uint32_t               token   = m_hover_pick.Token;
        const ZEngine::ECS::EntityID entity  = token <= ZEngine::Rendering::Scenes::SceneData::MAX_DRAW_COMMANDS ? m_hover_pick.Entities[token] : ZEngine::ECS::INVALID_ENTITY;
        const bool                   current = m_hover_pick.Cancelled.value.load(std::memory_order_acquire) == 0 && m_hover_pick.SceneEpoch == Session.SceneEpoch() && m_hover_pick.ViewportRevision == GizmoViewport.BindingRevision() && m_hover_pick.CameraRevision == m_camera_revision && m_hover_pick.RenderTargetRevision == m_render_target_revision;
        if (current)
        {
            if (entity.IsValid() && Session.Scene() && Session.Scene()->IsAlive(entity))
            {
                (void) Session.SetHovered(entity);
            }
            else
            {
                Session.ClearHovered();
            }
        }
        m_hover_pick.Phase.value.store(static_cast<uint32_t>(ObjectPickPhase::Free), std::memory_order_release);
    }

    void Editor::PrepareObjectPick(ZEngine::Applications::RenderFrameState& state)
    {
        state.ObjectPick = {};
        if (m_object_pick.Phase.value.load(std::memory_order_acquire) != static_cast<uint32_t>(ObjectPickPhase::Queued))
        {
            return;
        }
        uint32_t x = 0, y = 0;
        if (m_object_pick.SceneEpoch != Session.SceneEpoch() || m_object_pick.ViewportRevision != GizmoViewport.BindingRevision() || m_object_pick.CameraRevision != m_camera_revision || m_object_pick.RenderTargetRevision != state.ResizeSequence || !GizmoViewport.ToRenderPixel(m_object_pick.Pointer, state.RenderTargetW, state.RenderTargetH, x, y))
        {
            uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Queued);
            (void) m_object_pick.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Free), std::memory_order_acq_rel, std::memory_order_acquire);
            return;
        }
        state.ObjectPick.X           = x;
        state.ObjectPick.Y           = y;
        state.ObjectPick.Context     = &m_object_pick;
        state.ObjectPick.Begin       = &Editor::BeginObjectPick;
        state.ObjectPick.RecordToken = &Editor::RecordObjectPickToken;
        state.ObjectPick.Submitted   = &Editor::SubmitObjectPick;
        state.ObjectPick.Complete    = &Editor::CompleteObjectPick;
        state.ObjectPick.Cancelled   = &Editor::CancelSubmittedObjectPick;
    }

    void Editor::QueueViewportHoverPick(ZEngine::UI::ZUIContext* ctx, bool focused)
    {
        if (!ctx)
        {
            return;
        }
        // ViewportHovered is written while the overlay is built, after this
        // input update. The image-to-render-target conversion below remains
        // the authoritative bounds check when the pointer first enters it.
        if (!CanQueueViewportPick(ctx, focused) || ctx->MouseDown[0] || ctx->MouseDown[1] || ctx->MouseDown[2] || ctx->MouseReleased[0] || ctx->MousePressAlt[0])
        {
            Session.ClearHovered();
            return;
        }
        if (ctx->MousePos[0] == ctx->PrevMousePos[0] && ctx->MousePos[1] == ctx->PrevMousePos[1])
        {
            return;
        }

        uint32_t expected = static_cast<uint32_t>(ObjectPickPhase::Free);
        if (!m_hover_pick.Phase.value.compare_exchange_strong(expected, static_cast<uint32_t>(ObjectPickPhase::Resolving), std::memory_order_acq_rel, std::memory_order_acquire))
        {
            return; // coalesce pointer movement while the previous sample is in flight
        }
        m_hover_pick.SceneEpoch           = Session.SceneEpoch();
        m_hover_pick.ViewportRevision     = GizmoViewport.BindingRevision();
        m_hover_pick.CameraRevision       = m_camera_revision;
        m_hover_pick.RenderTargetRevision = m_render_target_revision;
        m_hover_pick.Pointer[0]           = ctx->MousePos[0];
        m_hover_pick.Pointer[1]           = ctx->MousePos[1];
        m_hover_pick.Mode                 = SelectionMode::Replace;
        m_hover_pick.Token                = 0;
        m_hover_pick.Cancelled.value.store(0, std::memory_order_relaxed);

        m_hover_pick.Phase.value.store(static_cast<uint32_t>(ObjectPickPhase::Queued), std::memory_order_release);
    }

    void Editor::PrepareHoverPick(ZEngine::Applications::RenderFrameState& state)
    {
        state.HoverPick = {};
        if (m_hover_pick.Phase.value.load(std::memory_order_acquire) != static_cast<uint32_t>(ObjectPickPhase::Queued))
        {
            return;
        }
        uint32_t x = 0, y = 0;
        if (m_hover_pick.SceneEpoch != Session.SceneEpoch() || m_hover_pick.ViewportRevision != GizmoViewport.BindingRevision() || m_hover_pick.CameraRevision != m_camera_revision || m_hover_pick.RenderTargetRevision != state.ResizeSequence || !GizmoViewport.ToRenderPixel(m_hover_pick.Pointer, state.RenderTargetW, state.RenderTargetH, x, y))
        {
            CancelHoverPick();
            Session.ClearHovered();
            return;
        }
        state.HoverPick.X           = x;
        state.HoverPick.Y           = y;
        state.HoverPick.Context     = &m_hover_pick;
        state.HoverPick.Begin       = &Editor::BeginObjectPick;
        state.HoverPick.RecordToken = &Editor::RecordObjectPickToken;
        state.HoverPick.Submitted   = &Editor::SubmitObjectPick;
        state.HoverPick.Complete    = &Editor::CompleteObjectPick;
        state.HoverPick.Cancelled   = &Editor::CancelSubmittedObjectPick;
    }

    void Editor::PrepareSelectionOutline(ZEngine::Applications::RenderFrameState& state)
    {
        state.SelectionOutline = {};
        if (!Session.Ready())
        {
            return;
        }
        for (const EntityTarget& target : Session.Selection().Entities())
        {
            if (!state.SelectionOutline.Add(Session.Resolve(target)))
            {
                continue;
            }
        }
        state.SelectionOutline.SortAndUnique();
        state.SelectionOutline.Hovered = Session.Resolve(Session.Selection().Hovered());
    }

    void Editor::OnInitializing()
    {
        // Reserve the editor owner before creating configuration and workspace
        // state. EditorScene will later carve its 200 MiB local arena from here.
        Memory->CreateBudgetedArena(Memory->Budget.EditorContext, &EditorArena);
        Configuration = ZPushStructCtor<EditorConfiguration>(&EditorArena);

        if (ZEngine::Helpers::secure_strlen(ConfigFile))
        {
            Configuration->ReadConfig(&EditorArena, ConfigFile);
        }

        if (Configuration->DefaultSceneName.empty())
        {
            ZENGINE_CORE_WARN("Editor Scene name is empty")

            cstring active_scene = "<empty scene>";
            Configuration->DefaultSceneName.init(&EditorArena, active_scene);
        }
        WorkingSpacePath = Configuration->WorkingSpacePath.c_str();
        if (Configuration->EnableLuaGameplay && !m_lua_authoring_manifest.IsValid())
        {
#if defined(ZENGINE_EDITOR_LUA)
            if (WorkingSpacePath && WorkingSpacePath[0])
            {
                m_lua_authoring_manifest            = Core::VFS::VFSPath::Parse(Gameplay::DefaultLuaManifestPath).Value();
                const ECS::RuntimeWorldBehavior lua = {
                    .Prepare = +[](void* context, ECS::Scene& world, ECS::ActorManager& actors, ECS::RuntimeBehaviorResources resources) noexcept -> void* {
                        const auto&                               editor = *static_cast<const Editor*>(context);
                        std::span<const Gameplay::LuaWorldSource> cooked = {};
                        if (!editor.m_lua_keyboard.Ready() || !resources.Read(Gameplay::LuaWorldSourceType, cooked))
                        {
                            return nullptr;
                        }
                        auto* engine = Engine::GetContext();
                        if (!engine || !engine->VFS || !editor.m_lua_authoring_manifest.IsValid())
                        {
                            return nullptr;
                        }
                        const Gameplay::LuaProjectVFS project = {engine->VFS, editor.m_lua_authoring_manifest};
                        auto*                         state   = Gameplay::PrepareLuaWorld(world, actors, cooked, &project, !editor.m_cooked_startup);
                        if (state)
                        {
                            state->Keyboard = &editor.m_lua_keyboard;
                        }
                        return state;
                    },
                    .Update =
                        +[](void* opaque, ECS::Scene& world, float dt, ECS::WorldCommands& commands) noexcept {
                            auto& state = *static_cast<Gameplay::LuaWorldState*>(opaque);
                            return !state.Count || (Gameplay::StartLuaWorld(state, world) && Gameplay::StepLuaWorld(state, world, dt, [&](Gameplay::LuaKey key) { return state.Keyboard->Read(key, commands.RuntimeInput()); }, &commands));
                        },
                    .Release    = +[](void* opaque) noexcept { delete static_cast<Gameplay::LuaWorldState*>(opaque); },
                    .StatusText = +[](const void* opaque) noexcept -> std::string_view { return static_cast<const Gameplay::LuaWorldState*>(opaque)->Text.data(); },
                    .Context    = this,
                    .Maintain =
                        +[](void* opaque, ECS::Scene& world, void* request) noexcept {
                            if (request)
                            {
                                Gameplay::MaintainLuaWorld(*static_cast<Gameplay::LuaWorldState*>(opaque), world, *static_cast<const Gameplay::LuaLiveReloadPoll*>(request));
                            }
                        },
                    .FrameUpdate =
                        +[](void* opaque, ECS::Scene& world, float dt, ECS::WorldCommands& commands) noexcept {
                            auto& state = *static_cast<Gameplay::LuaWorldState*>(opaque);
                            return !state.Count || (Gameplay::StartLuaWorld(state, world) && Gameplay::FrameLuaWorld(state, world, dt, [&](Gameplay::LuaKey key) { return state.Keyboard->Read(key, commands.RuntimeInput()); }, &commands));
                        },
                };
                m_project_lua_installed = ConfigureGameplay({}, ECS::WorldCommands::DEFAULT_COMMAND_CAPACITY, lua, ECS::RegisterLuaBehaviorSceneSchema) == Gameplay::ScheduleInstallResult::Installed;
            }
            if (!m_project_lua_installed)
            {
                m_lua_authoring_manifest = {};
                ZENGINE_CORE_ERROR("[Editor] Could not configure Lua gameplay for this project")
            }
#else
            ZENGINE_CORE_ERROR("[Editor] This project opts into Lua gameplay, but this editor was built without it")
#endif
        }
        if (WorkingSpacePath && WorkingSpacePath[0] != '\0')
        {
            WorkingSpaceBackend.Initialize(WorkingSpacePath, ZEngine::Core::VFS::VFSBackendCaps::Read | ZEngine::Core::VFS::VFSBackendCaps::Write | ZEngine::Core::VFS::VFSBackendCaps::List, &EditorArena);
            VFSBackend = &WorkingSpaceBackend;
        }
    }

    void Editor::ConfigureCookedStartup(std::string directory, const uuids::uuid& scene, bool exit_after_first_frame, uint32_t expected_draws, std::string capture_path, uint32_t reloads, const uuids::uuid& alternate_scene, bool cancel_reload_after_mesh, bool fail_reload_staging, bool cancel_reload_cpu)
    {
        m_cooked_package_directory        = std::move(directory);
        m_cooked_startup_scene            = scene;
        m_cooked_current_scene            = scene;
        m_cooked_alternate_scene          = alternate_scene;
        m_cooked_reloads_remaining        = reloads;
        m_cooked_cancel_after_mesh        = cancel_reload_after_mesh;
        m_cooked_cancel_cpu               = cancel_reload_cpu;
        m_cooked_fail_reload_staging      = fail_reload_staging;
        m_cooked_startup_exit_after_frame = exit_after_first_frame;
        m_cooked_expected_draws           = expected_draws;
        m_cooked_capture_path             = std::move(capture_path);
    }

    void Editor::ConfigureSourceCapture(std::string capture_path, uint32_t expected_draws, std::string import_path)
    {
        m_source_capture                  = true;
        m_cooked_startup_exit_after_frame = true;
        m_cooked_expected_draws           = expected_draws;
        m_cooked_capture_path             = std::move(capture_path);
        m_source_capture_import_path      = std::move(import_path);
    }

    bool Editor::BeginCookedCapture(void* context, uint32_t width, uint32_t height, uint64_t generation)
    {
        auto& editor = *static_cast<Editor*>(context);
        if (generation != editor.m_cooked_capture_generation || width != editor.m_cooked_capture_width || height != editor.m_cooked_capture_height)
        {
            uint32_t requested = 1;
            editor.m_cooked_capture_state.compare_exchange_strong(requested, 4, std::memory_order_acq_rel);
            return false;
        }
        uint32_t requested = 1;
        return editor.m_cooked_capture_state.compare_exchange_strong(requested, 2, std::memory_order_acq_rel);
    }

    void Editor::CompleteCookedCapture(const void* data, size_t size, void* context)
    {
        auto& editor = *static_cast<Editor*>(context);
        if (!data || size != editor.m_cooked_capture_bytes || !editor.m_cooked_capture_pixels)
        {
            editor.m_cooked_capture_state.store(4, std::memory_order_release);
            return;
        }
        if (secure_memcpy(editor.m_cooked_capture_pixels.get(), editor.m_cooked_capture_bytes, data, size) != MEMORY_OP_SUCCESS)
        {
            CancelCookedCapture(context);
            return;
        }
        editor.m_cooked_capture_state.store(3, std::memory_order_release);
    }

    void Editor::CancelCookedCapture(void* context)
    {
        static_cast<Editor*>(context)->m_cooked_capture_state.store(4, std::memory_order_release);
    }

    void Editor::OverrideWindowConfiguration()
    {
        const char* project_name = Configuration->ProjectName.empty() ? "ZEngine Editor" : Configuration->ProjectName.c_str();
        const char* scene_name   = Configuration->DefaultSceneName.empty() ? "<empty scene>" : Configuration->DefaultSceneName.c_str();
        std::string title        = fmt::format("{0} - Active Scene : {1}", project_name, scene_name);
        WindowCfg.EnableVsync    = true;
        WindowCfg.Title.init(&EditorArena, title.c_str());
    }

    bool Editor::ConfigureLuaAuthoring(const Core::VFS::VFSPath& manifest)
    {
        if (Memory || !manifest.IsValid() || !manifest.Extension().Equals(".zegameplay"))
        {
            return false;
        }
        m_lua_authoring_manifest = manifest;
        return true;
    }

    const Gameplay::LuaProjectCatalog* Editor::LuaAuthoringCatalog() const noexcept
    {
        return m_lua_authoring_enabled ? &m_lua_authoring_catalog : nullptr;
    }

    void Editor::RefreshLuaAuthoringCatalog()
    {
        if (m_lua_authoring_enabled && m_play_capture.Status() == EditorPlayCaptureHost::State::Idle)
        {
            auto* engine = Engine::GetContext();
            if (m_project_lua_installed && engine && engine->VFS && WorkingSpacePath && Session.Editable())
            {
                m_script_sync_error = ApplyLuaAuthoringEdit(*engine->VFS, {.Operation = LuaAuthoringOperation::SyncScripts});
            }
            m_lua_authoring_catalog = engine && engine->VFS ? Gameplay::ReadLuaProjectSources(*engine->VFS, m_lua_authoring_manifest).Catalog : Gameplay::LuaProjectCatalog{};
        }
    }

    cstring Editor::EditLuaGameplay(const LuaAuthoringEdit& edit)
    {
        auto* engine = ZEngine::Engine::GetContext();
        if (!m_project_lua_installed || !m_lua_authoring_enabled || !Session.Editable() || m_play_capture.Status() != EditorPlayCaptureHost::State::Idle || !engine || !engine->VFS || !WorkingSpacePath)
        {
            return "Gameplay assets can only be edited in an opted-in project while Play is stopped.";
        }
        if (const auto* error = ApplyLuaAuthoringEdit(*engine->VFS, edit))
        {
            return error;
        }
        RefreshLuaAuthoringCatalog();
        return m_lua_authoring_catalog.CatalogError();
    }

    bool Editor::ValidateLuaAuthoringForPlay(ECS::Scene& scene, ECS::SceneDiagnostics* diagnostics)
    {
        if (!m_lua_authoring_enabled)
        {
            if (Configuration && Configuration->EnableLuaGameplay)
            {
                ECS::SceneDiagnosticError(diagnostics, "This project requires Lua gameplay, but no Lua authoring backend is available.");
                return false;
            }
            return true;
        }
        Gameplay::LuaWorldBindings bindings = {};
        if (!Gameplay::CollectLuaWorldBindings(scene, bindings))
        {
            ECS::SceneDiagnosticError(diagnostics, "Lua bindings require unique Actors, one manifest, and at most 16 instances.");
            return false;
        }
        if (!bindings.Count)
        {
            return true;
        }
        RefreshLuaAuthoringCatalog();
        if (m_script_sync_error)
        {
            ECS::SceneDiagnosticError(diagnostics, m_script_sync_error);
            return false;
        }
        for (size_t i = 0; i < bindings.Count; ++i)
        {
            const auto& entry = bindings.Entries[i];
            const auto* error = m_lua_authoring_catalog.BindingError(entry.Component->ManifestUUID, entry.Component->Behavior.data());
            if (!error && !scene.HasComponent<ECS::Components::TransformComponent>(entry.Target))
            {
                error = "This prototype behavior requires a Transform component.";
            }
            if (error)
            {
                char message[ECS::SceneDiagnostics::MAX_MESSAGE_LEN] = {};
                std::snprintf(message, sizeof(message), "%s: %s", entry.Component->Behavior.data(), error);
                ECS::SceneDiagnosticError(diagnostics, message);
                return false;
            }
            const auto* declaration      = m_lua_authoring_catalog.Manifest.Find(entry.Component->Behavior.data());
            cstring     field            = nullptr;
            const auto  validate_targets = [&](const Gameplay::LuaReferenceUUIDs& identities, const Gameplay::LuaEntityReferenceSchema& schema, cstring& invalid_field) {
                Gameplay::LuaReferenceTargets targets = {};
                return Gameplay::ResolveLuaReferenceTargets(scene, identities, schema, targets, invalid_field);
            };
            if (const auto* parameter_error = Gameplay::ValidateLuaBindingParameters(*entry.Component, *declaration, validate_targets, Gameplay::LuaTargetValidationOrder::BeforeNumbers, field))
            {
                char message[ECS::SceneDiagnostics::MAX_MESSAGE_LEN] = {};
                std::snprintf(message, sizeof(message), "%s.%s: %s", entry.Component->Behavior.data(), field, parameter_error);
                ECS::SceneDiagnosticError(diagnostics, message);
                return false;
            }
        }
        // The cooker follows all declarations, not only those attached in this scene.
        for (size_t i = 0; i < m_lua_authoring_catalog.Manifest.Count; ++i)
        {
            const auto* name = m_lua_authoring_catalog.Manifest.Behaviors[i].Name.data();
            if (const auto* error = m_lua_authoring_catalog.BindingError(m_lua_authoring_catalog.ManifestUUID, name))
            {
                char message[ECS::SceneDiagnostics::MAX_MESSAGE_LEN] = {};
                std::snprintf(message, sizeof(message), "%s: %s", name, error);
                ECS::SceneDiagnosticError(diagnostics, message);
                return false;
            }
        }
        return true;
    }

    const ZEngine::Rendering::RendererSettings& Editor::EffectiveRendererSettings() const
    {
        return m_loaded_scene && m_loaded_scene->HasCookedRendererSettings() ? m_loaded_scene->CookedRendererSettings() : m_renderer_preview_active ? m_renderer_preview : m_renderer_settings;
    }

    bool Editor::RendererSettingsFromCookedScene() const
    {
        return m_loaded_scene && m_loaded_scene->HasCookedRendererSettings();
    }

    void Editor::OnInitialized()
    {
        auto* engine = ZEngine::Engine::GetContext();
        if (engine && engine->VFS && WorkingSpacePath && WorkingSpacePath[0])
        {
            const auto loaded = ZEngine::Rendering::LoadRendererSettings(*engine->VFS, &m_renderer_settings);
            if (loaded.Succeeded() || loaded.Error() == ZEngine::Core::VFS::VFSError::NotFound)
            {
                if (!BindRendererSettingsProject(engine->VFS))
                {
                    ZENGINE_CORE_WARN("[Editor] Could not prepare project renderer settings for saving")
                }
            }
            else
            {
                ZENGINE_CORE_ERROR("[Editor] Could not read project renderer settings (VFS error {}); editing is disabled", static_cast<uint32_t>(loaded.Error()))
            }
        }
        m_play_catalog_finalized = true;
        if (engine && !engine->RuntimeSystems.Sealed())
        {
            bool registered = true;
            for (uint32_t i = 0; i < m_configured_play_system_count; ++i)
            {
                registered = engine->RuntimeSystems.Register(m_configured_play_systems[i]) && registered;
            }
            m_play_catalog_sealed = registered && engine->RuntimeSystems.Seal(m_configured_play_commands);
            if (!m_play_catalog_sealed)
            {
                ZENGINE_CORE_ERROR("[Editor] Could not seal the declared Play system catalog")
            }
        }
        else if (engine)
        {
            m_play_catalog_sealed = !m_play_system_configuration_provided || engine->RuntimeSystems.Matches({m_configured_play_systems.data(), m_configured_play_system_count}, m_configured_play_commands);
            if (!m_play_catalog_sealed)
            {
                ZENGINE_CORE_ERROR("[Editor] The sealed Play catalog does not match the configured game systems")
            }
        }
        if (m_project_lua_installed && (!engine || !engine->InputManager || !m_lua_keyboard.Bind(*engine->InputManager)))
        {
            ZENGINE_CORE_ERROR("[Editor] Could not reserve input actions for Lua gameplay")
        }
        m_lua_authoring_enabled = engine && engine->RuntimeSystems.Behavior().Prepare && engine->SceneSchemas && engine->SceneSchemas->FindByKey("LuaBehaviorComponent") && m_lua_authoring_manifest.IsValid();
        RefreshLuaAuthoringCatalog();
        if (!engine || !MeshDrop.Initialize(engine->ImportPipelineArena))
        {
            ZENGINE_CORE_ERROR("[Editor] Could not initialize the bounded mesh-drop workspace")
        }
        auto editor_scene          = ZPushStructCtor<EditorScene>(&EditorArena);
        auto editor_cam_controller = ZPushStructCtor<Controllers::EditorCameraController>(&EditorArena);
        ZUIUILayer                 = ZPushStructCtor<ZUILayer>(&EditorArena);

        ZUIUILayer->Initialize(&EditorArena, this);

        // Single panel-manager component replaces all old per-panel components.
        // It owns the dock tree, tab bars, and all panel views.
        auto* pm = ZPushStructCtor<Tetragrama::Panels::ZUIPanelManagerComponent>(&EditorArena);
        pm->Initialize(ZUIUILayer, "PanelManager");
        m_panel_manager = pm;
        for (auto*& floating_host : m_floating_dock_hosts)
        {
            floating_host = new (std::nothrow) EditorFloatingDockHost{};
        }
        AssetThumbnails = &pm->thumbnails;
        AssetImporter   = &pm->importer;
        ContentBrowser  = &pm->project;
        Inspector       = &pm->inspector;
        Hierarchy       = &pm->hierarchy;
        ZUIUILayer->AddComponent(pm);

        // Editor shell: menu bar + floating overlays (settings, etc.)
        // Registered after PanelManager so it renders on top.
        auto* shell = ZPushStructCtor<Tetragrama::Components::ZUIDockspaceComponent>(&EditorArena);
        shell->Initialize(ZUIUILayer, "EditorShell");
        shell->ShellPanelManager = &pm->Manager;
        ZUIUILayer->AddComponent(shell);

        auto* sbar              = ZPushStructCtor<Tetragrama::Components::ZUIStatusBarComponent>(&EditorArena);
        sbar->ShellPanelManager = &pm->Manager;
        sbar->Initialize(ZUIUILayer, "StatusBar");
        ZUIUILayer->AddComponent(sbar);
        editor_cam_controller->Initialize(&EditorArena, CurrentWindow, ZEngine::Engine::GetContext()->InputManager, this);
        editor_scene->Initialize(&EditorArena, Configuration->DefaultSceneName.c_str(), Configuration->DefaultSky);

        CameraController = editor_cam_controller;
        CurrentScene     = editor_scene;

        if (!Session.Initialize(&EditorArena) || !Session.BeginMutationPhase())
        {
            ZENGINE_CORE_ERROR("[Editor] Could not initialize the shared editor session")
        }
        else
        {
            if (!Session.BindScene(ZEngine::Engine::GetContext()->Scene))
            {
                ZENGINE_CORE_ERROR("[Editor] Could not bind the authored scene to the editor session")
            }
            else if (!editor_scene->AttachSession(Session, *ZEngine::Engine::GetContext()))
            {
                ZENGINE_CORE_ERROR("[Editor] Could not attach scene mutation adapters")
            }
            Session.EndMutationPhase();

            // `sceneList.isDefault` names a persisted project scene.  The
            // bootstrap EditorScene only gives the editor a safe owner while
            // that source is loaded; it is not the configured scene itself.
            // Keep an absent default file as an empty-editor startup, but load
            // a present one through the normal transactional scene path.
            std::string directory = {};
            if (m_cooked_package_directory.empty() && Configuration && !Configuration->DefaultSceneName.empty() && TrySceneDialogDirectory(Configuration->WorkingSpacePath.c_str(), Configuration->ScenePath.c_str(), {}, &directory))
            {
                const std::filesystem::path source = std::filesystem::path(directory) / (std::string(Configuration->DefaultSceneName.c_str()) + ".zescene");
                std::error_code             error  = {};
                if (std::filesystem::is_regular_file(source, error) && !error)
                {
                    const auto scene_path = SceneSourcePathFromNative(Configuration->WorkingSpacePath.c_str(), source.string());
                    if (scene_path.Succeeded() && m_source_capture && !m_source_capture_import_path.empty())
                    {
                        m_source_capture_scene = scene_path.Value();
                    }
                    else if (scene_path.Succeeded() && !RequestSceneOpen(scene_path.Value(), Session.SceneEpoch()))
                    {
                        ZENGINE_CORE_WARN("[Editor] Could not queue configured default scene {}", source.string())
                    }
                }
            }
        }

        if (m_source_capture && !m_source_capture_import_path.empty() && engine && engine->ImportCoordinator)
        {
            const auto source = ZEngine::Core::VFS::VFSPath::Parse(m_source_capture_import_path.c_str());
            if (source.Succeeded())
            {
                m_source_capture_import = engine->ImportCoordinator->Enqueue(source.Value());
            }
            if (m_source_capture_import.is_nil() || !m_source_capture_scene.IsValid())
            {
                ZENGINE_CORE_ERROR("[Editor] Cannot schedule source capture fixture import")
                ZEngine::Engine::RequestClose();
            }
        }

        if (!m_cooked_package_directory.empty() && engine)
        {
            m_cooked_initial_world       = engine->Scene;
            m_cooked_initial_render      = CurrentScene;
            m_cooked_initial_generation  = engine->ScenePublication.Generation();
            m_cooked_startup             = ZEngine::Helpers::Scope<EditorCookedStartup>(new (std::nothrow) EditorCookedStartup{});
            m_cooked_startup_initialized = m_cooked_startup && m_cooked_startup->Initialize(*this, *engine, m_cooked_package_directory.c_str(), m_cooked_startup_scene);
            if (!m_cooked_startup_initialized)
            {
                ZENGINE_CORE_ERROR("[Editor] Could not initialize cooked scene startup")
            }
        }

        // Bake ZUI font atlases. Font sizes are chosen to be readable on high-resolution
        // displays where glfwGetWindowSize returns physical pixel counts (~3024px wide).
        // ImGui approach: fonts are baked at physical pixel density and all draw
        // coordinates are also in physical pixels — the NDC transform handles the rest.
        if (RenderPipeline && RenderPipeline->ZUICtx && RenderPipeline->ZUIRenderPass)
        {
            constexpr const char* kFontPath       = "/ZodiacEngine/Settings/Fonts/Inter/Inter-Regular.ttf";
            constexpr const char* kHeaderFontPath = "/ZodiacEngine/Settings/Fonts/Inter/Inter-SemiBold.ttf";
            constexpr const char* kIconFontPath   = "/ZodiacEngine/Settings/Fonts/Lucide/lucide.ttf";
            constexpr const char* kAssetIconsPath = "/ZodiacEngine/Settings/Icons/ContentBrowser/thumbnails.png";
            constexpr float       kIconLogical    = 16.f; // Figma icon slot
            auto*                 ctx             = RenderPipeline->ZUICtx;

            // Font atlas is always baked at 2× the logical base size so that
            // every display gets a 2× oversampled atlas — the same sharpness
            // advantage Retina screens had before, now available everywhere.
            //
            // kBase  = logical display size (matches ZUIStyle.FontSize)
            // kBake  = atlas physical size  (kBase * kOversample)
            // FontScale = 1/kOversample     (maps atlas px → logical px)
            //
            // UIScale (fb/win ratio) is set each frame by BeginOverlayFrame and
            // handles the physical pixel density independently of the font atlas.
            // Figma type ramp (Inter): caption 10, body / heading 11, large title 12.
            constexpr float       kBase           = 11.f;                // logical body size in px
            constexpr float       kSmallLogical   = 10.f;                // logical small size in px
            constexpr float       kHeaderLogical  = 12.f;                // large title, semibold
            constexpr float       kHeadingLogical = 11.f;                // section heading, semibold
            constexpr float       kTinyLogical    = 9.f;                 // logical caption size in px
            constexpr float       kLargeLogical   = 12.f;                // logical regular 12 px
            constexpr float       kOversample     = 2.f;                 // always 2× — sharp on every display
            const float           kBake           = kBase * kOversample; // 22 px atlas
            const float           kSmall          = kSmallLogical * kOversample;
            const float           kHeader         = kHeaderLogical * kOversample;
            const float           kFontScale      = 1.f / kOversample; // 0.5

            ZENGINE_CORE_INFO("[ZUI] FontBake body={:.0f} small={:.0f} header={:.0f}  FontScale={:.2f}", kBake, kSmall, kHeader, kFontScale);

            auto scratch = ZGetScratch(&EditorArena);
            ctx->Atlas   = ZEngine::UI::ZUIFontAtlasBake(&ctx->PersistentArena, scratch.Arena, RenderPipeline->Device, kFontPath, kSmall, kBake, kHeader, 32, 224, kHeaderFontPath, kIconFontPath, ZEngine::UI::kZUIIconCodepoints, (uint32_t) ZEngine::UI::ZUIIcon::Count, kIconLogical * kOversample, kTinyLogical * kOversample, kLargeLogical * kOversample, kHeadingLogical * kOversample, kAssetIconsPath);
            ZReleaseScratch(scratch);

            if (ctx->Atlas)
            {
                if (ctx->Atlas->Small)
                {
                    ctx->Atlas->Small->FontScale = kFontScale;
                }
                if (ctx->Atlas->Body)
                {
                    ctx->Atlas->Body->FontScale = kFontScale;
                }
                if (ctx->Atlas->Header)
                {
                    ctx->Atlas->Header->FontScale = kFontScale;
                }
                if (ctx->Atlas->Heading)
                {
                    ctx->Atlas->Heading->FontScale = kFontScale;
                }
                if (ctx->Atlas->Icon)
                {
                    ctx->Atlas->Icon->FontScale = kFontScale;
                }
                if (ctx->Atlas->Tiny)
                {
                    ctx->Atlas->Tiny->FontScale = kFontScale;
                }
                if (ctx->Atlas->Large)
                {
                    ctx->Atlas->Large->FontScale = kFontScale;
                }

                // Style.FontSize = logical body size → FrameHeight = 11 + 5.5*2 = 22 px (Figma field height)
                ctx->Style.FontSize = kBase;
                ZUIStyleUpdate(&ctx->Style);
                ZENGINE_CORE_INFO("[ZUI] Style.FontSize={:.0f}  FrameHeight={:.0f}", ctx->Style.FontSize, ctx->Style.FrameHeight);
            }
        }

        RestoreDockWorkspace();

        // Scene instance creation is handled directly in SceneViewportUIComponent::OnDrop
        // via ImportCoordinator::Enqueue's returned UUID — no callback needed here.
    }

    void Editor::ProcessEvent(ZEngine::Core::CoreEvent& e)
    {
        // Always route events to the window and ZUI layer
        if (CurrentWindow)
        {
            CurrentWindow->OnEvent(e);
        }
        if (ZUIUILayer)
        {
            ZUIUILayer->OnEvent(e);
        }

        if (e.GetType() == Core::EventType::WindowFocusLost || e.GetType() == Core::EventType::WindowMinimized)
        {
            // Event callbacks only retire input/layout. Authored rollback stays
            // at the exclusive mutation point, even if focus returns this poll.
            m_focus_lost_pending = true;
            if (!ZUIUILayer)
            {
                ZEngine::UI::ZUIFeedFocusLost(RenderPipeline ? RenderPipeline->ZUICtx : nullptr);
            }
        }
        if (e.GetType() == Core::EventType::WindowFocusGained && m_project_lua_installed)
        {
            m_script_refresh_pending = true;
        }

        if (!m_viewport_window && (e.GetType() == Core::EventType::WindowResized || e.GetType() == Core::EventType::WindowMinimized))
        {
            GizmoViewport.Unbind(); // retained layout is no longer valid after resize or minimization
        }

        auto* context = RenderPipeline ? RenderPipeline->ZUICtx : nullptr;
        ProcessEditorKeyEvent(e, context);
        ProcessNativeViewportDrop(e, context);
        OnEvent(e);
    }

    void Editor::ProcessEditorKeyEvent(const ZEngine::Core::CoreEvent& event, ZEngine::UI::ZUIContext* ctx)
    {
        if (event.GetType() == ZEngine::Windows::Events::KeyPressedEvent::GetStaticType())
        {
            const auto& key     = static_cast<const ZEngine::Windows::Events::KeyPressedEvent&>(event);
            const int   keycode = static_cast<int>(key.GetKeyCode());
            // Consume each scene-history edge after the UI modifier adapter,
            // not a pair of boolean flags on the next update. Counts, ordering
            // and ownership must survive an arbitrarily backpressured overlay.
            if (ctx && ctx->CtrlDown && !ctx->AltDown)
            {
                if (keycode == GLFW_KEY_Z)
                {
                    ProcessHistoryShortcut(ctx, ctx->ShiftDown);
                }
                else if (keycode == GLFW_KEY_Y)
                {
                    ProcessHistoryShortcut(ctx, true);
                }
            }
            if (key.GetRepeatCount() == 0)
            {
                QueueSceneFileShortcut(ctx, keycode);
                ZEngine::UI::ZUIKey shortcut = ZEngine::UI::ZUIKey::None;
                switch (keycode)
                {
                    case GLFW_KEY_Q:
                        shortcut = ZEngine::UI::ZUIKey::Q;
                        break;
                    case GLFW_KEY_W:
                        shortcut = ZEngine::UI::ZUIKey::W;
                        break;
                    case GLFW_KEY_E:
                        shortcut = ZEngine::UI::ZUIKey::E;
                        break;
                    case GLFW_KEY_R:
                        shortcut = ZEngine::UI::ZUIKey::R;
                        break;
                }
                if (ctx == ViewportContext())
                {
                    (void) ProcessGizmoShortcut(ctx, shortcut);
                }
            }
        }
    }

    bool Editor::BeginPlayCapture(ZEngine::EngineContext& engine, ZEngine::ECS::SceneDiagnostics* diagnostics)
    {
        if (!Session.OnOwnerThread())
        {
            return false;
        }
        if (m_play_catalog_finalized && !m_play_catalog_sealed)
        {
            ZEngine::ECS::SceneDiagnosticError(diagnostics, "The configured Play system catalog could not be sealed.", ZEngine::ECS::SceneDiagnosticCode::UnsupportedCapability);
            return false;
        }
        auto* assets = ZEngine::Managers::AssetManager::Instance();
        auto* owner  = static_cast<EditorScene*>(CurrentScene);
        if (m_play_capture.Status() != EditorPlayCaptureHost::State::Idle || m_closing || m_cooked_runtime_view || m_publishing_scene || m_processing_scene_open || SceneOpenPending() || m_scene_save.Pending || m_scene_save_picker.valid() || m_scene_open_picker.valid() || m_scene_file_input.Command != SceneFileCommand::None || m_new_scene_pending || m_editor_close_pending || SceneChangePromptState().Visible() || (AssetImporter && AssetImporter->HasOutstandingWork()) || !assets || !owner || !engine.SceneSchemas || engine.App != this)
        {
            return false;
        }
        if (!engine.Scene || !ValidateLuaAuthoringForPlay(*engine.Scene, diagnostics) || !engine.SceneSchemas->FreezeForWorker(diagnostics))
        {
            return false;
        }
        const bool opened_phase = !Session.InMutationPhase();
        if (opened_phase && !Session.BeginMutationPhase())
        {
            return false;
        }
        auto* const ctx               = RenderPipeline ? RenderPipeline->ZUICtx : nullptr;
        const bool  had_interaction   = Session.Active();
        const auto  suspension_serial = Session.SuspensionSerial();
        const auto  control_key       = Session.ControlKey();
        const auto  control_serial    = Session.ControlPointerSerial();
        const auto  pending_key       = ctx ? ctx->ActiveKey : 0;
        const auto  pending_serial    = ctx ? ctx->MousePressSerial[0] : 0;
        const bool  pending_control   = pending_serial && Session.HasPendingControl(pending_key, pending_serial);
        DiscardSceneSettings();
        const auto& authored = owner->AuthoredAssetVersions();
        const auto* first    = authored.Initialized() ? &authored : nullptr;
        const auto* second   = m_loaded_scene && m_loaded_scene->Instance().SourceAssets().Initialized() ? &m_loaded_scene->Instance().SourceAssets() : nullptr;
        const bool  started  = m_play_capture.Begin(Session, *owner, engine, *engine.SceneSchemas, engine.SceneDocumentWorkingBytes, first, second, *assets, diagnostics);
        if (started)
        {
            // The worker has not been submitted yet. Publish the restored
            // authoring pose once, then retain it until the snapshot read ends.
            ZEngine::ECS::Systems::SyncECSToRenderScene(*engine.Scene, 1.f, *owner);
            ZEngine::ECS::Systems::SyncECSToLights(*engine.Scene, *owner);
        }
        const bool interrupted = Session.SuspensionSerial() != suspension_serial || (had_interaction && !Session.Active()) || (pending_control && !Session.HasPendingControl(pending_key, pending_serial));
        if (interrupted)
        {
            if (CameraController)
            {
                CameraController->ResetForInputTransition();
            }
            if (Inspector)
            {
                Inspector->CancelEditing(ctx, Session);
            }
            if (Hierarchy)
            {
                Hierarchy->CancelEditing(ctx);
            }
            GizmoViewport.RetireCancelledInteraction(Session, ctx);
            if (ctx)
            {
                const bool retired_control = control_key && ctx->ActiveKey == control_key && ctx->MousePressSerial[0] == control_serial;
                const bool retired_pending = pending_control && ctx->ActiveKey == pending_key && ctx->MousePressSerial[0] == pending_serial;
                if (retired_control || retired_pending)
                {
                    ctx->ActiveKey       = 0;
                    ctx->MousePressed[0] = false;
                }
                ctx->InteractionCapture = {Session.Active(), Session.Active()};
            }
            CancelObjectPick();
            CancelHoverPick();
        }
        if (opened_phase)
        {
            Session.EndMutationPhase();
        }
        return started;
    }

    bool Editor::ConfigurePlaySystems(std::span<const ZEngine::ECS::SystemFn> systems, uint32_t max_commands) noexcept
    {
        if (m_play_catalog_finalized || systems.size() > m_configured_play_systems.size() || max_commands > ZEngine::ECS::WorldCommands::DEFAULT_COMMAND_CAPACITY)
        {
            return false;
        }
        for (const auto system : systems)
        {
            if (!system)
            {
                return false;
            }
        }
        std::copy(systems.begin(), systems.end(), m_configured_play_systems.begin());
        m_configured_play_system_count       = static_cast<uint32_t>(systems.size());
        m_configured_play_commands           = max_commands;
        m_play_system_configuration_provided = true;
        return true;
    }

    bool Editor::CancelPlayCapture()
    {
        if (!Session.OnOwnerThread())
        {
            return false;
        }
        return m_play_capture.Status() == EditorPlayCaptureHost::State::Recovery ? m_play_capture.RetryRecovery() : m_play_capture.Cancel();
    }

    void Editor::PumpPlayCapture(const ZEngine::Rendering::Scenes::SceneInitialView& view, ZEngine::ECS::SceneDiagnostics* diagnostics)
    {
        ZEngine::Applications::RenderFrameState current  = {};
        const bool                              captured = m_play_capture.Status() == EditorPlayCaptureHost::State::Returning && CapturePlayReturnFrame(&current);
        m_play_capture.Pump(view, diagnostics, captured ? &current : nullptr);
    }

    bool Editor::CapturePlayReturnFrame(ZEngine::Applications::RenderFrameState* frame) const
    {
        if (!frame || !Session.OnOwnerThread() || !CaptureRenderView(*frame))
        {
            return false;
        }
        frame->ShowGrid         = Session.GizmoSettings().ShowGrid;
        frame->RendererSettings = EffectiveRendererSettings();
        frame->SceneViewMode    = m_cooked_runtime_view ? ZEngine::Rendering::SceneViewMode::Lit : SceneViewMode;
        frame->GridLabelFont    = CaptureGridLabelFont();
        frame->RenderOverlay    = EnableRenderOverlay;
        frame->FramebufferW     = CurrentWindow ? CurrentWindow->GetWidth() : 0;
        frame->FramebufferH     = CurrentWindow ? CurrentWindow->GetHeight() : 0;
        return true;
    }

    bool Editor::ReservePlayReturnFrameSlot()
    {
        ZEngine::Applications::RenderFrameState frame = {};
        if (!CapturePlayReturnFrame(&frame))
        {
            return false;
        }
        return m_play_capture.ReserveReturnFrameSlot(frame);
    }

    bool Editor::ReservePlayReturnResourceSlot()
    {
        return Session.OnOwnerThread() && m_play_capture.ReserveReturnResourceSlot();
    }

    bool Editor::BeginPlayReturnResources(const ZEngine::Rendering::Scenes::SceneInitialView& view)
    {
        return Session.OnOwnerThread() && m_play_capture.BeginReturnResources(view);
    }

    bool Editor::PreparePlayRuntimeServices(std::span<const ZEngine::ECS::SystemFn> systems, uint32_t max_commands)
    {
        return Session.OnOwnerThread() && m_play_capture.PrepareRuntimeServices(systems, max_commands);
    }

    bool Editor::PrepareRegisteredPlayRuntimeServices()
    {
        return Session.OnOwnerThread() && m_play_capture.PrepareRegisteredRuntimeServices();
    }

    bool Editor::ReservePlayRuntimeFrameSlot()
    {
        if (!Session.OnOwnerThread())
        {
            return false;
        }
        ZEngine::Applications::RenderFrameState frame = {};
        if (!CaptureRenderView(frame))
        {
            return false;
        }
        frame.RendererSettings = EffectiveRendererSettings();
        frame.SceneViewMode    = m_cooked_runtime_view ? ZEngine::Rendering::SceneViewMode::Lit : SceneViewMode;
        return m_play_capture.ReserveRuntimeFrameSlot(frame);
    }

    bool Editor::InspectPlayAdmission(EditorPlayAdmissionReport* output, ZEngine::ECS::SceneDiagnostics* diagnostics)
    {
        if (!Session.OnOwnerThread())
        {
            return false;
        }
        ZEngine::Applications::RenderFrameState view     = {};
        const bool                              captured = CapturePlayReturnFrame(&view);
        return m_play_capture.InspectAdmission(output, diagnostics, captured ? &view : nullptr);
    }

    bool Editor::TryEnterPlay(EditorPlayAdmissionReport* output, ZEngine::ECS::SceneDiagnostics* diagnostics)
    {
        if (!InspectPlayAdmission(output, diagnostics))
        {
            return false;
        }
        if (output->CanActivate())
        {
            ZEngine::Applications::RenderFrameState frame = {};
            return CapturePlayReturnFrame(&frame) && m_play_capture.Enter(frame, output, diagnostics);
        }
        switch (output->Result)
        {
            case PlayAdmissionOutcome::NotPrepared:
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "Play resources are not prepared.", ZEngine::ECS::SceneDiagnosticCode::InvalidArgument);
                break;
            case PlayAdmissionOutcome::Invalidated:
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "The retained authoring or runtime candidate changed.", ZEngine::ECS::SceneDiagnosticCode::InvalidData);
                break;
            case PlayAdmissionOutcome::PendingCommands:
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "Authoring world commands must be quiescent and error-free before Play.", ZEngine::ECS::SceneDiagnosticCode::InvalidData);
                break;
            case PlayAdmissionOutcome::UnsupportedServices:
                if (output->UnsupportedServices & PlayBit(PlayService::MaterialOverrides))
                {
                    ZEngine::ECS::SceneDiagnosticError(diagnostics, PLAY_MATERIAL_OVERRIDE_UNSUPPORTED, ZEngine::ECS::SceneDiagnosticCode::UnsupportedCapability);
                }
                else
                {
                    ZEngine::ECS::SceneDiagnosticError(diagnostics, "Required world-scoped Play services are unavailable.", ZEngine::ECS::SceneDiagnosticCode::UnsupportedCapability);
                }
                break;
            case PlayAdmissionOutcome::MissingCapacity:
                ZEngine::ECS::SceneDiagnosticError(diagnostics, "Required Play transition capabilities or capacity are unavailable.", ZEngine::ECS::SceneDiagnosticCode::AllocationFailed);
                break;
            case PlayAdmissionOutcome::Ready:
            case PlayAdmissionOutcome::Busy:
                break;
        }
        return false;
    }

    void Editor::SetPlayError(const ZEngine::ECS::SceneDiagnostics& diagnostics, const char* fallback)
    {
        const char* message = diagnostics.Count ? diagnostics.Entries[0].Message : fallback;
        ZEngine::Helpers::secure_strncpy(m_play_error.data(), m_play_error.size(), message, m_play_error.size() - 1);
        ZENGINE_CORE_WARN("[Editor] {}", m_play_error.data())
    }

    bool Editor::RequestPlay()
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.RequestPlay");
        if (!Session.OnOwnerThread() || m_closing)
        {
            return false;
        }
        if (m_play_capture.Status() == EditorPlayCaptureHost::State::Playing)
        {
            return m_play_capture.ResumeRuntime();
        }
        if (m_play_capture.Status() == EditorPlayCaptureHost::State::Failed && !CancelPlayCapture())
        {
            return false;
        }
        auto*                          engine      = ZEngine::Engine::GetContext();
        ZEngine::ECS::SceneDiagnostics diagnostics = {};
        m_play_error[0]                            = '\0';
        m_play_external_conflict_reported          = false;
        m_play_watch_overflow_reported             = false;
        m_play_service_failure_reported            = false;
        if (!engine || !BeginPlayCapture(*engine, &diagnostics))
        {
            SetPlayError(diagnostics, "Play could not start in the current editor state.");
            return false;
        }
        m_play_requested = true;
        return true;
    }

    bool Editor::RequestPause()
    {
        return Session.OnOwnerThread() && m_play_capture.PauseRuntime();
    }

    EditorScene* Editor::AuthoringScene() const noexcept
    {
        if (auto* retained = m_play_capture.RetainedAuthoring())
        {
            return retained;
        }
        return static_cast<EditorScene*>(CurrentScene);
    }

    bool Editor::RequestStep()
    {
        return Session.OnOwnerThread() && m_play_capture.StepRuntime();
    }

    bool Editor::RequestStop()
    {
        ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.RequestStop");
        if (!Session.OnOwnerThread())
        {
            return false;
        }
        if (m_play_requested)
        {
            m_play_requested = false;
            return CancelPlayCapture();
        }
        if (m_play_capture.Status() == EditorPlayCaptureHost::State::Recovery || m_play_capture.Status() == EditorPlayCaptureHost::State::Failed)
        {
            return CancelPlayCapture();
        }
        ZEngine::Applications::RenderFrameState frame = {};
        (void) CapturePlayReturnFrame(&frame);
        const bool accepted = m_play_capture.StopRuntime(frame);
        if (accepted && CameraController)
        {
            CameraController->ResetForInputTransition();
        }
        return accepted;
    }

    cstring Editor::ActiveSceneDisplayName() const noexcept
    {
        if (const auto* scene = AuthoringScene(); scene && scene->Name && scene->Name[0])
        {
            return scene->Name;
        }
        return Configuration && !Configuration->DefaultSceneName.empty() ? Configuration->DefaultSceneName.c_str() : "Untitled";
    }

    void Editor::RefreshWindowTitle()
    {
        if (!CurrentWindow || !Configuration)
        {
            return;
        }
        const char* project_name                  = Configuration->ProjectName.empty() ? "ZEngine Editor" : Configuration->ProjectName.c_str();
        char        title[sizeof(m_window_title)] = {};
        const int   length                        = snprintf(title, sizeof(title), "%s - Active Scene : %s", project_name, ActiveSceneDisplayName());
        if (length <= 0 || static_cast<size_t>(length) >= sizeof(title) || ZEngine::Helpers::secure_strcmp(title, m_window_title) == 0)
        {
            return;
        }
        if (ZEngine::Helpers::secure_memcpy(m_window_title, sizeof(m_window_title), title, static_cast<size_t>(length) + 1) != ZEngine::Helpers::MEMORY_OP_SUCCESS)
        {
            return;
        }
        CurrentWindow->SetTitle({m_window_title, static_cast<size_t>(length)});
    }

    void Editor::OnUpdate(float dt)
    {
        RefreshWindowTitle();
        if (std::exchange(m_reset_workspace_pending, false) && !m_closing && m_panel_manager)
        {
            ResetDockWorkspace(m_panel_manager->Manager);
        }
        PollRendererSettingsOperation();
        if (m_panel_manager && !m_panel_manager->settings.Visible)
        {
            m_panel_manager->settings.DiscardRendererDraft();
        }
        if (ContentBrowser)
        {
            ContentBrowser->TickMaterialShading();
        }
        ProcessDockWindowDrag();
        ProcessCrossWindowViewportDrop();
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (floating_host && (floating_host->Active || floating_host->PendingTitle))
            {
                PumpFloatingDockHost(*floating_host);
            }
        }
        SaveDockWorkspace(dt);
        if (m_play_capture.Status() != EditorPlayCaptureHost::State::Idle)
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.Transition");
            ZEngine::Applications::RenderFrameState      frame = {};
            ZEngine::Rendering::Scenes::SceneInitialView view  = {};
            if (CaptureRenderView(frame) && frame.RenderTargetW && frame.RenderTargetH)
            {
                view = {frame.Camera, frame.RenderTargetW, frame.RenderTargetH, frame.ResizeSequence, Session.GizmoSettings().ShowGrid, true, CaptureGridLabelFont()};
            }
            ZEngine::ECS::SceneDiagnostics diagnostics     = {};
            const bool                     was_runtime     = m_play_capture.RuntimeActive() || m_play_capture.Status() == EditorPlayCaptureHost::State::Retiring;
            const bool                     pending_changes = was_runtime && m_play_capture.ExternalChangesPending();
            const bool                     lost_changes    = was_runtime && m_play_capture.ExternalChangesLost();
            PumpPlayCapture(view, &diagnostics);
#if defined(ZENGINE_EDITOR_LUA)
            if (m_lua_authoring_enabled && !m_cooked_startup && m_play_capture.Status() == EditorPlayCaptureHost::State::Playing)
            {
                uint64_t                    revision = 0;
                const bool                  covered  = m_play_capture.ExternalWatchHasCoverage() && m_play_capture.ExternalChangesRevision(&revision);
                Gameplay::LuaLiveReloadPoll poll     = {};
                auto*                       engine   = Engine::GetContext();
                if (engine && engine->VFS && m_lua_authoring_manifest.IsValid())
                {
                    poll.Project = {engine->VFS, m_lua_authoring_manifest};
                }
                poll.Context       = this;
                poll.WatchRevision = revision;
                poll.WatchCovered  = covered;
                poll.IsCurrent     = +[](void* opaque, uint64_t expected) noexcept {
                    auto& editor = *static_cast<Editor*>(opaque);
                    auto* engine = Engine::GetContext();
                    if (editor.m_closing || !engine || !engine->VFS || !editor.m_play_capture.RuntimeHealthy())
                    {
                        return false;
                    }
                    static_cast<Core::VFS::VFSContext*>(engine->VFS)->Tick();
                    uint64_t current = 0;
                    return editor.m_play_capture.ExternalWatchHasCoverage() && editor.m_play_capture.ExternalChangesRevision(&current) && current == expected;
                };
                (void) m_play_capture.MaintainBehavior(&poll);
            }
#endif
            if (m_play_capture.Status() == EditorPlayCaptureHost::State::Playing && !m_play_capture.RuntimeHealthy() && !m_play_service_failure_reported)
            {
                m_play_service_failure_reported = true;
                (void) m_play_capture.PauseRuntime();
                SetPlayError(diagnostics, "A runtime service became unavailable. Simulation stopped; use Stop to return to Edit.");
            }
            if ((lost_changes || (m_play_capture.RuntimeActive() && m_play_capture.ExternalChangesLost())) && !m_play_watch_overflow_reported)
            {
                m_play_watch_overflow_reported    = true;
                m_play_external_conflict_reported = true;
                SetPlayError(diagnostics, PLAY_WATCH_LOSS_MESSAGE);
            }
            else if ((pending_changes || (m_play_capture.RuntimeActive() && m_play_capture.ExternalChangesPending())) && !m_play_external_conflict_reported)
            {
                m_play_external_conflict_reported = true;
                SetPlayError(diagnostics, "Project changes remain pending for Edit mode until Stop.");
            }
            if (m_play_requested)
            {
                ZEngine::Applications::RenderFrameState current  = {};
                EditorPlayAdmissionReport               report   = {};
                const bool                              captured = CapturePlayReturnFrame(&current);
                const auto                              progress = captured ? m_play_capture.PrepareEntry(current, &report, &diagnostics) : EditorPlayCaptureHost::EntryResult::Waiting;
                if (progress == EditorPlayCaptureHost::EntryResult::Ready)
                {
                    if (m_play_capture.Enter(current, &report, &diagnostics))
                    {
                        m_play_requested = false;
                    }
                    else if (report.Result != EditorPlayAdmissionReport::Outcome::Busy)
                    {
                        m_play_requested = false;
                        SetPlayError(diagnostics, "Play activation was invalidated; retry Play.");
                        (void) CancelPlayCapture();
                    }
                }
                else if (progress == EditorPlayCaptureHost::EntryResult::Rejected)
                {
                    m_play_requested = false;
                    SetPlayError(diagnostics, "Play requires unavailable services or transition capabilities.");
                    (void) CancelPlayCapture();
                }
            }
            else if (diagnostics.HasErrors())
            {
                SetPlayError(diagnostics, "The Play transition failed.");
            }
        }
        if (m_close_after_play && !Session.AuthoringSuspended() && !m_closing)
        {
            m_close_after_play = false;
            if (OnCloseRequested())
            {
                ZEngine::Engine::RequestClose();
            }
        }
        if (m_source_capture && !m_source_capture_import.is_nil() && !m_source_capture_scene_queued)
        {
            auto* assets = ZEngine::Managers::AssetManager::Instance();
            bool  ready  = false;
            bool  failed = false;
            if (assets && assets->Registry)
            {
                std::lock_guard lock(assets->IngestMutex);
                const auto*     record = assets->Registry->FindByUUID(m_source_capture_import);
                ready                  = record && record->State == ZEngine::Core::VFS::AssetState::Loaded;
                failed                 = record && record->State == ZEngine::Core::VFS::AssetState::Failed;
            }
            if (failed)
            {
                ZENGINE_CORE_ERROR("[Editor] Source capture fixture import failed")
                ZEngine::Engine::RequestClose();
            }
            if (ready)
            {
                m_source_capture_scene_queued = RequestSceneOpen(m_source_capture_scene, Session.SceneEpoch());
                if (!m_source_capture_scene_queued)
                {
                    ZENGINE_CORE_ERROR("[Editor] Cannot queue source capture fixture scene")
                    ZEngine::Engine::RequestClose();
                }
            }
        }
        if ((m_cooked_supersede_cpu_armed && m_cooked_startup && m_cooked_startup->CpuProbeReached()) || m_cooked_supersede_gpu_reached)
        {
            const bool                    gpu        = m_cooked_supersede_gpu_reached;
            auto*                         engine     = ZEngine::Engine::GetContext();
            const auto                    old        = m_cooked_reload_request;
            ZEngine::ECS::SceneRequestId  latest     = {};
            ZEngine::ECS::SceneLoadResult superseded = {};
            if (!engine || !SceneOpenPending() || (!gpu && SceneOpenWorkPending()) || RequestCookedScene(m_cooked_startup_scene, Session.SceneEpoch(), &latest) != EditorCookedStartup::RestartResult::Started || !engine->SceneLoads.Poll(old, &superseded) || superseded.Outcome != ZEngine::ECS::SceneLoadOutcome::Superseded || !superseded.CleanupPending || !engine->SceneLoads.Acknowledge(old))
            {
                m_cooked_startup_failed = true;
                ZENGINE_CORE_ERROR("[Editor] Cooked CPU worker supersession failed")
            }
            else
            {
                m_cooked_reload_request        = latest;
                m_cooked_current_scene         = m_cooked_startup_scene;
                m_cooked_supersede_cpu_armed   = false;
                m_cooked_supersede_gpu_reached = false;
                m_cooked_supersede_gpu         = false;
                if (gpu)
                {
                    ZENGINE_CORE_INFO("[Editor] Superseded cooked GPU upload with cleanup pending")
                }
                else
                {
                    ZENGINE_CORE_INFO("[Editor] Superseded cooked CPU worker with cleanup pending")
                }
            }
        }
        if (m_cooked_startup_initialized)
        {
            m_cooked_startup->Tick(*this);
        }
        if (m_cooked_staging_limit_active && (m_cooked_startup->Failed() || m_cooked_startup_failed))
        {
            auto*      engine                 = ZEngine::Engine::GetContext();
            const auto stats                  = engine->Device->GpuMem.GetAllocationStatistics();
            const auto domain                 = static_cast<uint32_t>(ZEngine::Core::Memory::GpuMemoryDomain::HostStaging);
            m_cooked_staging_refusal_observed = m_cooked_staging_gpu_started && m_cooked_staging_request_failed && stats.DomainBudgetRefusals[domain] > m_cooked_staging_refusal_baseline;
            const bool restored               = engine->Device->GpuMem.SetAllocationLimits(m_cooked_saved_gpu_limits);
            ZENGINE_VALIDATE_ASSERT(restored, "Cooked test staging limit could not be restored")
            m_cooked_staging_limit_active = false;
            if (m_cooked_staging_refusal_observed)
            {
                ZENGINE_CORE_INFO("[Editor] Cooked replacement staging allocation was refused")
            }
        }
        if (m_cooked_startup_exit_after_frame && !m_source_capture && (!m_cooked_startup_initialized || m_cooked_startup->Failed() || m_cooked_startup_failed))
        {
            auto*                                                         engine    = ZEngine::Engine::GetContext();
            ZEngine::Rendering::Scenes::SceneSubmissionProgress::Snapshot submitted = {};
            if (!engine || engine->Scene != m_cooked_initial_world || CurrentScene != m_cooked_initial_render || engine->ScenePublication.Generation() != m_cooked_initial_generation)
            {
                ZENGINE_CORE_ERROR("[Editor] Cooked startup failure changed the outgoing scene")
                ZEngine::Engine::RequestClose();
            }
            else if (RenderPipeline && RenderPipeline->SceneSubmissions().TryRead(&submitted))
            {
                if (!m_cooked_failure_observed)
                {
                    m_cooked_failure_observed = true;
                    m_cooked_failure_baseline = submitted.Generation == m_cooked_initial_generation ? submitted.Count : 0;
                }
                else if (submitted.Generation == m_cooked_initial_generation && submitted.Count > m_cooked_failure_baseline)
                {
                    if (m_cooked_reload_request)
                    {
                        ZEngine::ECS::SceneLoadResult result = {};
                        if (!engine->SceneLoads.Poll(m_cooked_reload_request, &result) || result.Outcome == ZEngine::ECS::SceneLoadOutcome::Pending || result.CleanupPending)
                        {
                            return;
                        }
                        if (!engine->SceneLoads.Acknowledge(m_cooked_reload_request))
                        {
                            return;
                        }
                        m_cooked_reload_request = {};
                    }
                    m_cooked_failure_preserved = true;
                    ZENGINE_CORE_INFO("[Editor] Outgoing scene submitted after cooked startup failure")
                    if (m_cooked_retry_after_failure && m_cooked_startup_initialized && (m_cooked_startup->Failed() || m_cooked_startup_failed))
                    {
                        const auto retry = RequestCookedScene(m_cooked_startup_scene, Session.SceneEpoch(), &m_cooked_reload_request);
                        if (retry == EditorCookedStartup::RestartResult::Busy)
                        {
                            return;
                        }
                        if (retry == EditorCookedStartup::RestartResult::Started)
                        {
                            m_cooked_retry_after_failure = false;
                            m_cooked_startup_failed      = false;
                            m_cooked_current_scene       = m_cooked_startup_scene;
                            m_cooked_reload_generation   = engine->ScenePublication.Generation() + 1;
                            ZENGINE_CORE_INFO("[Editor] Retrying cooked scene after preserved failure")
                            return;
                        }
                    }
                    ZEngine::Engine::RequestClose();
                }
            }
        }
        if (m_cooked_startup_exit_after_frame && !m_cooked_startup_frame_recorded && m_loaded_scene)
        {
            ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationResult result          = {};
            ZEngine::Rendering::Scenes::SceneSubmissionProgress::Snapshot             submitted       = {};
            auto*                                                                     engine          = ZEngine::Engine::GetContext();
            // Observe multiple accepted frames: the prepared first frame and
            // subsequent retained-resource frames use different render paths.
            const bool                                                                awaiting_reload = !m_source_capture && m_cooked_reload_generation && (!engine || engine->ScenePublication.Generation() != m_cooked_reload_generation || SceneOpenPending() || m_cooked_startup->Pending());
            const bool                                                                prepared        = !awaiting_reload && (m_source_capture ? !SceneOpenPending() : m_loaded_scene->PollRenderResources(&result) && result.Cooked && result.FrameRecorded);
            if (engine && RenderPipeline && prepared && RenderPipeline->SceneSubmissions().TryRead(&submitted) && submitted.Generation == engine->ScenePublication.Generation() && submitted.Count >= 8)
            {
                if (m_cooked_reload_request)
                {
                    ZEngine::ECS::SceneLoadResult outcome = {};
                    if (!engine->SceneLoads.Poll(m_cooked_reload_request, &outcome) || outcome.Outcome != ZEngine::ECS::SceneLoadOutcome::Committed || outcome.CommittedGeneration != submitted.Generation || outcome.CleanupPending)
                    {
                        return;
                    }
                    if (!engine->SceneLoads.Acknowledge(m_cooked_reload_request))
                    {
                        return;
                    }
                    m_cooked_reload_request = {};
                }
                const auto* settings = m_loaded_scene->Document().Settings();
                if (!m_source_capture && (!settings || settings->UUID != m_cooked_current_scene))
                {
                    ZENGINE_CORE_ERROR("[Editor] Cooked scene replacement published the wrong scene identity")
                    ZEngine::Engine::RequestClose();
                    return;
                }
                if (!m_source_capture && m_cooked_memory_sample_generation != submitted.Generation)
                {
                    EditorCookedStartup::MemorySnapshot memory = {};
                    if (m_cooked_startup->SampleMemory(&memory))
                    {
                        const auto admitted = m_cooked_startup->AdmissionTimestampNs();
                        if (!admitted || submitted.Generation != m_cooked_startup->ExpectedGeneration() || submitted.FirstTimestampNs < admitted)
                        {
                            ZENGINE_CORE_ERROR("[Editor] Invalid cooked admission-to-submission timing")
                            ZEngine::Engine::RequestClose();
                            return;
                        }
                        ZENGINE_CORE_INFO("[CookedTiming] generation={} admission_ns={} first_submission_ns={} elapsed_ns={}", submitted.Generation, admitted, submitted.FirstTimestampNs, submitted.FirstTimestampNs - admitted)
                        const auto gpu        = engine->Device->GpuMem.GetAllocationStatistics();
                        const auto retirement = engine->Device->PendingFree.GetStatistics();
                        ZENGINE_CORE_INFO("[CookedLifecycle] generation={} cpu_live={} cpu_peak={} staging_live={} staging_peak={} metadata_live={} metadata_blocks={} gpu_live={} gpu_peak={} retirement_queued={} retirement_draining={}", submitted.Generation, memory.CpuLive, memory.CpuPeak, memory.StagingLive, memory.StagingPeak, memory.MetadataLive, memory.MetadataBlocks, gpu.AllocationBytes, gpu.PeakAllocationBytes, retirement.Queued, retirement.Draining)
                        m_cooked_memory_sample_generation = submitted.Generation;
                    }
                }
                const uint32_t prepared_draws = m_source_capture ? m_loaded_scene->DrawCount() : result.InitialDrawCount;
                const bool     draws_match    = !m_cooked_expected_draws || (prepared_draws == m_cooked_expected_draws && submitted.DrawCount == m_cooked_expected_draws);
                if (!draws_match)
                {
                    ZENGINE_CORE_ERROR("[Editor] Scene submitted {} draws (prepared {}, expected {})", submitted.DrawCount, prepared_draws, m_cooked_expected_draws)
                    ZEngine::Engine::RequestClose();
                }
                else if (!m_source_capture && m_cooked_reloads_remaining)
                {
                    if (m_cooked_fail_reload_staging && !m_cooked_staging_limit_active)
                    {
                        auto&      allocator        = engine->Device->GpuMem;
                        const auto stats            = allocator.GetAllocationStatistics();
                        const auto domain           = static_cast<uint32_t>(ZEngine::Core::Memory::GpuMemoryDomain::HostStaging);
                        auto       limited          = allocator.GetAllocationLimits();
                        m_cooked_saved_gpu_limits   = limited;
                        limited.DomainBytes[domain] = stats.DomainAdmittedBytes[domain];
                        if (!allocator.SetAllocationLimits(limited))
                        {
                            return;
                        }
                        m_cooked_staging_refusal_baseline = stats.DomainBudgetRefusals[domain];
                        m_cooked_staging_limit_active     = true;
                    }
                    const auto next      = m_cooked_current_scene == m_cooked_startup_scene ? m_cooked_alternate_scene : m_cooked_startup_scene;
                    const auto restarted = RequestCookedScene(next, Session.SceneEpoch(), &m_cooked_reload_request);
                    if (restarted == EditorCookedStartup::RestartResult::Started)
                    {
                        if (m_cooked_reject_reload_submit)
                        {
                            engine->RenderResourceManager->ArmCookedBatchRejectionProbe();
                            m_cooked_reject_reload_submit = false;
                        }
                        auto target = next;
                        if (m_cooked_supersede_reload)
                        {
                            const auto                    old        = m_cooked_reload_request;
                            ZEngine::ECS::SceneRequestId  latest     = {};
                            const auto                    newer      = RequestCookedScene(m_cooked_startup_scene, Session.SceneEpoch(), &latest);
                            ZEngine::ECS::SceneLoadResult superseded = {};
                            if (newer != EditorCookedStartup::RestartResult::Started || !SceneOpenPending() || SceneOpenWorkPending() || !engine->SceneLoads.Poll(old, &superseded) || superseded.Outcome != ZEngine::ECS::SceneLoadOutcome::Superseded || superseded.CleanupPending || !engine->SceneLoads.Acknowledge(old))
                            {
                                m_cooked_startup_failed = true;
                                ZENGINE_CORE_ERROR("[Editor] Cooked waiting request supersession failed")
                                return;
                            }
                            m_cooked_reload_request   = latest;
                            target                    = m_cooked_startup_scene;
                            m_cooked_supersede_reload = false;
                            ZENGINE_CORE_INFO("[Editor] Superseded cooked waiting request with a newer scene")
                        }
                        if (m_cooked_cancel_cpu)
                        {
                            m_cooked_startup->ArmCpuCancellationProbe();
                        }
                        if (m_cooked_supersede_cpu)
                        {
                            m_cooked_startup->ArmCpuSupersessionProbe();
                            m_cooked_supersede_cpu_armed = true;
                            m_cooked_supersede_cpu       = false;
                        }
                        m_cooked_initial_world      = engine->Scene;
                        m_cooked_initial_render     = CurrentScene;
                        m_cooked_initial_generation = engine->ScenePublication.Generation();
                        m_cooked_reload_generation  = m_cooked_initial_generation + 1;
                        m_cooked_current_scene      = target;
                        m_cooked_cancel_armed       = m_cooked_cancel_after_mesh || m_cooked_supersede_gpu;
                        --m_cooked_reloads_remaining;
                    }
                    else if (restarted == EditorCookedStartup::RestartResult::Failed)
                    {
                        m_cooked_startup_failed = true;
                        ZENGINE_CORE_ERROR("[Editor] Cooked scene reload admission failed")
                    }
                    else if (restarted == EditorCookedStartup::RestartResult::Busy && m_cooked_staging_limit_active)
                    {
                        const bool restored = engine->Device->GpuMem.SetAllocationLimits(m_cooked_saved_gpu_limits);
                        ZENGINE_VALIDATE_ASSERT(restored, "Cooked test staging limit could not be restored")
                        m_cooked_staging_limit_active = false;
                    }
                }
                else if (m_cooked_capture_path.empty())
                {
                    m_cooked_startup_frame_recorded = true;
                    ZENGINE_CORE_INFO("[Editor] Cooked scene submitted {} frames with {} draws", submitted.Count, submitted.DrawCount)
                    ZEngine::Engine::RequestClose();
                }
                else
                {
                    const auto state = m_cooked_capture_state.load(std::memory_order_acquire);
                    if (state == 0)
                    {
                        ZENGINE_CORE_INFO("[SceneCapture] generation={} prepared_draws={} submitted_draws={}", submitted.Generation, prepared_draws, submitted.DrawCount)
                        ZEngine::Applications::RenderFrameState frame = {};
                        if (!CaptureRenderView(frame) || !frame.RenderTargetW || !frame.RenderTargetH || uint64_t(frame.RenderTargetW) * frame.RenderTargetH > 32ULL * 1024 * 1024)
                        {
                            m_cooked_capture_state.store(4, std::memory_order_release);
                        }
                        else
                        {
                            m_cooked_capture_width      = frame.RenderTargetW;
                            m_cooked_capture_height     = frame.RenderTargetH;
                            m_cooked_capture_generation = submitted.Generation;
                            m_cooked_capture_bytes      = size_t(frame.RenderTargetW) * frame.RenderTargetH * 4;
                            m_cooked_capture_pixels.reset(new (std::nothrow) uint8_t[m_cooked_capture_bytes]);
                            m_cooked_capture_state.store(m_cooked_capture_pixels ? 1 : 4, std::memory_order_release);
                        }
                    }
                    else if (state == 3)
                    {
                        const size_t count  = size_t(m_cooked_capture_width) * m_cooked_capture_height;
                        auto*        pixels = m_cooked_capture_pixels.get();
                        for (size_t i = 0; i < count; ++i)
                        {
                            pixels[3 * i]     = pixels[4 * i];
                            pixels[3 * i + 1] = pixels[4 * i + 1];
                            pixels[3 * i + 2] = pixels[4 * i + 2];
                        }
                        std::ofstream image(m_cooked_capture_path, std::ios::binary | std::ios::trunc);
                        image << "P6\n" << m_cooked_capture_width << ' ' << m_cooked_capture_height << "\n255\n";
                        image.write(reinterpret_cast<const char*>(pixels), static_cast<std::streamsize>(count * 3));
                        image.close();
                        m_cooked_startup_frame_recorded = !image.fail();
                        if (!m_cooked_startup_frame_recorded)
                        {
                            ZENGINE_CORE_ERROR("[Editor] Could not write cooked scene capture")
                        }
                        ZEngine::Engine::RequestClose();
                    }
                    else if (state == 4)
                    {
                        ZENGINE_CORE_ERROR("[Editor] Cooked scene capture failed")
                        ZEngine::Engine::RequestClose();
                    }
                }
            }
        }
        auto*                    ctx               = RenderPipeline ? RenderPipeline->ZUICtx : nullptr;
        auto*                    eng               = ZEngine::Engine::GetContext();
        auto*                    main_native       = CurrentWindow ? CurrentWindow->GetNativeWindow() : nullptr;
        const bool               main_focused      = (!main_native || glfwGetWindowAttrib(main_native, GLFW_FOCUSED) == GLFW_TRUE) && !m_focus_lost_pending;
        auto*                    viewport_context  = ViewportContext();
        ZEngine::UI::ZUIContext* auxiliary_context = nullptr;
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (!floating_host || !floating_host->Shown || floating_host->Closing || SceneChangePromptState().Visible())
            {
                continue;
            }
            auto* native = floating_host->Host.Window()->GetNativeWindow();
            if (native && glfwGetWindowAttrib(native, GLFW_FOCUSED) == GLFW_TRUE)
            {
                auxiliary_context = &floating_host->Context;
                break;
            }
        }
        PollSceneSaveDialog();
        PollSceneOpenDialog();
        if (AssetImporter)
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Main.ImportPanelPoll");
            AssetImporter->Poll(eng);
        }
        const bool editor_focused = main_focused || auxiliary_context;
        UpdateSessionInput(auxiliary_context ? auxiliary_context : ctx, editor_focused, eng);

        if (m_script_refresh_pending && editor_focused && Session.Editable() && m_play_capture.Status() == EditorPlayCaptureHost::State::Idle)
        {
            m_script_refresh_pending = false;
            RefreshLuaAuthoringCatalog();
        }

        if (ZUIUILayer)
        {
            ZUIUILayer->Update(dt);
        }

        const bool prompt_visible   = SceneChangePromptState().Visible();
        const bool viewport_focused = m_viewport_window ? !prompt_visible && viewport_context == auxiliary_context : main_focused;
        UpdateGizmoInput(viewport_context, viewport_focused);

        if (CameraController)
        {
            const auto capture = ZEngine::UI::ZUIGetInputCapture(viewport_context);
            const bool runtime = m_play_capture.RuntimeActive();
            CameraController->SetInputCapture(capture.Pointer || runtime || !viewport_focused, capture.Keyboard || runtime || !viewport_focused);
        }
        for (auto* floating_host : m_floating_dock_hosts)
        {
            if (!floating_host || !floating_host->Active)
            {
                continue;
            }
            floating_host->Host.SetInputBlocked(prompt_visible);
            if (floating_host->Shown && !floating_host->Closing && floating_host->Host.GetRenderState() == Layers::ZUIWindowHost::RenderState::Ready)
            {
                floating_host->Host.UpdateRenderExtent();
                (void) floating_host->Host.ProduceOverlay(dt);
            }
        }
    }

    void Editor::OnSimulationInput(ZEngine::EngineContext& engine)
    {
        if (!engine.InputManager)
        {
            m_play_capture.RouteRuntimeInput(ZEngine::Input::InputFrame{}, false);
            return;
        }
        const auto* ctx     = ViewportContext();
        const auto  capture = ZEngine::UI::ZUIGetInputCapture(ctx);
        uint32_t    x = 0, y = 0;
        const bool  viewport = ctx && ctx->ViewportInputKey && ctx->HotKey == ctx->ViewportInputKey && GizmoViewport.ToRenderPixel(ctx->MousePos, 1, 1, x, y) && !capture.Pointer && !capture.Keyboard && !ctx->TextInputActive && !ctx->DragSourceKey;
        m_play_capture.RouteRuntimeInput(engine.InputManager->GetCurrentFrame(), viewport && engine.InputManager->IsWindowFocused() && !m_focus_lost_pending);
        if (Session.AuthoringSuspended())
        {
            // Play has consumed the focus-loss edge by revoking runtime input.
            // No authoring mutation phase can consume it until the world stops.
            m_focus_lost_pending = false;
        }
    }

    void Editor::UpdateSessionInput(ZEngine::UI::ZUIContext* ctx, bool focused, ZEngine::EngineContext* engine)
    {
        if (!engine)
        {
            engine = ZEngine::Engine::GetContext();
        }
        focused = focused && !m_focus_lost_pending;
        ProcessSceneChangeInput(ctx, focused);
        // Engine::MainThreadRun has joined runtime waves before App->Update. This
        // phase is never gated by BeginOverlayWrite, so lifetime/cancel and queued
        // editor commands continue even while presentation retains an old overlay.
        uint64_t    terminating_control = Session.ControlKey();
        const auto* owner               = static_cast<const EditorScene*>(CurrentScene);
        if (Session.BeginMutationPhase(!owner || !owner->SourceReadOnly))
        {
            const auto current_camera = CameraController && CameraController->GetCamera() ? CameraController->GetCamera()->CaptureFrameData() : ZEngine::Rendering::Cameras::CameraFrameData{};
            UpdateCameraRevision(current_camera);
            if (!focused)
            {
                CancelObjectPick();
                CancelHoverPick();
                Session.ClearHovered();
            }
            ResolveObjectPick();
            ResolveHoverPick();
            QueueViewportObjectPick(ctx, focused);
            QueueViewportHoverPick(ctx, focused);
            // Consume only after entering the phase; a failed/nested entry must
            // not lose the pending cancellation before a later successful update.
            m_focus_lost_pending       = false;
            const bool escape          = ctx && ctx->EscapePressed && (!ctx->TextInputActive || Session.Active());
            const bool discarded_edits = (escape || !focused) && Session.DiscardEditRequests();
            if (!focused || escape)
            {
                const bool had_interaction = Session.Active() || discarded_edits || m_scene_settings.Sky || m_scene_settings.Grid;
                DiscardSceneSettings();
                Session.Cancel();
                const bool cleared_pivot = focused && escape && !had_interaction && ctx && !ctx->TextInputActive && !ctx->ActiveModalKey && !ctx->ModalBox && !ctx->PopupStackSize && !ctx->PendingPopupKey && !ctx->DragSourceKey && Session.ClearCustomPivot();
                if (ctx && (had_interaction || cleared_pivot))
                {
                    // A retained UI payload must not rearm a cancelled source while
                    // its original pointer is still held or its press edge persists.
                    ctx->ActiveKey       = 0;
                    ctx->MousePressed[0] = false;
                    ctx->EscapePressed   = false;
                }
            }
            // Open may cancel only its captured physical owner, before any
            // queued edit or same-poll release can commit/replace that drag.
            ProcessSceneFileInput(ctx, focused && engine && engine->Scene == Session.Scene() && !engine->CloseRequested.value.load(std::memory_order_acquire), true);
            if (focused)
            {
                ProcessHistoryShortcuts(ctx);
                const bool pending_control = ctx && Session.HasPendingControl(ctx->ActiveKey);
                const auto previous_mode   = Session.GizmoSettings().Mode;
                const auto previous_space  = Session.GizmoSettings().Space;
                const bool processed       = Session.ProcessRequests();
                if (!processed)
                {
                    ZENGINE_CORE_WARN("[Editor] {}", Session.LastError())
                }
                if (pending_control && !Session.Active() && (!processed || previous_mode != Session.GizmoSettings().Mode || previous_space != Session.GizmoSettings().Space))
                {
                    // Retire a rejected or mode-cancelled press, including a
                    // delayed source that had not started its transaction yet.
                    ctx->ActiveKey       = 0;
                    ctx->MousePressed[0] = false;
                }
                if (Session.ControlKey())
                {
                    terminating_control         = Session.ControlKey();
                    const uint64_t serial       = Session.ControlPointerSerial();
                    const bool     released     = ctx && ctx->MouseReleaseSerial[0] == serial && (serial != 0 || ctx->MouseReleased[0]);
                    const bool     held         = ctx && ctx->MouseDown[0] && !released;
                    const bool     capture_lost = !ctx || (!released && (ctx->MousePressSerial[0] != serial || (held && ctx->ActiveKey != terminating_control)));
                    const float    pointer_x    = ctx ? (released ? ctx->MouseReleasePos[0][0] : ctx->MousePos[0]) : 0.f;
                    (void) Session.UpdateControlDrag(pointer_x, held, focused, false, capture_lost);
                }
            }
            else
            {
                // Do not replay a delayed click or shortcut when focus returns.
                Session.DiscardRequests();
                if (ZUIUILayer)
                {
                    ZUIUILayer->ResetInput();
                }
                else
                {
                    ZEngine::UI::ZUIFeedFocusLost(ctx);
                }
            }
            ProcessSceneFileInput(ctx, focused && engine && engine->Scene == Session.Scene() && !engine->CloseRequested.value.load(std::memory_order_acquire));
            if (engine && !engine->CloseRequested.value.load(std::memory_order_acquire))
            {
                if (m_scene_settings.Sky || m_scene_settings.Grid)
                {
                    ZEngine::ECS::SceneDiagnostics settings_diagnostics = {};
                    if (!ProcessSceneSettings(*engine, &settings_diagnostics))
                    {
                        for (uint32_t i = 0; i < settings_diagnostics.Count; ++i)
                        {
                            ZENGINE_CORE_WARN("[Editor] {}", settings_diagnostics.Entries[i].Message)
                        }
                    }
                }
                // Native save panels/minimized windows can temporarily lose
                // focus. Already queued save/close decisions must still finish.
                (void) ProcessCloseRequest(*engine);
                if (!engine->CloseRequested.value.load(std::memory_order_acquire))
                {
                    if (focused)
                    {
                        (void) ProcessNewScene(*engine);
                    }
                    // File input is focus-gated above, but an already admitted
                    // load owns worker/storage leases until its terminal cleanup.
                    // Continue its consent checks, publication and cancellation
                    // while unfocused; focus loss must not suspend that lifetime.
                    (void) ProcessSceneOpen(*engine);
                    if (focused)
                    {
                        if (MeshDrop.Pending())
                        {
                            ZEngine::ECS::SceneDiagnostics diagnostics = {};
                            if (!MeshDrop.Process(*engine, static_cast<EditorScene*>(CurrentScene), Session, &diagnostics))
                            {
                                for (uint32_t i = 0; i < diagnostics.Count; ++i)
                                {
                                    ZENGINE_CORE_WARN("[Editor] {}", diagnostics.Entries[i].Message)
                                }
                            }
                        }
                    }
                    (void) ProcessSceneSave(*engine);
                }
            }
            if (EnableGizmoDebug)
            {
                GizmoViewport.Unbind();
            }
            const auto input_camera = CameraController && CameraController->GetCamera() ? CameraController->GetCamera()->CaptureFrameData() : ZEngine::Rendering::Cameras::CameraFrameData{};
            // Start and finish owned interactions before camera input on every
            // update, even when overlay backpressure prevents a UI rebuild.
            GizmoViewport.UpdateTransformInput(Session, input_camera, ctx, focused, true);
            Session.EndMutationPhase();
        }

        if (ctx && terminating_control && Session.ControlKey() != terminating_control && ctx->ActiveKey == terminating_control)
        {
            ctx->ActiveKey       = 0;
            ctx->MousePressed[0] = false;
        }

        if (ctx)
        {
            ctx->InteractionCapture = {Session.Active(), Session.Active()};
        }
    }

    Editor::SceneFileDrag Editor::SceneFileDragOwner(const ZEngine::UI::ZUIContext* ctx) const
    {
        if (!ctx || !Session.OnOwnerThread() || !Session.Active() || !ctx->ActiveKey || !ctx->MousePressSerial[0])
        {
            return SceneFileDrag::None;
        }
        if (Session.ControlKey() == ctx->ActiveKey && Session.ControlPointerSerial() == ctx->MousePressSerial[0])
        {
            return SceneFileDrag::Control;
        }
        return GizmoViewport.OwnsPointerCapture(Session, ctx) ? SceneFileDrag::Viewport : SceneFileDrag::None;
    }

    bool Editor::CanUseSceneFileShortcut(const ZEngine::UI::ZUIContext* ctx, SceneFileDrag drag) const
    {
        if (!ctx || ctx->TextInputActive || ctx->DragSourceKey || ctx->ActiveModalKey || ctx->ModalBox || ctx->PopupStackSize || ctx->PendingPopupKey || ctx->MouseDown[1] || ctx->MouseDown[2])
        {
            return false;
        }
        if (drag != SceneFileDrag::None)
        {
            if (SceneFileDragOwner(ctx) != drag || (!ctx->MouseDown[0] && ctx->MouseReleaseSerial[0] != ctx->MousePressSerial[0]))
            {
                return false;
            }
        }
        else if (ctx->ActiveKey || ctx->InteractionCapture.Keyboard || ctx->MouseDown[0] || Session.Active())
        {
            return false;
        }
        const auto* owner = static_cast<const EditorScene*>(CurrentScene);
        return Session.OnOwnerThread() && Session.Ready() && !Session.AuthoringSuspended() && owner && owner->Session == &Session && !m_closing && !m_focus_lost_pending && !m_new_scene_pending && !m_editor_close_pending && !m_scene_save.Pending && !m_scene_save_picker.valid() && !m_scene_open_picker.valid() && !SceneOpenPending() && !SceneChangePromptState().Visible();
    }

    void Editor::QueueSceneFileShortcut(const ZEngine::UI::ZUIContext* ctx, int keycode)
    {
        if (!ctx || !ctx->CtrlDown || ctx->AltDown || m_scene_file_input.Command != SceneFileCommand::None)
        {
            return;
        }
        SceneFileCommand command = SceneFileCommand::None;
        if (keycode == GLFW_KEY_S)
        {
            command = ctx->ShiftDown ? SceneFileCommand::SaveAs : SceneFileCommand::Save;
        }
        else if (!ctx->ShiftDown && keycode == GLFW_KEY_N)
        {
            command = SceneFileCommand::New;
        }
        else if (!ctx->ShiftDown && keycode == GLFW_KEY_O)
        {
            command = SceneFileCommand::Open;
        }
        const auto drag = command == SceneFileCommand::Open && ctx->MouseDown[0] ? SceneFileDragOwner(ctx) : SceneFileDrag::None;
        if (command == SceneFileCommand::None || !CanUseSceneFileShortcut(ctx, drag))
        {
            return;
        }
        if ((command == SceneFileCommand::New || command == SceneFileCommand::Open) && m_play_capture.BlocksSceneReplacement())
        {
            return;
        }
        const auto* owner = static_cast<const EditorScene*>(CurrentScene);
        if ((command == SceneFileCommand::Save || command == SceneFileCommand::SaveAs) && (!Session.Editable() || owner->SourceReadOnly))
        {
            return;
        }
        if (!m_scene_file_input_owner.Capture(*this))
        {
            return;
        }
        m_scene_file_input = {.Epoch = Session.SceneEpoch(), .PointerKey = drag != SceneFileDrag::None ? ctx->ActiveKey : 0, .PointerSerial = drag != SceneFileDrag::None ? ctx->MousePressSerial[0] : 0, .Command = command, .Drag = drag};
    }

    void Editor::ProcessSceneFileInput(ZEngine::UI::ZUIContext* ctx, bool focused, bool before_requests)
    {
        // Drag interruption runs before authored requests/releases. Ordinary
        // file input still runs after edits, so Save cannot serialize a preview.
        // Both paths retire rejected edges; neither replays against a new owner.
        if ((m_scene_file_input.Drag != SceneFileDrag::None) != before_requests)
        {
            return;
        }
        const auto input = std::exchange(m_scene_file_input, {});
        if (input.Command == SceneFileCommand::None)
        {
            return; // Idle updates never scan/copy/clear the retained path buffer.
        }
        const bool matches = m_scene_file_input_owner.Matches(*this);
        m_scene_file_input_owner.Reset();
        if (!matches || !focused || input.Epoch != Session.SceneEpoch() || Session.PendingRequestCount() || !CanUseSceneFileShortcut(ctx, input.Drag))
        {
            return;
        }
        if (input.Drag != SceneFileDrag::None)
        {
            if (input.Command != SceneFileCommand::Open || ctx->ActiveKey != input.PointerKey || ctx->MousePressSerial[0] != input.PointerSerial)
            {
                return;
            }
            Session.Cancel();
            if (Session.Active())
            {
                return;
            }
            ctx->ActiveKey          = 0;
            ctx->MousePressed[0]    = false;
            ctx->InteractionCapture = {};
        }
        switch (input.Command)
        {
            case SceneFileCommand::New:
                (void) RequestNewScene();
                break;
            case SceneFileCommand::Open:
                OpenSceneDialog();
                break;
            case SceneFileCommand::Save:
                SaveScene();
                break;
            case SceneFileCommand::SaveAs:
                SaveSceneAs();
                break;
            case SceneFileCommand::None:
                break;
        }
    }

    void Editor::ProcessHistoryShortcuts(ZEngine::UI::ZUIContext* ctx)
    {
        ProcessHistoryShortcut(ctx, false);
        ProcessHistoryShortcut(ctx, true);
    }

    void Editor::ProcessHistoryShortcut(ZEngine::UI::ZUIContext* ctx, bool redo)
    {
        if (!ctx || ctx->TextInputActive || ctx->ActiveModalKey != 0 || ctx->ModalBox || ctx->PopupStackSize != 0 || ctx->PendingPopupKey)
        {
            return;
        }
        // Retire even rejected global edges immediately; they must not rearm
        // after an interaction, a full queue or a read-only scene becomes editable.
        if (!std::exchange(redo ? ctx->CtrlYPressed : ctx->CtrlZPressed, false))
        {
            return;
        }
        const auto* owner = static_cast<const EditorScene*>(CurrentScene);
        if (m_closing || m_focus_lost_pending || !Session.Editable() || (owner && owner->SourceReadOnly) || Session.Active() || ctx->InteractionCapture.Keyboard)
        {
            return;
        }
        // Earlier queued edits/shortcuts can change availability before this
        // command applies. Only skip a known empty history with no earlier work.
        if (!(redo ? Session.CanRedo() : Session.CanUndo()) && !Session.PendingRequestCount())
        {
            return;
        }
        if (!Session.Request(redo ? EditorCommand::Redo : EditorCommand::Undo))
        {
            ZENGINE_CORE_WARN("[Editor] {}", Session.LastError())
        }
    }

    bool Editor::ProcessGizmoShortcut(const ZEngine::UI::ZUIContext* ctx, ZEngine::UI::ZUIKey key)
    {
        // Event-time gating: no overlay rebuild/edge flag is needed, so a held
        // camera-flight key cannot replay a mode change when presentation resumes.
        if (m_focus_lost_pending || !ctx || !ctx->ViewportInputKey || ctx->TextInputActive || ctx->ActiveModalKey || ctx->ModalBox || ctx->PopupStackSize || ctx->PendingPopupKey || ctx->MouseDown[1] || ctx->CtrlDown || ctx->ShiftDown || ctx->AltDown)
        {
            return false;
        }
        Gizmo::Operation operation = Gizmo::Operation::Select;
        switch (key)
        {
            case ZEngine::UI::ZUIKey::Q:
                operation = Gizmo::Operation::Select;
                break;
            case ZEngine::UI::ZUIKey::W:
                operation = Gizmo::Operation::Translate;
                break;
            case ZEngine::UI::ZUIKey::E:
                operation = Gizmo::Operation::Rotate;
                break;
            case ZEngine::UI::ZUIKey::R:
                operation = Gizmo::Operation::Scale;
                break;
            default:
                return false;
        }
        return Session.RequestGizmoChange({.Kind = Gizmo::ChangeKind::Operation, .Mode = operation});
    }

    void Editor::OnEvent(Core::CoreEvent& /*e*/)
    {
        // Window and UI events are handled in ProcessEvent. Camera state is sampled
        // from InputManager during the application update.
    }

    void Editor::OnPreRender() {}

    void Editor::OnPostRender() {}

    void Editor::OnRenderUI()
    {
        if (m_cooked_runtime_view)
        {
            auto* ctx = RenderPipeline ? RenderPipeline->ZUICtx : nullptr;
            if (!ctx || !RenderPipeline->SceneRenderer)
            {
                return;
            }
            if (State && ctx->ScreenW && ctx->ScreenH && (ctx->ScreenW != m_cooked_runtime_width || ctx->ScreenH != m_cooked_runtime_height) && State->RenderTargetResizeRequests.push({.Width = ctx->ScreenW, .Height = ctx->ScreenH}))
            {
                m_cooked_runtime_width  = ctx->ScreenW;
                m_cooked_runtime_height = ctx->ScreenH;
            }
            const auto texture          = RenderPipeline->SceneRenderer->GetFrameOutput();
            auto*      image            = ZEngine::UI::ZUIBeginColumn(ctx, "##cooked_runtime", ZEngine::UI::ZPx(static_cast<float>(ctx->ScreenW)), ZEngine::UI::ZPx(static_cast<float>(ctx->ScreenH)));
            image->Flags                = image->Flags | ZEngine::UI::ZUI_DrawBackground;
            image->TextureIndex         = texture.Valid() ? static_cast<uint32_t>(texture.Index) : 0xFFFFFFFFu;
            image->TextureGeneration    = texture.Generation;
            image->TextureIdentityKnown = texture.Valid();
            image->EdgeSoftness         = 0.f;
            ZUIBoxSetColor(image, 1.f, 1.f, 1.f, texture.Valid() ? 1.f : 0.f);
            ZEngine::UI::ZUIEndColumn(ctx);
            return;
        }
        if (ZUIUILayer)
        {
            ZUIUILayer->Render(nullptr, nullptr);
        }
        BuildSceneChangePrompt(RenderPipeline ? RenderPipeline->ZUICtx : nullptr);
    }

    void Editor::OnClosing()
    {
        // A queued save retains its own pin; the editor must release its copy
        // even when recursive scene retirement defers the rest of shutdown.
        (void) BindRendererSettingsProject(nullptr);
        // Legacy retirement callbacks cannot recursively tear down the newly
        // published owner. The normal host close runs after this transition.
        if (m_publishing_scene || m_processing_scene_open)
        {
            return;
        }
        DiscardRendererSettingsPreview();
        if (m_cooked_startup)
        {
            m_cooked_startup->Cancel();
        }
        if (m_cooked_staging_limit_active)
        {
            auto*      engine   = ZEngine::Engine::GetContext();
            const bool restored = engine && engine->Device && engine->Device->GpuMem.SetAllocationLimits(m_cooked_saved_gpu_limits);
            ZENGINE_VALIDATE_ASSERT(restored, "Cooked test staging limit could not be restored during shutdown")
            m_cooked_staging_limit_active = false;
        }
        (void) CancelPlayCapture();
        DiscardSceneSettings();
        if (ContentBrowser)
        {
            ContentBrowser->CloseListings();
        }
        if (AssetImporter)
        {
            AssetImporter->Close();
        }
        CancelSceneOpen();
        MeshDrop.Cancel();
        m_scene_save.Pending = false;
        m_scene_file_input   = {};
        m_scene_file_input_owner.Reset();
        m_scene_save_picker_owner.Reset();
        m_new_scene_owner.Reset();
        m_editor_close_owner.Reset();
        m_new_scene_pending    = false;
        m_editor_close_pending = false;
        m_scene_change.Reset();
        // Runtime shutdown needs the suspended session until the render and
        // worker owners have joined and the retained world is rebound.
        const bool runtime_active = m_play_capture.RuntimeActive();
        if (!runtime_active)
        {
            Session.Shutdown(); // ECS targets are still alive.
        }
        GizmoViewport.Unbind();
        if (CurrentScene && !runtime_active)
        {
            static_cast<EditorScene*>(CurrentScene)->Session = nullptr;
        }
        if (RenderPipeline && RenderPipeline->ZUICtx)
        {
            RenderPipeline->ZUICtx->InteractionCapture = {};
            SyncSceneChangeCapture(RenderPipeline->ZUICtx);
        }
    }

    void Editor::OnClosed()
    {
        if (m_cooked_startup)
        {
            m_cooked_startup->AfterDeviceShutdown();
            m_cooked_startup.reset();
        }
        m_cooked_capture_pixels.reset();
    }

    bool Editor::ApplyCookedRuntimeCamera(const ZEngine::ECS::Scene& scene, ZEngine::Applications::RenderFrameState& state) const
    {
        if (!m_cooked_runtime_view)
        {
            return true;
        }
        ZEngine::ECS::SceneDiagnostics diagnostics = {};
        if (ZEngine::ECS::CaptureSceneRuntimeCamera(scene, m_cooked_runtime_camera, state.RenderTargetW, state.RenderTargetH, &state.Camera, &diagnostics))
        {
            return true;
        }
        for (uint32_t i = 0; i < diagnostics.Count; ++i)
        {
            ZENGINE_CORE_ERROR("[Editor] {}", diagnostics.Entries[i].Message)
        }
        return false;
    }

    void Editor::PrepareScene(ZEngine::Applications::RenderFrameState& state)
    {
        GameApplication::PrepareScene(state);
        state.RendererSettings    = EffectiveRendererSettings();
        state.SceneViewMode       = m_cooked_runtime_view ? ZEngine::Rendering::SceneViewMode::Lit : SceneViewMode;
        m_play_uses_editor_camera = false;
        if (!m_cooked_runtime_view && m_play_capture.RuntimeActive())
        {
            const auto* engine        = ZEngine::Engine::GetContext();
            m_play_uses_editor_camera = !engine || !engine->Scene || !ApplyScenePlayCamera(*engine->Scene, state.RenderTargetW, state.RenderTargetH, state.Camera);
        }
        if (m_cooked_runtime_view && m_loaded_scene && state.RenderTargetW && state.RenderTargetH && !ApplyCookedRuntimeCamera(m_loaded_scene->World(), state))
        {
            m_cooked_startup_failed = true;
            ZEngine::Engine::RequestClose();
            return;
        }
        state.SceneCapture = {};
        if (m_cooked_capture_state.load(std::memory_order_acquire) == 1)
        {
            if (m_cooked_runtime_view)
            {
                ZENGINE_CORE_INFO("[CookedRuntimeCamera] capture_position={} {} {}", state.Camera.Position.x, state.Camera.Position.y, state.Camera.Position.z)
            }
            state.SceneCapture = {this, &Editor::BeginCookedCapture, &Editor::CompleteCookedCapture, &Editor::CancelCookedCapture};
        }
        if (m_play_capture.Status() != EditorPlayCaptureHost::State::Idle)
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.ActiveResources");
            state.SceneResources = m_play_capture.ActiveSceneResources();
        }
        else
        {
            state.SceneResources = {};
        }
        if (!state.SceneResources && !m_play_capture.RuntimeActive())
        {
            state.SceneResources = m_loaded_scene ? m_loaded_scene->InitialRenderResources() : ZEngine::Rendering::RenderResourceManager::SceneResourcePreparationId{};
        }
        UpdateCameraRevision(state.Camera);
        m_render_target_revision = state.ResizeSequence;
        if (m_cooked_runtime_view || m_play_capture.RuntimeActive())
        {
            state.ShowGrid         = false;
            state.SelectionOutline = {};
            state.ObjectPick       = {};
            state.HoverPick        = {};
            state.Gizmo.Reset();
            return;
        }
        PrepareSelectionOutline(state);
        PrepareObjectPick(state);
        PrepareHoverPick(state);
        state.ShowGrid      = Session.GizmoSettings().ShowGrid;
        state.GridLabelFont = CaptureGridLabelFont();
        state.Gizmo.Reset();
        if (EnableGizmoDebug)
        {
            (void) Gizmo::BuildDebugFrame(state.Camera, GizmoLogicalViewportHeight, state.RenderTargetW, state.RenderTargetH, state.Gizmo);
        }
        else
        {
            GizmoViewport.BuildRender(Session, state.Camera, ViewportContext(), m_gizmo_focused, state.RenderTargetW, state.RenderTargetH, state.Gizmo);
        }
    }

    void Editor::PrepareScenePublication(ZEngine::Applications::RenderFrameState& state)
    {
        if (m_play_capture.Status() != EditorPlayCaptureHost::State::Idle)
        {
            ZENGINE_PROFILE_SCOPE("SceneLoad.Play.Main.TagFrame");
            m_play_capture.TagAuthoringFrame(state);
        }
        else
        {
            state.AuthoringMaterialCapture = 0;
        }
    }

    Rendering::Renderers::GridLabelFontSnapshot Editor::CaptureGridLabelFont() const
    {
        // Candidate admission and ordinary mailboxes copy the same value metrics;
        // neither retains UI/font/glyph pointers or duplicates the capture recipe.
        const auto* ctx   = RenderPipeline ? RenderPipeline->ZUICtx : nullptr;
        const auto* atlas = ctx ? ctx->Atlas : nullptr;
        const auto* font  = atlas ? atlas->Body : nullptr;
        if (font && font->Glyphs && atlas->Handle.Valid())
        {
            constexpr Core::Containers::FixedArray<uint32_t, 2> codepoints = {'U', 'V'};
            bool                                                complete   = true;
            Rendering::Renderers::GridLabelFontSnapshot         captured   = {};
            captured.Atlas                                                 = atlas->Handle;
            captured.LogicalViewportHeight                                 = GizmoLogicalViewportHeight;
            for (uint32_t i = 0; i < codepoints.size(); ++i)
            {
                if (codepoints[i] < font->FirstCodepoint || codepoints[i] - font->FirstCodepoint >= font->GlyphCount)
                {
                    complete = false;
                    break;
                }
                const auto& glyph  = font->Glyphs[codepoints[i] - font->FirstCodepoint];
                captured.Glyphs[i] = {
                    {glyph.U0, glyph.V0, glyph.U1, glyph.V1},
                    {glyph.Width * font->FontScale, glyph.Height * font->FontScale}
                };
            }
            if (complete)
            {
                return captured;
            }
        }
        return {};
    }

    void Editor::SaveScene()
    {
        if (!Session.OnOwnerThread())
        {
            return;
        }
        auto* scene = static_cast<EditorScene*>(CurrentScene);
        if (m_closing || !scene || !Session.Editable() || scene->SourceReadOnly)
        {
            return;
        }
        if (!scene->SourcePath.IsValid())
        {
            SaveSceneAs();
        }
        else if (!RequestSceneSave(scene->SourcePath, Session.SceneEpoch()))
        {
            ZENGINE_CORE_WARN("[Editor] Scene save request rejected; finish the active edit first")
        }
    }

    void Editor::SaveSceneAs()
    {
        if (!Session.OnOwnerThread())
        {
            return;
        }
        auto* scene = static_cast<EditorScene*>(CurrentScene);
        if (m_closing || !scene || !CurrentWindow || !Configuration || !Session.Editable() || scene->SourceReadOnly || Session.Active() || m_scene_save_picker.valid())
        {
            return;
        }

        std::string directory = {};
        if (!TrySceneDialogDirectory(Configuration->WorkingSpacePath.c_str(), Configuration->ScenePath.c_str(), scene->SourcePath, &directory))
        {
            ZENGINE_CORE_WARN("[Editor] Scene save directory is not a bounded UTF-8 native path")
            return;
        }
        std::string filename = "Scene.zescene";
        if (scene->SourcePath.IsValid())
        {
            const auto source_name = scene->SourcePath.Filename();
            filename.assign(source_name.Data, source_name.Length);
        }
        else
        {
            std::string_view name = {};
            if (TrySceneSourceName(scene->Name, &name) && !name.empty() && name.find_first_of("<>:\"/\\|?*\r\n") == std::string_view::npos && name != "." && name != "..")
            {
                filename = std::string(name) + ".zescene";
            }
        }
        std::string_view filters[] = {".zescene"};
        if (!m_scene_save_picker_owner.Capture(*this))
        {
            return;
        }
        m_scene_save_picker = CurrentWindow->SaveFileDialogAsync(filters, directory, filename, "Save scene");
    }

    void Editor::PollSceneSaveDialog()
    {
        if (!Session.OnOwnerThread())
        {
            return;
        }
        ZEngine::Windows::FileDialogResult result = {};
        if (!m_scene_save_picker.TryTake(&result))
        {
            return;
        }
        const auto epoch   = m_scene_save_picker_owner.Epoch;
        const bool matches = m_scene_save_picker_owner.Matches(*this);
        m_scene_save_picker_owner.Reset();
        // A stale picker owns neither current consent nor its saved checkpoint.
        if (!matches || m_closing)
        {
            return;
        }
        if (result.Outcome == ZEngine::Windows::FileDialogStatus::Failed)
        {
            m_scene_change.SaveFinished(epoch, false);
            ZENGINE_CORE_ERROR("[Editor] Scene save picker failed")
            return;
        }
        if (result.Outcome != ZEngine::Windows::FileDialogStatus::Selected || epoch != Session.SceneEpoch() || !Configuration)
        {
            m_scene_change.SaveCancelled(epoch);
            return;
        }
        const auto path = SceneSourcePathFromNative(Configuration->WorkingSpacePath.c_str(), result.Path);
        if (path.Failed() || !RequestSceneSave(path.Value(), epoch))
        {
            m_scene_change.SaveFinished(epoch, false);
            ZENGINE_CORE_WARN("[Editor] Save destination rejected; select a project .zescene path and finish the active edit")
        }
    }

    bool Editor::RequestSceneSave(const ZEngine::Core::VFS::VFSPath& path, uint64_t expected_epoch)
    {
        if (!Session.OnOwnerThread())
        {
            return false;
        }
        const auto* scene = static_cast<const EditorScene*>(CurrentScene);
        if (m_closing || !scene || scene->Session != &Session || !Session.Editable() || scene->SourceReadOnly || Session.Active() || expected_epoch != Session.SceneEpoch() || !IsSceneSourcePath(path) || m_scene_save.Pending)
        {
            return false;
        }
        if (!m_scene_save.Owner.Capture(*this))
        {
            return false;
        }
        m_scene_save.Path    = path;
        m_scene_save.Pending = true;
        return true;
    }

    bool Editor::ProcessSceneSave(ZEngine::EngineContext& engine)
    {
        if (!m_scene_save.Pending)
        {
            return true;
        }
        if (!Session.InMutationPhase())
        {
            return false;
        }
        if (!m_scene_save.Owner.Matches(*this))
        {
            m_scene_save.Pending = false;
            return false; // obsolete work cannot complete a replacement owner's consent
        }
        if (Session.PendingRequestCount() || !ProcessSceneSettings(engine))
        {
            return false;
        }
        m_scene_save.Pending = false;
        const auto complete  = [&](bool succeeded) {
            m_scene_change.SaveFinished(m_scene_save.Owner.Epoch, succeeded);
            return succeeded;
        };
        auto* scene = static_cast<EditorScene*>(CurrentScene);
        if (!scene || !engine.VFS || !engine.SceneSchemas || engine.Scene != Session.Scene())
        {
            return complete(false);
        }

        // Revalidate the project boundary at execution, not only when the native
        // picker completed. A queued save must not follow a newly retargeted symlink.
        if (!WorkingSpacePath || !WorkingSpacePath[0])
        {
            return complete(false);
        }
        RefreshLuaAuthoringCatalog();
        if (m_script_sync_error)
        {
            ZENGINE_CORE_WARN("[Editor] Could not update script component fields: {}", m_script_sync_error)
        }
        char native_path[ZEngine::Core::VFS::VFS_MAX_PATH] = {};
        m_scene_save.Path.ResolveNative(WorkingSpacePath, native_path, sizeof(native_path));
        const auto resolved = SceneSourcePathFromNative(WorkingSpacePath, native_path);
        if (resolved.Failed() || resolved.Value() != m_scene_save.Path)
        {
            ZENGINE_CORE_WARN("[Editor] Scene destination changed or escaped the project; save cancelled")
            return complete(false);
        }

        ZEngine::ECS::SceneDiagnostics diagnostics = {};
        if (!SaveEditorSceneDocument(*scene, Session, *engine.SceneSchemas, *engine.VFS, m_scene_save.Path, &diagnostics))
        {
            for (uint32_t i = 0; i < diagnostics.Count; ++i)
            {
                ZENGINE_CORE_ERROR("[Editor] {}", diagnostics.Entries[i].Message)
            }
            return complete(false);
        }
        ZENGINE_CORE_INFO("[Editor] Saved scene {}", scene->SourcePath.CStr())
        return complete(true);
    }

    bool Editor::RequestNewScene()
    {
        if (!Session.OnOwnerThread())
        {
            return false;
        }
        auto* scene = static_cast<EditorScene*>(CurrentScene);
        if (m_closing || m_play_capture.BlocksSceneReplacement() || !scene || scene->Session != &Session || !Session.Ready() || Session.AuthoringSuspended() || m_new_scene_pending || m_editor_close_pending || SceneChangePromptState().Visible())
        {
            return false;
        }
        if (!m_new_scene_owner.Capture(*this))
        {
            return false;
        }
        m_new_scene_pending = true;
        MeshDrop.Cancel(); // Delayed placement must not author behind lifecycle consent.
        return true;
    }

    bool Editor::ProcessNewScene(ZEngine::EngineContext& engine)
    {
        if (!m_new_scene_pending)
        {
            return true;
        }
        if (!Session.InMutationPhase())
        {
            return false;
        }
        const auto finish = [&] {
            m_new_scene_pending = false;
            m_scene_change.Finish(SceneChangeKind::NewScene, m_new_scene_owner.Epoch);
            m_new_scene_owner.Reset();
        };
        // Consent belongs to the original scene/project/window, not merely its
        // epoch. Retire foreign work before draining settings or cancelling a
        // newer interaction; restoring the old owners must never revive it.
        if (m_closing || !m_new_scene_owner.Matches(*this) || !Configuration || !engine.Scene || engine.Scene != Session.Scene())
        {
            finish();
            return false;
        }
        if (Session.PendingRequestCount() || !ProcessSceneSettings(engine))
        {
            return false;
        }
        auto* scene = static_cast<EditorScene*>(CurrentScene);
        // A lifecycle request cancels a preview, never silently commits it. Test
        // dirty state only after restoring the captured authored before-values.
        Session.Cancel();
        const auto gate = GateSceneChange(SceneChangeKind::NewScene);
        if (gate == SceneChangeGate::Waiting)
        {
            return true;
        }
        finish();
        if (gate != SceneChangeGate::Ready)
        {
            return true;
        }

        // Unbind first: restore the outgoing preview and publish its derived frame
        // before actor OnDestroy or entity teardown can observe it.
        if (!Session.BindScene(nullptr))
        {
            return false;
        }
        DiscardSceneSettings();
        m_scene_save.Pending = false;
        if (engine.WorldCommands)
        {
            engine.WorldCommands->Clear();
        }
        if (engine.ActorManager)
        {
            engine.ActorManager->DestroyAll();
        }
        engine.Scene->ForEachEntity([&](ZEngine::ECS::EntityID entity) { engine.Scene->DestroyEntity(entity); });
        scene->Reset(Configuration->DefaultSky);
        scene->Name = "Untitled Scene";
        if (!Session.BindScene(engine.Scene, false) || !scene->AttachSession(Session, engine))
        {
            return false;
        }
        return true;
    }

    void EditorConfiguration::ReadConfig(ZEngine::Core::Memory::ArenaAllocator* arena, const char* file)
    {
        std::ifstream  f(file);
        nlohmann::json config               = nlohmann::json::parse(f);
        const auto     lua                  = config.find("enableLuaGameplay");
        EnableLuaGameplay                   = lua != config.end() && lua->is_boolean() && lua->get<bool>();
        std::error_code path_error          = {};
        const auto      config_path         = std::filesystem::absolute(std::filesystem::path(file), path_error);
        std::string     root_project_dir    = path_error ? std::filesystem::path(file).parent_path().string() : config_path.parent_path().string();

        // Helper: expand $(workingSpace) token in a json string field.
        // Result is a workspace-relative sub-path, e.g. "Assets/Meshes" (no leading slash).
        auto            strip_leading_slash = [](std::string& s) {
            if (!s.empty() && s[0] == '/')
            {
                s.erase(0, 1);
            }
        };
        auto expand = [&](nlohmann::json& node, std::string_view key) {
            std::string_view lookup("$(workingSpace)");
            auto             s = node[key].get<std::string>();
            auto             p = s.find(lookup);
            if (p != std::string::npos)
            {
                s = s.replace(p, lookup.size(), "");
                strip_leading_slash(s);
                node[key] = s;
            }
        };
        auto expand_nested = [&](nlohmann::json& node, std::string_view section, std::string_view key) {
            std::string_view lookup("$(workingSpace)");
            auto             s = node[section][key].get<std::string>();
            auto             p = s.find(lookup);
            if (p != std::string::npos)
            {
                s = s.replace(p, lookup.size(), "");
                strip_leading_slash(s);
                node[section][key] = s;
            }
        };

        std::string working_space_path = config["workingSpace"];
        if (working_space_path == ".")
        {
            expand(config, "sceneDir");
            // Expand all fields inside assetDirs (new format)
            if (config.contains("assetDirs"))
            {
                for (auto& [key, val] : config["assetDirs"].items())
                {
                    expand_nested(config, "assetDirs", key);
                }
            }
            // Backward compat: old defaultImportDir format
            if (config.contains("defaultImportDir"))
            {
                expand_nested(config, "defaultImportDir", "textureDir");
                expand_nested(config, "defaultImportDir", "soundDir");
            }
            config["workingSpace"] = root_project_dir;
        }

        auto ws = config["workingSpace"].get<std::string>();
        ProjectName.init(arena, config["projectName"].get<std::string>().c_str());
        WorkingSpacePath.init(arena, ws.c_str());
        ScenePath.init(arena, config["sceneDir"].get<std::string>().c_str());

        // Asset directories — new assetDirs format, fall back to defaultImportDir
        auto asset_path = [&](const char* asset_key, const char* legacy_section, const char* legacy_key, const char* default_suffix) -> std::string {
            if (config.contains("assetDirs") && config["assetDirs"].contains(asset_key))
            {
                return config["assetDirs"][asset_key].get<std::string>();
            }
            if (legacy_section && config.contains(legacy_section) && config[legacy_section].contains(legacy_key))
            {
                return config[legacy_section][legacy_key].get<std::string>();
            }
            return fmt::format("{}{}", ws, default_suffix);
        };

        TexturePath.init(arena, asset_path("textureDir", "defaultImportDir", "textureDir", "/Assets/Textures").c_str());
        SoundPath.init(arena, asset_path("soundDir", "defaultImportDir", "soundDir", "/Assets/Sounds").c_str());
        MeshPath.init(arena, asset_path("meshDir", nullptr, nullptr, "/Assets/Meshes").c_str());
        MaterialPath.init(arena, asset_path("materialDir", nullptr, nullptr, "/Assets/Materials").c_str());
        SpritePath.init(arena, asset_path("spriteDir", nullptr, nullptr, "/Assets/Sprites").c_str());
        EnvironmentMapImportPath.init(arena, asset_path("environmentMapDir", nullptr, nullptr, "/Assets/EnvironmentMaps").c_str());

        // Project sky data is a template for newly created scenes. It never
        // replaces the SkyConfig serialized by an existing scene.
        const nlohmann::json* sky_defaults = nullptr;
        if (config.contains("skyDefaults") && config["skyDefaults"].is_object())
        {
            sky_defaults = &config["skyDefaults"];
        }
        else if (config.contains("sky") && config["sky"].is_object())
        {
            sky_defaults = &config["sky"]; // compatibility with the initial project template
        }

        if (sky_defaults)
        {
            const auto& sky = *sky_defaults;
            if (sky.contains("mode") && sky["mode"].is_string())
            {
                const std::string mode = sky["mode"].get<std::string>();
                if (mode == "hdri")
                {
                    DefaultSky.Mode = ZEngine::Rendering::Scenes::SkyMode::HDRI;
                }
                else if (mode == "skySphere")
                {
                    DefaultSky.Mode = ZEngine::Rendering::Scenes::SkyMode::SkySphere;
                }
            }
            if (sky.contains("environmentMap") && sky["environmentMap"].is_string())
            {
                auto environment_uuid = uuids::uuid::from_string(sky["environmentMap"].get<std::string>());
                if (environment_uuid.has_value())
                {
                    DefaultSky.EnvironmentMap = environment_uuid.value();
                }
            }
            if (sky.contains("environmentIntensity") && sky["environmentIntensity"].is_number())
            {
                DefaultSky.EnvironmentIntensity = sky["environmentIntensity"].get<float>();
            }
            if (sky.contains("skyLuminanceFactor") && sky["skyLuminanceFactor"].is_number())
            {
                DefaultSky.SkyLuminanceFactor = sky["skyLuminanceFactor"].get<float>();
            }
            if (sky.contains("skyDiffuseIntensity") && sky["skyDiffuseIntensity"].is_number())
            {
                DefaultSky.SkyDiffuseIntensity = sky["skyDiffuseIntensity"].get<float>();
            }
            if (sky.contains("skySpecularIntensity") && sky["skySpecularIntensity"].is_number())
            {
                DefaultSky.SkySpecularIntensity = sky["skySpecularIntensity"].get<float>();
            }
            if (sky.contains("aerialPerspectiveStartDepthKilometers") && sky["aerialPerspectiveStartDepthKilometers"].is_number())
            {
                DefaultSky.AerialPerspectiveStartDepthKilometers = sky["aerialPerspectiveStartDepthKilometers"].get<float>();
            }
            if (sky.contains("aerialPerspectiveDistanceScale") && sky["aerialPerspectiveDistanceScale"].is_number())
            {
                DefaultSky.AerialPerspectiveDistanceScale = sky["aerialPerspectiveDistanceScale"].get<float>();
            }
            if (sky.contains("environmentYawRadians") && sky["environmentYawRadians"].is_number())
            {
                DefaultSky.EnvironmentYawRadians = sky["environmentYawRadians"].get<float>();
            }
            if (sky.contains("environmentTint") && sky["environmentTint"].is_array() && sky["environmentTint"].size() == 4)
            {
                bool valid_tint = true;
                for (uint32_t i = 0; i < 4; ++i)
                {
                    if (!sky["environmentTint"][i].is_number())
                    {
                        valid_tint = false;
                        break;
                    }
                }
                if (valid_tint)
                {
                    for (uint32_t i = 0; i < 4; ++i)
                    {
                        DefaultSky.EnvironmentTint[i] = sky["environmentTint"][i].get<float>();
                    }
                }
            }
            if (sky.contains("skyLowerHemisphereColor") && sky["skyLowerHemisphereColor"].is_array() && sky["skyLowerHemisphereColor"].size() == 3)
            {
                bool valid_color = true;
                for (uint32_t i = 0; i < 3; ++i)
                {
                    if (!sky["skyLowerHemisphereColor"][i].is_number())
                    {
                        valid_color = false;
                        break;
                    }
                }
                if (valid_color)
                {
                    for (uint32_t i = 0; i < 3; ++i)
                    {
                        DefaultSky.SkyLowerHemisphereColor[i] = sky["skyLowerHemisphereColor"][i].get<float>();
                    }
                }
            }
        }
        DefaultSky.Sanitize();

        /*
         * Retreiving the Active Scene
         */
        for (const auto& scene : config["sceneList"])
        {
            bool is_default = scene["isDefault"].get<bool>();
            if (!is_default)
            {
                continue;
            }
            DefaultSceneName.init(arena, scene["name"].get<std::string>().c_str());
            break;
        }
    }
} // namespace Tetragrama
