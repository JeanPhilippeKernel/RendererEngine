#include <ZEngine/UI/ZUIDockWorkspace.h>

namespace ZEngine::UI
{
    static bool SameHost(ZUIWorkspaceHostId a, ZUIWorkspaceHostId b)
    {
        return a.Slot == b.Slot && a.Generation == b.Generation;
    }

    static bool HasPendingClose(const ZUIPanelManager* manager, uint64_t key)
    {
        for (uint32_t i = 0; i < manager->PendingCloseCount; ++i)
        {
            if (manager->PendingCloseKeys[i] == key)
            {
                return true;
            }
        }
        return false;
    }

    static bool PanelMatches(const ZUIWorkspacePanelId& captured, const ZUIPanelManager* manager, const ZUIPanel* panel, const ZUIDockNode* node)
    {
        const bool node_matches = node ? node->Generation == captured.NodeGeneration && node->IsCentral == captured.IsCentral && node->AutoHideTabBar == captured.AutoHideTabBar : captured.Hidden && !captured.NodeGeneration;
        if (!manager->DockTree || !panel || !node_matches || manager->DockTree->InstanceId != captured.TreeInstance || manager->DockTree->Revision != captured.TreeRevision || panel->ViewCount != captured.ViewCount || panel->ActiveTab != captured.ActiveTab || panel->Hidden != captured.Hidden)
        {
            return false;
        }
        for (uint32_t i = 0; i < captured.ViewCount; ++i)
        {
            const auto* view = panel->Views[i];
            if (!view || view->InstanceId() != captured.ViewInstances[i] || ZUIDockWorkspace::ViewKey(view) != captured.ViewKeys[i] || view->Visible != captured.ViewVisibility[i] || view->Closeable != captured.ViewCloseable[i] || view->Chromeless != captured.ViewChromeless[i])
            {
                return false;
            }
        }
        return true;
    }

    uint64_t ZUIDockWorkspace::ViewKey(const ZUIPanelView* view)
    {
        if (!view)
        {
            return 0;
        }
        if (view->Key)
        {
            return view->Key;
        }
        return view->Title && view->Title[0] ? ZUIDockHashName(view->Title) : 0;
    }

    bool ZUIDockWorkspace::HasUniqueViews(const ZUIPanelManager* additional) const
    {
        // At most half full, so duplicate detection stays bounded even when
        // every host and panel is occupied.
        static constexpr uint32_t kTableSize = MaxHosts * kMaxPanels * kMaxTabsPerPanel * 2;
        static_assert((kTableSize & (kTableSize - 1)) == 0);
        uint64_t keys[kTableSize] = {};
        for (uint32_t host = 0; host <= MaxHosts; ++host)
        {
            const auto* manager = host == MaxHosts ? additional : m_hosts[host].Manager;
            if (!manager)
            {
                continue;
            }
            if (manager->PanelCount > kMaxPanels || manager->PendingCloseCount > kMaxPanels)
            {
                return false;
            }
            for (uint32_t panel_index = 0; panel_index < manager->PanelCount; ++panel_index)
            {
                const auto& panel = manager->Panels[panel_index];
                if (!panel.DockKey || panel.ViewCount > kMaxTabsPerPanel)
                {
                    return false;
                }
                for (uint32_t previous = 0; previous < panel_index; ++previous)
                {
                    if (manager->Panels[previous].DockKey == panel.DockKey)
                    {
                        return false;
                    }
                }
                for (uint32_t tab = 0; tab < panel.ViewCount; ++tab)
                {
                    const uint64_t key = ViewKey(panel.Views[tab]);
                    if (!key)
                    {
                        return false;
                    }
                    uint64_t hash  = key ^ (key >> 33);
                    hash          *= 0xff51afd7ed558ccdull;
                    hash          ^= hash >> 33;
                    uint32_t slot  = static_cast<uint32_t>(hash) & (kTableSize - 1);
                    while (keys[slot] && keys[slot] != key)
                    {
                        slot = (slot + 1) & (kTableSize - 1);
                    }
                    if (keys[slot] == key)
                    {
                        return false;
                    }
                    keys[slot] = key;
                }
            }
        }
        return true;
    }

    bool ZUIDockWorkspace::AddHost(ZUIPanelManager* manager, ZUIWorkspaceHostId* out)
    {
        if (!manager || !out || !manager->DockTree || !manager->DockTree->Root)
        {
            return false;
        }
        uint32_t available = MaxHosts;
        for (uint32_t i = 0; i < MaxHosts; ++i)
        {
            if (m_hosts[i].Manager == manager)
            {
                return false;
            }
            if (!m_hosts[i].Manager && m_hosts[i].Generation != std::numeric_limits<uint64_t>::max() && available == MaxHosts)
            {
                available = i;
            }
        }
        if (available == MaxHosts || !HasUniqueViews(manager))
        {
            return false;
        }
        auto& slot = m_hosts[available];
        ++slot.Generation;
        slot.Manager = manager;
        *out         = {slot.Generation, available};
        return true;
    }

    ZUIPanelManager* ZUIDockWorkspace::FindHost(ZUIWorkspaceHostId host) const
    {
        if (host.Slot >= MaxHosts || !host.Generation || m_hosts[host.Slot].Generation != host.Generation)
        {
            return nullptr;
        }
        return m_hosts[host.Slot].Manager;
    }

    bool ZUIDockWorkspace::RemoveHost(ZUIWorkspaceHostId host)
    {
        auto* manager = FindHost(host);
        if (!manager || manager->PanelCount > kMaxPanels || manager->PendingCloseCount || manager->Drag.Active)
        {
            return false;
        }
        for (uint32_t i = 0; i < manager->PanelCount; ++i)
        {
            if (manager->Panels[i].ViewCount)
            {
                return false;
            }
        }
        m_hosts[host.Slot].Manager = nullptr;
        return true;
    }

    bool ZUIDockWorkspace::CapturePanel(ZUIWorkspaceHostId host, uint64_t dock_key, ZUIWorkspacePanelId* out, bool include_hidden) const
    {
        auto* manager = FindHost(host);
        if (!manager || manager->PanelCount > kMaxPanels || !out || !dock_key || !manager->DockTree)
        {
            return false;
        }
        auto* panel = manager->FindPanel(dock_key);
        auto* node  = ZUIDockFindLeaf(manager->DockTree, dock_key);
        if (!panel || (!node && !(include_hidden && panel->Hidden)) || panel->ViewCount > kMaxTabsPerPanel || (panel->ViewCount && panel->ActiveTab >= panel->ViewCount))
        {
            return false;
        }
        ZUIWorkspacePanelId captured = {};
        captured.Host                = host;
        captured.DockKey             = dock_key;
        captured.NodeGeneration      = node ? node->Generation : 0;
        captured.TreeInstance        = manager->DockTree->InstanceId;
        captured.TreeRevision        = manager->DockTree->Revision;
        captured.ViewCount           = panel->ViewCount;
        captured.ActiveTab           = panel->ActiveTab;
        captured.Hidden              = panel->Hidden;
        captured.IsCentral           = node && node->IsCentral;
        captured.AutoHideTabBar      = node && node->AutoHideTabBar;
        for (uint32_t i = 0; i < panel->ViewCount; ++i)
        {
            if (!panel->Views[i] || !ViewKey(panel->Views[i]))
            {
                return false;
            }
            captured.ViewInstances[i]  = panel->Views[i]->InstanceId();
            captured.ViewKeys[i]       = ViewKey(panel->Views[i]);
            captured.ViewVisibility[i] = panel->Views[i]->Visible;
            captured.ViewCloseable[i]  = panel->Views[i]->Closeable;
            captured.ViewChromeless[i] = panel->Views[i]->Chromeless;
        }
        *out = captured;
        return true;
    }

    bool ZUIDockWorkspace::CaptureEmptyHost(ZUIWorkspaceHostId host, ZUIWorkspacePanelId* out) const
    {
        auto* manager = FindHost(host);
        auto* root    = manager && manager->DockTree ? manager->DockTree->Root : nullptr;
        if (!out || !root || root->First || root->ContentKey)
        {
            return false;
        }
        ZUIWorkspacePanelId captured = {};
        captured.Host                = host;
        captured.NodeGeneration      = root->Generation;
        captured.TreeInstance        = manager->DockTree->InstanceId;
        captured.TreeRevision        = manager->DockTree->Revision;
        captured.IsCentral           = root->IsCentral;
        captured.AutoHideTabBar      = root->AutoHideTabBar;
        *out                         = captured;
        return true;
    }

    bool ZUIDockWorkspace::FindView(uint64_t view_key, ZUIWorkspaceViewLocation* out) const
    {
        if (!view_key || !out)
        {
            return false;
        }
        bool                     found    = false;
        ZUIWorkspaceViewLocation location = {};
        for (uint32_t host = 0; host < MaxHosts; ++host)
        {
            const auto* manager = m_hosts[host].Manager;
            if (!manager)
            {
                continue;
            }
            if (manager->PanelCount > kMaxPanels)
            {
                return false;
            }
            for (uint32_t panel_index = 0; panel_index < manager->PanelCount; ++panel_index)
            {
                const auto& panel = manager->Panels[panel_index];
                if (panel.ViewCount > kMaxTabsPerPanel)
                {
                    return false;
                }
                for (uint32_t tab = 0; tab < panel.ViewCount; ++tab)
                {
                    if (ViewKey(panel.Views[tab]) == view_key)
                    {
                        if (found)
                        {
                            return false;
                        }
                        location = {
                            {m_hosts[host].Generation, host},
                            panel.DockKey, tab, panel.Hidden
                        };
                        found = true;
                    }
                }
            }
        }
        if (found)
        {
            *out = location;
        }
        return found;
    }

    ZUIWorkspaceMoveResult ZUIDockWorkspace::Move(ZUIWorkspacePanelId source, uint64_t view_key, bool whole_panel, const ZUIWorkspaceTarget& target)
    {
        return MoveImpl(source, view_key, whole_panel, target, true);
    }

    ZUIWorkspaceMoveResult ZUIDockWorkspace::CanMove(const ZUIWorkspacePanelId& source, uint64_t view_key, bool whole_panel, const ZUIWorkspaceTarget& target) const
    {
        return MoveImpl(source, view_key, whole_panel, target, false);
    }

    ZUIWorkspaceMoveResult ZUIDockWorkspace::MoveImpl(const ZUIWorkspacePanelId& source, uint64_t view_key, bool whole_panel, const ZUIWorkspaceTarget& target, bool commit) const
    {
        auto* source_manager = FindHost(source.Host);
        auto* target_manager = FindHost(target.Panel.Host);
        if (!source_manager || !target_manager)
        {
            return ZUIWorkspaceMoveResult::InvalidHost;
        }
        if (SameHost(source.Host, target.Panel.Host) || target.Zone < ZUIDropZone::Center || target.Zone > ZUIDropZone::Bottom)
        {
            return ZUIWorkspaceMoveResult::InvalidTarget;
        }
        if (!HasUniqueViews())
        {
            return ZUIWorkspaceMoveResult::DuplicateView;
        }
        if (!target_manager->DockTree || !target_manager->DockTree->Root)
        {
            return ZUIWorkspaceMoveResult::StaleTarget;
        }
        auto*      source_panel   = source_manager->FindPanel(source.DockKey);
        auto*      source_leaf    = ZUIDockFindLeaf(source_manager->DockTree, source.DockKey);
        const bool restore_hidden = target.RestoreHiddenTabs && target.Panel.DockKey && target.Zone == ZUIDropZone::Center;
        if (!source.DockKey || !PanelMatches(source, source_manager, source_panel, source_leaf) || (!restore_hidden && (source_panel->Hidden || !source_leaf)) || !source_panel->ViewCount)
        {
            return ZUIWorkspaceMoveResult::StaleSource;
        }
        if (source_panel->ActiveTab >= source_panel->ViewCount || HasPendingClose(source_manager, source.DockKey) || target_manager->Drag.Active)
        {
            return ZUIWorkspaceMoveResult::Busy;
        }
        uint32_t source_tab    = kWholePanel;
        uint32_t visible_count = 0;
        for (uint32_t i = 0; i < source_panel->ViewCount; ++i)
        {
            visible_count += source_panel->Views[i]->Visible;
        }
        if (!visible_count && !restore_hidden)
        {
            return ZUIWorkspaceMoveResult::InvalidView;
        }
        if (!whole_panel)
        {
            for (uint32_t i = 0; i < source_panel->ViewCount; ++i)
            {
                if (ViewKey(source_panel->Views[i]) == view_key && (source_panel->Views[i]->Visible || restore_hidden))
                {
                    source_tab = i;
                    break;
                }
            }
            if (source_tab == kWholePanel)
            {
                return ZUIWorkspaceMoveResult::InvalidView;
            }
        }
        const uint32_t first_view = whole_panel ? 0 : source_tab;
        const uint32_t count      = whole_panel ? source_panel->ViewCount : 1;
        for (uint32_t i = first_view; i < first_view + count; ++i)
        {
            if (!source_panel->Views[i]->Detachable)
            {
                return ZUIWorkspaceMoveResult::InvalidView;
            }
        }
        if (source_manager->Drag.Active)
        {
            const auto dragged_tab             = source_manager->Drag.SrcTabIdx;
            // Crossing a host boundary with the last visible tab can carry
            // its hidden siblings. The drag still belongs to the same panel.
            const bool carries_hidden_siblings = whole_panel && visible_count == 1 && dragged_tab < source_panel->ViewCount && source_panel->Views[dragged_tab]->Visible;
            if (source_manager->Drag.SrcPanel != source_panel || (dragged_tab != (whole_panel ? kWholePanel : source_tab) && !carries_hidden_siblings))
            {
                return ZUIWorkspaceMoveResult::Busy;
            }
        }
        const bool empty_target = target.Panel.DockKey == 0;
        auto*      target_leaf  = empty_target ? target_manager->DockTree->Root : ZUIDockFindLeaf(target_manager->DockTree, target.Panel.DockKey);
        auto*      destination  = empty_target ? nullptr : target_manager->FindPanel(target.Panel.DockKey);
        if (!target_leaf || target_manager->DockTree->InstanceId != target.Panel.TreeInstance || target_manager->DockTree->Revision != target.Panel.TreeRevision || target_leaf->Generation != target.Panel.NodeGeneration || (empty_target && (target_leaf->First || target_leaf->ContentKey || target_leaf->IsCentral != target.Panel.IsCentral || target_leaf->AutoHideTabBar != target.Panel.AutoHideTabBar)) || (!empty_target && (!PanelMatches(target.Panel, target_manager, destination, target_leaf) || destination->Hidden)))
        {
            return ZUIWorkspaceMoveResult::StaleTarget;
        }
        if ((empty_target && target.Zone != ZUIDropZone::Center) || (!empty_target && HasPendingClose(target_manager, target.Panel.DockKey)))
        {
            return ZUIWorkspaceMoveResult::InvalidTarget;
        }
        auto* split_target = target_leaf;
        if (target.SplitLastDockKey)
        {
            if (empty_target || target.Zone == ZUIDropZone::Center)
            {
                return ZUIWorkspaceMoveResult::InvalidTarget;
            }
            const auto* last = ZUIDockFindLeaf(target_manager->DockTree, target.SplitLastDockKey);
            if (!last)
            {
                return ZUIWorkspaceMoveResult::StaleTarget;
            }
            // Both boundary leaves were captured from the retained subtree.
            // Its root is their nearest common ancestor in this tree revision.
            for (; split_target; split_target = split_target->Parent)
            {
                const auto* ancestor = last;
                while (ancestor && ancestor != split_target)
                {
                    ancestor = ancestor->Parent;
                }
                if (ancestor)
                {
                    break;
                }
            }
            if (!split_target)
            {
                return ZUIWorkspaceMoveResult::StaleTarget;
            }
        }
        if (target.Zone != ZUIDropZone::Center && !(target.SplitShare > 0.f && target.SplitShare < 1.f))
        {
            return ZUIWorkspaceMoveResult::InvalidTarget;
        }

        const bool create_panel = empty_target || target.Zone != ZUIDropZone::Center;
        if (!create_panel && (destination->ViewCount > kMaxTabsPerPanel || count > kMaxTabsPerPanel - destination->ViewCount))
        {
            return ZUIWorkspaceMoveResult::CapacityExceeded;
        }
        if (create_panel && !target_manager->FindAvailablePanelSlot())
        {
            return ZUIWorkspaceMoveResult::CapacityExceeded;
        }

        // No source state changes until the destination slot and, for a split,
        // both nodes have been reserved successfully.
        if (create_panel)
        {
            uint64_t key = target_manager->DragKeySeq;
            do
            {
                if (key == std::numeric_limits<uint64_t>::max())
                {
                    return ZUIWorkspaceMoveResult::CapacityExceeded;
                }
                ++key;
            } while (target_manager->FindPanel(key));
            if (!commit)
            {
                return ZUIWorkspaceMoveResult::Success;
            }
            ZUIDockNode* inserted = target_leaf;
            if (!empty_target)
            {
                const bool before = target.Zone == ZUIDropZone::Left || target.Zone == ZUIDropZone::Top;
                const auto axis   = target.Zone == ZUIDropZone::Left || target.Zone == ZUIDropZone::Right ? ZUIAxis::X : ZUIAxis::Y;
                inserted          = ZUIDockInsertSibling(target_manager->DockTree, split_target, axis, before, target.SplitShare, key);
                if (!inserted)
                {
                    return ZUIWorkspaceMoveResult::AllocationFailed;
                }
            }
            else
            {
                ZUIDockSetLeafKey(target_manager->DockTree, inserted, key);
            }
            if (whole_panel || source_panel->ViewCount == 1)
            {
                inserted->IsCentral      = source_leaf->IsCentral;
                inserted->AutoHideTabBar = source_leaf->AutoHideTabBar;
            }
            destination                = target_manager->AddPanel(key);
            target_manager->DragKeySeq = key;
        }
        else if (!commit)
        {
            return ZUIWorkspaceMoveResult::Success;
        }

        const uint32_t insertion             = target.InsertAt < destination->ViewCount ? target.InsertAt : destination->ViewCount;
        const uint32_t active                = whole_panel ? source_panel->ActiveTab : 0;
        const bool     has_visible_selection = whole_panel ? visible_count != 0 : source_panel->Views[source_tab]->Visible;
        const uint32_t previous_active       = destination->ActiveTab;
        for (uint32_t i = 0; i < count; ++i)
        {
            ZUIPanelInsertViewAt(destination, source_panel->Views[whole_panel ? i : source_tab], insertion + i);
        }
        destination->Hidden    = false;
        destination->ActiveTab = has_visible_selection ? insertion + active : previous_active + (insertion <= previous_active ? count : 0);
        if (!destination->Views[destination->ActiveTab]->Visible)
        {
            for (uint32_t i = 0; i < destination->ViewCount; ++i)
            {
                if (destination->Views[i] && destination->Views[i]->Visible)
                {
                    destination->ActiveTab = i;
                    break;
                }
            }
        }
        ZUIPanelRemoveViews(source_panel, whole_panel ? kWholePanel : source_tab);
        if (source_panel->Hidden && source_leaf)
        {
            if (source_leaf->Parent)
            {
                ZUIDockCollapseLeaf(source_manager->DockTree, source_leaf);
            }
            else
            {
                ZUIDockSetLeafKey(source_manager->DockTree, source_leaf, 0);
                source_leaf->IsCentral            = false;
                source_leaf->AutoHideTabBar       = false;
                source_manager->DockTree->Focused = nullptr;
            }
        }
        source_manager->Drag            = {};
        target_manager->FocusedPanelIdx = static_cast<uint32_t>(destination - target_manager->Panels);
        source_manager->LayoutDirty     = true;
        target_manager->LayoutDirty     = true;
        return ZUIWorkspaceMoveResult::Success;
    }
} // namespace ZEngine::UI
