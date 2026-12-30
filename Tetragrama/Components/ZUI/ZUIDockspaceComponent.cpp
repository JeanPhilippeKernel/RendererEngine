#include <Tetragrama/Components/ZUI/ZUIChrome.h>
#include <Tetragrama/Components/ZUI/ZUIDockspaceComponent.h>
#include <Tetragrama/Components/ZUI/ZUIRecentScenes.h>
#include <Tetragrama/Editor.h>
#include <Tetragrama/EditorScene.h>
#include <Tetragrama/Panels/SettingsPanel.h>
#include <ZEngine/Core/MainThreadScheduler.h>
#include <ZEngine/Core/VFS/Registry/AssetRegistry.h>
#include <ZEngine/ECS/ActorManager.h>
#include <ZEngine/ECS/Components/LightComponent.h>
#include <ZEngine/ECS/Components/NameComponent.h>
#include <ZEngine/ECS/Components/TransformComponent.h>
#include <ZEngine/ECS/Components/UUIDComponent.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Logging/LoggerDefinition.h>
#include <ZEngine/Managers/AssetManager.h>
#include <ZEngine/UI/ZUIDockspace.h>
#include <ZEngine/UI/ZUIFont.h>
#include <ZEngine/UI/ZUITokens.h>
#include <ZEngine/UI/ZUIWidgets.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

using namespace ZEngine::UI;
using PlayHostState       = Tetragrama::EditorPlayCaptureHost::State;
using PlayCoordinatorMode = Tetragrama::EditorPlayCoordinator::Mode;

namespace Tetragrama::Components
{
    static constexpr float k_dim[4] = {0.55f, 0.55f, 0.60f, 1.f};

    // Trim only the display title; the complete hidden ID must survive.
    static void            PanelMenuLabel(char (&label)[ZUIMenuLabelCapacity], const ZUIPanelView& view, cstring prefix, cstring action)
    {
        constexpr size_t hex_digits_per_byte = 2;
        constexpr size_t key_digits          = sizeof(view.Key) * hex_digits_per_byte;
        const size_t     reserved            = ZEngine::Helpers::secure_strlen(prefix) + ZEngine::Helpers::secure_strlen(action) + sizeof("##_") + key_digits;
        const size_t     limit               = reserved < sizeof(label) ? sizeof(label) - reserved : 0;
        const char*      title               = view.MenuTitle ? view.MenuTitle : view.Title;
        const char*      separator           = std::strstr(title, "##");
        size_t           bytes               = separator ? static_cast<size_t>(separator - title) : ZEngine::Helpers::secure_strlen(title);
        if (bytes > limit)
        {
            constexpr auto utf8_continuation_mask = 0b11000000;
            constexpr auto utf8_continuation_bits = 0b10000000;
            bytes                                 = limit;
            while (bytes && (static_cast<unsigned char>(title[bytes]) & utf8_continuation_mask) == utf8_continuation_bits)
            {
                --bytes;
            }
        }
        std::snprintf(label, sizeof(label), "%s%.*s##%s_%0*llx", prefix, static_cast<int>(bytes), title, action, static_cast<int>(key_digits), static_cast<unsigned long long>(view.Key));
    }

    void ZUIDockspaceComponent::Initialize(Tetragrama::Layers::ZUILayer* parent, cstring name, bool visibility)
    {
        ParentLayer = parent;
        Name        = name;
        Visible     = visibility;
    }

    void ZUIDockspaceComponent::BuildUI(ZUIContext* ctx)
    {
        if (!Visible)
        {
            return;
        }

        float   sw      = (float) ctx->ScreenW;
        float   sh      = (float) ctx->ScreenH;

        // Full-screen overlay — alpha=0 background so ZFill() children resolve
        // correctly, but visually transparent. Renders on top of PanelManagerComponent.
        ZUIBox* bg      = ZUIBeginColumn(ctx, "##dockspace_bg", ZPx(sw), ZPx(sh));
        bg->Flags       = bg->Flags | ZUI_DrawBackground | ZUI_FloatX | ZUI_FloatY;
        bg->FloatPos[0] = 0.f;
        bg->FloatPos[1] = 0.f;
        ZUIBoxSetColor(bg, 0.f, 0.f, 0.f, 0.f);
        bg->EdgeSoftness = 0.f;

        // Platform-aware shortcut display strings
#if defined(__APPLE__)
        static constexpr const char* kMod          = "Cmd+";
        static constexpr const char* kModShift     = "Cmd+Shift+";
        static constexpr const char* kQuitShortcut = "Cmd+Q";
#else
        static constexpr const char* kMod          = "Ctrl+";
        static constexpr const char* kModShift     = "Ctrl+Shift+";
        static constexpr const char* kQuitShortcut = "Alt+F4";
#endif
        char sc_new[24] = {}, sc_open[24] = {}, sc_save[24] = {}, sc_save_as[24] = {}, sc_undo[24] = {}, sc_redo[24] = {}, sc_all[24] = {};
        snprintf(sc_new, sizeof(sc_new), "%sN", kMod);
        snprintf(sc_open, sizeof(sc_open), "%sO", kMod);
        snprintf(sc_save, sizeof(sc_save), "%sS", kMod);
        snprintf(sc_save_as, sizeof(sc_save_as), "%sS", kModShift);
        snprintf(sc_undo, sizeof(sc_undo), "%sZ", kMod);
        snprintf(sc_redo, sizeof(sc_redo), "%sY", kMod);
        snprintf(sc_all, sizeof(sc_all), "%sA", kMod);

        // Menu bar
        if (ZUIBeginMenuBar(ctx))
        {
            // Engine mark: the app logo, a 26 px box whose artwork fills ~19 px so the mark sits at x=12
            // as in Figma; menus start at x=43 (labels at 54, 22 px apart).
            if (!m_logo_requested)
            {
                m_logo_requested = true;
                const auto* eng  = ZEngine::Engine::GetContext();
                if (eng && eng->EngineAssetsNativeRoot && eng->RenderResourceManager)
                {
                    const auto logo_path = (std::filesystem::path(eng->EngineAssetsNativeRoot) / "Settings/Icons/AppIconWhite.png").string();
                    m_logo_texture       = eng->RenderResourceManager->SubmitTextureFile(logo_path.c_str());
                }
            }
            ZUISpacer(ctx, 9.f);
            {
                ZUIBox* mark  = ZUIPushBox(ctx, "##engine_mark", 13, m_logo_texture.Valid() ? ZUI_DrawBackground : ZUI_None);
                mark->Size[0] = ZPx(26.f);
                mark->Size[1] = ZPx(26.f);
                if (m_logo_texture.Valid())
                {
                    mark->TextureIndex         = (uint32_t) m_logo_texture.Index;
                    mark->TextureGeneration    = m_logo_texture.Generation;
                    mark->TextureIdentityKnown = true;
                    mark->TextureFlipV         = true;
                    ZUIBoxSetColor(mark, 1.f, 1.f, 1.f, 1.f); // quad must have alpha > 0 to be emitted
                    mark->EdgeSoftness = 0.f;
                }
                ZUIPopBox(ctx);
            }
            ZUISpacer(ctx, 8.f);

            // "File" menu
            ctx->PopupDesiredW = 280.f; // Figma "File menu" width; consumed only if the popup is open
            if (ZUIBeginMenu(ctx, "File"))
            {
                auto* file_app = (ParentLayer && ParentLayer->CurrentApp) ? reinterpret_cast<EditorPtr>(ParentLayer->CurrentApp) : nullptr;

                if (ZUIMenuItemEx(ctx, "New Scene" ZUI_GLYPH_ELLIPSIS, sc_new, false, true, (int) ZUIIcon::Plus))
                {
                    if (file_app)
                    {
                        (void) file_app->RequestNewScene();
                    }
                }
                if (ZUIMenuItemEx(ctx, "Open Scene" ZUI_GLYPH_ELLIPSIS, sc_open, false, true, (int) ZUIIcon::Folder))
                {
                    ZEngine::Core::MainThreadScheduler::Post(file_app, [](void* ptr) {
                        if (auto* app = reinterpret_cast<EditorPtr>(ptr))
                        {
                            app->OpenSceneDialog();
                        }
                    });
                }
                if (Recent().File.empty() && file_app && file_app->Configuration)
                {
                    Recent().LoadProject(file_app->Configuration->WorkingSpacePath.c_str());
                }
                ctx->PopupDesiredW = 270.f; // Figma "Open Recent submenu" width
                if (ZUIBeginSubMenu(ctx, "Open Recent", true, (int) ZUIIcon::Layers))
                {
                    if (Recent().Count == 0)
                    {
                        ZUIMenuItemEx(ctx, "No recent scenes", nullptr, false, false);
                    }
                    for (int ri = 0; ri < Recent().Count; ++ri)
                    {
                        char name[128] = {}, age[32] = {}, label[160] = {};
                        RecentScenes::Stem(Recent().Items[ri].Path, name, sizeof(name));
                        RecentScenes::Age(Recent().Items[ri].Time, age, sizeof(age));
                        snprintf(label, sizeof(label), "%s##recent%d", name, ri);
                        if (ZUIMenuItemEx(ctx, label, age, false, true, (int) ZUIIcon::Grid3x3))
                        {
                            const std::string path = Recent().Items[ri].Path;
                            if (file_app)
                            {
                                file_app->OpenScene(path.c_str());
                            }
                        }
                    }
                    ZUISeparator(ctx);
                    if (ZUIMenuItemEx(ctx, "Clear Recent Scenes", nullptr, false, Recent().Count > 0))
                    {
                        Recent().Clear();
                    }
                    ZUIEndSubMenu(ctx);
                }
                ctx->PopupDesiredW = 280.f;
                ZUISeparator(ctx);
                if (ZUIMenuItemEx(ctx, "Save", sc_save, false, true, (int) ZUIIcon::Save))
                {
                    ZEngine::Core::MainThreadScheduler::Post(file_app, [](void* ptr) {
                        if (auto* app = reinterpret_cast<EditorPtr>(ptr))
                        {
                            app->SaveScene();
                        }
                    });
                }
                if (ZUIMenuItemEx(ctx, "Save As" ZUI_GLYPH_ELLIPSIS, sc_save_as))
                {
                    ZEngine::Core::MainThreadScheduler::Post(file_app, [](void* ptr) {
                        if (auto* app = reinterpret_cast<EditorPtr>(ptr))
                        {
                            app->SaveSceneAs();
                        }
                    });
                }
                ZUIMenuItemEx(ctx, "Save All", nullptr, false, false); // No Save All command yet (CB1).
                ZUISeparator(ctx);
                if (ZUIMenuItemEx(ctx, "Import" ZUI_GLYPH_ELLIPSIS, nullptr, false, true, (int) ZUIIcon::Image))
                {
                    if (file_app && file_app->Configuration)
                    {
                        file_app->Configuration->ShowImporter  = true;
                        file_app->Configuration->FocusImporter = true;
                    }
                }
                ZUIMenuItemEx(ctx, "Export Selected" ZUI_GLYPH_ELLIPSIS, nullptr, false, false);
                ZUISeparator(ctx);
                ZUIMenuItemEx(ctx, "Project Settings" ZUI_GLYPH_ELLIPSIS, nullptr, false, true, (int) ZUIIcon::SlidersHorizontal);
                ZUISeparator(ctx);
                if (ZUIMenuItemEx(ctx, "Exit", kQuitShortcut, false, true, (int) ZUIIcon::X))
                {
                    ZEngine::Core::MainThreadScheduler::Post(file_app, [](void*) { ZEngine::Engine::RequestApplicationClose(); });
                }
                ZUIEndMenu(ctx);
            }

            ctx->PopupDesiredW = 0.f;

            // "Edit" menu
            if (ZUIBeginMenu(ctx, "Edit"))
            {
                auto* edit_app  = (ParentLayer && ParentLayer->CurrentApp) ? static_cast<Editor*>(ParentLayer->CurrentApp) : nullptr;
                auto* session   = edit_app ? &edit_app->Session : nullptr;
                char  undo[192] = {};
                char  redo[192] = {};
                snprintf(undo, sizeof(undo), "Undo%s%s##editor_undo", session && session->History().UndoCount() ? " " : "", session ? session->History().UndoName() : "");
                snprintf(redo, sizeof(redo), "Redo%s%s##editor_redo", session && session->History().RedoCount() ? " " : "", session ? session->History().RedoName() : "");
                const bool text_owns_command = ctx->TextInputActive || ctx->ActiveModalKey != 0;
                if (ZUIMenuItemEx(ctx, undo, sc_undo, false, session && session->CanUndo() && !text_owns_command))
                {
                    if (!session->Request(EditorCommand::Undo))
                    {
                        ZENGINE_CORE_WARN("[Editor] {}", session->LastError())
                    }
                }
                if (ZUIMenuItemEx(ctx, redo, sc_redo, false, session && session->CanRedo() && !text_owns_command))
                {
                    if (!session->Request(EditorCommand::Redo))
                    {
                        ZENGINE_CORE_WARN("[Editor] {}", session->LastError())
                    }
                }
                ZUIEndMenu(ctx);
            }

            // "Window" menu
            if (ZUIBeginMenu(ctx, "Window"))
            {
                auto*      window_app = (ParentLayer && ParentLayer->CurrentApp) ? static_cast<Editor*>(ParentLayer->CurrentApp) : nullptr;
                const auto panels     = window_app && ShellPanelManager ? window_app->RegisteredPanels() : std::span<ZUIPanelView* const>{};
                if (ZUIBeginSubMenu(ctx, "Show Panels", !panels.empty()))
                {
                    for (const auto* view : panels)
                    {
                        const bool detached = window_app->IsPanelDetached(view->Key);
                        if (!detached && !view->Closeable)
                        {
                            continue;
                        }
                        const bool visible                     = detached || ShellPanelManager->IsViewVisible(*view);
                        char       label[ZUIMenuLabelCapacity] = {};
                        PanelMenuLabel(label, *view, "", "show");
                        if (ZUIMenuItemEx(ctx, label, nullptr, visible, !detached))
                        {
                            ShellPanelManager->SetViewVisible(*view, !visible);
                        }
                    }
                    ZUIEndSubMenu(ctx);
                }
                ZUISeparator(ctx);
                for (const auto* view : panels)
                {
                    if (!view->Detachable)
                    {
                        continue;
                    }
                    const bool detached                    = window_app->IsPanelDetached(view->Key);
                    const bool enabled                     = detached || window_app->CanDetachPanel(view->Key);
                    char       label[ZUIMenuLabelCapacity] = {};
                    PanelMenuLabel(label, *view, detached ? "Dock Back: " : "Detach ", "dock");
                    if (ZUIMenuItemEx(ctx, label, nullptr, false, enabled))
                    {
                        if (detached)
                        {
                            window_app->RequestDockPanelToMain(view->Key);
                        }
                        else
                        {
                            window_app->RequestDetachPanel(view->Key);
                        }
                    }
                }
                if (window_app && ZUIBeginSubMenu(ctx, "Move Panel to Detached Window"))
                {
                    for (const auto* source : panels)
                    {
                        if (!source->Detachable)
                        {
                            continue;
                        }
                        const bool can_move                           = std::any_of(panels.begin(), panels.end(), [&](const auto* destination) { return window_app->CanMovePanelToWindow(source->Key, destination->Key); });
                        char       source_label[ZUIMenuLabelCapacity] = {};
                        PanelMenuLabel(source_label, *source, "", "source");
                        if (ZUIBeginSubMenu(ctx, source_label, can_move))
                        {
                            for (const auto* destination : panels)
                            {
                                if (!window_app->CanMovePanelToWindow(source->Key, destination->Key))
                                {
                                    continue;
                                }
                                char destination_label[ZUIMenuLabelCapacity] = {};
                                PanelMenuLabel(destination_label, *destination, "", "target");
                                if (ZUIMenuItemEx(ctx, destination_label))
                                {
                                    window_app->MovePanelToWindow(source->Key, destination->Key);
                                }
                            }
                            ZUIEndSubMenu(ctx);
                        }
                    }
                    ZUIEndSubMenu(ctx);
                }
                ZUIEndMenu(ctx);
            }

            // "Tools" menu
            if (ZUIBeginMenu(ctx, "Tools"))
            {
                auto* app = ParentLayer && ParentLayer->CurrentApp ? static_cast<Editor*>(ParentLayer->CurrentApp) : nullptr;
                if (ZUIMenuItemEx(ctx, "Engine Settings", nullptr, false, app != nullptr))
                {
                    app->OpenEngineSettings();
                }
                ZUIEndMenu(ctx);
            }

            // "Build" menu (no build pipeline in the editor yet)
            if (ZUIBeginMenu(ctx, "Build"))
            {
                ZUIMenuItemEx(ctx, "Build Lighting", nullptr, false, false);
                ZUIEndMenu(ctx);
            }

            // "Select" menu
            if (ZUIBeginMenu(ctx, "Select"))
            {
                if (ZUIMenuItemEx(ctx, "Select All", sc_all))
                {
                    if (ParentLayer && ParentLayer->CurrentApp)
                    {
                        auto* edit_app   = reinterpret_cast<EditorPtr>(ParentLayer->CurrentApp);
                        auto* edit_scene = reinterpret_cast<EditorScenePtr>(edit_app->CurrentScene);
                        auto* eng        = ZEngine::Engine::GetContext();
                        if (edit_scene && eng && eng->ActorManager && eng->ActorManager->Count() > 0)
                        {
                            bool found = false;
                            eng->ActorManager->ForEach([&](ZEngine::ECS::ActorHandle h, ZEngine::ECS::Actor*) {
                                if (!found)
                                {
                                    if (!edit_scene->SelectActor(*eng->ActorManager, h))
                                    {
                                        ZENGINE_CORE_WARN("[Editor] Could not queue the selection")
                                    }
                                    found = true;
                                }
                            });
                        }
                    }
                }
                ZUIMenuItemEx(ctx, "Select None", nullptr, false, false);
                ZUIEndMenu(ctx);
            }

            // "Actor" menu (actor creation lives in the Outliner for now)
            if (ZUIBeginMenu(ctx, "Actor"))
            {
                ZUIMenuItemEx(ctx, "Add Actor", nullptr, false, false);
                ZUIEndMenu(ctx);
            }

            // "Help" menu
            if (ZUIBeginMenu(ctx, "Help"))
            {
                ZUIMenuItemEx(ctx, "About ZEngine", nullptr, false, false);
                ZUIEndMenu(ctx);
            }

            // Project title, right-aligned (the native window supplies the window controls).
            {
                ZUIBox* fill  = ZUIPushBox(ctx, "##menu_fill", 11, ZUI_None);
                fill->Size[0] = ZFill();
                fill->Size[1] = ZPx(1.f);
                ZUIPopBox(ctx);

                auto*       title_app  = (ParentLayer && ParentLayer->CurrentApp) ? reinterpret_cast<EditorPtr>(ParentLayer->CurrentApp) : nullptr;
                const char* project    = (title_app && title_app->Configuration && !title_app->Configuration->ProjectName.empty()) ? title_app->Configuration->ProjectName.c_str() : "ZEngine";
                char        title[160] = {};
                snprintf(title, sizeof(title), "%s - Scene Editor", project);
                ZUILabel(ctx, title, ctx->Theme.TextDim);
                ZUISpacer(ctx, 12.f);
            }

            ZUIEndMenuBar(ctx);
        }

        // Scene tab row and main toolbar (Figma chrome, 100 px in total with the menu bar).
        {
            auto*       chrome_app   = (ParentLayer && ParentLayer->CurrentApp) ? reinterpret_cast<EditorPtr>(ParentLayer->CurrentApp) : nullptr;
            auto*       chrome_scene = chrome_app ? chrome_app->AuthoringScene() : nullptr;
            const char* scene_name   = chrome_app && chrome_app->Configuration && !chrome_app->Configuration->DefaultSceneName.empty() ? chrome_app->Configuration->DefaultSceneName.c_str() : "Untitled";
            if (chrome_scene && chrome_scene->Name && chrome_scene->Name[0])
            {
                scene_name = chrome_scene->Name;
            }
            Chrome::BuildSceneTabs(ctx, ShellPanelManager, scene_name, chrome_scene && chrome_scene->IsDirty());

            Chrome::ToolbarPlayState play = {};
            if (chrome_app)
            {
                const auto state     = chrome_app->PlayCaptureState();
                const auto mode      = chrome_app->PlayMode();
                const bool preparing = state == PlayHostState::PreparingResources || state == PlayHostState::Capturing || state == PlayHostState::WaitingResources || state == PlayHostState::Ready || state == PlayHostState::Cancelling;
                play.CanPlay         = state == PlayHostState::Idle || state == PlayHostState::Failed || (state == PlayHostState::Playing && mode == PlayCoordinatorMode::Paused);
                play.CanPause        = state == PlayHostState::Playing && mode == PlayCoordinatorMode::Play;
                play.CanStop         = preparing || state == PlayHostState::Playing || state == PlayHostState::ReturnError || state == PlayHostState::Recovery;
                play.CanStep         = state == PlayHostState::Playing && mode == PlayCoordinatorMode::Paused;
                play.Label           = state == PlayHostState::Returning ? "Stopping" : state == PlayHostState::ReturnError || state == PlayHostState::Recovery ? "Play error" : state == PlayHostState::Retiring ? "Finishing" : preparing ? "Starting" : mode == PlayCoordinatorMode::Play ? "Play" : mode == PlayCoordinatorMode::Paused || mode == PlayCoordinatorMode::Stepping ? "Paused" : "Edit";
                play.Error           = chrome_app->PlayError();
            }
            const Chrome::ToolbarResult tb = Chrome::BuildMainToolbar(ctx, play);
            if (chrome_app && (tb.Play || tb.Pause || tb.Stop || tb.Step))
            {
                if (tb.Play)
                {
                    ZEngine::Core::MainThreadScheduler::Post(chrome_app, [](void* ptr) { (void) static_cast<Editor*>(ptr)->RequestPlay(); });
                }
                else if (tb.Pause)
                {
                    ZEngine::Core::MainThreadScheduler::Post(chrome_app, [](void* ptr) { (void) static_cast<Editor*>(ptr)->RequestPause(); });
                }
                else if (tb.Stop)
                {
                    ZEngine::Core::MainThreadScheduler::Post(chrome_app, [](void* ptr) { (void) static_cast<Editor*>(ptr)->RequestStop(); });
                }
                else
                {
                    ZEngine::Core::MainThreadScheduler::Post(chrome_app, [](void* ptr) { (void) static_cast<Editor*>(ptr)->RequestStep(); });
                }
            }
            if (tb.SaveScene && chrome_app)
            {
                ZEngine::Core::MainThreadScheduler::Post(chrome_app, [](void* ptr) {
                    if (auto* app = reinterpret_cast<EditorPtr>(ptr))
                    {
                        app->SaveScene();
                    }
                });
            }
            if ((tb.NewActor || tb.NewCollection) && chrome_app && chrome_scene && chrome_scene->Session == &chrome_app->Session && chrome_app->Session.Editable() && !chrome_scene->SourceReadOnly)
            {
                if (!chrome_app->Session.RequestCollection(tb.NewCollection ? "Collection" : "Actor"))
                {
                    ZENGINE_CORE_WARN("[Editor] The actor request could not be queued.")
                }
            }
            if (tb.OpenSettings && chrome_app)
            {
                chrome_app->OpenEngineSettings();
            }
        }

        // Drag ghost: small box following the cursor during a drag, so the
        // user gets visual feedback regardless of which panel started it.
        if (ctx->DragSourceKey != 0)
        {
            ZUIDragCursor(ctx);
        }

        ZUIEndColumn(ctx);
    }
} // namespace Tetragrama::Components
