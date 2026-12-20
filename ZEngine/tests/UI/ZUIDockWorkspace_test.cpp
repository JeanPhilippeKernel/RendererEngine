#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/UI/ZUIDockWorkspace.h>
#include <gtest/gtest.h>
#include <memory>

using ZEngine::UI::ZUIDockFindLeaf;
using ZEngine::UI::ZUIDockSplitH;
using ZEngine::UI::ZUIDockWorkspace;
using ZEngine::UI::ZUIDropZone;
using ZEngine::UI::ZUIPanelManager;
using ZEngine::UI::ZUIPanelView;
using ZEngine::UI::ZUIWorkspaceHostId;
using ZEngine::UI::ZUIWorkspaceMoveResult;
using ZEngine::UI::ZUIWorkspacePanelId;
using ZEngine::UI::ZUIWorkspaceTarget;
using ZEngine::UI::ZUIWorkspaceViewLocation;

struct WorkspaceTestView : ZUIPanelView
{
    WorkspaceTestView(cstring title, uint64_t key)
    {
        Title = title;
        Key   = key;
    }
    void BuildContent(ZEngine::UI::ZUIContext*, float[4]) override {}
};

class ZUIDockWorkspaceTest : public testing::Test
{
protected:
    ZEngine::Core::Memory::MemoryManager Memory    = {};
    ZUIPanelManager                      Main      = {};
    ZUIPanelManager                      Other     = {};
    ZUIPanelManager                      Empty     = {};
    ZUIDockWorkspace                     Workspace = {};
    ZUIWorkspaceHostId                   MainHost  = {};
    ZUIWorkspaceHostId                   OtherHost = {};
    ZUIWorkspaceHostId                   EmptyHost = {};
    WorkspaceTestView                    First{"First", 101};
    WorkspaceTestView                    Second{"Second", 102};
    WorkspaceTestView                    Hidden{"Hidden", 103};
    WorkspaceTestView                    Destination{"Destination", 201};

    void                                 SetUp() override
    {
        Memory.Initialize(ZMega(8), {});
        Main.Init(&Memory.MainArena);
        Other.Init(&Memory.MainArena);
        Empty.Init(&Memory.MainArena);
        Hidden.Visible                  = false;
        Main.DockTree->Root->ContentKey = 10;
        auto* source                    = Main.AddPanel(10);
        Main.AddView(source, &First);
        Main.AddView(source, &Second);
        Main.AddView(source, &Hidden);
        source->ActiveTab                = 1;
        Other.DockTree->Root->ContentKey = 20;
        Other.AddView(Other.AddPanel(20), &Destination);
        ASSERT_TRUE(Workspace.AddHost(&Main, &MainHost));
        ASSERT_TRUE(Workspace.AddHost(&Other, &OtherHost));
        ASSERT_TRUE(Workspace.AddHost(&Empty, &EmptyHost));
    }

    ZUIWorkspacePanelId Panel(ZUIWorkspaceHostId host, uint64_t key)
    {
        ZUIWorkspacePanelId result = {};
        EXPECT_TRUE(Workspace.CapturePanel(host, key, &result));
        return result;
    }

    ZUIWorkspaceTarget EmptyTarget(ZUIWorkspaceHostId host)
    {
        ZUIWorkspaceTarget target = {};
        EXPECT_TRUE(Workspace.CaptureEmptyHost(host, &target.Panel));
        return target;
    }
};

TEST_F(ZUIDockWorkspaceTest, MovesATabToAnEmptyHostAndBackWithoutDuplicatingIt)
{
    ZUIWorkspaceViewLocation location = {};
    ASSERT_TRUE(Workspace.FindView(Second.Key, &location));
    EXPECT_EQ(location.Host.Generation, MainHost.Generation);
    EXPECT_EQ(location.Host.Slot, MainHost.Slot);
    EXPECT_EQ(location.DockKey, 10u);
    const auto source = Panel(MainHost, 10);
    EXPECT_EQ(Workspace.Move(source, Second.Key, false, EmptyTarget(EmptyHost)), ZUIWorkspaceMoveResult::Success);
    auto* original = Main.FindPanel(10);
    ASSERT_NE(original, nullptr);
    ASSERT_EQ(original->ViewCount, 2u);
    EXPECT_EQ(original->Views[0], &First);
    EXPECT_EQ(original->Views[1], &Hidden);
    auto* moved = Empty.FindPanel(Empty.DockTree->Root->ContentKey);
    ASSERT_NE(moved, nullptr);
    ASSERT_EQ(moved->ViewCount, 1u);
    EXPECT_EQ(moved->Views[0], &Second);
    ASSERT_TRUE(Workspace.FindView(Second.Key, &location));
    EXPECT_EQ(location.Host.Generation, EmptyHost.Generation);
    EXPECT_EQ(location.Host.Slot, EmptyHost.Slot);
    EXPECT_EQ(location.DockKey, moved->DockKey);
    EXPECT_FALSE(Workspace.RemoveHost(EmptyHost));

    ZUIWorkspaceTarget destination = {};
    destination.Panel              = Panel(MainHost, 10);
    destination.InsertAt           = 1;
    EXPECT_EQ(Workspace.Move(Panel(EmptyHost, moved->DockKey), Second.Key, false, destination), ZUIWorkspaceMoveResult::Success);
    ASSERT_EQ(original->ViewCount, 3u);
    EXPECT_EQ(original->Views[0], &First);
    EXPECT_EQ(original->Views[1], &Second);
    EXPECT_EQ(original->Views[2], &Hidden);
    EXPECT_EQ(Empty.DockTree->Root->ContentKey, 0u);
    EXPECT_TRUE(Workspace.RemoveHost(EmptyHost));
}

TEST_F(ZUIDockWorkspaceTest, NonDetachableViewCannotMoveToAnotherHostAloneOrInAGroup)
{
    Hidden.Detachable = false;
    const auto source = Panel(MainHost, 10);
    const auto target = EmptyTarget(EmptyHost);
    EXPECT_EQ(Workspace.CanMove(source, 0, true, target), ZUIWorkspaceMoveResult::InvalidView);
    EXPECT_EQ(Workspace.Move(source, 0, true, target), ZUIWorkspaceMoveResult::InvalidView);
    EXPECT_EQ(Empty.PanelCount, 0u);
    ASSERT_EQ(Main.FindPanel(10)->ViewCount, 3u);

    Second.Detachable = false;
    EXPECT_EQ(Workspace.CanMove(source, Second.Key, false, target), ZUIWorkspaceMoveResult::InvalidView);
    EXPECT_EQ(Workspace.Move(source, First.Key, false, target), ZUIWorkspaceMoveResult::Success);
}

TEST_F(ZUIDockWorkspaceTest, RestoresASplitBesideTheWholeNeighborSubtree)
{
    WorkspaceTestView bottom{"Bottom", 202};
    auto*             retained = Other.DockTree->Root;
    ASSERT_NE(ZEngine::UI::ZUIDockSplitV(Other.DockTree, retained, 0.4f, 20, 21), nullptr);
    Other.AddView(Other.AddPanel(21), &bottom);
    auto*              top_leaf    = retained->First;
    auto*              bottom_leaf = retained->Last;

    ZUIWorkspaceTarget target      = {};
    target.Panel                   = Panel(OtherHost, 20);
    target.Zone                    = ZUIDropZone::Right;
    target.SplitLastDockKey        = 21;
    target.SplitShare              = 0.25f;
    ASSERT_EQ(Workspace.Move(Panel(MainHost, 10), 0, true, target), ZUIWorkspaceMoveResult::Success);

    auto* root = Other.DockTree->Root;
    ASSERT_EQ(root->First, retained);
    EXPECT_EQ(retained->First, top_leaf);
    EXPECT_EQ(retained->Last, bottom_leaf);
    EXPECT_FLOAT_EQ(retained->PctOfParent, 0.75f);
    EXPECT_FLOAT_EQ(root->Last->PctOfParent, 0.25f);
    const float rect[] = {0.f, 0.f, 800.f, 600.f};
    ZEngine::UI::ZUIDockLayout(Other.DockTree, rect);
    EXPECT_FLOAT_EQ(root->Last->RectMin[0], 600.f);
    EXPECT_FLOAT_EQ(root->Last->RectMin[1], 0.f);
    EXPECT_FLOAT_EQ(root->Last->RectMax[1], 600.f);
    EXPECT_FLOAT_EQ(top_leaf->RectMax[1], 240.f);
}

TEST_F(ZUIDockWorkspaceTest, WholePanelMovePreservesHiddenTabsAndActiveView)
{
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    target.InsertAt           = 0;
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), 0, true, target), ZUIWorkspaceMoveResult::Success);
    auto* destination = Other.FindPanel(20);
    ASSERT_EQ(destination->ViewCount, 4u);
    EXPECT_EQ(destination->Views[0], &First);
    EXPECT_EQ(destination->Views[1], &Second);
    EXPECT_EQ(destination->Views[2], &Hidden);
    EXPECT_EQ(destination->Views[3], &Destination);
    EXPECT_EQ(destination->ActiveTab, 1u);
    EXPECT_FALSE(Hidden.Visible);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 0u);
    EXPECT_EQ(Main.DockTree->Root->ContentKey, 0u);
}

TEST_F(ZUIDockWorkspaceTest, HiddenViewsCanBeReopenedAfterTheLastVisibleTabMoves)
{
    First.Visible = false;
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), Second.Key, false, EmptyTarget(EmptyHost)), ZUIWorkspaceMoveResult::Success);
    EXPECT_TRUE(Main.FindPanel(10)->Hidden);
    EXPECT_EQ(Main.DockTree->Root->ContentKey, 0u);
    ZUIWorkspaceViewLocation location = {};
    ASSERT_TRUE(Workspace.FindView(Hidden.Key, &location));
    EXPECT_EQ(location.Host.Slot, MainHost.Slot);
    EXPECT_TRUE(location.PanelHidden);
    Main.SetPanelVisible("Hidden", true, true);
    EXPECT_FALSE(Main.FindPanel(10)->Hidden);
    EXPECT_TRUE(Hidden.Visible);
    EXPECT_EQ(Main.DockTree->Root->ContentKey, 10u);
    EXPECT_EQ(Main.DockTree->Root->First, nullptr);
}

TEST_F(ZUIDockWorkspaceTest, FullDestinationRejectsTheEntireMove)
{
    WorkspaceTestView extra[] = {
        {"A", 300},
        {"B", 301},
        {"C", 302},
        {"D", 303},
        {"E", 304},
        {"F", 305},
        {"G", 306},
        {"H", 307},
        {"I", 308},
        {"J", 309},
        {"K", 310},
        {"L", 311},
        {"M", 312}
    };
    auto* destination = Other.FindPanel(20);
    for (auto& view : extra)
    {
        Other.AddView(destination, &view);
    }
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), 0, true, target), ZUIWorkspaceMoveResult::CapacityExceeded);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_EQ(destination->ViewCount, 14u);
    EXPECT_EQ(Main.DockTree->Root->ContentKey, 10u);
    EXPECT_FALSE(Main.LayoutDirty);
    EXPECT_FALSE(Other.LayoutDirty);
}

TEST_F(ZUIDockWorkspaceTest, ReusedHostSlotRejectsAnOldHandle)
{
    const auto stale      = EmptyHost;
    const auto old_target = EmptyTarget(stale);
    ASSERT_TRUE(Workspace.RemoveHost(stale));
    ZUIWorkspaceHostId replacement = {};
    ASSERT_TRUE(Workspace.AddHost(&Empty, &replacement));
    EXPECT_EQ(replacement.Slot, stale.Slot);
    EXPECT_NE(replacement.Generation, stale.Generation);
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), First.Key, false, old_target), ZUIWorkspaceMoveResult::InvalidHost);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_EQ(Empty.DockTree->Root->ContentKey, 0u);
}

TEST_F(ZUIDockWorkspaceTest, ReusingAnEmptyRootInvalidatesItsCapturedTarget)
{
    const auto stale_empty = EmptyTarget(EmptyHost);
    ASSERT_EQ(Workspace.Move(Panel(MainHost, 10), First.Key, false, stale_empty), ZUIWorkspaceMoveResult::Success);
    const auto         moved_key = Empty.DockTree->Root->ContentKey;
    ZUIWorkspaceTarget back      = {};
    back.Panel                   = Panel(MainHost, 10);
    ASSERT_EQ(Workspace.Move(Panel(EmptyHost, moved_key), First.Key, false, back), ZUIWorkspaceMoveResult::Success);
    ASSERT_EQ(Empty.DockTree->Root->ContentKey, 0u);
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), Second.Key, false, stale_empty), ZUIWorkspaceMoveResult::StaleTarget);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_EQ(Empty.DockTree->Root->ContentKey, 0u);
}

TEST_F(ZUIDockWorkspaceTest, ReplacedDestinationLeafRejectsTheCapturedTarget)
{
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    ASSERT_NE(ZUIDockSplitH(Other.DockTree, Other.DockTree->Root, .5f, 20, 21), nullptr);
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), First.Key, false, target), ZUIWorkspaceMoveResult::StaleTarget);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_EQ(Other.FindPanel(20)->ViewCount, 1u);
}

TEST_F(ZUIDockWorkspaceTest, ReplacedSourceLeafRejectsTheCapturedDrag)
{
    const auto source = Panel(MainHost, 10);
    ASSERT_NE(ZUIDockSplitH(Main.DockTree, Main.DockTree->Root, .5f, 10, 11), nullptr);
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    EXPECT_EQ(Workspace.Move(source, First.Key, false, target), ZUIWorkspaceMoveResult::StaleSource);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_EQ(Other.FindPanel(20)->ViewCount, 1u);
}

TEST_F(ZUIDockWorkspaceTest, ReparentedLeafRejectsTheCapturedDrag)
{
    ASSERT_NE(ZUIDockSplitH(Main.DockTree, Main.DockTree->Root, .5f, 10, 11), nullptr);
    const auto source  = Panel(MainHost, 10);
    auto*      sibling = ZUIDockFindLeaf(Main.DockTree, 11);
    ASSERT_NE(sibling, nullptr);
    ZEngine::UI::ZUIDockCollapseLeaf(Main.DockTree, sibling);
    ASSERT_EQ(Main.DockTree->Root->Generation, source.NodeGeneration);
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    EXPECT_EQ(Workspace.Move(source, First.Key, false, target), ZUIWorkspaceMoveResult::StaleSource);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
}

TEST_F(ZUIDockWorkspaceTest, ReinitializedHostTreeInvalidatesOldCaptures)
{
    const auto source = Panel(MainHost, 10);
    Main.Init(&Memory.MainArena);
    Main.DockTree->Root->ContentKey = 10;
    auto* panel                     = Main.AddPanel(10);
    Main.AddView(panel, &First);
    Main.AddView(panel, &Second);
    Main.AddView(panel, &Hidden);
    panel->ActiveTab = 1;
    EXPECT_EQ(Main.DockTree->Root->Generation, source.NodeGeneration);
    EXPECT_EQ(Main.DockTree->Revision, source.TreeRevision);
    EXPECT_NE(Main.DockTree->InstanceId, source.TreeInstance);
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    EXPECT_EQ(Workspace.Move(source, First.Key, false, target), ZUIWorkspaceMoveResult::StaleSource);
    EXPECT_EQ(panel->ViewCount, 3u);
}

TEST_F(ZUIDockWorkspaceTest, ChangedSourceOrDestinationTabsInvalidateCapturedMoves)
{
    const auto         source = Panel(MainHost, 10);
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    WorkspaceTestView replacement{"Replacement", First.Key};
    Main.FindPanel(10)->Views[0] = &replacement;
    EXPECT_EQ(Workspace.Move(source, First.Key, false, target), ZUIWorkspaceMoveResult::StaleSource);
    Main.FindPanel(10)->Views[0] = &First;
    WorkspaceTestView extra{"Extra", 202};
    Other.AddView(Other.FindPanel(20), &extra);
    EXPECT_EQ(Workspace.Move(source, First.Key, false, target), ZUIWorkspaceMoveResult::StaleTarget);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_EQ(Other.FindPanel(20)->ViewCount, 2u);
}

TEST_F(ZUIDockWorkspaceTest, ChangedTabPolicyAndUnrelatedDragDoNotCommit)
{
    const auto         source = Panel(MainHost, 10);
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    First.Chromeless          = true;
    EXPECT_EQ(Workspace.Move(source, First.Key, false, target), ZUIWorkspaceMoveResult::StaleSource);
    First.Chromeless    = false;
    Main.Drag.Active    = true;
    Main.Drag.SrcPanel  = Main.FindPanel(10);
    Main.Drag.SrcTabIdx = 1;
    EXPECT_EQ(Workspace.Move(source, First.Key, false, target), ZUIWorkspaceMoveResult::Busy);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_TRUE(Main.Drag.Active);
}

TEST_F(ZUIDockWorkspaceTest, ReplacingAViewAtTheSameAddressInvalidatesTheCapturedMove)
{
    alignas(WorkspaceTestView) unsigned char storage[sizeof(WorkspaceTestView)] = {};
    auto*                                    first                              = std::construct_at(reinterpret_cast<WorkspaceTestView*>(storage), "Transient", 999);
    Main.FindPanel(10)->Views[0]                                                = first;
    const auto         source                                                   = Panel(MainHost, 10);
    ZUIWorkspaceTarget target                                                   = {};
    target.Panel                                                                = Panel(OtherHost, 20);
    const auto old_instance                                                     = first->InstanceId();
    std::destroy_at(first);
    auto* replacement            = std::construct_at(reinterpret_cast<WorkspaceTestView*>(storage), "Transient", 999);
    Main.FindPanel(10)->Views[0] = replacement;
    EXPECT_NE(replacement->InstanceId(), old_instance);
    EXPECT_EQ(Workspace.Move(source, 999, false, target), ZUIWorkspaceMoveResult::StaleSource);
    Main.FindPanel(10)->Views[0] = &First;
    std::destroy_at(replacement);
}

TEST_F(ZUIDockWorkspaceTest, SplitMovesAViewAndPreservesTheExistingLeafPolicy)
{
    Other.DockTree->Root->IsCentral      = true;
    Other.DockTree->Root->AutoHideTabBar = true;
    ZUIWorkspaceTarget target            = {};
    target.Panel                         = Panel(OtherHost, 20);
    target.Zone                          = ZUIDropZone::Left;
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), First.Key, false, target), ZUIWorkspaceMoveResult::Success);
    auto* retained = ZUIDockFindLeaf(Other.DockTree, 20);
    ASSERT_NE(retained, nullptr);
    EXPECT_TRUE(retained->IsCentral);
    EXPECT_TRUE(retained->AutoHideTabBar);
    auto* inserted = Other.DockTree->Root->First;
    ASSERT_NE(inserted, nullptr);
    EXPECT_NE(inserted->ContentKey, 20u);
    EXPECT_FALSE(inserted->IsCentral);
    auto* moved = Other.FindPanel(inserted->ContentKey);
    ASSERT_NE(moved, nullptr);
    ASSERT_EQ(moved->ViewCount, 1u);
    EXPECT_EQ(moved->Views[0], &First);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 2u);
}

TEST_F(ZUIDockWorkspaceTest, WholePanelSplitCarriesItsChromePolicy)
{
    Main.DockTree->Root->IsCentral      = true;
    Main.DockTree->Root->AutoHideTabBar = true;
    ZUIWorkspaceTarget target           = {};
    target.Panel                        = Panel(OtherHost, 20);
    target.Zone                         = ZUIDropZone::Bottom;
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), 0, true, target), ZUIWorkspaceMoveResult::Success);
    auto* moved = Other.DockTree->Root->Last;
    ASSERT_NE(moved, nullptr);
    EXPECT_TRUE(moved->IsCentral);
    EXPECT_TRUE(moved->AutoHideTabBar);
    EXPECT_EQ(Other.FindPanel(moved->ContentKey)->ViewCount, 3u);
    EXPECT_EQ(Main.DockTree->Root->ContentKey, 0u);
    EXPECT_FALSE(Main.DockTree->Root->IsCentral);
}

TEST_F(ZUIDockWorkspaceTest, SplitAllocationFailureLeavesBothHostsUnchanged)
{
    alignas(16) unsigned char             storage[sizeof(ZEngine::UI::ZUIDockNode) + 16] = {};
    ZEngine::Core::Memory::ArenaAllocator limited                                        = {};
    ASSERT_TRUE(limited.InitializeBorrowed(storage, sizeof(storage), "WorkspaceAllocationFailure"));
    auto* tree                = Other.DockTree;
    auto* original_arena      = tree->Arena;
    auto* original_free       = tree->FreeNodes;
    tree->Arena               = &limited;
    tree->FreeNodes           = nullptr;
    ZUIWorkspaceTarget target = {};
    target.Panel              = Panel(OtherHost, 20);
    target.Zone               = ZUIDropZone::Right;
    const auto sequence       = Other.DragKeySeq;
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), First.Key, false, target), ZUIWorkspaceMoveResult::AllocationFailed);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_EQ(Other.FindPanel(20)->ViewCount, 1u);
    EXPECT_EQ(Other.PanelCount, 1u);
    EXPECT_EQ(Other.DragKeySeq, sequence);
    EXPECT_EQ(tree->Root->First, nullptr);
    EXPECT_EQ(tree->Root->ContentKey, 20u);
    tree->Arena     = original_arena;
    tree->FreeNodes = original_free;
}

TEST_F(ZUIDockWorkspaceTest, DuplicateViewIdentityAndPendingCloseRejectMoves)
{
    ZUIWorkspaceTarget target         = {};
    target.Panel                      = Panel(OtherHost, 20);
    Destination.Key                   = First.Key;
    ZUIWorkspaceViewLocation location = {};
    EXPECT_FALSE(Workspace.FindView(First.Key, &location));
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), First.Key, false, target), ZUIWorkspaceMoveResult::DuplicateView);
    Destination.Key          = 201;
    Main.PendingCloseKeys[0] = 10;
    Main.PendingCloseCount   = 1;
    EXPECT_EQ(Workspace.Move(Panel(MainHost, 10), First.Key, false, target), ZUIWorkspaceMoveResult::Busy);
    EXPECT_EQ(Main.FindPanel(10)->ViewCount, 3u);
    EXPECT_EQ(Other.FindPanel(20)->ViewCount, 1u);
}

TEST_F(ZUIDockWorkspaceTest, HostRegistrationRejectsDuplicateViewIdentity)
{
    ZUIPanelManager duplicate = {};
    duplicate.Init(&Memory.MainArena);
    duplicate.DockTree->Root->ContentKey = 40;
    WorkspaceTestView view{"Other name", First.Key};
    duplicate.AddView(duplicate.AddPanel(40), &view);
    ZUIWorkspaceHostId output = {};
    EXPECT_FALSE(Workspace.AddHost(&duplicate, &output));
    EXPECT_EQ(output.Generation, 0u);
    EXPECT_EQ(Workspace.FindHost(MainHost), &Main);
}

TEST_F(ZUIDockWorkspaceTest, HostCapacityIsBoundedWithoutInvalidatingExistingHosts)
{
    ZUIPanelManager    additional[ZUIDockWorkspace::MaxHosts] = {};
    ZUIWorkspaceHostId ids[ZUIDockWorkspace::MaxHosts]        = {};
    for (uint32_t i = 0; i < ZUIDockWorkspace::MaxHosts - 3; ++i)
    {
        additional[i].Init(&Memory.MainArena);
        ASSERT_TRUE(Workspace.AddHost(&additional[i], &ids[i]));
    }
    additional[ZUIDockWorkspace::MaxHosts - 3].Init(&Memory.MainArena);
    ZUIWorkspaceHostId rejected = {};
    EXPECT_FALSE(Workspace.AddHost(&additional[ZUIDockWorkspace::MaxHosts - 3], &rejected));
    EXPECT_EQ(rejected.Generation, 0u);
    EXPECT_EQ(Workspace.FindHost(MainHost), &Main);
    EXPECT_EQ(Workspace.FindHost(OtherHost), &Other);
    EXPECT_EQ(Workspace.FindHost(EmptyHost), &Empty);
}
