#include <Tetragrama/EditorDockLayout.h>
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Core/VFS/IVFSContext.h>
#include <ZEngine/Core/VFS/VFSFileIO.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

using ZEngine::Core::Containers::FixedArray;

using namespace ZEngine::UI;
using namespace ZEngine::Core::VFS;
using nlohmann::json;

namespace Tetragrama
{
    static constexpr char   SettingsPath[] = "/ZodiacEngine/Settings";
    static constexpr char   LayoutPath[]   = "/ZodiacEngine/Settings/zui_workspace.json";
    static constexpr size_t MaxLayoutBytes = 64 * 1024;

    DockWindowGeometry      FitDockWindowToWorkAreas(DockWindowGeometry geometry, DockWindowInsets frame, std::span<const DockWindowGeometry> work_areas, bool preserve_reachable_title)
    {
        if (geometry.Width <= 0 || geometry.Height <= 0)
        {
            return geometry;
        }

        const int64_t             left         = std::max(0, frame.Left);
        const int64_t             top          = std::max(0, frame.Top);
        const int64_t             right        = std::max(0, frame.Right);
        const int64_t             bottom       = std::max(0, frame.Bottom);
        const auto                overlap      = [](int64_t a, int64_t a_length, int64_t b, int64_t b_length) { return std::max<int64_t>(0, std::min(a + a_length, b + b_length) - std::max(a, b)); };

        const DockWindowGeometry* best         = nullptr;
        int64_t                   best_overlap = -1;
        for (const auto& area : work_areas)
        {
            if (area.Width <= 0 || area.Height <= 0)
            {
                continue;
            }
            const auto common_width = overlap(geometry.X, geometry.Width, area.X, area.Width);
            if (preserve_reachable_title)
            {
                // A decorated window's position starts below the title bar.
                // Frameless hosts use their top row for workspace controls.
                const auto title_height = top ? top : std::min(geometry.Height, 24);
                const auto common_title = overlap(int64_t{geometry.Y} - top, title_height, area.Y, area.Height);
                if (common_width >= std::min({geometry.Width, area.Width, 120}) && common_title >= std::min<int64_t>({title_height, area.Height, 16}))
                {
                    return geometry;
                }
            }
            const auto common_area = common_width * overlap(geometry.Y, geometry.Height, area.Y, area.Height);
            if (common_area > best_overlap)
            {
                best         = &area;
                best_overlap = common_area;
            }
        }

        if (best)
        {
            geometry.Width      = static_cast<int>(std::min<int64_t>(geometry.Width, std::max<int64_t>(1, best->Width - left - right)));
            geometry.Height     = static_cast<int>(std::min<int64_t>(geometry.Height, std::max<int64_t>(1, best->Height - top - bottom)));

            const int64_t min_x = int64_t{best->X} + left;
            const int64_t min_y = int64_t{best->Y} + top;
            const auto    max_x = std::max(min_x, int64_t{best->X} + best->Width - right - geometry.Width);
            const auto    max_y = std::max(min_y, int64_t{best->Y} + best->Height - bottom - geometry.Height);
            const auto    place = [best_overlap](int position, int64_t lo, int64_t hi) {
                const auto fit = best_overlap > 0 ? std::clamp<int64_t>(position, lo, hi) : lo + (hi - lo) / 2;
                return static_cast<int>(std::clamp<int64_t>(fit, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
            };
            geometry.X = place(geometry.X, min_x, max_x);
            geometry.Y = place(geometry.Y, min_y, max_y);
        }
        return geometry;
    }

    static ZUIPanelView* FindDockView(std::span<ZUIPanelView* const> views, uint64_t key)
    {
        const auto found = std::find_if(views.begin(), views.end(), [key](const auto* view) { return ZUIDockWorkspace::ViewKey(view) == key; });
        return found == views.end() ? nullptr : *found;
    }

    static bool CaptureDockNode(const ZUIDockNode& node, int parent, DockHostLayout& output)
    {
        if (output.NodeCount >= output.Nodes.size())
        {
            return false;
        }
        const auto index    = output.NodeCount++;
        float      fraction = node.PctOfParent;
        if (node.Parent && node.SizePx > 0.f)
        {
            const float total = node.Parent->First->SizePx + node.Parent->Last->SizePx;
            if (total > 0.f)
            {
                fraction = node.SizePx / total;
            }
        }
        output.Nodes[index] = {node.ContentKey, parent, fraction, node.SplitAxis, node.IsCentral, node.AutoHideTabBar};
        for (auto* child = node.First; child; child = child->Next)
        {
            if (!CaptureDockNode(*child, static_cast<int>(index), output))
            {
                return false;
            }
        }
        return true;
    }

    bool CaptureDockHost(const ZUIPanelManager& manager, DockHostLayout& output)
    {
        output.NodeCount  = 0;
        output.PanelCount = 0;
        if (!manager.DockTree || !manager.DockTree->Root || !CaptureDockNode(*manager.DockTree->Root, -1, output))
        {
            return false;
        }
        for (uint32_t i = 0; i < manager.PanelCount; ++i)
        {
            const auto& panel = manager.Panels[i];
            if (!panel.ViewCount)
            {
                continue;
            }
            auto& saved = output.Panels[output.PanelCount++];
            saved       = {.Dock = panel.DockKey, .Active = panel.ActiveTab, .Hidden = panel.Hidden, .TabCount = panel.ViewCount};
            for (uint32_t j = 0; j < panel.ViewCount; ++j)
            {
                auto* view    = panel.Views[j];
                saved.Tabs[j] = {ZUIDockWorkspace::ViewKey(view), view->Visible};
            }
        }
        return true;
    }

    bool EditorDockLayout::Available(IVFSContext& vfs)
    {
        const auto path = VFSPath::Parse(SettingsPath);
        if (path.Failed())
        {
            return false;
        }
        const auto info = vfs.Stat(path.Value());
        return info.Succeeded() && info.Value().IsDirectory;
    }

    bool EditorDockLayout::Write(IVFSContext& vfs) const
    {
        auto hosts = json::array();
        for (uint32_t i = 0; i < HostCount; ++i)
        {
            const auto& host   = Hosts[i];
            auto        nodes  = json::array();
            auto        panels = json::array();
            for (uint32_t j = 0; j < host.NodeCount; ++j)
            {
                const auto& node = host.Nodes[j];
                nodes.push_back({node.Parent, node.Dock, static_cast<int>(node.Axis), node.Fraction, node.Central, node.AutoHideTabs});
            }
            for (uint32_t j = 0; j < host.PanelCount; ++j)
            {
                const auto& panel = host.Panels[j];
                auto        tabs  = json::array();
                for (uint32_t k = 0; k < panel.TabCount; ++k)
                {
                    const auto& tab = panel.Tabs[k];
                    tabs.push_back({tab.View, tab.Visible});
                }
                panels.push_back({panel.Dock, panel.Active, panel.Hidden, std::move(tabs)});
            }
            const auto& geometry = host.Geometry;
            hosts.push_back({
                {"geometry", {geometry.X, geometry.Y, geometry.Width, geometry.Height}},
                {   "nodes",                                          std::move(nodes)},
                {  "panels",                                         std::move(panels)}
            });
        }
        auto returns = json::array();
        for (const auto& placement : ReturnPlacements)
        {
            if (placement.ViewKey)
            {
                returns.push_back({placement.ViewKey, placement.Dock, placement.Neighbor, placement.Tab, placement.Share, static_cast<int>(placement.Zone), placement.Closeable, placement.NeighborLast});
            }
        }
        const auto bytes =
            json{
            {"version",                  6},
            {  "hosts",   std::move(hosts)},
            { "return", std::move(returns)}
        }
                .dump();
        const auto path = VFSPath::Parse(LayoutPath);
        return path.Succeeded() && bytes.size() <= MaxLayoutBytes && WriteFileAtomically(vfs, path.Value(), {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()}).Succeeded();
    }

    static bool ReadInteger(const json& input, int& output, int min, int max)
    {
        if (!input.is_number_integer())
        {
            return false;
        }
        if (input.is_number_unsigned() && (max < 0 || input.get<uint64_t>() > static_cast<uint64_t>(max)))
        {
            return false;
        }
        const auto value = input.get<int64_t>();
        if (value < min || value > max)
        {
            return false;
        }
        output = static_cast<int>(value);
        return true;
    }

    static bool ReadHost(const json& input, DockHostLayout& host)
    {
        const auto& geometry = input.at("geometry");
        const auto& nodes    = input.at("nodes");
        const auto& panels   = input.at("panels");
        if (!geometry.is_array() || geometry.size() != 4 || !ReadInteger(geometry[0], host.Geometry.X, -100000, 100000) || !ReadInteger(geometry[1], host.Geometry.Y, -100000, 100000) || !ReadInteger(geometry[2], host.Geometry.Width, 0, 32768) || !ReadInteger(geometry[3], host.Geometry.Height, 0, 32768) || !nodes.is_array() || nodes.empty() || nodes.size() > host.Nodes.size() || !panels.is_array() || panels.empty() || panels.size() > host.Panels.size())
        {
            return false;
        }

        FixedArray<uint8_t, DockHostLayout::MaxNodes> children = {};
        for (const auto& row : nodes)
        {
            auto&      node  = host.Nodes[host.NodeCount];
            int        axis  = 0;
            const auto index = static_cast<int>(host.NodeCount);
            if (!row.is_array() || row.size() != 6 || !ReadInteger(row[0], node.Parent, index ? 0 : -1, index - 1) || !row[1].is_number_unsigned() || !ReadInteger(row[2], axis, 0, 1) || !row[3].is_number() || !row[4].is_boolean() || !row[5].is_boolean())
            {
                return false;
            }
            node.Dock         = row[1].get<uint64_t>();
            node.Axis         = static_cast<ZUIAxis>(axis);
            node.Fraction     = row[3].get<float>();
            node.Central      = row[4].get<bool>();
            node.AutoHideTabs = row[5].get<bool>();
            if (!std::isfinite(node.Fraction) || node.Fraction <= 0.f || node.Fraction > 1.f || (node.Parent >= 0 && ++children[node.Parent] > 2))
            {
                return false;
            }
            ++host.NodeCount;
        }

        for (const auto& row : panels)
        {
            auto& panel  = host.Panels[host.PanelCount];
            int   active = 0;
            if (!row.is_array() || row.size() != 4 || !row[0].is_number_unsigned() || !row[0].get<uint64_t>() || !row[2].is_boolean() || !row[3].is_array() || row[3].empty() || row[3].size() > panel.Tabs.size() || !ReadInteger(row[1], active, 0, static_cast<int>(row[3].size()) - 1))
            {
                return false;
            }
            panel.Dock   = row[0].get<uint64_t>();
            panel.Active = static_cast<uint32_t>(active);
            panel.Hidden = row[2].get<bool>();
            if (std::any_of(host.Panels.begin(), host.Panels.begin() + host.PanelCount, [&](const auto& old) { return old.Dock == panel.Dock; }))
            {
                return false;
            }
            for (const auto& tab : row[3])
            {
                if (!tab.is_array() || tab.size() != 2 || !tab[0].is_number_unsigned() || !tab[0].get<uint64_t>() || !tab[1].is_boolean())
                {
                    return false;
                }
                panel.Tabs[panel.TabCount++] = {tab[0].get<uint64_t>(), tab[1].get<bool>()};
            }
            if (!panel.Hidden && !panel.Tabs[panel.Active].Visible)
            {
                return false;
            }
            ++host.PanelCount;
        }
        for (uint32_t i = 0; i < host.NodeCount; ++i)
        {
            const auto key = host.Nodes[i].Dock;
            if (children[i] == 1 || (key && children[i]) || (!key && !children[i]) || (key && std::none_of(host.Panels.begin(), host.Panels.begin() + host.PanelCount, [key](const auto& panel) { return panel.Dock == key && !panel.Hidden; })))
            {
                return false;
            }
        }
        for (uint32_t i = 0; i < host.PanelCount; ++i)
        {
            const auto& panel  = host.Panels[i];
            const auto  leaves = std::count_if(host.Nodes.begin(), host.Nodes.begin() + host.NodeCount, [&](const auto& node) { return node.Dock == panel.Dock; });
            if (leaves != (panel.Hidden ? 0 : 1))
            {
                return false;
            }
        }
        return true;
    }

    bool EditorDockLayout::Read(IVFSContext& vfs, std::span<ZUIPanelView* const> views, uint64_t optional_new_view)
    {
        const auto path = VFSPath::Parse(LayoutPath);
        if (path.Failed())
        {
            return false;
        }
        auto opened = vfs.Open(path.Value(), VFSOpenFlags::Read);
        if (opened.Failed())
        {
            return false;
        }
        auto*      file = opened.Value();
        const auto size = file->Size();
        if (size.Failed() || size.Value() > MaxLayoutBytes)
        {
            (void) vfs.CloseChecked(file);
            return false;
        }
        std::string bytes(static_cast<size_t>(size.Value()), '\0');
        const auto  read   = file->ReadAll({reinterpret_cast<uint8_t*>(bytes.data()), bytes.size()});
        const auto  closed = vfs.CloseChecked(file);
        if (read.Failed() || closed.Failed() || read.Value() != bytes.size() || views.size() > ReturnPlacements.size())
        {
            return false;
        }

        try
        {
            struct LayoutTooDeep
            {
            };
            const auto data = json::parse(
                bytes,
                [](int depth, json::parse_event_t, json&) {
                    if (depth > 12)
                    {
                        throw LayoutTooDeep{};
                    }
                    return true;
                },
                false);
            if (!data.is_object() || (data.at("version") != 5 && data.at("version") != 6))
            {
                return false;
            }
            const bool  has_subtree_hints = data.at("version") == 6;
            const auto& hosts             = data.at("hosts");
            const auto& returns           = data.at("return");
            if (!hosts.is_array() || hosts.empty() || hosts.size() > Hosts.size() || !returns.is_array() || returns.size() > ReturnPlacements.size())
            {
                return false;
            }

            FixedArray<size_t, ZEngine::UI::kMaxPanels> assigned_hosts = {};
            std::fill(assigned_hosts.begin(), assigned_hosts.end(), Hosts.size());
            for (const auto& input : hosts)
            {
                auto& host = Hosts[HostCount];
                if (!ReadHost(input, host) || (HostCount && (!host.Geometry.Width || !host.Geometry.Height)))
                {
                    return false;
                }
                for (uint32_t i = 0; i < host.PanelCount; ++i)
                {
                    for (uint32_t j = 0; j < host.Panels[i].TabCount; ++j)
                    {
                        const auto  key   = host.Panels[i].Tabs[j].View;
                        const auto* view  = FindDockView(views, key);
                        const auto  index = static_cast<size_t>(std::find(views.begin(), views.end(), view) - views.begin());
                        if (!view || (HostCount != 0 && !view->Detachable) || assigned_hosts[index] != Hosts.size())
                        {
                            return false;
                        }
                        assigned_hosts[index] = HostCount;
                    }
                }
                ++HostCount;
            }

            size_t index = 0;
            for (const auto& row : returns)
            {
                int tab = 0, zone = 0;
                if (!row.is_array() || row.size() != (has_subtree_hints ? 8u : 7u) || (has_subtree_hints && !row[7].is_number_unsigned()) || !row[0].is_number_unsigned() || !row[1].is_number_unsigned() || !row[2].is_number_unsigned() || !ReadInteger(row[3], tab, 0, kMaxTabsPerPanel - 1) || !row[4].is_number() || !ReadInteger(row[5], zone, static_cast<int>(ZUIDropZone::Left), static_cast<int>(ZUIDropZone::Bottom)) || !row[6].is_boolean())
                {
                    return false;
                }
                auto& placement = ReturnPlacements[index++];
                placement       = {row[0].get<uint64_t>(), row[1].get<uint64_t>(), row[2].get<uint64_t>(), static_cast<uint32_t>(tab), row[4].get<float>(), static_cast<ZUIDropZone>(zone), row[6].get<bool>(), has_subtree_hints ? row[7].get<uint64_t>() : 0};
                if (!FindDockView(views, placement.ViewKey) || !placement.Dock || !std::isfinite(placement.Share) || placement.Share <= 0.f || placement.Share >= 1.f)
                {
                    return false;
                }
            }
            for (size_t i = 0; i < views.size(); ++i)
            {
                const auto key   = ZUIDockWorkspace::ViewKey(views[i]);
                const auto count = std::count_if(ReturnPlacements.begin(), ReturnPlacements.end(), [key](const auto& placement) { return placement.ViewKey == key; });
                if (assigned_hosts[i] >= HostCount && key == optional_new_view && count == 0)
                {
                    // Older workspace snapshots predate this built-in. Preserve
                    // their existing layout and attach the new view hidden.
                    auto& main  = Hosts[0];
                    auto* panel = std::find_if(main.Panels.begin(), main.Panels.begin() + main.PanelCount, [](const auto& candidate) { return !candidate.Hidden && candidate.TabCount < candidate.Tabs.size(); });
                    if (panel == main.Panels.begin() + main.PanelCount)
                    {
                        panel = std::find_if(main.Panels.begin(), main.Panels.begin() + main.PanelCount, [](const auto& candidate) { return candidate.TabCount < candidate.Tabs.size(); });
                    }
                    if (panel == main.Panels.begin() + main.PanelCount)
                    {
                        if (main.PanelCount >= main.Panels.size())
                        {
                            return false;
                        }
                        // Hidden panels have no tree node, preserving every
                        // existing split while keeping the new view reopenable.
                        uint64_t dock = key;
                        while (!dock || std::any_of(main.Panels.begin(), main.Panels.begin() + main.PanelCount, [dock](const auto& candidate) { return candidate.Dock == dock; }) || std::any_of(main.Nodes.begin(), main.Nodes.begin() + main.NodeCount, [dock](const auto& candidate) { return candidate.Dock == dock; }))
                        {
                            ++dock;
                        }
                        panel         = &main.Panels[main.PanelCount++];
                        *panel        = {};
                        panel->Dock   = dock;
                        panel->Hidden = true;
                    }
                    panel->Tabs[panel->TabCount++] = {key, false};
                    assigned_hosts[i]              = 0;
                }
                if (assigned_hosts[i] >= HostCount || count != (assigned_hosts[i] ? 1 : 0))
                {
                    return false;
                }
            }
            return true;
        }
        catch (const json::exception&)
        {
            return false;
        }
        catch (...)
        {
            return false;
        }
    }

    PreparedDockHost::~PreparedDockHost()
    {
        if (m_root)
        {
            ZUIDockReleaseSubtree(m_manager->DockTree, m_root);
        }
    }

    bool PreparedDockHost::Prepare(ZUIPanelManager& manager, const DockHostLayout& layout, std::span<ZUIPanelView* const> views)
    {
        if (!manager.DockTree || !layout.NodeCount || m_root)
        {
            return false;
        }
        for (uint32_t i = 0; i < layout.PanelCount; ++i)
        {
            const auto& saved = layout.Panels[i];
            auto&       panel = m_panels[i];
            panel.DockKey     = saved.Dock;
            panel.ActiveTab   = saved.Active;
            panel.Hidden      = saved.Hidden;
            panel.ViewCount   = saved.TabCount;
            for (uint32_t j = 0; j < saved.TabCount; ++j)
            {
                panel.Views[j] = FindDockView(views, saved.Tabs[j].View);
                if (!panel.Views[j])
                {
                    return false;
                }
            }
        }
        m_manager                                                = &manager;
        m_layout                                                 = &layout;
        FixedArray<ZUIDockNode*, DockHostLayout::MaxNodes> nodes = {};
        for (uint32_t i = 0; i < layout.NodeCount; ++i)
        {
            auto* node = ZUIDockAllocNode(manager.DockTree);
            if (!node)
            {
                return false;
            }
            nodes[i]             = node;
            const auto& saved    = layout.Nodes[i];
            node->ContentKey     = saved.Dock;
            node->IsCentral      = saved.Central;
            node->AutoHideTabBar = saved.AutoHideTabs;
            node->SplitAxis      = saved.Axis;
            node->PctOfParent    = saved.Fraction;
            if (saved.Parent < 0)
            {
                m_root = node;
                continue;
            }
            auto* parent = nodes[saved.Parent];
            node->Parent = parent;
            node->Prev   = parent->Last;
            if (parent->Last)
            {
                parent->Last->Next = node;
            }
            else
            {
                parent->First = node;
            }
            parent->Last = node;
            ++parent->ChildCount;
        }
        return true;
    }

    void PreparedDockHost::Apply()
    {
        auto* tree = m_manager->DockTree;
        ZUIDockReleaseSubtree(tree, tree->Root);
        tree->Root    = m_root;
        tree->Focused = nullptr;
        ++tree->Revision;
        m_root = nullptr;
        std::copy(m_panels.begin(), m_panels.end(), m_manager->Panels);
        m_manager->PanelCount        = m_layout->PanelCount;
        m_manager->FocusedPanelIdx   = 0;
        m_manager->PendingCloseCount = 0;
        m_manager->Drag              = {};
        m_manager->LayoutDirty       = false;
        for (uint32_t i = 0; i < m_layout->PanelCount; ++i)
        {
            for (uint32_t j = 0; j < m_layout->Panels[i].TabCount; ++j)
            {
                m_manager->Panels[i].Views[j]->Visible = m_layout->Panels[i].Tabs[j].Visible;
            }
        }
    }
} // namespace Tetragrama
