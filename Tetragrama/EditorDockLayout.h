#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/UI/ZUIDockWorkspace.h>
#include <span>

using ZEngine::Core::Containers::FixedArray;

namespace ZEngine::Core::VFS
{
    struct IVFSContext;
}

namespace Tetragrama
{
    inline constexpr size_t EditorFloatingDockHostLimit = 3;

    struct DockWindowGeometry
    {
        int  X                                           = 0;
        int  Y                                           = 0;
        int  Width                                       = 0;
        int  Height                                      = 0;

        bool operator==(const DockWindowGeometry&) const = default;
    };

    struct DockWindowInsets
    {
        int Left   = 0;
        int Top    = 0;
        int Right  = 0;
        int Bottom = 0;
    };

    // Work areas are in client-coordinate units, primary first.
    [[nodiscard]] DockWindowGeometry FitDockWindowToWorkAreas(DockWindowGeometry geometry, DockWindowInsets frame, std::span<const DockWindowGeometry> work_areas, bool preserve_reachable_title);

    struct DockReturnPlacement
    {
        uint64_t                 ViewKey      = 0;
        uint64_t                 Dock         = 0;
        uint64_t                 Neighbor     = 0;
        uint32_t                 Tab          = 0;
        float                    Share        = 0.5f;
        ZEngine::UI::ZUIDropZone Zone         = ZEngine::UI::ZUIDropZone::Left;
        bool                     Closeable    = false;
        uint64_t                 NeighborLast = 0;
    };

    struct DockHostLayout
    {
        static constexpr size_t MaxNodes = 2 * ZEngine::UI::kMaxPanels - 1;

        struct Node
        {
            uint64_t             Dock         = 0;
            int                  Parent       = -1;
            float                Fraction     = 1.f;
            ZEngine::UI::ZUIAxis Axis         = ZEngine::UI::ZUIAxis::X;
            bool                 Central      = false;
            bool                 AutoHideTabs = false;
        };

        struct Tab
        {
            uint64_t View    = 0;
            bool     Visible = false;
        };

        struct Panel
        {
            uint64_t                                       Dock     = 0;
            uint32_t                                       Active   = 0;
            bool                                           Hidden   = false;
            uint32_t                                       TabCount = 0;
            FixedArray<Tab, ZEngine::UI::kMaxTabsPerPanel> Tabs     = {};
        };

        DockWindowGeometry                         Geometry   = {};
        FixedArray<Node, MaxNodes>                 Nodes      = {};
        FixedArray<Panel, ZEngine::UI::kMaxPanels> Panels     = {};
        uint32_t                                   NodeCount  = 0;
        uint32_t                                   PanelCount = 0;
    };

    struct EditorDockLayout
    {
        FixedArray<DockHostLayout, EditorFloatingDockHostLimit + 1> Hosts            = {}; // Main first.
        FixedArray<DockReturnPlacement, ZEngine::UI::kMaxPanels>    ReturnPlacements = {};
        uint32_t                                                    HostCount        = 0;

        static bool                                                 Available(ZEngine::Core::VFS::IVFSContext& vfs);
        // An explicitly named new built-in may be absent from an older workspace.
        bool                                                        Read(ZEngine::Core::VFS::IVFSContext& vfs, std::span<ZEngine::UI::ZUIPanelView* const> views, uint64_t optional_new_view = 0);
        bool                                                        Write(ZEngine::Core::VFS::IVFSContext& vfs) const;
    };

    bool CaptureDockHost(const ZEngine::UI::ZUIPanelManager& manager, DockHostLayout& output);

    // Allocates replacement nodes in the existing tree's pool. Until Apply,
    // the manager and shared view visibility are untouched.
    struct PreparedDockHost
    {
        ~PreparedDockHost();
        PreparedDockHost()                                   = default;
        PreparedDockHost(const PreparedDockHost&)            = delete;
        PreparedDockHost& operator=(const PreparedDockHost&) = delete;

        bool              Prepare(ZEngine::UI::ZUIPanelManager& manager, const DockHostLayout& layout, std::span<ZEngine::UI::ZUIPanelView* const> views);
        void              Apply();

    private:
        ZEngine::UI::ZUIPanelManager*                              m_manager = nullptr;
        ZEngine::UI::ZUIDockNode*                                  m_root    = nullptr;
        const DockHostLayout*                                      m_layout  = nullptr;
        FixedArray<ZEngine::UI::ZUIPanel, ZEngine::UI::kMaxPanels> m_panels  = {};
    };
} // namespace Tetragrama
