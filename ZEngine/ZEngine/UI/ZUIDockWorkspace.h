#pragma once
#include <ZEngine/UI/ZUIPanel.h>
#include <cstdint>
#include <limits>

namespace ZEngine::UI
{
    struct ZUIWorkspaceHostId
    {
        uint64_t Generation = 0;
        uint32_t Slot       = std::numeric_limits<uint32_t>::max();
    };

    /// A leaf identity captured before a drag or asynchronous window creation.
    struct ZUIWorkspacePanelId
    {
        ZUIWorkspaceHostId Host                             = {};
        uint64_t           DockKey                          = 0;
        uint64_t           NodeGeneration                   = 0;
        uint64_t           TreeInstance                     = 0;
        uint64_t           TreeRevision                     = 0;
        uint64_t           ViewInstances[kMaxTabsPerPanel]  = {};
        uint64_t           ViewKeys[kMaxTabsPerPanel]       = {};
        bool               ViewVisibility[kMaxTabsPerPanel] = {};
        bool               ViewCloseable[kMaxTabsPerPanel]  = {};
        bool               ViewChromeless[kMaxTabsPerPanel] = {};
        uint32_t           ViewCount                        = 0;
        uint32_t           ActiveTab                        = 0;
        bool               Hidden                           = false;
        bool               IsCentral                        = false;
        bool               AutoHideTabBar                   = false;
    };

    struct ZUIWorkspaceTarget
    {
        ZUIWorkspacePanelId Panel             = {};
        uint64_t            SplitLastDockKey  = 0; ///< Optional second leaf identifying the same target subtree.
        ZUIDropZone         Zone              = ZUIDropZone::Center;
        uint32_t            InsertAt          = kWholePanel;
        float               SplitShare        = 0.5f;  ///< Fraction allocated to the moved panel.
        bool                RestoreHiddenTabs = false; ///< Recovery into an existing dock, preserving visibility.
    };

    /// A current view assignment. The tab index is invalidated by later edits.
    struct ZUIWorkspaceViewLocation
    {
        ZUIWorkspaceHostId Host        = {};
        uint64_t           DockKey     = 0;
        uint32_t           TabIndex    = 0;
        bool               PanelHidden = false;
    };

    enum class ZUIWorkspaceMoveResult : uint8_t
    {
        Success = 0,
        InvalidHost,
        StaleSource,
        StaleTarget,
        InvalidView,
        DuplicateView,
        InvalidTarget,
        CapacityExceeded,
        AllocationFailed,
        Busy,
    };

    /// Main-thread workspace over externally owned panel managers. Managers and
    /// registered views must outlive their host registration. Existing manager
    /// mutations remain supported; move operations revalidate ownership before
    /// changing either host.
    struct ZUIDockWorkspace
    {
        static constexpr uint32_t MaxHosts                                      = 8;

        ZUIDockWorkspace()                                                      = default;
        ZUIDockWorkspace(const ZUIDockWorkspace&)                               = delete;
        ZUIDockWorkspace&                    operator=(const ZUIDockWorkspace&) = delete;

        [[nodiscard]] bool                   AddHost(ZUIPanelManager* manager, ZUIWorkspaceHostId* out);
        /// A host with assigned views cannot be removed until they are moved.
        [[nodiscard]] bool                   RemoveHost(ZUIWorkspaceHostId host);
        [[nodiscard]] ZUIPanelManager*       FindHost(ZUIWorkspaceHostId host) const;
        [[nodiscard]] bool                   CapturePanel(ZUIWorkspaceHostId host, uint64_t dock_key, ZUIWorkspacePanelId* out, bool include_hidden = false) const;
        /// Capture the unused root of a new empty host (DockKey is zero).
        [[nodiscard]] bool                   CaptureEmptyHost(ZUIWorkspaceHostId host, ZUIWorkspacePanelId* out) const;
        [[nodiscard]] static uint64_t        ViewKey(const ZUIPanelView* view);
        /// Resolve visible or hidden views to their current owner.
        [[nodiscard]] bool                   FindView(uint64_t view_key, ZUIWorkspaceViewLocation* out) const;

        /// Atomically move a visible tab, or an entire panel including hidden
        /// tabs, to another host. A zero target key means a new empty host.
        [[nodiscard]] ZUIWorkspaceMoveResult Move(ZUIWorkspacePanelId source, uint64_t view_key, bool whole_panel, const ZUIWorkspaceTarget& target);
        /// Checks whether a proposed drop is valid before attempting allocation.
        [[nodiscard]] ZUIWorkspaceMoveResult CanMove(const ZUIWorkspacePanelId& source, uint64_t view_key, bool whole_panel, const ZUIWorkspaceTarget& target) const;

    private:
        struct HostSlot
        {
            ZUIPanelManager* Manager    = nullptr;
            uint64_t         Generation = 0;
        };
        [[nodiscard]] bool                   HasUniqueViews(const ZUIPanelManager* additional = nullptr) const;
        [[nodiscard]] ZUIWorkspaceMoveResult MoveImpl(const ZUIWorkspacePanelId& source, uint64_t view_key, bool whole_panel, const ZUIWorkspaceTarget& target, bool commit) const;
        HostSlot                             m_hosts[MaxHosts] = {};
    };
} // namespace ZEngine::UI
