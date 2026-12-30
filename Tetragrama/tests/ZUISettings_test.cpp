#include <Tetragrama/Components/ZUI/ZUIDockspaceComponent.h>
#include <Tetragrama/Components/ZUI/ZUIRecentScenes.h>
#include <Tetragrama/Editor.h>
#include <Tetragrama/Panels/SettingsPanel.h>
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/Applications/TemporalRenderState.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/ECS/Components/LightComponent.h>
#include <ZEngine/ECS/Components/NameComponent.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Helpers/ThreadPool.h>
#include <ZEngine/Rendering/RendererSettingsFile.h>
#include <ZEngine/UI/ZUIInput.h>
#include <ZEngine/UI/ZUIWidgets.h>
#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include "../../ZEngine/tests/TemporaryDirectory.h"

using namespace ZEngine::UI;
using ZEngine::Helpers::secure_strlen;

struct TemporalFailureTestAccess
{
    static bool Ensure(ZEngine::Applications::AppRenderPipeline& pipeline, uint32_t instances = 0)
    {
        return pipeline.EnsureTemporalRenderState(instances);
    }
    static void SetRetry(ZEngine::Applications::AppRenderPipeline& pipeline, uint32_t frames)
    {
        pipeline.m_temporal_retry_frames = frames;
        pipeline.m_temporal_state_failed.value.store(true);
    }
    static void SetStatus(ZEngine::Applications::AppRenderPipeline& pipeline, ZEngine::Applications::AppRenderPipeline::TemporalStatus status)
    {
        pipeline.m_temporal_status.value.store(status);
    }
    static uint64_t Prepare(ZEngine::Applications::AppRenderPipeline& pipeline)
    {
        ZEngine::Rendering::Cameras::CameraFrameData camera = {};
        ZEngine::Rendering::TemporalViewFrame        frame  = {};
        return pipeline.m_temporal_state->Prepare(1, 1, 640, 480, camera, {}, &frame, {}) ? frame.Temporal.Ticket : 0;
    }
    static bool Cancel(ZEngine::Applications::AppRenderPipeline& pipeline, uint64_t ticket)
    {
        return pipeline.m_temporal_state->Cancel(ticket);
    }
    static uint32_t Retry(const ZEngine::Applications::AppRenderPipeline& pipeline)
    {
        return pipeline.m_temporal_retry_frames;
    }
    static bool UsesEmbeddedStorage(const ZEngine::Applications::AppRenderPipeline& pipeline)
    {
        return pipeline.m_temporal_state == &pipeline.m_temporal_storage;
    }
    static void Shutdown(ZEngine::Applications::AppRenderPipeline& pipeline)
    {
        if (pipeline.m_temporal_state)
        {
            pipeline.m_temporal_state->Shutdown();
        }
    }
};

namespace Tetragrama::Panels
{
    struct SettingsPanelTestAccess
    {
        static void Open(SettingsPanel& component, int page)
        {
            component.Visible         = true;
            component.m_settings_page = page;
        }
        static void Close(SettingsPanel& component)
        {
            component.Visible = false;
        }
        static void OpenAll(SettingsPanel& component)
        {
            for (auto& open : component.m_sky_sections)
            {
                open = true;
            }
        }
        static bool Section(const SettingsPanel& component, int index)
        {
            return component.m_sky_sections[index];
        }
        static void OpenShadows(SettingsPanel& panel)
        {
            panel.m_shadows_section = true;
        }
        static void SetJitterSlider(SettingsPanel& panel, float value)
        {
            panel.m_renderer_jitter_slider = value;
        }
        static void SetDraftJitter(SettingsPanel& panel, uint32_t value)
        {
            panel.m_renderer_draft.Taa.JitterSamples = value;
        }
        static void SetDraftMethod(SettingsPanel& panel, ZEngine::Rendering::AntiAliasing method)
        {
            panel.m_renderer_draft.AntiAliasingMode = method;
        }
        static void SetRendererDraft(SettingsPanel& panel, const ZEngine::Rendering::RendererSettings& draft)
        {
            panel.m_renderer_draft       = draft;
            panel.m_renderer_initialized = true;
            panel.m_renderer_dirty       = true;
        }
        static uint32_t DraftJitter(const SettingsPanel& panel)
        {
            return panel.m_renderer_draft.Taa.JitterSamples;
        }
        static float JitterSlider(const SettingsPanel& panel)
        {
            return panel.m_renderer_jitter_slider;
        }
        static bool RendererDirty(const SettingsPanel& panel)
        {
            return panel.m_renderer_dirty;
        }
        static bool RendererPreviewActive(const Tetragrama::Editor& editor)
        {
            return editor.m_renderer_preview_active;
        }
        static void BindRendererProject(Tetragrama::Editor& editor, ZEngine::Core::VFS::IVFSContext* project)
        {
            (void) editor.BindRendererSettingsProject(project);
        }
        static void SetSceneCloseGuard(Tetragrama::Editor& editor, bool publishing, bool opening)
        {
            editor.m_publishing_scene      = publishing;
            editor.m_processing_scene_open = opening;
        }
    };
} // namespace Tetragrama::Panels

class ZUISettingsTest : public testing::Test
{
protected:
    using Access                                                     = Tetragrama::Panels::SettingsPanelTestAccess;
    static constexpr float                        SettingsWidth      = 760.f;
    static constexpr float                        SettingsHeight     = 520.f;
    static constexpr int                          RendererPage       = 2;
    static constexpr int                          ThemePage          = 3;
    static constexpr size_t                       GlyphCount         = 96;
    static constexpr int                          LayoutPage         = 4;
    ZEngine::Core::Memory::MemoryManager          memory             = {};
    ZUIContext                                    ctx                = {};
    ZUIGlyph                                      glyphs[GlyphCount] = {};
    ZUIFont                                       font               = {};
    ZUIFontAtlas                                  atlas              = {};
    Tetragrama::EditorScene                       scene              = {};
    Tetragrama::EditorConfiguration               configuration      = {};
    std::unique_ptr<Tetragrama::Editor>           editor             = {};
    Tetragrama::Layers::ZUILayer                  layer              = {};
    Tetragrama::Components::ZUIDockspaceComponent component          = {};
    ZUIPanelManager                               panels             = {};
    Tetragrama::Panels::SettingsPanel             settings           = {};
    ZEngine::ECS::Scene                           world              = {};
    std::unique_ptr<ZEngine::EngineContext>       engine             = {};

    void                                          SetUp() override
    {
        memory.Initialize(ZMega(64), {});
        ZUIContextInit(&ctx, &memory.MainArena, ZMega(8), ZMega(1), 4096, 4096);
        ctx.ScreenW     = 1200;
        ctx.ScreenH     = 900;
        ctx.MousePos[0] = ctx.MousePos[1] = -100.f;
        for (auto& glyph : glyphs)
        {
            glyph.AdvanceX = 5.5f;
        }
        font.Glyphs     = glyphs;
        font.GlyphCount = GlyphCount;
        font.LineHeight = 13.f;
        atlas.Body = atlas.Small = atlas.Large = atlas.Header = atlas.Heading = atlas.Tiny = &font;
        ctx.Atlas                                                                          = &atlas;
        editor                                                                             = std::make_unique<Tetragrama::Editor>();
        world.Initialize(&memory.MainArena);
        ASSERT_TRUE(editor->Session.Initialize(&memory.MainArena, {.MaxTargets = 8, .HistoryEntries = 8, .HistoryBytes = 4096}));
        ASSERT_TRUE(editor->Session.BeginMutationPhase());
        ASSERT_TRUE(editor->Session.BindScene(&world));
        editor->Session.EndMutationPhase();
        scene.UUID    = *uuids::uuid::from_string("11111111-1111-4111-8111-111111111111");
        scene.Session = &editor->Session;
        engine        = std::make_unique<ZEngine::EngineContext>();
        engine->Scene = &world;
        ASSERT_TRUE(editor->Session.BeginMutationPhase());
        ASSERT_TRUE(scene.AttachSession(editor->Session, *engine));
        editor->Session.EndMutationPhase();
        editor->CurrentScene  = &scene;
        editor->Configuration = &configuration;
        layer.CurrentApp      = editor.get();
        component.Initialize(&layer);
        Access::Open(settings, 1);
        panels.Init(&memory.MainArena);
        component.ShellPanelManager = &panels;
        settings.ParentLayer        = &layer;
        settings.ShellPanelManager  = &panels;
    }
    void TearDown() override
    {
        editor->OnClosing();
        world.Shutdown();
        panels.Shutdown();
        ZUIContextDestroy(&ctx);
    }
    bool ProcessSettings()
    {
        if (!editor->Session.BeginMutationPhase(!scene.SourceReadOnly))
        {
            return false;
        }
        const bool result = editor->Session.ProcessRequests() && editor->ProcessSceneSettings(*engine);
        editor->Session.EndMutationPhase();
        return result;
    }
    uint64_t Key(const char* key)
    {
        return ZUIHashStr(key, static_cast<uint32_t>(secure_strlen(key)));
    }
    ZUIBox* Find(const char* key)
    {
        const auto hash = Key(key);
        for (auto* box = ctx.Root; box;)
        {
            if (box->Key == hash)
            {
                return box;
            }
            if (box->FirstChild)
            {
                box = box->FirstChild;
            }
            else
            {
                while (box && !box->NextSib)
                {
                    box = box->Parent;
                }
                if (box)
                {
                    box = box->NextSib;
                }
            }
        }
        return nullptr;
    }
    std::string Label(const char* key)
    {
        const auto* box = Find(key);
        return box && box->Label.Ptr ? std::string(box->Label.Ptr, box->Label.Len) : "";
    }
    void Frame()
    {
        ZUIBeginFrame(&ctx, 1.f / 60.f);
        component.BuildUI(&ctx);
        if (settings.Visible)
        {
            ZUIBeginColumn(&ctx, "##settings_test_host", ZPx(SettingsWidth), ZPx(SettingsHeight));
            float rect[] = {0.f, 0.f, SettingsWidth, SettingsHeight};
            settings.BuildContent(&ctx, rect);
            ZUIEndColumn(&ctx);
        }
        ZUIEndFrame(&ctx);
    }
    void Toggle(const char* key, bool space = false)
    {
        ctx.FocusKey      = Key(key);
        ctx.KeyboardFocus = true;
        ctx.SpacePressed  = space;
        ctx.EnterPressed  = !space;
        Frame();
    }
    std::string Text(ZUIBox* box = nullptr)
    {
        if (!box)
        {
            box = ctx.Root;
        }
        std::string result = box->Label.Ptr ? std::string(box->Label.Ptr, box->Label.Len) : "";
        for (auto* child = box->FirstChild; child; child = child->NextSib)
        {
            result += Text(child);
        }
        return result;
    }
};

TEST_F(ZUISettingsTest, ShellUsesSceneTerminologyAndPreservesDirtySceneTitles)
{
    struct SceneView : ZUIPanelView
    {
        SceneView()
        {
            Title      = "Viewport";
            Chromeless = true;
        }
        void BuildContent(ZUIContext*, float[4]) override {}
    } view = {};
    Access::Close(settings);
    auto* panel = panels.AddPanel(100);
    panels.AddView(panel, &view);
    configuration.ProjectName.init(&memory.MainArena, "Terminology");
    configuration.DefaultSceneName.init(&memory.MainArena, "Scene_A");
    scene.MarkDirty(true);
    Frame();
    EXPECT_NE(Find("##scene_tabs"), nullptr);
    EXPECT_EQ(Find("##level_tabs"), nullptr);
    EXPECT_NE(Text().find("Terminology - Scene Editor"), std::string::npos);
    EXPECT_NE(Text().find("Scene_A*"), std::string::npos);
    EXPECT_EQ(Text().find("Level Editor"), std::string::npos);
    scene.MarkDirty(false);
    Frame();
    EXPECT_NE(Text().find("Scene_A"), std::string::npos);
    EXPECT_EQ(Text().find("Scene_A*"), std::string::npos);
}

TEST_F(ZUISettingsTest, ShellUsesTheCurrentDocumentNameAfterSceneReplacement)
{
    struct SceneView : ZUIPanelView
    {
        SceneView()
        {
            Title      = "Viewport";
            Chromeless = true;
        }
        void BuildContent(ZUIContext*, float[4]) override {}
    } view = {};
    Access::Close(settings);
    auto* panel = panels.AddPanel(100);
    panels.AddView(panel, &view);
    configuration.DefaultSceneName.init(&memory.MainArena, "Startup Scene");
    scene.Name = "Untitled Scene";
    Frame();
    EXPECT_NE(Text().find("Untitled Scene"), std::string::npos);
    EXPECT_EQ(Text().find("Startup Scene"), std::string::npos);
}

TEST_F(ZUISettingsTest, FileAndRecentMenusUseSceneTerminology)
{
    Access::Close(settings);
    component.Initialize(nullptr); // No workspace or file-system interaction is needed for these labels.
    Toggle("File##menu_File");
    ctx.EnterPressed = false;
    Frame();
    EXPECT_NE(Text().find("New Scene"), std::string::npos);
    EXPECT_NE(Text().find("Open Scene"), std::string::npos);
    EXPECT_EQ(Text().find("New Level"), std::string::npos);
    EXPECT_EQ(Text().find("Open Level"), std::string::npos);
    Toggle("##smrow_Open Recent");
    ctx.EnterPressed = false;
    Frame();
    EXPECT_NE(Text().find("No recent scenes"), std::string::npos);
    EXPECT_NE(Text().find("Clear Recent Scenes"), std::string::npos);
    EXPECT_EQ(Text().find("recent levels"), std::string::npos);
    EXPECT_EQ(Text().find("Recent Levels"), std::string::npos);
}

namespace
{
    struct TemporaryProjectConfiguration
    {
        std::filesystem::path Root = std::filesystem::current_path() / ("zui-project-config-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

        ~TemporaryProjectConfiguration()
        {
            std::error_code error = {};
            std::filesystem::remove_all(Root, error);
        }
    };

    struct RecentHistoryFile
    {
        std::filesystem::path Path = std::filesystem::temp_directory_path() / ("zui-recent-scenes-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".txt");
        ~RecentHistoryFile()
        {
            std::error_code error = {};
            std::filesystem::remove(Path, error);
        }
    };
} // namespace

TEST(EditorConfigurationTest, RelativeWorkingSpaceUsesTheAbsoluteProjectRoot)
{
    TemporaryProjectConfiguration project = {};
    std::error_code               error   = {};
    ASSERT_TRUE(std::filesystem::create_directories(project.Root / "Scenes", error));
    ASSERT_FALSE(error);
    const auto config_path = project.Root / "project.json";
    {
        std::ofstream config(config_path);
        ASSERT_TRUE(config.is_open());
        config << R"({
            "projectName": "TestProject",
            "workingSpace": ".",
            "sceneDir": "$(workingSpace)/Scenes",
            "sceneList": [{"name": "DefaultScene", "isDefault": true}]
        })";
    }

    ZEngine::Core::Memory::MemoryManager memory        = {};
    Tetragrama::EditorConfiguration      configuration = {};
    memory.Initialize(ZMega(4), {});
    const auto relative_config = std::filesystem::relative(config_path, std::filesystem::current_path(), error);
    ASSERT_FALSE(error);
    configuration.ReadConfig(&memory.MainArena, relative_config.string().c_str());

    EXPECT_EQ(std::filesystem::path(configuration.WorkingSpacePath.c_str()), std::filesystem::absolute(project.Root));
    EXPECT_STREQ(configuration.ScenePath.c_str(), "Scenes");
    EXPECT_FALSE(configuration.EnableLuaGameplay);
    memory.Shutdown();
}

TEST(EditorConfigurationTest, LuaGameplayRequiresExplicitBooleanOptIn)
{
    TemporaryProjectConfiguration project = {};
    ASSERT_TRUE(std::filesystem::create_directories(project.Root));
    const auto                           config_path    = project.Root / "project.json";
    ZEngine::Core::Memory::MemoryManager memory         = {};
    constexpr auto                       TestArenaBytes = ZMega(4);
    memory.Initialize(TestArenaBytes, {});
    for (const auto* setting : {"true", "false", "\"true\""})
    {
        {
            std::ofstream config(config_path);
            ASSERT_TRUE(config.is_open());
            config << R"({"projectName":"Gameplay","workingSpace":".","sceneDir":"Scenes","sceneList":[],"enableLuaGameplay":)" << setting << '}';
        }
        Tetragrama::EditorConfiguration configuration = {};
        configuration.ReadConfig(&memory.MainArena, config_path.string().c_str());
        EXPECT_EQ(configuration.EnableLuaGameplay, std::string_view(setting) == "true");
    }
    memory.Shutdown();
}

TEST(RecentScenesTest, ExistingHistoryFormatRoundtripsWithoutLosingScenePaths)
{
    RecentHistoryFile file = {};
    {
        std::ofstream out(file.Path);
        ASSERT_TRUE(out.is_open());
        out << "1700000000\t/Project/Scenes/Scene A.zescene\n1699999999\t/Project/Scenes/Scene B.zescene\n";
    }
    Tetragrama::Components::RecentScenes recent = {};
    recent.Load(file.Path.string());
    ASSERT_EQ(recent.Count, 2);
    EXPECT_STREQ(recent.Items[0].Path, "/Project/Scenes/Scene A.zescene");
    EXPECT_EQ(recent.Items[0].Time, 1700000000);
    recent.Push("/Project/Scenes/Scene B.zescene");
    recent.Load(file.Path.string());
    ASSERT_EQ(recent.Count, 2);
    EXPECT_STREQ(recent.Items[0].Path, "/Project/Scenes/Scene B.zescene");
    EXPECT_STREQ(recent.Items[1].Path, "/Project/Scenes/Scene A.zescene");
}

TEST(RecentScenesTest, ProjectHistoryUsesEngineCacheAndKeepsLegacyEntries)
{
    TemporaryProjectConfiguration project = {};
    const auto                    legacy  = project.Root / ".zengine" / "recent_levels.txt";
    const auto                    current = project.Root / ".zodiacengine" / "editor" / "recent_levels.txt";
    std::error_code               error   = {};
    ASSERT_TRUE(std::filesystem::create_directories(legacy.parent_path(), error));
    ASSERT_FALSE(error);
    {
        std::ofstream output(legacy);
        ASSERT_TRUE(output.is_open());
        output << "1700000000\t/Project/Scenes/Old.zescene\n";
    }
    Tetragrama::Components::RecentScenes recent = {};
    recent.LoadProject(project.Root.string());
    ASSERT_EQ(recent.Count, 1);
    EXPECT_STREQ(recent.Items[0].Path, "/Project/Scenes/Old.zescene");
    EXPECT_TRUE(recent.IsProject(project.Root.string()));
    recent.Push("/Project/Scenes/New.zescene");
    ASSERT_TRUE(std::filesystem::exists(current));
    Tetragrama::Components::RecentScenes reloaded = {};
    reloaded.LoadProject(project.Root.string());
    ASSERT_EQ(reloaded.Count, 2);
    EXPECT_STREQ(reloaded.Items[1].Path, "/Project/Scenes/Old.zescene");
    reloaded.Clear();
    reloaded.LoadProject(project.Root.string());
    EXPECT_EQ(reloaded.Count, 0); // An intentionally empty current list wins over legacy.
    EXPECT_TRUE(std::filesystem::exists(legacy));
}

TEST(RecentScenesTest, HistoryParsingIsBoundedAndRejectsMalformedRecords)
{
    using Tetragrama::Components::RecentScenes;
    RecentHistoryFile file    = {};
    const std::string longest = "/" + std::string(sizeof(RecentScenes::Entry::Path) - 2, 'a');
    {
        std::ofstream out(file.Path, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "not-a-record\n12oops\t/bad.zescene\n-1\t/negative.zescene\n9223372036854775808\t/overflow.zescene\n"
               "\t/no-time.zescene\n1700000000\t\n1700000000\t/"
            << std::string(10000, 'x')
            << "\n"
               "1700000000\t/One.zescene\r\n1700000001\t/One.zescene\n"
               "1700000000\t/invalid"
            << '\0'
            << "/hidden.zescene\n"
               "1700000000\t"
            << longest << "\n1700000000\t/Final.zescene";
    }
    RecentScenes recent = {};
    recent.Load(file.Path.string());
    ASSERT_EQ(recent.Count, 3);
    EXPECT_STREQ(recent.Items[0].Path, "/One.zescene");
    EXPECT_STREQ(recent.Items[1].Path, longest.c_str());
    EXPECT_STREQ(recent.Items[2].Path, "/Final.zescene");
}

TEST(RecentScenesTest, PushIsAliasSafeRejectsInvalidPathsAndStaysWithinCapacity)
{
    using Tetragrama::Components::RecentScenes;
    RecentScenes recent = {};
    for (int i = 0; i < RecentScenes::kMax + 2; ++i)
    {
        recent.Push(("/Scene" + std::to_string(i) + ".zescene").c_str());
    }
    ASSERT_EQ(recent.Count, RecentScenes::kMax);
    EXPECT_STREQ(recent.Items[0].Path, "/Scene9.zescene");
    EXPECT_STREQ(recent.Items[7].Path, "/Scene2.zescene");
    recent.Push(recent.Items[3].Path);
    EXPECT_EQ(recent.Count, RecentScenes::kMax);
    EXPECT_STREQ(recent.Items[0].Path, "/Scene6.zescene");
    EXPECT_STREQ(recent.Items[1].Path, "/Scene9.zescene");
    const char* invalid_paths[] = {nullptr, "", "/bad\tname.zescene", "/bad\nname.zescene", "/bad\rname.zescene"};
    for (const char* path : invalid_paths)
    {
        recent.Push(path);
    }
    recent.Push(std::string(sizeof(RecentScenes::Entry::Path), 'x').c_str());
    EXPECT_EQ(recent.Count, RecentScenes::kMax);
    EXPECT_STREQ(recent.Items[0].Path, "/Scene6.zescene");
    recent.Clear();
    EXPECT_EQ(recent.Count, 0);
    for (const auto& item : recent.Items)
    {
        EXPECT_EQ(item.Time, 0);
        for (char ch : item.Path)
        {
            EXPECT_EQ(ch, '\0');
        }
    }
}

TEST(RecentScenesTest, SceneStemsUseBoundedBuffersAndEitherPlatformsSeparators)
{
    using Tetragrama::Components::RecentScenes;
    struct Case
    {
        const char* Path = nullptr;
        const char* Stem = nullptr;
    };
    const Case cases[] = {
        {     "/Project/Scenes/My Scene.zescene",       "My Scene"},
        {"C:\\Project\\Scenes\\My Scene.zescene",       "My Scene"},
        {   "C:/Project/Scenes/My Scene.zescene",       "My Scene"},
        {               "/dir.with.dots/.hidden",        ".hidden"},
        {"/dir.with.dots/Name.with.dots.zescene", "Name.with.dots"},
        {                                "/dir/",               ""},
        {                                    ".",              "."},
        {                                   "..",             ".."},
        {                                     "",               ""},
        {                                nullptr,               ""}
    };
    for (const auto& item : cases)
    {
        char out[64] = {};
        RecentScenes::Stem(item.Path, out, sizeof(out));
        EXPECT_STREQ(out, item.Stem);
    }
    char tiny[4] = {};
    RecentScenes::Stem("/Scene.zescene", tiny, sizeof(tiny));
    EXPECT_STREQ(tiny, "Sce");
    RecentScenes::Stem("/Scene.zescene", tiny, 1);
    EXPECT_STREQ(tiny, "");
    RecentScenes::Stem("/Scene.zescene", nullptr, 0);
    char aliased[64] = "/Scenes/My Scene.zescene";
    RecentScenes::Stem(aliased, aliased, sizeof(aliased));
    EXPECT_STREQ(aliased, "My Scene");
}

TEST(RecentScenesTest, ExtremeTimestampsCannotOverflowAgeLabels)
{
    using Tetragrama::Components::RecentScenes;
    char out[32] = {};
    RecentScenes::Age(std::numeric_limits<int64_t>::min(), out, sizeof(out));
    EXPECT_STREQ(out, "Last week");
    RecentScenes::Age(std::numeric_limits<int64_t>::max(), out, sizeof(out));
    EXPECT_STREQ(out, "Just now");
    RecentScenes::Age(RecentScenes::Now(), out, 1);
    EXPECT_STREQ(out, "");
    RecentScenes::Age(0, nullptr, 0);
}

TEST_F(ZUISettingsTest, SettingsContentIsAnOrdinaryPanelWithoutAModalFocusTrap)
{
    Frame();
    ASSERT_NE(Find("##stg_win"), nullptr);
    EXPECT_EQ(Find("##stg_dim"), nullptr);
    EXPECT_EQ(ctx.ModalBox, nullptr);
    EXPECT_FALSE(Find("##stg_win")->Flags & (ZUI_FloatX | ZUI_FloatY));
}

TEST_F(ZUISettingsTest, DefaultsAndModeSwitchesPreserveEverySectionFlag)
{
    Frame();
    for (int i = 0; i < 11; ++i)
    {
        EXPECT_EQ(Access::Section(settings, i), i == 0 || i == 1 || i == 10);
    }
    EXPECT_NE(Find("##sky_mode_r"), nullptr);
    EXPECT_EQ(Find("##sky_atm_planet_center_r"), nullptr);
    EXPECT_EQ(Find("##ch_Gradient"), nullptr);
    Toggle("##ch_Planet");
    EXPECT_NE(Find("##sky_atm_planet_center_r"), nullptr);
    EXPECT_TRUE(Access::Section(settings, 2));
    scene.Sky.Mode = ZEngine::Rendering::Scenes::SkyMode::SkySphere;
    Frame();
    EXPECT_EQ(Find("##ch_Planet"), nullptr);
    EXPECT_NE(Find("##ch_Gradient"), nullptr);
    Toggle("##ch_Gradient", true);
    EXPECT_NE(Find("##sky_sphere_horizon_r"), nullptr);
    scene.Sky.Mode = ZEngine::Rendering::Scenes::SkyMode::HDRI;
    Frame();
    EXPECT_NE(Find("##sky_hdri_r"), nullptr);
    EXPECT_EQ(Find("##ch_Gradient"), nullptr);
    scene.Sky.Mode = ZEngine::Rendering::Scenes::SkyMode::Atmosphere;
    Frame();
    EXPECT_NE(Find("##sky_atm_planet_center_r"), nullptr);
    EXPECT_TRUE(Access::Section(settings, 8));
    Toggle("##ch_Planet", true);
    EXPECT_EQ(Find("##sky_atm_planet_center_r"), nullptr);
}

TEST_F(ZUISettingsTest, AllOpenAtDefaultSizeUsesExactControlWidthsAndScrolls)
{
    Access::OpenAll(settings);
    Frame();
    Frame();
    ASSERT_NE(Find("##stg_win"), nullptr);
    EXPECT_FLOAT_EQ(Find("##stg_win")->ComputedSize[0], 760.f);
    EXPECT_FLOAT_EQ(Find("##stg_win")->ComputedSize[1], 520.f);
    const auto* rows = Find("##settings_rows_Planet");
    ASSERT_NE(rows, nullptr);
    EXPECT_FLOAT_EQ(rows->Padding[0], 8.f);
    EXPECT_FLOAT_EQ(rows->Padding[1], 10.f);
    EXPECT_FLOAT_EQ(rows->Padding[3], 6.f);
    EXPECT_FLOAT_EQ(rows->Gap, 10.f);
    const auto* row = Find("##sky_atm_planet_center_r");
    ASSERT_NE(row, nullptr);
    EXPECT_FLOAT_EQ(row->ComputedSize[1], 25.f);
    EXPECT_FLOAT_EQ(row->FirstChild->ComputedSize[0], 152.f);
    const auto* vector = Find("##sky_atm_planet_center");
    ASSERT_NE(vector, nullptr);
    EXPECT_FLOAT_EQ(vector->ComputedSize[0], 304.f);
    EXPECT_FLOAT_EQ(vector->Gap, 8.f);
    for (auto* field = vector->FirstChild; field; field = field->NextSib)
    {
        EXPECT_FLOAT_EQ(field->ComputedSize[0], 96.f);
        EXPECT_FLOAT_EQ(field->ComputedSize[1], 22.f);
        EXPECT_LE(field->ScreenMax[0], vector->ScreenMax[0]);
        EXPECT_NE(field->CustomDraw, nullptr);
    }
    EXPECT_EQ(Label("##sky_atm_sun_radius"), "0.00465");
    EXPECT_EQ(Label("##sky_atm_rayleigh_scatter_0"), "0.005802");
    EXPECT_EQ(Label("##sky_atm_ozone_absorb_2"), "0.000085");
    ASSERT_NE(Find("##sky_atm_world_scale"), nullptr);
    EXPECT_FLOAT_EQ(Find("##sky_atm_world_scale")->ComputedSize[0], 120.f);
    EXPECT_FLOAT_EQ(Find("##sky_intensity_track")->ComputedSize[0], 216.f);
    EXPECT_FLOAT_EQ(Find("##sky_intensity_value")->ComputedSize[0], 48.f);
    ASSERT_NE(Find("##sky_mode_r"), nullptr);
    ASSERT_NE(Find("##sky_mode_r")->LastChild, nullptr);
    EXPECT_FLOAT_EQ(Find("##sky_mode_r")->LastChild->ComputedSize[0], 280.f);
    auto* scroll = ZUIStateGetOrInsert(&ctx.StateStore, Key("##stg_scroll"));
    ASSERT_GT(scroll->MaxScrollY, 0.f);
    scroll->ScrollYTarget   = scroll->MaxScrollY;
    ctx.Style.ReducedMotion = true;
    Frame();
    EXPECT_FLOAT_EQ(scroll->ScrollY, scroll->MaxScrollY);
}

TEST_F(ZUISettingsTest, HeaderHasCorrectHeightAndFullSurfaceMouseAndKeyboardToggle)
{
    Frame();
    auto* header = Find("##ch_Environment light");
    ASSERT_NE(header, nullptr);
    EXPECT_FLOAT_EQ(header->ComputedSize[1], 26.f);
    EXPECT_FLOAT_EQ(header->Padding[0], 8.f);
    EXPECT_FLOAT_EQ(header->FirstChild->ComputedSize[0], 16.f);
    EXPECT_FLOAT_EQ(header->FirstChild->NextSib->ComputedSize[0], 6.f);
    EXPECT_TRUE(header->Flags & ZUI_Clickable);
    ctx.MousePos[0] = header->ScreenMax[0] - 30.f;
    ctx.MousePos[1] = header->ScreenMin[1] + 13.f;
    Frame();
    ASSERT_EQ(ctx.HotKey, header->Key);
    Frame(); // Rebuild its hovered appearance, not only the hit-test state.
    EXPECT_FLOAT_EQ(Find("##ch_Environment light")->Colors[0][0], Tokens::BgSurface.R);
    EXPECT_FLOAT_EQ(Find("##ch_Environment light")->Colors[0][3], 1.f);
    ctx.MouseDown[0] = ctx.MousePressed[0] = true;
    Frame();
    ctx.MouseDown[0]     = false;
    ctx.MouseReleased[0] = true;
    Frame();
    EXPECT_FALSE(Access::Section(settings, 1));
    EXPECT_EQ(Find("##sky_intensity_r"), nullptr);
    Toggle("##ch_Environment light", true);
    EXPECT_TRUE(Access::Section(settings, 1));
    EXPECT_FALSE(ctx.SpacePressed);
    EXPECT_TRUE(Find("##ch_Environment light")->Flags & ZUI_KeyboardFocused);
}

TEST_F(ZUISettingsTest, ResetSkyRestoresAllModesMarksDirtyAndKeepsApplicationCameraPreference)
{
    Frame();
    scene.Sky.EnvironmentIntensity              = 10.f;
    scene.Sky.Atmosphere.PlanetRadiusKilometers = 7000.f;
    scene.Sky.Sphere.ShowSunDisc                = false;
    editor->ConstrainCameraToAtmosphereGround   = true;
    const auto revision                         = scene.SkyRevision.value.load();
    Toggle("Reset##stg_reset");
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 10.f);
    EXPECT_FLOAT_EQ(scene.Sky.Atmosphere.PlanetRadiusKilometers, 7000.f);
    EXPECT_FALSE(scene.Sky.Sphere.ShowSunDisc);
    EXPECT_EQ(scene.SkyRevision.value.load(), revision);
    EXPECT_FALSE(scene.IsDirty());
    EXPECT_FLOAT_EQ(editor->SceneSkyForUI().EnvironmentIntensity, 1.f);
    ASSERT_TRUE(ProcessSettings());
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 1.f);
    EXPECT_FLOAT_EQ(scene.Sky.Atmosphere.PlanetRadiusKilometers, 6360.f);
    EXPECT_TRUE(scene.Sky.Sphere.ShowSunDisc);
    EXPECT_GT(scene.SkyRevision.value.load(), revision);
    EXPECT_TRUE(scene.IsDirty());
    EXPECT_TRUE(editor->ConstrainCameraToAtmosphereGround);
}

TEST_F(ZUISettingsTest, ThemeHasOnlyDarkCardAndResetAffectsOnlyCurrentPage)
{
    Access::Open(settings, ThemePage);
    Frame();
    ASSERT_NE(Find("##ch_Appearance"), nullptr);
    ASSERT_NE(Find("##ch_Motion"), nullptr);
    const auto* dark = Find("##thm_0");
    ASSERT_NE(dark, nullptr);
    EXPECT_FLOAT_EQ(dark->ComputedSize[0], 110.f);
    EXPECT_FLOAT_EQ(dark->ComputedSize[1], 80.f);
    EXPECT_FLOAT_EQ(dark->BorderThickness, 2.f);
    EXPECT_EQ(Find("##thm_1"), nullptr);
    ctx.Style.ReducedMotion        = true;
    configuration.DarkTheme        = false;
    scene.Sky.EnvironmentIntensity = 9.f;
    Toggle("Reset##stg_reset");
    EXPECT_FALSE(ctx.Style.ReducedMotion);
    EXPECT_TRUE(configuration.DarkTheme);
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 9.f);
    Access::Open(settings, RendererPage);
    Frame();
    const auto* reset = Find("Reset##stg_reset");
    ASSERT_NE(reset, nullptr);
    EXPECT_TRUE(reset->Flags & ZUI_Disabled);
    EXPECT_FALSE(reset->Flags & ZUI_Clickable);
    ctx.Style.ReducedMotion = true;
    Toggle("Reset##stg_reset");
    EXPECT_TRUE(ctx.Style.ReducedMotion);
}

TEST_F(ZUISettingsTest, RendererUsesCollapsibleSectionsAndDisablesChangesWithoutAProject)
{
    Access::Open(settings, RendererPage);
    Frame();
    Frame();
    EXPECT_NE(Find("##settings_rows_Anti-Aliasing"), nullptr);
    EXPECT_NE(Find("##settings_rows_FXAA"), nullptr);
    EXPECT_NE(Find("##settings_rows_TAA"), nullptr);
    ASSERT_NE(Find("##taa_history"), nullptr);
    EXPECT_TRUE(Find("##taa_history")->Flags & ZUI_Disabled);
    ASSERT_NE(Find("##renderer_edge"), nullptr);
    EXPECT_TRUE(Find("##renderer_edge")->Flags & ZUI_Disabled);
    ASSERT_NE(Find("##renderer_edge_row_label"), nullptr);
    ASSERT_NE(Find("##renderer_min_edge_row_label"), nullptr);
    ASSERT_NE(Find("##taa_history_row_label"), nullptr);
    ASSERT_NE(Find("##taa_scale_row_label"), nullptr);
    ASSERT_NE(Find("##taa_sharpness_row_label"), nullptr);
    ASSERT_NE(Find("##taa_samples_row_label"), nullptr);
    EXPECT_NE(Find("##renderer_edge_row_label")->Key, Find("##taa_history_row_label")->Key);
    ASSERT_NE(Find("Apply##renderer_apply"), nullptr);
    EXPECT_TRUE(Find("Apply##renderer_apply")->Flags & ZUI_Disabled);
    Toggle("##ch_FXAA", true);
    EXPECT_EQ(Find("##settings_rows_FXAA"), nullptr);
}

TEST_F(ZUISettingsTest, ReportsUnavailableTemporalHistory)
{
    auto                                  pipeline    = std::make_unique<ZEngine::Applications::AppRenderPipeline>();
    auto                                  device      = std::make_unique<ZEngine::Hardwares::VulkanDevice>();
    ZEngine::Core::Memory::ArenaAllocator empty_arena = {};
    device->Arena                                     = &empty_arena;
    pipeline->Device                                  = device.get();
    editor->RenderPipeline                            = pipeline.get();
    Access::Open(settings, RendererPage);
    Frame();
    Access::SetDraftMethod(settings, ZEngine::Rendering::AntiAliasing::Taa);
    EXPECT_TRUE(pipeline->TemporalAntiAliasingAvailable());
    EXPECT_FALSE(TemporalFailureTestAccess::Ensure(*pipeline));
    EXPECT_FALSE(pipeline->TemporalAntiAliasingAvailable());
    device->Arena = &memory.MainArena;
    EXPECT_FALSE(TemporalFailureTestAccess::Ensure(*pipeline));
    Frame();
    EXPECT_NE(Text().find("TAA is unavailable: history allocation failed."), std::string::npos);
    for (uint32_t i = 1; i < ZEngine::Applications::AppRenderPipeline::TemporalRetryFrames; ++i)
    {
        EXPECT_FALSE(TemporalFailureTestAccess::Ensure(*pipeline));
    }
    EXPECT_TRUE(TemporalFailureTestAccess::Ensure(*pipeline));
    EXPECT_TRUE(pipeline->TemporalAntiAliasingAvailable());
    Frame();
    EXPECT_EQ(Text().find("TAA is unavailable"), std::string::npos);
    TemporalFailureTestAccess::Shutdown(*pipeline);
    editor->RenderPipeline = nullptr;
}

TEST_F(ZUISettingsTest, ReportsSpecificTemporalFailureReasons)
{
    using Status           = ZEngine::Applications::AppRenderPipeline::TemporalStatus;
    auto pipeline          = std::make_unique<ZEngine::Applications::AppRenderPipeline>();
    editor->RenderPipeline = pipeline.get();
    Access::Open(settings, RendererPage);
    Frame();
    Access::SetDraftMethod(settings, ZEngine::Rendering::AntiAliasing::Taa);
    for (const auto& [status, message] : {
         std::pair{         Status::InstanceLimit,    "scene exceeds the instance limit"},
         std::pair{ Status::ProjectionUnsupported,    "camera projection is unsupported"},
         std::pair{Status::FramePreparationFailed,     "camera or scene data is invalid"},
         std::pair{  Status::GpuPreparationFailed, "GPU resources could not be prepared"}
    })
    {
        TemporalFailureTestAccess::SetStatus(*pipeline, status);
        Frame();
        EXPECT_NE(Text().find(message), std::string::npos);
        if (status == Status::InstanceLimit)
            EXPECT_EQ(Text().find("engine will retry"), std::string::npos);
    }
    editor->RenderPipeline = nullptr;
}

TEST_F(ZUISettingsTest, TemporalBackoffDoesNotBlockExistingCapacity)
{
    auto pipeline    = std::make_unique<ZEngine::Applications::AppRenderPipeline>();
    auto device      = std::make_unique<ZEngine::Hardwares::VulkanDevice>();
    device->Arena    = &memory.MainArena;
    pipeline->Device = device.get();
    ASSERT_TRUE(TemporalFailureTestAccess::Ensure(*pipeline, 64));
    TemporalFailureTestAccess::SetRetry(*pipeline, 2);
    EXPECT_FALSE(TemporalFailureTestAccess::Ensure(*pipeline, 128));
    EXPECT_TRUE(TemporalFailureTestAccess::Ensure(*pipeline, 32));
    EXPECT_TRUE(pipeline->TemporalAntiAliasingAvailable());
    EXPECT_FALSE(TemporalFailureTestAccess::Ensure(*pipeline, 128));
    EXPECT_FALSE(pipeline->TemporalAntiAliasingAvailable());
    EXPECT_TRUE(TemporalFailureTestAccess::Ensure(*pipeline, 128));
    TemporalFailureTestAccess::Shutdown(*pipeline);
}

TEST_F(ZUISettingsTest, PendingTemporalTicketDoesNotArmAllocationBackoff)
{
    auto pipeline    = std::make_unique<ZEngine::Applications::AppRenderPipeline>();
    auto device      = std::make_unique<ZEngine::Hardwares::VulkanDevice>();
    device->Arena    = &memory.MainArena;
    pipeline->Device = device.get();
    ASSERT_TRUE(TemporalFailureTestAccess::Ensure(*pipeline, 64));
    EXPECT_TRUE(TemporalFailureTestAccess::UsesEmbeddedStorage(*pipeline));
    const uint64_t ticket = TemporalFailureTestAccess::Prepare(*pipeline);
    ASSERT_NE(ticket, 0u);
    EXPECT_FALSE(TemporalFailureTestAccess::Ensure(*pipeline, 64));
    EXPECT_FALSE(TemporalFailureTestAccess::Ensure(*pipeline, 128));
    EXPECT_TRUE(pipeline->TemporalAntiAliasingAvailable());
    EXPECT_EQ(TemporalFailureTestAccess::Retry(*pipeline), 0u);
    ASSERT_TRUE(TemporalFailureTestAccess::Cancel(*pipeline, ticket));
    EXPECT_TRUE(TemporalFailureTestAccess::Ensure(*pipeline, 64));
    TemporalFailureTestAccess::Shutdown(*pipeline);
}

TEST_F(ZUISettingsTest, ExcessTemporalInstancesReportUnavailableAndRecover)
{
    auto pipeline              = std::make_unique<ZEngine::Applications::AppRenderPipeline>();
    auto device                = std::make_unique<ZEngine::Hardwares::VulkanDevice>();
    device->Arena              = &memory.MainArena;
    pipeline->Device           = device.get();
    constexpr uint32_t TooMany = ZEngine::Rendering::Scenes::SceneFrameData::MaxInstances + 1;
    EXPECT_FALSE(TemporalFailureTestAccess::Ensure(*pipeline, TooMany));
    EXPECT_FALSE(pipeline->TemporalAntiAliasingAvailable());
    EXPECT_TRUE(TemporalFailureTestAccess::Ensure(*pipeline));
    EXPECT_TRUE(pipeline->TemporalAntiAliasingAvailable());
    TemporalFailureTestAccess::Shutdown(*pipeline);
}

TEST_F(ZUISettingsTest, ApplyingRendererChangesPersistsThemAndUpdatesTheEditor)
{
    namespace VFS                 = ZEngine::Core::VFS;
    namespace Rendering           = ZEngine::Rendering;
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(4), 128).Succeeded());
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    VFS::VFSMemoryBackend engine_assets = {};
    ASSERT_TRUE(engine_assets.InitializeOwned(ZMega(2), 32).Succeeded());
    ASSERT_TRUE(project.Mount(&engine_assets, VFS::VFSPath::Parse("/ZodiacEngine").Value(), -1).Succeeded());
    Access::BindRendererProject(*editor, &project);
    Access::Open(settings, RendererPage);
    Frame();
    Frame();
    Toggle("##combo_btn_##renderer_aa_method");
    ctx.EnterPressed = false;
    Frame();
    ASSERT_NE(Find("FXAA"), nullptr);
    Toggle("FXAA");
    EXPECT_EQ(editor->ProjectRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::Fxaa);
    ctx.EnterPressed = false;
    Frame();
    Toggle("##combo_btn_##fxaa_quality");
    ctx.EnterPressed = false;
    Frame();
    ASSERT_NE(Find("High"), nullptr);
    Toggle("High");
    EXPECT_EQ(editor->EffectiveRendererSettings().Fxaa.Quality, Rendering::FxaaQuality::High);
    EXPECT_EQ(editor->ProjectRendererSettings().Fxaa.Quality, Rendering::FxaaQuality::Medium);
    Rendering::RendererSettings unsaved = {};
    EXPECT_EQ(Rendering::LoadRendererSettings(project, &unsaved).Error(), VFS::VFSError::NotFound);
    ctx.EnterPressed = false;
    Frame();
    ctx.FocusKey          = Key("##renderer_edge");
    ctx.KeyboardFocus     = true;
    ctx.ArrowRightPressed = true;
    Frame();
    ctx.ArrowRightPressed = false;
    EXPECT_EQ(editor->ProjectRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    ctx.FocusKey         = Key("##taa_history");
    ctx.KeyboardFocus    = true;
    ctx.ArrowLeftPressed = true;
    Frame();
    ctx.ArrowLeftPressed = false;
    EXPECT_LT(editor->EffectiveRendererSettings().Taa.HistoryWeight, Rendering::TaaSettings{}.HistoryWeight);
    EXPECT_FLOAT_EQ(editor->ProjectRendererSettings().Taa.HistoryWeight, Rendering::TaaSettings{}.HistoryWeight);
    Toggle("Apply##renderer_apply");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (editor->RendererSettingsOperationState() == Tetragrama::Editor::RendererSettingsOperation::Saving && std::chrono::steady_clock::now() < deadline)
    {
        editor->PollRendererSettingsOperation();
        std::this_thread::yield();
    }
    ASSERT_EQ(editor->RendererSettingsOperationState(), Tetragrama::Editor::RendererSettingsOperation::Saved);
    EXPECT_EQ(editor->ProjectRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::Fxaa);
    EXPECT_GT(editor->ProjectRendererSettings().Fxaa.EdgeThreshold, Rendering::FxaaSettings::DefaultEdgeThreshold);
    Rendering::RendererSettings saved = {};
    ASSERT_TRUE(Rendering::LoadRendererSettings(project, &saved).Succeeded());
    EXPECT_EQ(saved.AntiAliasingMode, Rendering::AntiAliasing::Fxaa);
    EXPECT_EQ(saved.Fxaa.Quality, Rendering::FxaaQuality::High);
    EXPECT_FLOAT_EQ(saved.Fxaa.EdgeThreshold, editor->ProjectRendererSettings().Fxaa.EdgeThreshold);
    EXPECT_FLOAT_EQ(saved.Taa.HistoryWeight, editor->ProjectRendererSettings().Taa.HistoryWeight);
    EXPECT_LT(saved.Taa.HistoryWeight, Rendering::TaaSettings{}.HistoryWeight);
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
}

TEST_F(ZUISettingsTest, ShadowControlsPreviewAndSaveProjectSettings)
{
    namespace VFS                 = ZEngine::Core::VFS;
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(4), 128).Succeeded());
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Access::BindRendererProject(*editor, &project);
    Access::Open(settings, RendererPage);
    Access::OpenShadows(settings);
    Frame();
    ASSERT_NE(Find("##shadow_distance"), nullptr);
    ASSERT_NE(Find("##shadow_caster"), nullptr);
    ctx.FocusKey          = Key("##shadow_distance");
    ctx.KeyboardFocus     = true;
    ctx.ArrowRightPressed = true;
    Frame();
    ctx.ArrowRightPressed = false;
    EXPECT_TRUE(Access::RendererDirty(settings));
    EXPECT_TRUE(Access::RendererPreviewActive(*editor));
    EXPECT_GT(editor->EffectiveRendererSettings().Shadows.Distance, ZEngine::Rendering::ShadowSettings{}.Distance);
    const auto preview = editor->EffectiveRendererSettings();
    ASSERT_TRUE(editor->SetProjectRendererSettings(preview));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (editor->RendererSettingsOperationState() == Tetragrama::Editor::RendererSettingsOperation::Saving && std::chrono::steady_clock::now() < deadline)
    {
        editor->PollRendererSettingsOperation();
        std::this_thread::yield();
    }
    ASSERT_EQ(editor->RendererSettingsOperationState(), Tetragrama::Editor::RendererSettingsOperation::Saved);
    ZEngine::Rendering::RendererSettings saved = {};
    ASSERT_TRUE(ZEngine::Rendering::LoadRendererSettings(project, &saved).Succeeded());
    EXPECT_EQ(saved.Shadows, preview.Shadows);
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
}

TEST_F(ZUISettingsTest, JitterSliderPreviewsOnlyWhenTheRoundedSequenceChanges)
{
    namespace VFS                 = ZEngine::Core::VFS;
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(4), 128).Succeeded());
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Access::BindRendererProject(*editor, &project);
    Access::Open(settings, RendererPage);
    Frame();
    Frame();
    constexpr float FractionalSliderValue = 7.6f;
    Access::SetJitterSlider(settings, FractionalSliderValue);
    ctx.ActiveKey         = Key("##taa_samples");
    ctx.MouseDown[0]      = true;
    ctx.FocusKey          = Key("##taa_samples");
    ctx.KeyboardFocus     = true;
    ctx.ArrowRightPressed = true;
    Frame();
    EXPECT_FALSE(Access::RendererDirty(settings));
    EXPECT_FALSE(Access::RendererPreviewActive(*editor));
    // This row is below the test host's visible area, so focus is retired at
    // the end of each frame. Restore it for the second simulated key press.
    ctx.FocusKey          = Key("##taa_samples");
    ctx.KeyboardFocus     = true;
    ctx.ArrowRightPressed = true;
    Frame();
    ctx.ArrowRightPressed = false;
    EXPECT_TRUE(Access::RendererDirty(settings));
    EXPECT_TRUE(Access::RendererPreviewActive(*editor));
    EXPECT_EQ(editor->EffectiveRendererSettings().Taa.JitterSamples, 9u);
    ctx.MouseDown[0] = false;
    ctx.ActiveKey    = 0;
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
}

TEST_F(ZUISettingsTest, JitterSliderResynchronizesAndShowsTheRoundedValue)
{
    namespace VFS                 = ZEngine::Core::VFS;
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(4), 128).Succeeded());
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Access::BindRendererProject(*editor, &project);
    Access::Open(settings, RendererPage);
    Frame();
    Frame();
    constexpr uint32_t ReloadedSequence = 16;
    Access::SetDraftJitter(settings, ReloadedSequence);
    Frame();
    EXPECT_EQ(Access::DraftJitter(settings), ReloadedSequence);
    EXPECT_FLOAT_EQ(Access::JitterSlider(settings), static_cast<float>(ReloadedSequence));
    EXPECT_FALSE(Access::RendererDirty(settings));
    EXPECT_FALSE(Access::RendererPreviewActive(*editor));
    constexpr uint32_t RoundedSequence = 9;
    constexpr float    HalfwayValue    = 8.5f;
    Access::SetDraftJitter(settings, RoundedSequence);
    Access::SetJitterSlider(settings, HalfwayValue);
    ctx.ActiveKey    = Key("##taa_samples");
    ctx.MouseDown[0] = true;
    Frame();
    auto* row = Find("##taa_samples_row");
    ASSERT_NE(row, nullptr);
    EXPECT_NE(Text(row).find("9"), std::string::npos);
    EXPECT_EQ(Access::DraftJitter(settings), RoundedSequence);
    EXPECT_FALSE(Access::RendererDirty(settings));
    ctx.MouseDown[0] = false;
    ctx.ActiveKey    = 0;
    Frame();
    EXPECT_FLOAT_EQ(Access::JitterSlider(settings), static_cast<float>(RoundedSequence));
    EXPECT_FALSE(Access::RendererDirty(settings));
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
}

TEST_F(ZUISettingsTest, RendererRevertAndCloseDiscardOnlyThePreview)
{
    namespace VFS                 = ZEngine::Core::VFS;
    namespace Rendering           = ZEngine::Rendering;
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(4), 128).Succeeded());
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Access::BindRendererProject(*editor, &project);
    Access::Open(settings, RendererPage);
    Frame();
    Toggle("##combo_btn_##renderer_aa_method");
    ctx.EnterPressed = false;
    Frame();
    Toggle("FXAA");
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::Fxaa);
    Toggle("Revert##renderer_revert");
    ctx.EnterPressed = false;
    Frame();
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    Toggle("##combo_btn_##renderer_aa_method");
    ctx.EnterPressed = false;
    Frame();
    Toggle("FXAA");
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::Fxaa);
    Access::Close(settings);
    settings.DiscardRendererDraft();
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    Rendering::RendererSettings saved = {};
    EXPECT_EQ(Rendering::LoadRendererSettings(project, &saved).Error(), VFS::VFSError::NotFound);
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
}

TEST_F(ZUISettingsTest, RendererSaveFinishesAfterThePanelCloses)
{
    namespace VFS       = ZEngine::Core::VFS;
    namespace Rendering = ZEngine::Rendering;
    using ZEngine::Helpers::ThreadPoolHelper;
    constexpr uint32_t WorkerCount = 2;
    ThreadPoolHelper::Shutdown();
    ThreadPoolHelper::Pool = ZEngine::Helpers::CreateScope<ZEngine::Helpers::ThreadPool>(WorkerCount);
    struct Gate
    {
        std::atomic<bool> Started = false;
        std::atomic<bool> Release = false;
        ~Gate()
        {
            Release.store(true, std::memory_order_release);
            ThreadPoolHelper::Shutdown();
            ThreadPoolHelper::Initialize();
        }
    } gate;
    ASSERT_TRUE(ThreadPoolHelper::Submit(&gate, [](void* context) {
        auto& gate = *static_cast<Gate*>(context);
        gate.Started.store(true, std::memory_order_release);
        while (!gate.Release.load(std::memory_order_acquire))
        {
            std::this_thread::yield();
        }
    }));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!gate.Started.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::yield();
    }
    ASSERT_TRUE(gate.Started.load(std::memory_order_acquire));
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(4), 128).Succeeded());
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Access::BindRendererProject(*editor, &project);
    Rendering::RendererSettings draft = {};
    draft.AntiAliasingMode            = Rendering::AntiAliasing::Fxaa;
    ASSERT_TRUE(editor->PreviewRendererSettings(draft));
    ASSERT_TRUE(editor->SetProjectRendererSettings(draft));
    Access::SetRendererDraft(settings, draft);
    Access::Close(settings);
    settings.DiscardRendererDraft();
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::Fxaa);
    EXPECT_TRUE(Access::RendererDirty(settings));
    EXPECT_EQ(editor->RendererSettingsOperationState(), Tetragrama::Editor::RendererSettingsOperation::Saving);
    const auto settings_path = VFS::VFSPath::Parse("/Settings");
    ASSERT_TRUE(settings_path.Succeeded());
    const auto exists = project.Exists(settings_path.Value());
    ASSERT_TRUE(exists.Succeeded());
    EXPECT_FALSE(exists.Value());
    editor->DiscardRendererSettingsPreview();
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    // The save owns its rooted publication authority and remains safe if the
    // editor releases the project VFS before the queued worker runs.
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
    gate.Release.store(true, std::memory_order_release);
    while (editor->RendererSettingsOperationState() == Tetragrama::Editor::RendererSettingsOperation::Saving && std::chrono::steady_clock::now() < deadline)
    {
        editor->PollRendererSettingsOperation();
        std::this_thread::yield();
    }
    ASSERT_EQ(editor->RendererSettingsOperationState(), Tetragrama::Editor::RendererSettingsOperation::Saved);
    VFS::VFSContext reopened = {};
    reopened.Initialize(&memory.MainArena);
    ASSERT_TRUE(reopened.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Rendering::RendererSettings saved = {};
    ASSERT_TRUE(Rendering::LoadRendererSettings(reopened, &saved).Succeeded());
    EXPECT_EQ(saved.AntiAliasingMode, Rendering::AntiAliasing::Fxaa);
    reopened.Shutdown();
}

TEST_F(ZUISettingsTest, ClosingAfterFailedRendererSaveDiscardsDraftAndFailure)
{
    namespace VFS       = ZEngine::Core::VFS;
    namespace Rendering = ZEngine::Rendering;
    using ZEngine::Helpers::ThreadPoolHelper;
    ThreadPoolHelper::Shutdown();
    struct RestorePool
    {
        ~RestorePool()
        {
            ThreadPoolHelper::Initialize();
        }
    } restore;
    VFS::VFSMemoryBackend backend = {};
    ASSERT_TRUE(backend.InitializeOwned(ZMega(4), 128).Succeeded());
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Access::BindRendererProject(*editor, &project);
    Rendering::RendererSettings draft = {};
    draft.AntiAliasingMode            = Rendering::AntiAliasing::Fxaa;
    ASSERT_TRUE(editor->PreviewRendererSettings(draft));
    ASSERT_TRUE(editor->SetProjectRendererSettings(draft));
    Access::SetRendererDraft(settings, draft);
    Access::Open(settings, 1); // The save fails while a different page is shown.
    editor->PollRendererSettingsOperation();
    EXPECT_EQ(editor->RendererSettingsOperationState(), Tetragrama::Editor::RendererSettingsOperation::Failed);
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    Access::Close(settings);
    settings.DiscardRendererDraft();
    EXPECT_FALSE(Access::RendererDirty(settings));
    EXPECT_EQ(editor->RendererSettingsOperationState(), Tetragrama::Editor::RendererSettingsOperation::Idle);
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    EXPECT_EQ(editor->ProjectRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    Rendering::RendererSettings saved = {};
    EXPECT_EQ(Rendering::LoadRendererSettings(project, &saved).Error(), VFS::VFSError::NotFound);
    Access::Open(settings, RendererPage);
    Frame();
    EXPECT_EQ(Text().find("Renderer settings were not saved."), std::string::npos);
    EXPECT_FALSE(Access::RendererDirty(settings));
    EXPECT_EQ(editor->EffectiveRendererSettings().AntiAliasingMode, Rendering::AntiAliasing::None);
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
}

TEST_F(ZUISettingsTest, EarlyClosingReleasesTheEditorsSettingsMountPin)
{
    namespace VFS = ZEngine::Core::VFS;
    for (bool publishing : {false, true})
    {
        VFS::VFSMemoryBackend backend = {};
        ASSERT_TRUE(backend.InitializeOwned(ZMega(4), 128).Succeeded());
        VFS::VFSContext project = {};
        project.Initialize(&memory.MainArena);
        ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
        Access::BindRendererProject(*editor, &project);
        ASSERT_TRUE(editor->CanEditProjectRendererSettings());
        EXPECT_EQ(project.Unmount(VFS::VFSPath::Root()).Error(), VFS::VFSError::AlreadyExists);
        Access::SetSceneCloseGuard(*editor, publishing, !publishing);
        editor->OnClosing();
        EXPECT_FALSE(editor->CanEditProjectRendererSettings());
        EXPECT_TRUE(project.Unmount(VFS::VFSPath::Root()).Succeeded());
        Access::SetSceneCloseGuard(*editor, false, false);
        project.Shutdown();
    }
}

TEST_F(ZUISettingsTest, ReadOnlyProjectDisablesRendererPreviewAndSaving)
{
    namespace VFS                                = ZEngine::Core::VFS;
    ZEngine::Tests::TemporaryDirectory directory = {};
    std::error_code                    error     = {};
    ASSERT_TRUE(directory.Create("zengine_renderer_readonly", error));
    const auto          native  = directory.Path().generic_u8string();
    VFS::VFSDiskBackend backend = {};
    backend.Initialize(reinterpret_cast<cstring>(native.c_str()), VFS::VFSBackendCaps::Read, &memory.MainArena);
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Access::BindRendererProject(*editor, &project);
    EXPECT_FALSE(editor->CanEditProjectRendererSettings());
    auto draft             = editor->ProjectRendererSettings();
    draft.AntiAliasingMode = ZEngine::Rendering::AntiAliasing::Taa;
    EXPECT_FALSE(editor->PreviewRendererSettings(draft));
    EXPECT_FALSE(editor->SetProjectRendererSettings(draft));
    Access::Open(settings, RendererPage);
    Frame();
    ASSERT_NE(Find("##taa_history"), nullptr);
    EXPECT_TRUE(Find("##taa_history")->Flags & ZUI_Disabled);
    EXPECT_NE(Text().find("Renderer settings are unavailable for this project."), std::string::npos);
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
}

TEST_F(ZUISettingsTest, RendererSavePublishesToADiskProject)
{
    namespace VFS                                = ZEngine::Core::VFS;
    namespace Rendering                          = ZEngine::Rendering;
    ZEngine::Tests::TemporaryDirectory directory = {};
    std::error_code                    error     = {};
    ASSERT_TRUE(directory.Create("zengine_renderer_preview", error));
    VFS::VFSDiskBackend backend = {};
    const auto          native  = directory.Path().generic_u8string();
    backend.Initialize(reinterpret_cast<cstring>(native.c_str()), VFS::VFSBackendCaps::Read | VFS::VFSBackendCaps::Write, &memory.MainArena);
    VFS::VFSContext project = {};
    project.Initialize(&memory.MainArena);
    ASSERT_TRUE(project.Mount(&backend, VFS::VFSPath::Root(), 0).Succeeded());
    Access::BindRendererProject(*editor, &project);
    Rendering::RendererSettings draft = {};
    draft.AntiAliasingMode            = Rendering::AntiAliasing::Fxaa;
    ASSERT_TRUE(editor->PreviewRendererSettings(draft));
    ASSERT_TRUE(editor->SetProjectRendererSettings(draft));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (editor->RendererSettingsOperationState() == Tetragrama::Editor::RendererSettingsOperation::Saving && std::chrono::steady_clock::now() < deadline)
    {
        editor->PollRendererSettingsOperation();
        std::this_thread::yield();
    }
    ASSERT_EQ(editor->RendererSettingsOperationState(), Tetragrama::Editor::RendererSettingsOperation::Saved);
    Rendering::RendererSettings saved = {};
    ASSERT_TRUE(Rendering::LoadRendererSettings(project, &saved).Succeeded());
    EXPECT_EQ(saved.AntiAliasingMode, Rendering::AntiAliasing::Fxaa);
    Access::BindRendererProject(*editor, nullptr);
    project.Shutdown();
}

TEST_F(ZUISettingsTest, DetachedSettingsUpdatesTheMainContextMotionPreference)
{
    auto       pipeline     = std::make_unique<ZEngine::Applications::AppRenderPipeline>();
    ZUIContext main_context = {};
    pipeline->ZUICtx        = &main_context;
    editor->RenderPipeline  = pipeline.get();
    struct ResetPipeline
    {
        Tetragrama::Editor& Editor;
        ~ResetPipeline()
        {
            Editor.RenderPipeline = nullptr;
        }
    } reset{*editor};

    Access::Open(settings, ThemePage);
    Frame();
    ASSERT_NE(Find("##ui_reduced_motion"), nullptr);
    Toggle("##cb_##ui_reduced_motion");
    EXPECT_TRUE(main_context.Style.ReducedMotion);
    EXPECT_TRUE(ctx.Style.ReducedMotion);
    Toggle("Reset##stg_reset");
    EXPECT_FALSE(main_context.Style.ReducedMotion);
    EXPECT_FALSE(ctx.Style.ReducedMotion);
}

TEST_F(ZUISettingsTest, DiagnosticsCoverEveryModeAndAssetAndLightCondition)
{
    Frame();
    EXPECT_NE(Text().find("Runtime bake state and per-viewport previews are intentionally not scene data."), std::string::npos);
    EXPECT_NE(Text().find("No primary celestial light is assigned; the sky has no direct sun source."), std::string::npos);
    scene.Sky.Mode = ZEngine::Rendering::Scenes::SkyMode::HDRI;
    Frame();
    EXPECT_NE(Text().find("No HDRI asset is assigned. The runtime will select its safe environment state."), std::string::npos);
    scene.Sky.EnvironmentMap        = uuids::uuid::from_string("27c0d523-66ab-4b61-a75e-bcd3e4cb2f89").value();
    scene.Sky.PrimaryCelestialLight = scene.Sky.EnvironmentMap;
    Frame();
    EXPECT_NE(Text().find("HDRI is referenced by stable asset UUID; generated cache paths are not scene data."), std::string::npos);
    EXPECT_EQ(Text().find("No primary celestial light"), std::string::npos);
    scene.Sky.Mode = ZEngine::Rendering::Scenes::SkyMode::SkySphere;
    Frame();
    EXPECT_NE(Text().find("Runtime bake state and per-viewport previews are intentionally not scene data."), std::string::npos);
}

TEST_F(ZUISettingsTest, LayoutUsesLabelColumnAndBothResetActionsRestorePanels)
{
    struct View : ZUIPanelView
    {
        void BuildContent(ZUIContext*, float[4]) override {}
    };
    View view   = {};
    view.Title  = "Outliner";
    auto* panel = panels.AddPanel(ZUIDockHashName("Outliner"));
    ASSERT_NE(panel, nullptr);
    panels.AddView(panel, &view);
    Access::Open(settings, LayoutPage);
    Frame();
    auto* row = Find("##lp_r0");
    ASSERT_NE(row, nullptr);
    EXPECT_FLOAT_EQ(row->FirstChild->ComputedSize[0], 152.f);
    EXPECT_FLOAT_EQ(row->Gap, 12.f);
    EXPECT_EQ(Text().find("Panels"), std::string::npos);
    panels.SetPanelVisible("Outliner", false);
    EXPECT_FALSE(panels.IsPanelVisible("Outliner"));
    Toggle("Reset Layout##lp_rst");
    EXPECT_TRUE(panels.IsPanelVisible("Outliner"));
    panels.SetPanelVisible("Outliner", false);
    Toggle("Reset##stg_reset");
    EXPECT_TRUE(panels.IsPanelVisible("Outliner"));
}

TEST_F(ZUISettingsTest, AllSkyHeadersToggleWithoutLosingValuesAndSphereSunValuesStayEnabled)
{
    Access::OpenAll(settings);
    Frame();
    const char* titles[] = {"Source", "Environment light", "Planet", "Molecular", "Aerosols", "Ozone", "Sun", "Ground", "Diagnostics"};
    for (const char* title : titles)
    {
        char key[80] = {};
        snprintf(key, sizeof(key), "##ch_%s", title);
        // FocusPass excludes fully scrolled-away controls. Present the target
        // at the scroll origin before delivering its keyboard activation.
        auto* header = Find(key);
        ASSERT_NE(header, nullptr);
        auto* scroll    = ZUIStateGetOrInsert(&ctx.StateStore, Key("##stg_scroll"));
        scroll->ScrollY = scroll->ScrollYTarget = std::max(0.f, header->ScreenMin[1] - Find("##stg_scroll")->ScreenMin[1] + scroll->ScrollY);
        ctx.Style.ReducedMotion                 = true;
        Frame();
        Toggle(key);
        Toggle(key, true);
    }
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 1.f);
    EXPECT_FLOAT_EQ(scene.Sky.Atmosphere.SunAngularRadiusRadians, .00465f);
    scene.Sky.Mode               = ZEngine::Rendering::Scenes::SkyMode::SkySphere;
    scene.Sky.Sphere.ShowSunDisc = false;
    Frame();
    Frame();
    ASSERT_NE(Find("##sky_sphere_radius_track"), nullptr);
    EXPECT_TRUE(Find("##sky_sphere_radius_track")->Flags & ZUI_Clickable);
    EXPECT_FALSE(Find("##sky_sphere_radius_track")->Flags & ZUI_Disabled);
    EXPECT_TRUE(Find("##sky_sphere_intensity_track")->Flags & ZUI_Clickable);
}

TEST_F(ZUISettingsTest, ReadOnlyPagesDisableAuthoredControlsButNotSectionsCameraPreferenceOrClose)
{
    scene.SourceReadOnly = true;
    Access::OpenAll(settings);
    Frame();
    EXPECT_EQ(ctx.DisabledDepth, 0);
    EXPECT_FALSE(ctx.Disabled);
    ASSERT_NE(Find("##sky_intensity_track"), nullptr);
    EXPECT_TRUE(Find("##sky_intensity_track")->Flags & ZUI_Disabled);
    EXPECT_TRUE(Find("Reset##stg_reset")->Flags & ZUI_Disabled);
    EXPECT_FALSE(Find("Close##stg_closebtn")->Flags & ZUI_Disabled);
    EXPECT_FALSE(Find("##ch_Source")->Flags & ZUI_Disabled);
    ASSERT_NE(Find("##sky_atm_camera_ground_cb"), nullptr);
    EXPECT_FALSE(Find("##sky_atm_camera_ground_cb")->Flags & ZUI_Disabled);
    scene.Sky.EnvironmentIntensity = 9.f;
    Toggle("Reset##stg_reset");
    ASSERT_TRUE(ProcessSettings());
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 9.f);
    Access::Open(settings, 0);
    Frame();
    EXPECT_TRUE(Find("##sg_cs_s")->Flags & ZUI_Disabled);
    EXPECT_EQ(ctx.DisabledDepth, 0);
    EXPECT_FALSE(ctx.Disabled);
}

TEST_F(ZUISettingsTest, OpeningGridWithValidValuesOutsideTheCompactControlRangeDoesNotAuthorChanges)
{
    Access::Open(settings, 0);
    scene.AuthoredGrid.BaseSpacing  = 4.f;
    scene.AuthoredGrid.Origin.y     = 500.f;
    scene.AuthoredGrid.FadeRadius   = 10000.f;
    scene.AuthoredGrid.LineWidth    = 8.f;
    scene.AuthoredGrid.FadeStrength = 0.f;
    const auto before               = scene.AuthoredGrid;
    Frame();
    ASSERT_TRUE(ProcessSettings());
    EXPECT_TRUE(ZEngine::ECS::EqualSceneGridSettings(scene.AuthoredGrid, before));
    EXPECT_FALSE(scene.IsDirty());
}

TEST_F(ZUISettingsTest, GridSettingsUsePlaneAndUVTerminologyRatherThanFixedGroundAxes)
{
    Access::Open(settings, 0);
    Frame();
    const auto text = Text();
    EXPECT_NE(text.find("Plane Origin Y"), std::string::npos);
    EXPECT_NE(text.find("U Axis"), std::string::npos);
    EXPECT_NE(text.find("V Axis"), std::string::npos);
    EXPECT_EQ(text.find("Ground Y"), std::string::npos);
    EXPECT_EQ(text.find("X Axis"), std::string::npos);
    EXPECT_EQ(text.find("Z Axis"), std::string::npos);
}

TEST_F(ZUISettingsTest, OpeningAndHoveringGridOrActivatingAnotherPageDoesNotSelectTheGrid)
{
    Access::Open(settings, 0);
    const auto revision = editor->Session.Selection().Revision();
    Frame();
    auto* nav = Find("##nav_0");
    ASSERT_NE(nav, nullptr);
    ZUIFeedMousePos(&ctx, (nav->ScreenMin[0] + nav->ScreenMax[0]) * .5f, (nav->ScreenMin[1] + nav->ScreenMax[1]) * .5f);
    Frame();
    Frame();
    EXPECT_EQ(editor->Session.PendingRequestCount(), 0u);
    EXPECT_EQ(editor->Session.Selection().Revision(), revision);
    Toggle("##nav_1");
    EXPECT_EQ(editor->Session.PendingRequestCount(), 0u);
    EXPECT_EQ(editor->Session.Selection().ActiveSceneTarget(), Tetragrama::SceneTarget::None);
    EXPECT_EQ(editor->Session.Selection().Revision(), revision);
    EXPECT_FALSE(scene.IsDirty());
}

TEST_F(ZUISettingsTest, ExplicitGridRowMouseEnterAndSpaceQueueSelectionWithoutAuthoringDuringBuild)
{
    using namespace ZEngine::ECS;
    using namespace ZEngine::ECS::Components;
    const auto entity   = world.CreateEntity();
    const auto identity = *uuids::uuid::from_string("22222222-2222-4222-8222-222222222222");
    world.AddComponent<UUIDComponent>(entity, {identity});
    world.AddComponent<TransformComponent>(entity, {});
    for (uint32_t activation = 0; activation < 3; ++activation)
    {
        ASSERT_TRUE(editor->Session.BeginMutationPhase());
        ASSERT_TRUE(editor->Session.Select(entity));
        editor->Session.EndMutationPhase();
        const auto revision = editor->Session.DocumentRevision();
        const auto before   = scene.AuthoredGrid;
        Access::Open(settings, 0);
        Frame();
        auto* nav = Find("##nav_0");
        ASSERT_NE(nav, nullptr);
        EXPECT_FLOAT_EQ(nav->ComputedSize[1], 28.f);
        EXPECT_FALSE(nav->Flags & ZUI_Disabled);
        if (activation == 0)
        {
            ZUIFeedMousePos(&ctx, (nav->ScreenMin[0] + nav->ScreenMax[0]) * .5f, (nav->ScreenMin[1] + nav->ScreenMax[1]) * .5f);
            Frame();
            ZUIFeedMouseButton(&ctx, 0, true);
            Frame();
            ZUIFeedMouseButton(&ctx, 0, false);
            Frame();
        }
        else
        {
            Toggle("##nav_0", activation == 2);
        }
        EXPECT_EQ(editor->Session.PendingRequestCount(), 1u);
        EXPECT_EQ(editor->Session.Selection().ActiveUUID(), identity);
        EXPECT_EQ(editor->Session.Selection().ActiveSceneTarget(), Tetragrama::SceneTarget::None);
        EXPECT_EQ(editor->Session.DocumentRevision(), revision);
        EXPECT_TRUE(EqualSceneGridSettings(scene.AuthoredGrid, before));
        EXPECT_FALSE(scene.IsDirty());
        ASSERT_TRUE(ProcessSettings());
        EXPECT_EQ(editor->Session.Selection().ActiveSceneTarget(), Tetragrama::SceneTarget::Grid);
        EXPECT_TRUE(editor->Session.Selection().Entities().empty());
        EXPECT_EQ(editor->Session.History().UndoCount(), 0u);
        EXPECT_EQ(editor->Session.DocumentRevision(), revision);
        EXPECT_FALSE(scene.IsDirty());
    }
}

TEST_F(ZUISettingsTest, ExplicitGridSelectionCancelsPreviewAtMutationTimeWithoutDiscardingRedo)
{
    using namespace ZEngine::ECS;
    using namespace ZEngine::ECS::Components;
    const auto entity = world.CreateEntity();
    world.AddComponent<UUIDComponent>(entity, {*uuids::uuid::from_string("22222222-2222-4222-8222-222222222222")});
    world.AddComponent<TransformComponent>(entity, {});
    ASSERT_TRUE(editor->Session.BeginMutationPhase());
    ASSERT_TRUE(editor->Session.Select(entity));
    const auto target = editor->Session.TargetFor(entity);
    ASSERT_TRUE(editor->Session.BeginTransform({&target, 1}));
    LocalTransformValue value = {};
    value.Position.x          = 4.f;
    ASSERT_TRUE(editor->Session.PreviewTransforms({&value, 1}));
    ASSERT_TRUE(editor->Session.Commit());
    ASSERT_TRUE(editor->Session.Undo());
    ASSERT_TRUE(editor->Session.BeginTransform({&target, 1}));
    value.Position.x = 9.f;
    ASSERT_TRUE(editor->Session.PreviewTransforms({&value, 1}));
    editor->Session.EndMutationPhase();
    Access::Open(settings, 0);
    Frame();
    Toggle("##nav_0");
    EXPECT_TRUE(editor->Session.Active());
    EXPECT_FLOAT_EQ(world.GetComponent<TransformComponent>(entity)->Position.x, 9.f);
    ASSERT_TRUE(ProcessSettings());
    EXPECT_FALSE(editor->Session.Active());
    EXPECT_FLOAT_EQ(world.GetComponent<TransformComponent>(entity)->Position.x, 0.f);
    EXPECT_EQ(editor->Session.Selection().ActiveSceneTarget(), Tetragrama::SceneTarget::Grid);
    EXPECT_EQ(editor->Session.History().UndoCount(), 0u);
    EXPECT_EQ(editor->Session.History().RedoCount(), 1u);
    EXPECT_FALSE(scene.IsDirty());
    ASSERT_TRUE(editor->Session.BeginMutationPhase());
    ASSERT_TRUE(editor->Session.Redo());
    editor->Session.EndMutationPhase();
    EXPECT_FLOAT_EQ(world.GetComponent<TransformComponent>(entity)->Position.x, 4.f);
}

TEST_F(ZUISettingsTest, ReadOnlyGridRemainsExplicitlySelectableWithoutEnablingAuthoredControls)
{
    scene.SourceReadOnly = true;
    Access::Open(settings, 0);
    Frame();
    Toggle("##nav_0", true);
    EXPECT_EQ(editor->Session.PendingRequestCount(), 1u);
    ASSERT_TRUE(ProcessSettings());
    EXPECT_EQ(editor->Session.Selection().ActiveSceneTarget(), Tetragrama::SceneTarget::Grid);
    EXPECT_FALSE(editor->Session.Editable());
    EXPECT_EQ(editor->Session.History().UndoCount(), 0u);
    EXPECT_FALSE(scene.IsDirty());
    Frame();
    ASSERT_NE(Find("##sg_cs_s"), nullptr);
    EXPECT_TRUE(Find("##sg_cs_s")->Flags & ZUI_Disabled);
    EXPECT_FALSE(Find("##nav_0")->Flags & ZUI_Disabled);
}

TEST_F(ZUISettingsTest, RetainedGridNavigationCannotSelectANewEpochUntilExplicitlyReactivated)
{
    Access::Open(settings, 0);
    Frame();
    ASSERT_TRUE(editor->Session.BeginMutationPhase());
    ASSERT_TRUE(editor->Session.BindScene(&world));
    ASSERT_TRUE(scene.AttachSession(editor->Session, *engine));
    editor->Session.EndMutationPhase();
    Toggle("##nav_0");
    EXPECT_EQ(editor->Session.PendingRequestCount(), 0u);
    EXPECT_EQ(editor->Session.Selection().ActiveSceneTarget(), Tetragrama::SceneTarget::None);
    Toggle("##nav_0", true);
    EXPECT_EQ(editor->Session.PendingRequestCount(), 1u);
    ASSERT_TRUE(ProcessSettings());
    EXPECT_EQ(editor->Session.Selection().ActiveSceneTarget(), Tetragrama::SceneTarget::Grid);
}

TEST_F(ZUISettingsTest, AGridRowPressCannotCompleteAgainstAReplacementScene)
{
    Access::Open(settings, 0);
    Frame();
    const auto* nav = Find("##nav_0");
    ASSERT_NE(nav, nullptr);
    ZUIFeedMousePos(&ctx, (nav->ScreenMin[0] + nav->ScreenMax[0]) * .5f, (nav->ScreenMin[1] + nav->ScreenMax[1]) * .5f);
    Frame();
    ZUIFeedMouseButton(&ctx, 0, true);
    Frame();
    ASSERT_EQ(ctx.ActiveKey, Key("##nav_0"));
    ASSERT_TRUE(editor->Session.BeginMutationPhase());
    ASSERT_TRUE(editor->Session.BindScene(&world));
    ASSERT_TRUE(scene.AttachSession(editor->Session, *engine));
    editor->Session.EndMutationPhase();
    Frame();
    EXPECT_EQ(ctx.ActiveKey, 0u);
    EXPECT_TRUE(Find("##nav_0")->Flags & ZUI_Disabled);
    ZUIFeedMouseButton(&ctx, 0, false);
    Frame();
    EXPECT_EQ(editor->Session.PendingRequestCount(), 0u);
    EXPECT_EQ(editor->Session.Selection().ActiveSceneTarget(), Tetragrama::SceneTarget::None);
    EXPECT_FALSE(Find("##nav_0")->Flags & ZUI_Disabled);
    EXPECT_EQ(ctx.DisabledDepth, 0);
    EXPECT_FALSE(ctx.Disabled);
}

TEST_F(ZUISettingsTest, GridResetQueuesAuthoredValuesThenSynchronizesRuntimeWithoutResettingSky)
{
    Access::Open(settings, 0);
    scene.AuthoredGrid.BaseSpacing = .7f;
    scene.AuthoredGrid.Origin.y    = 42.f;
    scene.Sky.EnvironmentIntensity = 9.f;
    Frame();
    Toggle("Reset##stg_reset");
    EXPECT_FLOAT_EQ(scene.AuthoredGrid.BaseSpacing, .7f);
    EXPECT_FLOAT_EQ(scene.AuthoredGrid.Origin.y, 42.f);
    EXPECT_TRUE(ZEngine::ECS::EqualSceneGridSettings(editor->SceneGridForUI(), {}));
    ASSERT_TRUE(ProcessSettings());
    EXPECT_TRUE(ZEngine::ECS::EqualSceneGridSettings(scene.AuthoredGrid, {}));
    EXPECT_FLOAT_EQ(scene.Grid.Origin.y, 0.f);
    EXPECT_FLOAT_EQ(scene.Grid.CellSize, .025f);
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 9.f);
    EXPECT_TRUE(scene.IsDirty());
    EXPECT_EQ(editor->Session.History().UndoCount(), 1u);
    EXPECT_EQ(scene.ExternalRevision(), 0u);
    ASSERT_TRUE(editor->Session.BeginMutationPhase());
    ASSERT_TRUE(editor->Session.Undo());
    editor->Session.EndMutationPhase();
    EXPECT_FLOAT_EQ(scene.AuthoredGrid.BaseSpacing, .7f);
    EXPECT_FLOAT_EQ(scene.AuthoredGrid.Origin.y, 42.f);
    EXPECT_FLOAT_EQ(scene.Grid.Origin.y, 42.f);
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 9.f);
    EXPECT_FALSE(scene.IsDirty());
}

TEST_F(ZUISettingsTest, PrimaryLightPickerListsPureECSLightsAndQueuesSelectionWithoutCreatingIdentity)
{
    using namespace ZEngine::ECS;
    using namespace ZEngine::ECS::Components;
    const auto identity = *uuids::uuid::from_string("22222222-2222-4222-8222-222222222222");
    const auto entity   = world.CreateEntity();
    world.AddComponent<UUIDComponent>(entity, {identity});
    world.AddComponent<TransformComponent>(entity, {});
    world.AddComponent<LightComponent>(entity, {});
    world.AddComponent<NameComponent>(entity, {"Pure ECS Sun"});
    const auto anonymous = world.CreateEntity();
    world.AddComponent<LightComponent>(anonymous, {});
    world.AddComponent<TransformComponent>(anonymous, {});
    world.AddComponent<NameComponent>(anonymous, {"Anonymous Sun"});
    Frame();
    ASSERT_NE(Find("##combo_btn_##sky_light"), nullptr);
    Toggle("##combo_btn_##sky_light");
    ctx.EnterPressed = false;
    Frame();
    EXPECT_NE(Text().find("Pure ECS Sun"), std::string::npos);
    EXPECT_EQ(Text().find("Anonymous Sun"), std::string::npos);
    EXPECT_FALSE(world.HasComponent<UUIDComponent>(anonymous));
    char item[196] = {};
    snprintf(item, sizeof(item), "Pure ECS Sun##sky_light_%u_%u", entity.Index, entity.Generation);
    ASSERT_NE(Find(item), nullptr);
    Toggle(item);
    EXPECT_TRUE(scene.Sky.PrimaryCelestialLight.is_nil());
    EXPECT_EQ(editor->SceneSkyForUI().PrimaryCelestialLight, identity);
    ASSERT_TRUE(ProcessSettings());
    EXPECT_EQ(scene.Sky.PrimaryCelestialLight, identity);
    ctx.EnterPressed = false;
    Frame();
    EXPECT_NE(Text().find("Pure ECS Sun"), std::string::npos);
}

TEST_F(ZUISettingsTest, RepeatedSliderInputAccumulatesInPendingViewWithoutAuthoredWritesDuringBuild)
{
    Frame();
    const auto revision = scene.SkyRevision.value.load();
    for (uint32_t i = 0; i < 3; ++i)
    {
        ctx.FocusKey          = Key("##sky_intensity_track");
        ctx.KeyboardFocus     = true;
        ctx.ArrowRightPressed = true;
        Frame();
        EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 1.f);
        EXPECT_FLOAT_EQ(editor->SceneSkyForUI().EnvironmentIntensity, 1.f + .32f * float(i + 1));
        EXPECT_EQ(scene.SkyRevision.value.load(), revision);
        EXPECT_FALSE(scene.IsDirty());
    }
    ctx.ArrowRightPressed = false;
    ASSERT_TRUE(ProcessSettings());
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 1.96f);
    EXPECT_EQ(scene.SkyRevision.value.load(), revision + 1);
    EXPECT_TRUE(scene.IsDirty());
}

TEST_F(ZUISettingsTest, SceneRebindRetiresOldSliderOwnershipAndPrimaryPopupWithoutEditingTheNewScene)
{
    Frame();
    ZUIOpenPopup(&ctx, "##sky_light", 0.f, 22.f);
    Frame();
    ASSERT_EQ(ctx.PopupStackSize, 1u);
    ctx.ActiveKey = ctx.FocusKey = ctx.HotKey = Key("##sky_intensity_track");
    ctx.MouseDown[0]                          = true;
    ctx.ArrowRightPressed                     = true;
    ASSERT_TRUE(editor->Session.BeginMutationPhase());
    ASSERT_TRUE(editor->Session.BindScene(&world));
    editor->Session.EndMutationPhase();
    Frame();
    EXPECT_EQ(ctx.PopupStackSize, 0u);
    EXPECT_EQ(ctx.ActiveKey, 0u);
    EXPECT_NE(ctx.FocusKey, Key("##sky_intensity_track"));
    EXPECT_FLOAT_EQ(editor->SceneSkyForUI().EnvironmentIntensity, 1.f);
    ASSERT_TRUE(ProcessSettings());
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 1.f);
    EXPECT_FALSE(scene.IsDirty());
    ctx.ArrowRightPressed = false;
    Frame();
    EXPECT_FALSE(Find("##sky_intensity_track")->Flags & ZUI_Disabled);
    EXPECT_FLOAT_EQ(scene.Sky.EnvironmentIntensity, 1.f);
}
