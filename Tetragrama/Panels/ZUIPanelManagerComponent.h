#pragma once
#include <Tetragrama/Components/ZUI/ZUIComponent.h>
#include <Tetragrama/Layers/ZUILayer.h>
#include <Tetragrama/Panels/EditorPanels.h>
#include <Tetragrama/Thumbnails/ThumbnailService.h>
#include <ZEngine/UI/ZUIDockSerial.h>
#include <ZEngine/UI/ZUIDockWorkspace.h>
#include <ZEngine/UI/ZUIPanel.h>
#include <span>

namespace Tetragrama::Panels
{
    // Default editor layout — matches a standard game engine editor:
    //
    //   ┌─────────┬──────────────────────┬──────────┐
    //   │         │                      │          │
    //   │Hierarchy│      Viewport        │Inspector │
    //   │  (18%)  │       (60%)          │  (22%)   │
    //   │         ├──────────────────────┤          │
    //   │         │        Output        │          │
    //   │         │        (25%)         │          │
    //   └─────────┴──────────────────────┴──────────┘

    /// @brief ZUIComponent that hosts the ZUIPanelManager and owns all editor
    ///        panel instances.  Sets up the default dock-tree split layout and
    ///        delegates per-frame BuildUI to the panel manager.
    struct ZUIPanelManagerComponent : public Tetragrama::Components::ZUIComponent
    {
        ZEngine::UI::ZUIPanelManager             Manager   = {};
        ZEngine::UI::ZUIDockWorkspace            Workspace = {};
        ZEngine::UI::ZUIWorkspaceHostId          MainHost  = {};

        HierarchyPanel                           hierarchy{};
        ViewportPanel                            viewport{};
        InspectorPanel                           inspector{};
        ConsolePanel                             output{};
        ProjectViewPanel                         project{};
        MemoryProfilerPanel                      profiler{};
        AssetImporterPanel                       importer{};
        SettingsPanel                            settings{};
        Tetragrama::Thumbnails::ThumbnailService thumbnails{};

        ZUIPanelManagerComponent();

        /// Register an extension view before Initialize. The view and its labels must outlive the workspace.
        /// Use a namespaced stable ID (e.g. "studio.quest.editor"), never the localized display title.
        [[nodiscard]] bool                                        RegisterPanel(ZEngine::UI::ZUIPanelView& view, cstring stable_id, bool detachable);
        [[nodiscard]] std::span<ZEngine::UI::ZUIPanelView* const> RegisteredPanels() const;
        [[nodiscard]] bool                                        HasExtensionPanels() const;

        /// @brief Initializes the panel manager, splits the dock tree, and registers
        ///        all panel views.
        /// @param parent     Owning ZUI layer.
        /// @param name       Component name used for identification.
        /// @param visibility Initial visibility.
        void                                                      Initialize(Tetragrama::Layers::ZUILayer* parent, cstring name = "PanelManager", bool visibility = true) override;

        void                                                      RestoreDefaultLayout();

        /// @brief Delegates to ZUIPanelManager::BuildUI with menu and status bar heights.
        /// @param ctx ZUI context for the current frame.
        void                                                      BuildUI(ZEngine::UI::ZUIContext* ctx) override;

    private:
        static constexpr uint32_t  BuiltInCount                                          = 8;
        // Extension views start in the Content Browser dock, which ships with two tabs.
        static constexpr uint32_t  ExtensionCapacity                                     = ZEngine::UI::kMaxTabsPerPanel - 2;
        ZEngine::UI::ZUIPanelView* m_registered_panels[BuiltInCount + ExtensionCapacity] = {};
        bool                       m_extension_default_visibility[ExtensionCapacity]     = {};
        uint32_t                   m_registered_count                                    = 0;

        bool                       RegisterPanelByKey(ZEngine::UI::ZUIPanelView& view, uint64_t key, bool detachable);
    };

} // namespace Tetragrama::Panels
