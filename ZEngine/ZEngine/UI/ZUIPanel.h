#pragma once
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/UI/ZUIBox.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIDockspace.h>
#include <cstdint>

namespace ZEngine::UI
{
    /// @brief Base class for any view that can live in a panel tab.
    ///
    /// Derive from ZUIPanelView and implement BuildContent() to provide the
    /// panel's rendered content. Register the view with ZUIPanelManager::AddView().
    struct ZUIPanelView
    {
    private:
        uint64_t m_instance_id = 0;

    public:
        ZUIPanelView();
        ZUIPanelView(const ZUIPanelView&)            = delete;
        ZUIPanelView& operator=(const ZUIPanelView&) = delete;
        cstring       Title                          = "Panel";              ///< Displayed in the tab bar
        cstring       LegacyTitle                    = nullptr;              ///< Previous persisted title, accepted when restoring layouts and showing tools.
        cstring       MenuTitle                      = nullptr;              ///< Optional Window menu label; defaults to Title.
        uint64_t      Key                            = 0;                    ///< Optional stable key; 0 = derive from Title
        int           Icon                           = -1;                   ///< ZUIIcon shown in the tab, -1 = none
        float         TabColor[4]                    = {0.f, 0.f, 0.f, 0.f}; ///< Per-tab accent (alpha=0 → theme default)
        bool          Visible                        = true;
        bool          Closeable                      = true;  ///< false = no close button on this tab (e.g. main viewport)
        bool          Chromeless                     = false; ///< true = this dock's tabs are rendered in the external document strip
        bool          Detachable                     = true;  ///< May move to another native dock host.

        virtual ~ZUIPanelView()                      = default;

        /// Runtime identity for detecting replacement of a view with the same key.
        [[nodiscard]] uint64_t InstanceId() const noexcept;

        bool                   MatchesTitle(cstring title) const;

        /// @brief Called every frame to build the view's widget tree.
        /// @param ctx  Active ZUI context.
        /// @param rect Screen rect {x0, y0, x1, y1} allocated to this view.
        virtual void           BuildContent(ZUIContext* ctx, float rect[4]) = 0;

        /// @brief Called once after the ZUI font atlas is baked. Optional.
        virtual void           Initialize(ZUIContext*) {}

    private:
        friend struct ZUIPanelManager;
        bool DefaultVisible = true; ///< Captured at registration, not changed by tab moves or saved layouts.
    };

    static constexpr uint32_t kMaxTabsPerPanel = 16;

    /// @brief One entry of the document tab bar (the top strip), describing a view of the viewport slot.
    struct ZUIDocumentTab
    {
        const char* Title     = "";
        int         Icon      = -1;
        bool        Active    = false;
        bool        Closeable = true;
    };

    /// @brief One docked panel holding 1..N views as tabs.
    struct ZUIPanel
    {
        uint64_t      DockKey                 = 0;
        ZUIPanelView* Views[kMaxTabsPerPanel] = {};
        uint32_t      ViewCount               = 0;
        uint32_t      ActiveTab               = 0;
        bool          Hidden                  = false; ///< Closed by user; restorable from Window menu

        bool          ReorderActive           = false;
        uint32_t      ReorderTabIdx           = 0;
        float         ReorderAccumX           = 0.f;
        ZUIPanelView* LastActiveView          = nullptr; ///< Reveal newly activated tabs in a horizontally scrolled strip.
        float         LastActiveTabOffset     = -1.f;
        float         LastTabBarWidth         = 0.f;
    };

    /// SrcTabIdx == kWholePanel means the drag moves the entire panel, not a single tab.
    static constexpr uint32_t kWholePanel = 0xFFFFFFFFu;

    /// Transfer helpers. Callers validate capacity and source indices before mutation.
    void                      ZUIPanelInsertViewAt(ZUIPanel* panel, ZUIPanelView* view, uint32_t index);
    void                      ZUIPanelRemoveViews(ZUIPanel* panel, uint32_t index);

    /// @brief Target zone when a dragged panel is released over another panel.
    enum class ZUIDropZone
    {
        None   = 0, ///< No drop target.
        Center = 1, ///< Drop onto the target panel (merge into its tab bar).
        Left   = 2, ///< Split: insert as new panel to the left.
        Right  = 3, ///< Split: insert as new panel to the right.
        Top    = 4, ///< Split: insert as new panel above.
        Bottom = 5  ///< Split: insert as new panel below.
    };

    struct ZUIDockDropPreview
    {
        uint64_t    DockKey        = 0;
        uint64_t    LeafGeneration = 0;
        ZUIDropZone Zone           = ZUIDropZone::None;
    };

    /// @brief Transient drag-to-dock state — valid only while a drag is active.
    struct ZUIDragDockState
    {
        ZUIPanel*    SrcPanel         = nullptr;
        ZUIDockNode* HoverNode        = nullptr;
        uint32_t     SrcTabIdx        = 0; ///< Tab index or kWholePanel
        float        GhostX           = 0.f;
        float        GhostY           = 0.f;
        float        StartX           = 0.f;
        float        StartY           = 0.f;
        ZUIDropZone  DropZone         = ZUIDropZone::None;
        uint32_t     DropTabInsertIdx = 0xFFFFFFFFu; ///< kWholePanel = append at end
        bool         Active           = false;
    };

    static constexpr uint32_t kMaxPanels = 32;

    /// @brief Manages the panel layout: docking tree, tab bars, drag-to-dock,
    ///        divider resize, and ini persistence.
    ///
    /// Typical setup:
    /// @code
    ///   ZUIPanelManager mgr;
    ///   mgr.Init(&arena);
    ///   ZUIDockSplitH(mgr.DockTree, mgr.DockTree->Root, 0.25f, kHierKey, kViewportKey);
    ///   auto* p = mgr.AddPanel(kHierKey);
    ///   mgr.AddView(p, &hierarchyView);
    ///   mgr.SetLayoutPath("layout.ini");
    ///   // each frame:
    ///   mgr.BuildUI(ctx, menu_h, status_h);
    /// @endcode
    struct ZUIPanelManager
    {
        ZUIDockTree*       DockTree                     = nullptr;
        ZUIPanel           Panels[kMaxPanels]           = {};
        uint32_t           PanelCount                   = 0;
        uint32_t           FocusedPanelIdx              = 0;

        char               LayoutPath[256]              = {}; ///< Set before first BuildUI; empty = no persistence
        bool               LayoutDirty                  = false;
        bool               LayoutSaveSuspended          = false; ///< A workspace owner can defer single-host snapshots during a move.
        bool               DrawMenuBar                  = true;  ///< false = external shell owns the menu bar
        bool               DrawBuiltinStatusBar         = true;  ///< false = external component owns the status bar

        uint64_t           PendingCloseKeys[kMaxPanels] = {};
        uint32_t           PendingCloseCount            = 0;

        ZUIDragDockState   Drag                         = {};
        ZUIDockDropPreview ExternalDropPreview          = {};
        uint64_t           DragKeySeq                   = 0xD0C400000000ULL; ///< Monotone counter for drag-split panel keys

        /// @brief Allocate the dock tree and reset panel state.
        /// @param arena Persistent arena; must outlive the manager.
        void               Init(ZEngine::Core::Memory::ArenaAllocator* arena);
        void               Shutdown();

        /// @brief Register a new panel slot keyed by @p dock_key.
        /// @param dock_key  ZUIDockHashName("PanelName") or a drag-generated key.
        /// @returns Pointer to the new panel, or nullptr if capacity is reached.
        ZUIPanel*          AddPanel(uint64_t dock_key);

        /// @brief Append @p view to @p panel's tab list.
        /// @param panel Target panel to add the view to.
        /// @param view  View to register.
        /// @note No-op when panel is null or already at kMaxTabsPerPanel.
        void               AddView(ZUIPanel* panel, ZUIPanelView* view);

        /// @brief Build the entire panel UI for this frame.
        /// @param ctx      Active ZUI context.
        /// @param menu_h   Height of the menu bar in logical pixels.
        /// @param status_h Height of the status bar in logical pixels.
        void               BuildUI(ZUIContext* ctx, float menu_h, float status_h);

        /// @brief Find the panel registered with @p dock_key.
        /// @param dock_key Dock node key to search for.
        /// @return Pointer to the panel, or nullptr if not found.
        ZUIPanel*          FindPanel(uint64_t dock_key);

        /// @brief Set the filesystem path used for ini layout persistence.
        /// @param path Relative or absolute path; empty string disables saving.
        void               SetLayoutPath(cstring path);

        // Shell API — used by ZUIDockspaceComponent's Layout settings page.

        /// @brief Restore registered default visibility, re-dock missing panels and discard the saved layout.
        void               ResetLayout();

        /// @brief Show or hide a view by title, optionally activating its tab.
        /// @param name    View title.
        /// @param visible True to show, false to hide.
        /// @param focus   Activate and focus even an already-visible tab (ignored when hiding).
        void               SetPanelVisible(cstring name, bool visible, bool focus = false);
        void               SetViewVisible(const ZUIPanelView& view, bool visible, bool focus = false);
        bool               IsViewVisible(const ZUIPanelView& view) const;

        /// @brief Return whether the panel for @p key is currently visible.
        /// @param key Dock node key.
        /// @returns True if the panel is visible.
        bool               IsPanelVisible(cstring name) const;

        /// @brief List the visible views of the panel hosting @p anchor_title, for the document tab bar.
        /// @details A panel holding a Chromeless view draws no tab strip of its own: its tabs live in the
        ///          document bar instead, so the editor never stacks a second tab bar under the first.
        /// @return Number of entries written to @p out (at most @p cap).
        uint32_t           GetDocumentTabs(cstring anchor_title, ZUIDocumentTab* out, uint32_t cap) const;

        /// Draw the external document strip using the same input/overflow logic as docked tabs.
        void               BuildDocumentTabBar(ZUIContext* ctx, cstring anchor_title, cstring anchor_label, float height = 30.f);

    private:
        friend struct ZUIDockWorkspace;
        struct SplitDivider
        {
            ZUIDockNode* Node       = nullptr;
            uint64_t     Generation = 0;
            bool         Dragging   = false;
            bool         Hovered    = false;
        };
        static constexpr uint32_t kMaxSplitDividers                   = 32;
        SplitDivider              m_split_dividers[kMaxSplitDividers] = {};
        uint32_t                  m_split_divider_count               = 0;

        void                      PreDetectCloseEvents(ZUIContext* ctx);
        void                      BuildMenuBar(ZUIContext* ctx, float sw, float mh);
        void                      BuildDockedPanel(ZUIContext* ctx, ZUIPanel* p, float rect[4]);
        void                      BuildTabBar(ZUIContext* ctx, ZUIPanel* p, float rect[4], const char* anchor_title = nullptr, const char* anchor_label = nullptr);
        void                      BuildDropZones(ZUIContext* ctx, ZUIPanel* p, float rect[4], bool document_bar = false);
        void                      BuildDividerHitZones(ZUIContext* ctx); ///< Invisible input layer above panel content; owns resize capture
        void                      BuildDividerVisuals(ZUIContext* ctx);  ///< Render pass — last; confined to backdrop gutters
        void                      CommitDrop(ZUIPanel* src, uint32_t tab_idx, ZUIDockNode* dst, ZUIDropZone zone);
        ZUIPanel*                 FindAvailablePanelSlot();
        void                      FocusPanel(uint32_t idx);
        void                      SyncSplitDividers();
        bool                      GetSplitDividerDragging(ZUIDockNode* node) const;
        void                      SetSplitDividerDragging(ZUIDockNode* node, bool v);
    };

} // namespace ZEngine::UI
