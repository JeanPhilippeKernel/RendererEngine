#include <Tetragrama/EditorLuaAuthoring.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSDiskBackend.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/Helpers/Filesystem.h>
#include <gtest/gtest.h>
#include <chrono>
#include <fstream>

using Tetragrama::ApplyLuaAuthoringEdit;
using Tetragrama::LuaAuthoringOperation;
namespace Gameplay = ZEngine::Gameplay;
namespace VFS      = ZEngine::Core::VFS;

class EditorLuaAuthoringTest : public testing::Test
{
protected:
    ZEngine::Core::Memory::MemoryManager Memory   = {};
    VFS::VFSDiskBackend                  Backend  = {};
    VFS::VFSContext                      Files    = {};
    std::filesystem::path                Root     = {};
    std::filesystem::path                Folder   = {};
    std::filesystem::path                Manifest = {};

    void                                 SetUp() override
    {
        constexpr auto TestArenaBytes = ZMega(128);
        Memory.Initialize(TestArenaBytes, {});
        const auto root = std::filesystem::temp_directory_path() / ("zengine-lua-authoring-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        ASSERT_TRUE(std::filesystem::create_directory(root));
        Root              = root;
        Folder            = Root / "Assets" / "Gameplay";
        Manifest          = Folder / "gameplay.zegameplay";
        const auto native = Root.u8string();
        Backend.Initialize(reinterpret_cast<const char*>(native.c_str()), VFS::VFSBackendCaps::Read | VFS::VFSBackendCaps::Write | VFS::VFSBackendCaps::List, &Memory.MainArena);
        Files.Initialize(&Memory.MainArena);
        ASSERT_TRUE(Files.Mount(&Backend, VFS::VFSPath::Root(), 0).Succeeded());
    }

    void TearDown() override
    {
        if (!Root.empty())
        {
            Files.Shutdown();
            std::filesystem::remove_all(Root);
        }
        Memory.Shutdown();
    }

    static std::string Read(const std::filesystem::path& path)
    {
        std::ifstream input(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(input), {}};
    }
};

TEST(EditorLuaAuthoringPathTest, ConvertsUtf8WorkspaceToNativePath)
{
    const std::string utf8   = "zengine-\xE5\xB7\xA5\xE6\x88\xBF";
    const auto        native = ZEngine::Helpers::PathFromUTF8(utf8);
    const auto        result = native.u8string();
    EXPECT_EQ(std::string(result.begin(), result.end()), utf8);
}

TEST_F(EditorLuaAuthoringTest, FirstBehaviorCreatesUsableCatalogAndStableIdentities)
{
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, {.Behavior = "collect.pickup"}), nullptr);
    const auto initial = Gameplay::ReadLuaProjectSources(Files, VFS::VFSPath::Parse(Gameplay::DefaultLuaManifestPath).Value());
    ASSERT_EQ(initial.Catalog.Status, Gameplay::LuaProjectStatus::Loaded);
    ASSERT_FALSE(initial.Catalog.ManifestUUID.is_nil());
    ASSERT_EQ(initial.Catalog.Manifest.Count, 1u);
    EXPECT_EQ(initial.Catalog.Manifest.Actions.Count, 0u);
    const auto script = initial.Find(initial.Catalog.ManifestUUID, "collect.pickup");
    ASSERT_FALSE(script.empty());
    EXPECT_NE(script.find("on_create = function(self)"), std::string_view::npos);
    EXPECT_NE(script.find("on_update = function(self, dt)"), std::string_view::npos);
    EXPECT_NE(script.find("on_fixed_update = function(self, dt)"), std::string_view::npos);
    EXPECT_NE(script.find("on_destroy = function(self)"), std::string_view::npos);
    EXPECT_TRUE(script.starts_with("--[[zengine-component\n"));
    const auto id      = initial.Catalog.Manifest.Find("collect.pickup")->Script;
    const auto sidecar = Read(Folder / "gameplay.zegameplay.meta");
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, {.Behavior = "collect.player"}), nullptr);
    const auto updated = Gameplay::ReadLuaProjectSources(Files, VFS::VFSPath::Parse(Gameplay::DefaultLuaManifestPath).Value());
    ASSERT_EQ(updated.Catalog.Status, Gameplay::LuaProjectStatus::Loaded);
    ASSERT_EQ(updated.Catalog.Manifest.Count, 2u);
    EXPECT_EQ(updated.Catalog.ManifestUUID, initial.Catalog.ManifestUUID);
    EXPECT_EQ(updated.Catalog.Manifest.Find("collect.pickup")->Script, id);
    EXPECT_NE(updated.Catalog.Manifest.Find("collect.player")->Script, id);
    EXPECT_EQ(Read(Folder / "gameplay.zegameplay.meta"), sidecar);
    EXPECT_EQ(updated.Find(updated.Catalog.ManifestUUID, "collect.pickup"), script);
}

TEST_F(EditorLuaAuthoringTest, BoundedProjectReadPreservesOutputOnFailure)
{
    ASSERT_TRUE(std::filesystem::create_directories(Folder));
    const auto file = Folder / "test.lua";
    std::ofstream(file, std::ios::binary) << "return {}\n";
    std::string text = "unchanged";
    EXPECT_FALSE(Gameplay::ReadBoundedLuaProjectFile(Files, VFS::VFSPath::Parse("/Assets/Gameplay/test.lua").Value(), 3, text));
    EXPECT_EQ(text, "unchanged");
    ASSERT_TRUE(Gameplay::ReadBoundedLuaProjectFile(Files, VFS::VFSPath::Parse("/Assets/Gameplay/test.lua").Value(), 32, text));
    EXPECT_EQ(text, "return {}\n");
    EXPECT_FALSE(Gameplay::ReadBoundedLuaProjectFile(Files, VFS::VFSPath::Parse("/Assets/Gameplay/missing.lua").Value(), 32, text));
    EXPECT_EQ(text, "return {}\n");
}

TEST_F(EditorLuaAuthoringTest, ProjectSourceViewsSurviveMovingTheirArenaOwner)
{
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, {.Behavior = "pickup"}), nullptr);
    auto       sources  = Gameplay::ReadLuaProjectSources(Files, VFS::VFSPath::Parse(Gameplay::DefaultLuaManifestPath).Value());
    const auto identity = sources.Catalog.ManifestUUID;
    const auto before   = sources.Find(identity, "pickup");
    ASSERT_FALSE(before.empty());
    auto moved = std::move(sources);
    EXPECT_EQ(moved.Find(identity, "pickup"), before);
}

TEST_F(EditorLuaAuthoringTest, DiscoveryIsSortedAndRejectsAnOversizedDirectory)
{
    ASSERT_TRUE(std::filesystem::create_directories(Folder));
    std::ofstream(Folder / "Z.lua", std::ios::binary) << "--[[zengine-component\n{\"name\":\"zed\"}\n]]\nreturn {}\n";
    std::ofstream(Folder / "A.lua", std::ios::binary) << "--[[zengine-component\n{\"name\":\"alpha\"}\n]]\nreturn {}\n";
    std::ofstream(Folder / "util.lua", std::ios::binary) << "return {}\n";
    const auto found = Tetragrama::DiscoverLuaComponents(Files);
    ASSERT_EQ(found.size(), 2u);
    EXPECT_STREQ(found[0].Name.data(), "alpha");
    EXPECT_STREQ(found[1].Name.data(), "zed");
    for (size_t i = 0; i < Gameplay::MaxLuaProjectEntries; ++i)
    {
        std::ofstream(Folder / (std::to_string(i) + ".txt"), std::ios::binary) << "x";
    }
    EXPECT_TRUE(Tetragrama::DiscoverLuaComponents(Files).empty());
}

TEST_F(EditorLuaAuthoringTest, AuthoringAndDiscoveryWorkWithAnInMemoryVFS)
{
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(8), 64).Succeeded());
    VFS::VFSContext files = {};
    files.Initialize(&Memory.MainArena);
    ASSERT_TRUE(files.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    ASSERT_EQ(ApplyLuaAuthoringEdit(files, {.Behavior = "pickup"}), nullptr);
    const auto manifest = VFS::VFSPath::Parse(Gameplay::DefaultLuaManifestPath).Value();
    const auto sources  = Gameplay::ReadLuaProjectSources(files, manifest);
    ASSERT_EQ(sources.Catalog.Status, Gameplay::LuaProjectStatus::Loaded);
    EXPECT_FALSE(sources.Find(sources.Catalog.ManifestUUID, "pickup").empty());
    const auto scripts = Tetragrama::DiscoverLuaComponents(files);
    ASSERT_EQ(scripts.size(), 1u);
    EXPECT_STREQ(scripts[0].Name.data(), "pickup");
    files.Shutdown();
}

TEST_F(EditorLuaAuthoringTest, RejectsASymlinkedGameplayParent)
{
    const auto outside = Root / "outside";
    ASSERT_TRUE(std::filesystem::create_directory(outside));
    std::error_code error = {};
    std::filesystem::create_directory_symlink(outside, Root / "Assets", error);
    if (error)
    {
        GTEST_SKIP() << "Directory symlinks are unavailable: " << error.message();
    }
    EXPECT_NE(ApplyLuaAuthoringEdit(Files, {.Behavior = "pickup"}), nullptr);
    EXPECT_FALSE(std::filesystem::exists(outside / "Gameplay"));
}

TEST_F(EditorLuaAuthoringTest, DeclarationsPersistAndInvalidEditsAreNonMutating)
{
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, {.Behavior = "pickup"}), nullptr);
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, {.Behavior = "pickup", .Name = "player", .Operation = LuaAuthoringOperation::AddReference}), nullptr);
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, {.Behavior = "pickup", .Name = "radius", .Default = 0.5f, .Operation = LuaAuthoringOperation::SetNumber}), nullptr);
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, {.Name = "move", .PositiveKey = "D", .NegativeKey = "A", .Operation = LuaAuthoringOperation::SetAction}), nullptr);
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, {.Name = "retry", .PositiveKey = "Space", .Operation = LuaAuthoringOperation::SetAction}), nullptr);
    const auto updated = Gameplay::ReadLuaProjectSources(Files, VFS::VFSPath::Parse(Gameplay::DefaultLuaManifestPath).Value()).Catalog;
    ASSERT_EQ(updated.Status, Gameplay::LuaProjectStatus::Loaded);
    const auto* pickup = updated.Manifest.Find("pickup");
    ASSERT_NE(pickup, nullptr);
    ASSERT_EQ(pickup->References.Count, 1u);
    EXPECT_STREQ(pickup->References.Names[0].data(), "player");
    ASSERT_EQ(pickup->Numbers.Count, 1u);
    EXPECT_FLOAT_EQ(pickup->Numbers.Entries[0].Default, 0.5f);
    ASSERT_EQ(updated.Manifest.Actions.Count, 2u);
    EXPECT_EQ(updated.Manifest.Actions.Entries[0].Negative, Gameplay::ParseLuaKey("A"));
    EXPECT_EQ(updated.Manifest.Actions.Entries[1].Positive, Gameplay::LuaKey::Space);

    const auto saved = Read(Manifest);
    EXPECT_NE(ApplyLuaAuthoringEdit(Files, {.Behavior = "../../outside"}), nullptr);
    EXPECT_NE(ApplyLuaAuthoringEdit(Files, {.Behavior = "pickup"}), nullptr);
    EXPECT_NE(ApplyLuaAuthoringEdit(Files, {.Behavior = "pickup", .Name = "radius", .Default = 2.f, .Operation = LuaAuthoringOperation::SetNumber}), nullptr);
    EXPECT_NE(ApplyLuaAuthoringEdit(Files, {.Name = "wrong", .PositiveKey = "Enter", .Operation = LuaAuthoringOperation::SetAction}), nullptr);
    EXPECT_EQ(Read(Manifest), saved);
}

TEST_F(EditorLuaAuthoringTest, ExistingSidecarCollisionDoesNotOverwriteProjectFiles)
{
    ASSERT_TRUE(std::filesystem::create_directories(Folder));
    const auto sidecar = Folder / "pickup.lua.meta";
    std::ofstream(sidecar) << "existing content";
    EXPECT_NE(ApplyLuaAuthoringEdit(Files, {.Behavior = "pickup"}), nullptr);
    EXPECT_EQ(Read(sidecar), "existing content");
    EXPECT_FALSE(std::filesystem::exists(Folder / "pickup.lua"));
    EXPECT_FALSE(std::filesystem::exists(Manifest));
    EXPECT_FALSE(std::filesystem::exists(Folder / "gameplay.zegameplay.meta"));
}

TEST_F(EditorLuaAuthoringTest, ExternalScriptRegistersAndSynchronizesItsOwnFields)
{
    ASSERT_TRUE(std::filesystem::create_directories(Folder));
    const auto     file    = Folder / "Pickup.lua";
    constexpr auto initial = R"lua(--[[zengine-component
{"name":"pickup", "actor_refs":["collector"], "number_params":{"points":{"default":5,"min":0,"max":100}}}
]]
error("The editor must not execute this file")
)lua";
    // Preserve the fixture bytes for the exact comparison after registration.
    std::ofstream(file, std::ios::binary) << initial;
    std::ofstream(Folder / "util.lua") << "return {}\n";
    const auto discovered = Tetragrama::DiscoverLuaComponents(Files);
    ASSERT_EQ(discovered.size(), 1u);
    EXPECT_STREQ(discovered[0].Name.data(), "pickup");
    EXPECT_STREQ(discovered[0].Path.CStr(), "/Assets/Gameplay/Pickup.lua");
    const Tetragrama::LuaAuthoringEdit attach{.Behavior = "pickup", .Operation = LuaAuthoringOperation::RegisterScript, .ScriptPath = discovered[0].Path.CStr()};
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, attach), nullptr);
    EXPECT_EQ(Read(file), initial);
    const auto first = Gameplay::ReadLuaProjectSources(Files, VFS::VFSPath::Parse(Gameplay::DefaultLuaManifestPath).Value()).Catalog;
    ASSERT_EQ(first.BindingError(first.ManifestUUID, "pickup"), nullptr);
    const auto* declaration = first.Manifest.Find("pickup");
    ASSERT_NE(declaration, nullptr);
    ASSERT_EQ(declaration->Numbers.Count, 1u);
    EXPECT_FLOAT_EQ(declaration->Numbers.Entries[0].Default, 5.f);
    ASSERT_EQ(declaration->References.Count, 1u);
    EXPECT_STREQ(declaration->References.Names[0].data(), "collector");

    const auto metadata = Read(Folder / "Pickup.lua.meta");
    std::filesystem::rename(file, Folder / "Collect.lua");
    std::filesystem::rename(Folder / "Pickup.lua.meta", Folder / "Collect.lua.meta");
    std::ofstream(Folder / "Collect.lua") << R"lua(--[[zengine-component
{"name":"pickup", "number_params":{"points":{"default":15,"min":0,"max":100}}}
]]
return {}
)lua";
    constexpr Tetragrama::LuaAuthoringEdit sync{.Operation = LuaAuthoringOperation::SyncScripts};
    ASSERT_EQ(ApplyLuaAuthoringEdit(Files, sync), nullptr);
    const auto updated = Gameplay::ReadLuaProjectSources(Files, VFS::VFSPath::Parse(Gameplay::DefaultLuaManifestPath).Value()).Catalog;
    ASSERT_EQ(updated.BindingError(first.ManifestUUID, "pickup"), nullptr);
    const auto* after = updated.Manifest.Find("pickup");
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(after->Script, declaration->Script);
    ASSERT_EQ(after->Numbers.Count, 1u);
    EXPECT_FLOAT_EQ(after->Numbers.Entries[0].Default, 15.f);
    EXPECT_EQ(after->References.Count, 0u);
    EXPECT_EQ(Read(Folder / "Collect.lua.meta"), metadata);

    const auto published = Read(Manifest);
    std::ofstream(Folder / "Collect.lua") << "--[[zengine-component\n{\"name\":\"renamed\"}\n]]\nreturn {}\n";
    EXPECT_NE(ApplyLuaAuthoringEdit(Files, sync), nullptr);
    EXPECT_EQ(Read(Manifest), published);
    EXPECT_NE(ApplyLuaAuthoringEdit(Files, {.Operation = LuaAuthoringOperation::RegisterScript, .ScriptPath = "/Assets/Gameplay/util.lua"}), nullptr);
    EXPECT_FALSE(std::filesystem::exists(Folder / "util.lua.meta"));
}
