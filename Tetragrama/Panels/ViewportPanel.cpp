#include <Tetragrama/Editor.h>
#include <Tetragrama/Panels/ViewportPanel.h>
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/ECS/RuntimeWorldServices.h>
#include <ZEngine/Engine.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Rendering/Renderers/GraphicRenderer.h>
#include <ZEngine/UI/GameplayStatusOverlay.h>
#include <ZEngine/UI/ZUIFont.h>
#include <ZEngine/UI/ZUIWidgets.h>
#include <cstdio>
#include <cstring>
#include <iterator>

using namespace ZEngine::UI;
using namespace ZEngine::Helpers;

namespace Tetragrama::Panels
{
    void ViewportPanel::Initialize(Tetragrama::Layers::ZUILayer* layer)
    {
        m_layer = layer;
    }

    namespace
    {
        void QueueGizmoChange(EditorSession& session, const Gizmo::Change& change)
        {
            if (!session.RequestGizmoChange(change))
            {
                ZENGINE_CORE_WARN("[Gizmo] Toolbar request rejected; preferences were preserved")
            }
        }

        void SnapControl(ZUIContext* ctx, EditorSession& session, Gizmo::SnapTarget target, const char* key, const char* popup_key, ZUIIcon icon, const char* toggle_label)
        {
            const auto* setting = Gizmo::SnapFor(session.GizmoSettings(), target);
            if (!setting)
            {
                return;
            }
            const auto  presets = Gizmo::SnapPresets(target);
            const char* label   = "";
            for (const auto& preset : presets)
            {
                if (preset.Increment == setting->Increment)
                {
                    label = preset.Label;
                }
            }
            const auto signal = ZUIEditorControl(ctx, key, icon, label, true, setting->Enabled);
            ZUISetTooltip(ctx, signal, toggle_label);
            if (signal.Flags & ZUI_SignalClicked)
            {
                const auto* bounds = ZUIStateGetOrInsert(&ctx->StateStore, signal.Key);
                ZUIOpenPopup(ctx, popup_key, bounds ? bounds->ScreenMinX : ctx->MousePos[0], bounds ? bounds->ScreenMaxY : ctx->MousePos[1]);
            }

            const float previous_width = ctx->PopupDesiredW;
            ctx->PopupDesiredW         = Gizmo::Constants::SnapMenuWidthPx - ctx->Style.PopupInnerPaddingX * 2.f;
            if (ZUIBeginPopup(ctx, popup_key))
            {
                if (ZUIMenuItemEx(ctx, toggle_label, nullptr, setting->Enabled))
                {
                    QueueGizmoChange(session, {.Kind = Gizmo::ChangeKind::SnapEnabled, .Target = target, .Enabled = !setting->Enabled});
                }
                ZUISeparator(ctx);
                for (const auto& preset : presets)
                {
                    if (ZUIMenuItemEx(ctx, preset.Label, nullptr, preset.Increment == setting->Increment))
                    {
                        QueueGizmoChange(session, {.Kind = Gizmo::ChangeKind::SnapIncrement, .Target = target, .Increment = preset.Increment});
                    }
                }
                if (target == Gizmo::SnapTarget::Translation)
                {
                    ZUISeparator(ctx);
                    const bool shown = session.GizmoSettings().ShowGrid;
                    if (ZUIMenuItemEx(ctx, "Show grid", nullptr, shown))
                    {
                        QueueGizmoChange(session, {.Kind = Gizmo::ChangeKind::GridVisibility, .Enabled = !shown});
                    }
                }
                ZUIEndPopup(ctx);
            }
            ctx->PopupDesiredW = previous_width;
        }
    } // namespace

    void ViewportPanel::BuildProjectionControl(ZUIContext* ctx, const EditorSession& session, ZEngine::Controllers::ICameraController* controller)
    {
        using ZEngine::Rendering::Cameras::CameraType;
        const auto* camera = controller ? controller->GetCamera() : nullptr;
        const auto  type   = camera ? camera->Type : CameraType::UNDEFINED;
        const bool  usable = type == CameraType::PERSPECTIVE || type == CameraType::ORTHOGRAPHIC;
        const bool  locked = !usable || session.Active();
        if (locked)
        {
            ZUIBeginDisabled(ctx);
        }
        const auto signal = ZUIEditorControl(ctx, "##vp_persp", ZUIIcon::Box, type == CameraType::ORTHOGRAPHIC ? "Orthographic" : (usable ? "Perspective" : "Projection"), true);
        if (signal.Flags & ZUI_SignalClicked)
        {
            const auto* bounds = ZUIStateGetOrInsert(&ctx->StateStore, signal.Key);
            ZUIOpenPopup(ctx, "##vp_projection_menu", bounds ? bounds->ScreenMinX : ctx->MousePos[0], bounds ? bounds->ScreenMaxY : ctx->MousePos[1]);
        }
        if (ZUIBeginPopup(ctx, "##vp_projection_menu"))
        {
            // This is editor-camera navigation, not an authored edit. Explicit
            // choices cannot double-toggle or alter a captured gizmo projection.
            if (ZUIMenuItemEx(ctx, "Perspective", nullptr, type == CameraType::PERSPECTIVE) && !controller->SetProjectionType(CameraType::PERSPECTIVE))
            {
                ZENGINE_CORE_WARN("[Viewport] Controller rejected perspective projection")
            }
            if (ZUIMenuItemEx(ctx, "Orthographic", nullptr, type == CameraType::ORTHOGRAPHIC) && !controller->SetProjectionType(CameraType::ORTHOGRAPHIC))
            {
                ZENGINE_CORE_WARN("[Viewport] Controller rejected orthographic projection")
            }
            ZUIEndPopup(ctx);
        }
        if (locked)
        {
            ZUIEndDisabled(ctx);
        }
    }

    void ViewportPanel::BuildViewModeControl(ZUIContext* ctx, ZEngine::Rendering::SceneViewMode& mode)
    {
        using ZEngine::Rendering::SceneViewMode;
        const bool unlit   = mode == SceneViewMode::Unlit;
        const auto control = ZUIEditorControl(ctx, "##vp_lit", ZUIIcon::Sun, unlit ? "Unlit" : "Lit", true);
        if (control.Flags & ZUI_SignalClicked)
        {
            const auto* bounds = ZUIStateGetOrInsert(&ctx->StateStore, control.Key);
            ZUIOpenPopup(ctx, "##vp_view_mode_menu", bounds ? bounds->ScreenMinX : ctx->MousePos[0], bounds ? bounds->ScreenMaxY : ctx->MousePos[1]);
        }
        if (ZUIBeginPopup(ctx, "##vp_view_mode_menu"))
        {
            if (ZUIMenuItemEx(ctx, "Lit", nullptr, !unlit))
            {
                mode = SceneViewMode::Lit;
            }
            if (ZUIMenuItemEx(ctx, "Unlit", nullptr, unlit))
            {
                mode = SceneViewMode::Unlit;
            }
            ZUIEndPopup(ctx);
        }
    }

    void ViewportPanel::BuildTransformToolbar(ZUIContext* ctx, EditorSession& session)
    {
        const auto& state = session.GizmoSettings();
        const bool  grid  = session.Selection().ActiveSceneTarget() == SceneTarget::Grid;
        ZUIBox*     right = ZUIBeginRow(ctx, "##vp_transform", ZFit(), ZPx(ZEngine::UI::Metrics::HeightControl));
        right->Gap        = ZEngine::UI::Metrics::Space4;
        if (!session.Ready())
        {
            ZUIBeginDisabled(ctx);
        }
        const auto mode_control = [&](const char* key, ZUIIcon icon, Gizmo::Operation mode, const char* tooltip) {
            const auto signal = ZUIEditorControl(ctx, key, icon, nullptr, false, state.Mode == mode);
            ZUISetTooltip(ctx, signal, tooltip);
            if (signal.Flags & ZUI_SignalClicked)
            {
                QueueGizmoChange(session, {.Kind = Gizmo::ChangeKind::Operation, .Mode = mode});
            }
        };
        mode_control("##vp_sel", ZUIIcon::MousePointer2, Gizmo::Operation::Select, "Select (Q)");
        mode_control("##vp_move", ZUIIcon::Move, Gizmo::Operation::Translate, "Move (W)");
        mode_control("##vp_rot", ZUIIcon::Rotate3D, Gizmo::Operation::Rotate, "Rotate (E)");
        if (grid)
        {
            ZUIBeginDisabled(ctx);
        }
        mode_control("##vp_scale", ZUIIcon::Scaling, Gizmo::Operation::Scale, "Scale (R)");
        if (grid)
        {
            ZUIEndDisabled(ctx);
        }
        const bool local = grid || state.Space == TransformSpacePolicy::Local;
        if (grid)
        {
            ZUIBeginDisabled(ctx);
        }
        const auto space = ZUIEditorControl(ctx, "##vp_space", local ? ZUIIcon::Box : ZUIIcon::Globe, nullptr, false, local);
        ZUISetTooltip(ctx, space, local ? "Space: Local" : "Space: World");
        if (space.Flags & ZUI_SignalClicked)
        {
            QueueGizmoChange(session, {.Kind = Gizmo::ChangeKind::Space, .Space = local ? TransformSpacePolicy::World : TransformSpacePolicy::Local});
        }
        if (grid)
        {
            ZUIEndDisabled(ctx);
        }
        SnapControl(ctx, session, Gizmo::SnapTarget::Translation, "##vp_grid", "##vp_grid_menu", ZUIIcon::Grid3x3, "Snap to grid");
        SnapControl(ctx, session, Gizmo::SnapTarget::Rotation, "##vp_snaprot", "##vp_angle_menu", ZUIIcon::RotateCw, "Snap to angle");
        if (grid)
        {
            ZUIBeginDisabled(ctx);
        }
        SnapControl(ctx, session, Gizmo::SnapTarget::Scale, "##vp_snapscale", "##vp_scale_menu", ZUIIcon::Maximize, "Snap scale");
        if (grid)
        {
            ZUIEndDisabled(ctx);
        }
        if (!session.Ready())
        {
            ZUIEndDisabled(ctx);
        }
        ZUIEditorControl(ctx, "##vp_cam", ZUIIcon::Camera, "4", true);
        ZUIEndRow(ctx);
    }

    // HOT PATH — runs every frame, no heap allocation allowed.
    void ViewportPanel::BuildContent(ZUIContext* ctx, float rect[4])
    {
        static const float kDarkBg[4] = {0.09f, 0.09f, 0.095f, 1.f};

        if (!m_layer || !m_layer->CurrentApp)
        {
            EmptyPanelBg(ctx, "##vp_bg", kDarkBg, nullptr);
            return;
        }

        auto* app = reinterpret_cast<Tetragrama::EditorPtr>(m_layer->CurrentApp);
        if (!app->RenderPipeline || !app->RenderPipeline->SceneRenderer)
        {
            EmptyPanelBg(ctx, "##vp_bg", kDarkBg, nullptr);
            return;
        }

        m_scene_texture                 = app->IsDetachedViewportContext(ctx) ? app->RenderPipeline->GetAuxiliaryViewportTexture() : app->RenderPipeline->SceneRenderer->GetFrameOutput();

        float sw                        = rect[2] - rect[0];
        float sh                        = rect[3] - rect[1];
        app->GizmoLogicalViewportHeight = sh;

        // Outer fill column — scene image fills the whole docked area, no chrome
        ZUIBox* bg                      = ZUIBeginColumn(ctx, "##vp_bg", ZFill(), ZFill());
        bg->Flags                       = bg->Flags | ZUI_DrawBackground;
        ZUIBoxSetColorArr(bg, kDarkBg);
        bg->EdgeSoftness          = 0.f;

        // Scene image — fills the column, drag-drop target
        ZUIBox* img               = ZUIPushBox(ctx, "##vp_img", 8, ZUI_DrawBackground | ZUI_Clickable | ZUI_NoKeyboardFocus);
        img->Size[0]              = ZFill();
        img->Size[1]              = ZFill();
        img->TextureIndex         = m_scene_texture.Valid() ? (uint32_t) m_scene_texture.Index : 0xFFFFFFFFu;
        img->TextureGeneration    = m_scene_texture.Generation;
        img->TextureIdentityKnown = m_scene_texture.Valid();
        ZUIBoxSetColor(img, 1.f, 1.f, 1.f, m_scene_texture.Valid() ? 1.f : 0.f);
        ctx->ViewportInputKey   = img->Key;
        // Read-only scenes remain selectable. Authoring tools add their own
        // Editable gate when they begin a transaction.
        ctx->ViewportSelectable = app->Session.Ready();
        ctx->ViewportEditable   = app->Session.Editable();

        ZUISignal img_sig       = ZUISignalFromBox(ctx, img);
        ZUIPopBox(ctx);

        // The camera consumes raw GLFW cursor positions, not UI-space positions.
        // Convert both the hover bounds and the extent used by camera rays/panning.
        if (app->CameraController)
        {
            app->CameraController->SetViewportFromUI(rect, ctx->InputScale);
        }

        // One transparent full-viewport surface. The custom filter accepts only
        // actual handles, so empty viewport space remains available to navigation.
        // Toolbar siblings are built later and retain paint-order priority.
        auto* gizmo              = ZUIPushBox(ctx, "##vp_gizmo", 10, ZUI_Clickable | ZUI_NoKeyboardFocus | ZUI_FloatX | ZUI_FloatY);
        gizmo->Size[0]           = ZFill();
        gizmo->Size[1]           = ZFill();
        gizmo->CustomHitTest     = Gizmo::Viewport::Filter;
        gizmo->CustomHitTestData = &app->GizmoViewport;
        app->GizmoViewport.Bind(ctx, rect, img->Key, gizmo->Key);
        ctx->ViewportOverlayKey = gizmo->Key;
        app->RefreshGizmoHitFrame(ctx);
        // A captured gizmo remains precise even when its drag leaves the image.
        // The semantic request is resolved once by the UI platform layer.
        if (app->Session.Active() && !ctx->TextInputActive && !ctx->ActiveModalKey && !ctx->ModalBox && !ctx->PopupStackSize && !ctx->PendingPopupKey)
        {
            ZUIRequestCursor(ctx, ZUICursor::Crosshair, ZUI_CursorPriorityCapture);
        }
        ZUIPopBox(ctx);

        // Keep ViewportHovered for ZUI-level concerns (drag-drop, scroll routing).
        ctx->ViewportHovered              = (img_sig.Flags & ZUI_SignalHovered) != 0;

        char               drop_path[512] = {};
        ZUIDragPayloadKind drop_kind      = ZUIDragPayloadKind::Opaque;
        if (ZUIAcceptDrop(ctx, img, drop_path, sizeof(drop_path), &drop_kind))
        {
            app->HandleViewportDrop(drop_path, drop_kind);
        }

        // The scene uses the retained frame state during native live resize.
        // Queue the final extent when normal UI production resumes.
        const uint32_t requested_width  = static_cast<uint32_t>(sw);
        const uint32_t requested_height = static_cast<uint32_t>(sh);
        if (requested_width > 0 && requested_height > 0 && (requested_width != m_last_w || requested_height != m_last_h) && app->State && !app->IsDetachedViewportLiveResize(ctx))
        {
            if (app->State->RenderTargetResizeRequests.push({.Width = requested_width, .Height = requested_height}))
            {
                m_last_w = requested_width;
                m_last_h = requested_height;
            }
        }

        // Figma viewport overlays: display controls top-left, transform/snapping controls top-right,
        // scene info bottom-left, performance readout bottom-right.
        {
            ZUIBox* top      = ZUIBeginRow(ctx, "##vp_top", ZPx(sw - 16.f), ZPx(26.f));
            top->Flags       = top->Flags | ZUI_FloatX | ZUI_FloatY | ZUI_BlockDrop;
            top->FloatPos[0] = 8.f;
            top->FloatPos[1] = 8.f;
            top->MainAlign   = ZUIAlign::SpaceBetween;

            ZUIBox* left     = ZUIBeginRow(ctx, "##vp_display", ZFit(), ZPx(26.f));
            left->Gap        = 5.f;
            ZUIEditorControl(ctx, "##vp_menu", ZUIIcon::Menu, nullptr, false);
            BuildProjectionControl(ctx, app->Session, app->CameraController);
            BuildViewModeControl(ctx, app->SceneViewMode);
            ZUIEditorControl(ctx, "##vp_show", ZUIIcon::Count, "Show", true);
            ZUIEndRow(ctx);

            BuildTransformToolbar(ctx, app->Session);

            ZUIEndRow(ctx);
        }

        {
            // Scene information, bottom-left.
            const char* scene_name = (app->Configuration && !app->Configuration->ActiveSceneName.empty()) ? app->Configuration->ActiveSceneName.c_str() : "Untitled";
            char        info[200]  = {};
            snprintf(info, sizeof(info), "%s  •  Persistent Scene", scene_name);
            ZUIBox* row      = ZUIBeginRow(ctx, "##vp_scene", ZFit(), ZPx(13.f));
            row->Flags       = row->Flags | ZUI_FloatX | ZUI_FloatY;
            row->FloatPos[0] = 12.f;
            row->FloatPos[1] = sh - 12.f - 13.f;
            row->Gap         = 8.f;
            row->CrossAlign  = ZUIAlign::Center;
            ZUIIconBox(ctx, ZUIIcon::Map, 12.f);
            ZUILabelTight(ctx, info, ctx->Theme.TextDefault, ZUIFontSize::Body);
            ZUIEndRow(ctx);
        }

        {
            // Performance readout, bottom-right: render-thread SmoothedDeltaTime (includes vsync wait).
            const float smooth_dt   = ZEngine::Engine::GetContext()->SmoothedDeltaTime;
            const float fps         = smooth_dt > 0.f ? 1.f / smooth_dt : 0.f;
            char        fps_buf[24] = {};
            char        ms_buf[24]  = {};
            snprintf(fps_buf, sizeof(fps_buf), "%.1f FPS", (double) fps);
            snprintf(ms_buf, sizeof(ms_buf), "%.2f ms", (double) (smooth_dt * 1000.f));

            ZUIBox* row      = ZUIBeginRow(ctx, "##vp_perf", ZFit(), ZPx(12.f));
            row->Flags       = row->Flags | ZUI_FloatX | ZUI_FloatY;
            row->FloatPos[0] = sw - 14.f - 99.f;
            row->FloatPos[1] = sh - 12.f - 12.f;
            row->Gap         = 8.f;
            row->CrossAlign  = ZUIAlign::Center;
            ZUILabelTight(ctx, fps_buf, ctx->Theme.TextDefault, ZUIFontSize::Body);
            ZUIBox* sep  = ZUIPushBox(ctx, "##vp_perf_sep", 13, ZUI_DrawBackground);
            sep->Size[0] = ZPx(1.f);
            sep->Size[1] = ZPx(12.f);
            ZUIBoxSetColorArr(sep, ctx->Theme.TextDim);
            sep->EdgeSoftness = 0.f;
            ZUIPopBox(ctx);
            ZUILabelTight(ctx, ms_buf, ctx->Theme.TextDefault, ZUIFontSize::Body);
            ZUIEndRow(ctx);
        }

        if (app->UsingEditorPlayCamera())
        {
            constexpr char  Key[]        = "##play_camera_fallback";
            constexpr char  Message[]    = "Using editor camera (no valid main camera)";
            constexpr float MaxWidth     = 350.f;
            constexpr float Height       = 22.f;
            constexpr float BottomOffset = 28.f;
            constexpr float Center       = 0.5f;
            auto*           notice       = ZUIPushBox(ctx, Key, sizeof(Key) - 1, ZUI_DrawText | ZUI_DrawBackground | ZUI_FloatX | ZUI_FloatY);
            const float     notice_width = sw < MaxWidth ? sw : MaxWidth;
            notice->Size[0]              = ZPx(notice_width);
            notice->Size[1]              = ZPx(Height);
            notice->FloatPos[0]          = (sw - notice_width) * Center;
            notice->FloatPos[1]          = sh > BottomOffset ? sh - BottomOffset : 0.f;
            notice->TextAlign            = ZUITextAlign::Center;
            notice->Label                = ZUIPushStr(&ctx->FrameArena, Message, sizeof(Message) - 1);
            ZUIBoxSetColorArr(notice, ctx->Theme.PanelBg);
            for (size_t i = 0; i < std::size(notice->TextColor); ++i)
            {
                notice->TextColor[i] = ctx->Theme.TextDefault[i];
            }
            ZUIPopBox(ctx);
        }

        ZUIEndColumn(ctx);
        app->GizmoViewport.BuildPill(app->Session, ctx);
        if (app->PlayMode() != EditorPlayCoordinator::Mode::Edit)
        {
            const auto* engine = ZEngine::Engine::GetContext();
            if (engine && engine->RuntimeServices)
            {
                constexpr float ToolbarClearance = 36.f;
                DrawGameplayStatus(*ctx, engine->RuntimeServices->StatusText(*engine), rect[0], rect[1] + ToolbarClearance * ctx->UIScale, sw);
            }
        }
    }

} // namespace Tetragrama::Panels
