#pragma once
#include <ZEngine/UI/ZUIBox.h>
#include <ZEngine/UI/ZUIColorMath.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIIcons.h>
#include <ZEngine/UI/ZUIInteraction.h>

namespace ZEngine::UI
{
    // Size constructors — wrap ZUISize for use as function arguments.

    /// @brief Fixed pixel size (logical coordinates; no UIScale multiplication).
    /// @returns ZUISize with the specified kind.
    inline ZUISize ZPx(float v)
    {
        return {ZUISizeKind::Pixels, v, 1.f};
    }
    /// @brief Alias of ZPx — kept for call-site clarity.
    /// @returns ZUISize with the specified kind.
    inline ZUISize ZSPx(const ZUIContext* /*ctx*/, float v)
    {
        return ZPx(v);
    }
    /// @brief Fill all available space along the parent's layout axis.
    /// @returns ZUISize with the specified kind.
    inline ZUISize ZFill()
    {
        return {ZUISizeKind::Fill, 0.f, 1.f};
    }
    /// @brief Size to the rendered text width (includes FramePadding.x on each side).
    /// @returns ZUISize with the specified kind.
    inline ZUISize ZText()
    {
        return {ZUISizeKind::Text, 0.f, 1.f};
    }
    /// @brief Percentage of the parent's dimension.
    /// @param v Fraction in [0, 1].
    /// @returns ZUISize with the specified kind.
    inline ZUISize ZPct(float v)
    {
        return {ZUISizeKind::ParentPercent, v, 1.f};
    }
    /// @brief Size to the sum of children (intrinsic fit).
    /// @returns ZUISize with the specified kind.
    inline ZUISize ZFit()
    {
        return {ZUISizeKind::ChildrenSum, 0.f, 1.f};
    }

    // Padding helpers — call immediately after ZUIBeginColumn / ZUIBeginRow.

    /// @brief Apply uniform padding on all four sides of @p box.
    /// @param box Target box.
    /// @param all Padding in logical pixels applied to all four sides.
    inline void ZUIPadding(ZUIBox* box, float all)
    {
        box->Padding[0] = box->Padding[1] = box->Padding[2] = box->Padding[3] = all;
    }
    /// @brief Apply separate horizontal and vertical padding to @p box.
    /// @param box Target box.
    /// @param horiz Horizontal (left+right) padding in logical pixels.
    /// @param vert Vertical (top+bottom) padding in logical pixels.
    inline void ZUIPaddingXY(ZUIBox* box, float horiz, float vert)
    {
        box->Padding[0] = box->Padding[2] = horiz;
        box->Padding[1] = box->Padding[3] = vert;
    }

    // Layout containers — always pair Begin with the matching End.

    /// @brief Push a vertical stack; children are laid out along the Y axis.
    /// @param ctx Active ZUI context.
    /// @return The container box — override size/color before adding children.
    ZUIBox*   ZUIBeginColumn(ZUIContext* ctx, const char* key, ZUISize w = ZFill(), ZUISize h = ZFit());
    /// @brief Close the column opened by ZUIBeginColumn.
    /// @param ctx Active ZUI context.
    void      ZUIEndColumn(ZUIContext* ctx);

    /// @brief Push a horizontal stack; children are laid out along the X axis.
    /// @param ctx Active ZUI context.
    /// @return The container box.
    ZUIBox*   ZUIBeginRow(ZUIContext* ctx, const char* key, ZUISize w = ZFill(), ZUISize h = ZFit());
    /// @brief Close the row opened by ZUIBeginRow.
    /// @param ctx Active ZUI context.
    void      ZUIEndRow(ZUIContext* ctx);

    /// @brief Push a vertically-scrollable clipped region.
    ///
    /// Children that overflow the height are scissored; the user scrolls with
    /// the mouse wheel. Horizontal scroll is supported when LayoutAxis==X.
    /// @param ctx Active ZUI context.
    /// @return The container box — set Size / BgColor before adding children.
    ZUIBox*   ZUIBeginScrollRegion(ZUIContext* ctx, const char* key, ZUISize w = ZFill(), ZUISize h = ZFill());
    /// @brief Close the scroll region opened by ZUIBeginScrollRegion.
    /// @param ctx Active ZUI context.
    void      ZUIEndScrollRegion(ZUIContext* ctx);

    /// @brief Request the named scroll region to jump to its bottom on the next frame.
    /// @param ctx Active ZUI context.
    /// @note Call once whenever new content is appended (e.g. a new log entry).
    void      ZUIScrollToBottom(ZUIContext* ctx, const char* key);

    /// @brief Read the current vertical scroll offset of the named region.
    /// @param ctx Active ZUI context.
    /// @return Scroll offset in logical pixels, or 0 if key not found.
    float     ZUIGetScrollY(ZUIContext* ctx, const char* key);

    // Leaf widgets

    /// @brief Non-interactive text label.
    /// @param ctx Active ZUI context.
    /// @param text  Null-terminated string to display.
    /// @param color RGBA color, or nullptr to use Theme.TextDefault.
    /// @param size  Font variant (Body/Small/Header).
    void      ZUILabel(ZUIContext* ctx, const char* text, const float color[4] = nullptr, ZUIFontSize size = ZUIFontSize::Body);

    /// @brief Non-interactive text label sized exactly to its glyphs (no FramePadding), for tight rows
    ///        where the surrounding container supplies padding and gaps.
    /// @param size Font face; Tiny 9, Small 10, Body 11, Heading 11 semibold, Large 12, Header 12 semibold.
    /// @returns The label box.
    /// @param key Optional stable identity; when supplied, text is literal (including any ##).
    /// @param text_scale Positive multiplier for both measured text and atlas glyphs; invalid values use 1.
    ZUIBox*   ZUILabelTight(ZUIContext* ctx, const char* text, const float color[4] = nullptr, ZUIFontSize size = ZUIFontSize::Body, const char* key = nullptr, float text_scale = 1.f);

    /// @brief Single-line tight label, ellipsized by measured glyph width.
    /// Uses the shared atlas's ellipsis (or three dots if unavailable). Retains
    /// the full text's key; allocates only frame-local text, never heap storage.
    ZUIBox*   ZUILabelEllipsized(ZUIContext* ctx, const char* text, float max_width, const float color[4] = nullptr, ZUIFontSize size = ZUIFontSize::Body, const char* key = nullptr, float text_scale = 1.f);

    /// @brief Non-interactive Lucide icon, centred in a square box.
    /// @param ctx   Active ZUI context.
    /// @param icon  Icon id (see ZUIIcons.h).
    /// @param size  Box edge in logical px (the Figma icon slot is 16).
    /// @param color RGBA color, or nullptr to use Theme.TextDim (Figma text/secondary).
    /// @returns The icon box, so callers can override size or color.
    ZUIBox*   ZUIIconBox(ZUIContext* ctx, ZUIIcon icon, float size = 16.f, const float color[4] = nullptr);

    /// @brief 26 px editor control from the Figma toolbar: [icon] [label] [chevron] on a rounded surface.
    /// Padding 8, gap 6, 16 px icon, 10 px chevron, Body 11 label; icon-only controls are 32 px wide.
    /// @param key        Unique box key.
    /// @param icon       Leading icon, or ZUIIcon::Count for none.
    /// @param label      Optional label (nullptr = none).
    /// @param chevron    Trailing dropdown chevron.
    /// @param active     Selected state: selection fill, blue border/icon, primary label.
    /// @param icon_color Optional icon tint (ignored when active).
    /// @param dim        Disabled appearance and interaction.
    /// @param primary    Primary button recipe, including its dedicated hover/pressed colors.
    /// @returns The control's signal.
    ZUISignal ZUIEditorControl(ZUIContext* ctx, const char* key, ZUIIcon icon, const char* label, bool chevron, bool active = false, const float* icon_color = nullptr, bool dim = false, bool primary = false);

    enum class ZUIButtonKind : uint8_t
    {
        Primary,
        Secondary,
        Ghost
    };

    /// @brief Standard push button, using the shared Figma button recipe.
    /// @param ctx Active ZUI context.
    /// @param label Button label text.
    /// @param w Width (default ZText() = label width + FramePadding.x × 2).
    /// @param h Height (default 26 logical px, Figma height/control).
    /// @return ZUISignal — check ZUI_SignalClicked for activation.
    ZUISignal               ZUIButton(ZUIContext* ctx, const char* label, ZUISize w = ZText(), ZUISize h = ZPx(Metrics::HeightControl), ZUIButtonKind kind = ZUIButtonKind::Secondary);

    /// @brief Content-sized Secondary button, 26 px high.
    /// @param ctx Active ZUI context.
    /// @param label Button label text.
    /// @returns True on click.
    ZUISignal               ZUISmallButton(ZUIContext* ctx, const char* label);

    /// @brief Invisible hit-area box — no drawing; use for custom-drawn clickable regions.
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    ZUISignal               ZUIInvisibleButton(ZUIContext* ctx, const char* key, ZUISize w = ZText(), ZUISize h = ZPx(28.f));

    /// @brief Stateful Secondary button — selection fill and blue border when active.
    /// @param ctx Active ZUI context.
    /// @param label Button label text.
    /// @param active Toggled in-place on click.
    /// @return true the frame @p *active changes.
    bool                    ZUIToggleButton(ZUIContext* ctx, const char* label, bool* active, ZUISize w = ZText(), ZUISize h = ZPx(Metrics::HeightControl));

    /// @brief Begin a disabled scope — nested widgets cannot interact and use disabled tokens.
    /// @param ctx Active ZUI context.
    void                    ZUIBeginDisabled(ZUIContext* ctx);
    /// @brief End the disabled scope opened by ZUIBeginDisabled.
    /// @param ctx Active ZUI context.
    void                    ZUIEndDisabled(ZUIContext* ctx);

    /// @brief 1 px horizontal divider line.
    /// @param ctx Active ZUI context.
    void                    ZUISeparator(ZUIContext* ctx);

    /// @brief Empty gap of @p px pixels along the parent's layout axis.
    /// @param ctx Active ZUI context.
    /// @param px Space size in logical pixels.
    void                    ZUISpacer(ZUIContext* ctx, float px);

    /// @brief Collapsible tree row with a disclosure triangle.
    /// @param ctx Active ZUI context.
    /// @param label Node label text.
    /// @param open Toggled on click.
    /// @return Signal from the row box (check ZUI_SignalClicked for external handling).
    ZUISignal               ZUITreeNode(ZUIContext* ctx, const char* label, bool* open);

    /// @brief Checkbox with a text label.
    /// @param ctx Active ZUI context.
    /// @param label Checkbox label text.
    /// @param checked Toggled in-place on click.
    /// @return true the frame @p *checked changes.
    /// @param leading_label_width Positive width places the label before the tick, for property forms.
    bool                    ZUICheckbox(ZUIContext* ctx, const char* label, bool* checked, float leading_label_width = 0.f);
    /// @brief Figma "Toggle": 28x16 pill, accent/blue when on, with a 12 px thumb. Returns true when flipped.
    bool                    ZUIToggle(ZUIContext* ctx, const char* key, bool* on);
    /// @brief Figma active-tab indicator: a 2 px accent/blue bar along the top of the enclosing tab.
    ///        Call inside the tab's row; it floats, so it takes no layout space.
    void                    ZUIActiveTabIndicator(ZUIContext* ctx, const char* key, float tab_width);

    /// @brief Radio button — sets @p *selected = index when clicked.
    /// @param ctx Active ZUI context.
    /// @return true when the value changes.
    bool                    ZUIRadioButton(ZUIContext* ctx, const char* label, int* selected, int index);

    /// @brief Filled horizontal progress bar.
    /// @param ctx Active ZUI context.
    /// @param fraction  Progress in [0, 1].
    /// @param overlay_text Optional label drawn centered on the bar (may be nullptr).
    void                    ZUIProgressBar(ZUIContext* ctx, const char* key, float fraction, ZUISize w = ZFill(), ZUISize h = ZPx(18.f), const char* overlay_text = nullptr);

    /// @brief Show a tooltip near the cursor while @p sig contains ZUI_SignalHovered.
    /// @param ctx Active ZUI context.
    /// @param sig Signal from the widget to watch for hover.
    /// @param text Tooltip text to display.
    /// @note Call immediately after the relevant ZUISignalFromBox call.
    void                    ZUISetTooltip(ZUIContext* ctx, const ZUISignal& sig, const char* text);

    /// @brief Full-width collapsible section header — behaves as a mini-panel in a vertical stack.
    ///
    /// Click toggles open/close internally (no close button). The returned ZUISignal exposes
    /// the full interaction state so the owning stack can detect drag for section reorder:
    ///   ZUI_SignalClicked → toggle already applied to *open
    ///   ZUI_SignalHeld    → header held; DragDelta[1] available for threshold accumulation
    ///
    /// @param ctx Active ZUI context.
    /// @param label Header label text.
    /// @param open Pointer to the open/close state (toggled on click).
    /// @param bg_color         Optional RGBA background override; nullptr = transparent.
    /// @param show_focus_border Draw a 1 px blue focus ring when focused (default true).
    ///                          Pass false to suppress it — e.g. mini-panel section stacks.
    /// @return Interaction signal from the header box.
    ZUISignal               ZUICollapsingHeader(ZUIContext* ctx, const char* label, bool* open, const float* bg_color = nullptr, bool show_focus_border = true);

    /// @brief 4 px horizontal drag sash between two adjacent collapsible sections.
    ///
    /// Positioned in the layout immediately between the bottom of section[boundary]
    /// and the header of section[boundary+1]. On drag applies VS Code's greedy
    /// cascade resize:
    ///   delta > 0 (drag DOWN) → sections above boundary grow, sections below shrink
    ///   delta < 0 (drag UP)   → sections above shrink, sections below grow
    /// Each side absorbs as much delta as it can (respecting min_h) before passing
    /// the remainder to the next section in that direction.
    ///
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    /// @param heights   Content-height array for all N sections (in/out).
    /// @param opens     Open-state array (collapsed sections are skipped in resize).
    /// @param n         Total number of sections.
    /// @param boundary  Index of the section ABOVE this sash (sash sits after section[boundary]).
    /// @param min_h     Minimum content height per section (default 30 px).
    void                    ZUIPaneSash(ZUIContext* ctx, const char* key, float* heights, const bool* opens, int n, int boundary, float min_h = 30.f);

    // Shared drag / drop-zone helpers (used by panel docking and section stack)

    /// @brief Teal drop-zone fill with border — matches panel docking `DockingDropPreviewAlpha`.
    ///
    /// Rendered as ZUI_FloatX | ZUI_FloatY; @p float_x / @p float_y are relative to the
    /// current parent box (##pm_bg → absolute screen coords; panel content → panel-relative).
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    /// @param float_x Absolute X position.
    /// @param float_y Absolute Y position.
    /// @param w Width in pixels.
    /// @param h Height in pixels.
    void                    ZUIDropZoneFill(ZUIContext* ctx, const char* key, float float_x, float float_y, float w, float h);

    /// @brief 2 px solid blue horizontal divider rendered in flow.
    /// Marks the exact insertion boundary between sections or panels.
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    void                    ZUIDockDividerH(ZUIContext* ctx, const char* key);

    /// @brief Full drag ghost: drop-shadow + content-body stub + labeled header row.
    ///
    /// @p cursor_x / @p cursor_y are absolute logical screen coordinates.
    /// The ghost is offset so the cursor sits at ~30 % of the ghost width horizontally
    /// and is vertically centered on cursor_y.
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    /// @param label Tab label shown in the ghost.
    /// @param cursor_x Cursor X position.
    /// @param cursor_y Cursor Y position.
    void                    ZUIDockGhostHeader(ZUIContext* ctx, const char* key, const char* label, float cursor_x, float cursor_y, int icon = -1, bool closeable = true);

    /// @brief Foreground drag feedback: centered 28 px chip, or a tooltip label offset 12 px.
    void                    ZUIDragCursor(ZUIContext* ctx);
    void                    ZUIDragLabel(ZUIContext* ctx, const char* label);

    /// @brief Full-width selectable row.
    /// @param selected Toggled in-place on click.
    /// @return true the frame @p *selected changes.
    bool                    ZUISelectable(ZUIContext* ctx, const char* label, bool* selected, ZUISize h = ZPx(24.f));

    /// @brief Horizontal separator with a centered label.
    void                    ZUISeparatorText(ZUIContext* ctx, const char* text);

    /// @brief Drag-to-edit a float value.
    ///
    /// Horizontal mouse drag changes @p *value by delta * speed.
    /// Click to enter text-edit mode.
    /// @param ctx Active ZUI context.
    /// @return true if @p *value changed this frame.
    bool                    ZUIDragFloat(ZUIContext* ctx, const char* key, float* value, float speed = 0.05f, float width_px = 60.f);

    /// @brief Drag-to-edit an integer value. Same mechanics as ZUIDragFloat.
    /// @return true if @p *value changed this frame.
    bool                    ZUIDragInt(ZUIContext* ctx, const char* key, int* value, float speed = 1.f, float width_px = 60.f);

    /// @brief Three-component drag in a single compact row.
    ///
    /// Renders three drag boxes with colored component labels.
    /// @param component_w Per-component box width; 0 = equal distribution.
    /// @param labels Optional labels for the three components; uses X, Y, Z when null.
    /// @return true if any component changed this frame.
    bool                    ZUIDragFloat3(ZUIContext* ctx, const char* key, float v[3], float speed = 0.05f, float component_w = 0.f, const char* const labels[3] = nullptr);

    /// @brief Text field that edits a float — click to focus, type, press Enter.
    /// @param ctx Active ZUI context.
    /// Escape cancels. Invalid/non-finite text leaves the model unchanged.
    /// @return true when the value changes (on Enter, Tab or focus loss).
    bool                    ZUIInputFloat(ZUIContext* ctx, const char* key, float* value, float width_px = 80.f);

    /// @brief Inline color editor: 22px swatch + four 72px byte/percentage fields.
    /// @param ctx Active ZUI context.
    /// @param color RGBA in the specified storage encoding; alpha is linear coverage.
    /// @param space Defaults to display sRGB. Linear properties convert only here;
    ///              swatch, hex text and popup all use the same sRGB values.
    /// @param width Defaults to the Settings width; ZFill() shares the available
    ///              row width between the channel fields in compact panels.
    /// @param binding_identity Nonzero owner revision for copied/reused storage;
    ///                         a change retires stale input and local color undo.
    /// @return true when changed.
    bool                    ZUIColorEdit4(ZUIContext* ctx, const char* key, float color[4], ZUIColorSpace space = ZUIColorSpace::Srgb, ZUISize width = ZPx(342.f), uintptr_t binding_identity = 0);

    /// RGB-only counterpart (262px wide). Never accesses an alpha component.
    /// A nonzero binding_identity lets an owner reuse presentation storage safely:
    /// changing it retires stale interaction/undo state without retaining a model pointer.
    bool                    ZUIColorEdit3(ZUIContext* ctx, const char* key, float color[3], ZUIColorSpace space = ZUIColorSpace::Srgb, ZUISize width = ZPx(262.f), uintptr_t binding_identity = 0);

    /// @brief Animated loading arc driven by ctx->Time.
    /// @param ctx Active ZUI context.
    /// @param radius_px Visual radius in logical pixels.
    /// @param speed      Angular velocity in radians per second.
    void                    ZUISpinner(ZUIContext* ctx, const char* key, float radius_px = 10.f, float speed = 5.f);

    // Popup / overlay system

    /// @brief Request a popup to open at the given screen position.
    /// @param pos_x X position; -1 = current mouse X.
    /// @param pos_y Y position; -1 = current mouse Y.
    void                    ZUIOpenPopup(ZUIContext* ctx, const char* key, float pos_x = -1.f, float pos_y = -1.f);

    /// @brief Begin building a popup.
    ///
    /// Pushes a floated root-level column. Always pair with ZUIEndPopup when
    /// this returns true.
    /// @param ctx Active ZUI context.
    /// @return true while the popup is active.
    bool                    ZUIBeginPopup(ZUIContext* ctx, const char* key);
    /// @brief Close the popup opened by ZUIBeginPopup.
    /// @param ctx Active ZUI context.
    void                    ZUIEndPopup(ZUIContext* ctx);

    /// @brief Close whichever popup is currently active.
    void                    ZUIClosePopup(ZUIContext* ctx);

    /// @brief Open a popup on right-click over the previous signal's box.
    /// @param item_signal Signal obtained from ZUISignalFromBox immediately before.
    /// @return true if the popup is now active.
    bool                    ZUIBeginPopupContextItem(ZUIContext* ctx, const char* key, const ZUISignal& item_signal);

    /// @brief Menu item inside a popup — returns true on click (also closes the popup).
    /// @param ctx Active ZUI context.
    /// @param key Optional stable identity; when supplied, label is literal (including any ##).
    bool                    ZUIMenuItem(ZUIContext* ctx, const char* label, bool enabled = true, const char* key = nullptr);

    inline constexpr size_t ZUIMenuWidgetKeyCapacity = 128;
    /// Capacity including NUL that fits the longest generated menu widget prefix.
    inline constexpr size_t ZUIMenuLabelCapacity     = ZUIMenuWidgetKeyCapacity - (sizeof("##miex_lbl_") - 1);

    /// @brief Extended menu item — checkmark, keyboard shortcut, enabled flag.
    /// @param icon    Optional leading ZUIIcon index (-1 = none); a checked item shows a check mark when no icon is given.
    /// @param submenu Draws a trailing chevron (the item opens a submenu).
    bool                    ZUIMenuItemEx(ZUIContext* ctx, const char* label, const char* shortcut = nullptr, bool selected = false, bool enabled = true, int icon = -1, bool submenu = false);

    /// @brief Selectable item inside a ZUIBeginCombo popup.
    /// @param ctx Active ZUI context.
    /// @param selected true tints the item with RowSelectedBg.
    /// @return true when clicked; also closes the combo.
    bool                    ZUIComboItem(ZUIContext* ctx, const char* label, bool selected = false);

    // Layout helpers

    /// @brief Place the next item on the same line as the previous one.
    /// @note Use ZUISpacer() for explicit gaps rather than @p spacing.
    void                    ZUISameLine(ZUIContext* ctx, float spacing = 0.f);

    /// @brief Begin a simple fixed-column table.
    /// @param ctx Active ZUI context.
    /// @param col_count Number of columns.
    /// @param widths    Per-column pixel widths; nullptr = equal distribution.
    void                    ZUIBeginTable(ZUIContext* ctx, const char* key, int columns, const float* widths = nullptr, ZUISize h = ZFit());
    void                    ZUITableNextRow(ZUIContext* ctx);
    void                    ZUITableSetColumn(ZUIContext* ctx, int col_index);
    /// @brief End the table opened by ZUIBeginTable.
    /// @param ctx Active ZUI context.
    void                    ZUIEndTable(ZUIContext* ctx);

    /// @brief Set the text alignment on any ZUIBox.
    inline void             ZUISetTextAlign(ZUIBox* box, ZUITextAlign align)
    {
        box->TextAlign = align;
    }

    /// @brief Apply a vertical gradient to @p box (top → bottom).
    inline void ZUISetGradient(ZUIBox* box, const float top[4], const float bot[4])
    {
        ZUIBoxSetGradientV(box, top, bot);
    }
    /// @brief Convenience gradient: solid color at top, transparent at bottom.
    inline void ZUISetGradientFade(ZUIBox* box, float r, float g, float b, float a)
    {
        const float top[4] = {r, g, b, a};
        const float bot[4] = {r, g, b, 0.f};
        ZUIBoxSetGradientV(box, top, bot);
    }

    // Complex widgets

    /// @brief Begin a tab bar.
    ///
    /// @code
    ///   ZUIBeginTabBar(ctx, "##tabs");
    ///   if (ZUIBeginTabItem(ctx, "Tab A")) { /* content */ ZUIEndTabItem(ctx); }
    ///   if (ZUIBeginTabItem(ctx, "Tab B")) { /* content */ ZUIEndTabItem(ctx); }
    ///   ZUIEndTabBar(ctx);
    /// @endcode
    /// @param ctx Active ZUI context.
    void    ZUIBeginTabBar(ZUIContext* ctx, const char* key);
    bool    ZUIBeginTabItem(ZUIContext* ctx, const char* label);
    void    ZUIEndTabItem(ZUIContext* ctx);
    /// @brief Close the tab bar opened by ZUIBeginTabBar.
    /// @param ctx Active ZUI context.
    void    ZUIEndTabBar(ZUIContext* ctx);

    /// @brief Scrollable list box wrapping a scroll region with Selectable items.
    /// @return The container box.
    ZUIBox* ZUIBeginListBox(ZUIContext* ctx, const char* key, ZUISize w = ZFill(), ZUISize h = ZPx(120.f));
    void    ZUIEndListBox(ZUIContext* ctx);

    /// @brief Horizontal slider — maps thumb position linearly to [v_min, v_max].
    /// @param ctx Active ZUI context.
    /// @return true while the value changes.
    bool    ZUISliderFloat(ZUIContext* ctx, const char* key, float* value, float v_min, float v_max, ZUISize w = ZFill(), ZUISize h = ZPx(Metrics::HeightControlSm));

    /// @brief Integer text field clamped to [v_min, v_max].
    /// @return true when value changes.
    bool    ZUIInputInt(ZUIContext* ctx, const char* key, int* value, int v_min = -0x7FFFFFFF, int v_max = 0x7FFFFFFF, ZUISize w = ZFill());

    /// @brief Multi-line text input inside a scroll region.
    /// @param ctx Active ZUI context.
    /// @return true when @p buf changes.
    bool    ZUIInputTextMultiline(ZUIContext* ctx, const char* key, char* buf, uint32_t buf_size, ZUISize w = ZFill(), ZUISize h = ZPx(120.f));

    /// @brief 320x567 Figma picker: live field/bars, RGB/HSB/HSL channels, hex,
    ///        old/new and session Recent. Ctrl/Cmd+Z and redo group each gesture.
    /// @param color Normalized display sRGB [0,1], alpha linear coverage. Modified
    ///              in-place. ZUIColorEdit4 converts linear storage at its boundary.
    /// @return true when changed.
    bool    ZUIColorPicker4(ZUIContext* ctx, const char* key, float color[4]);

    /// @brief Context menu — opens on right-click anywhere in the caller's region.
    /// @param ctx Active ZUI context.
    bool    ZUIBeginContextMenu(ZUIContext* ctx, const char* key);
    /// @brief Close the context menu opened by ZUIBeginContextMenu.
    /// @param ctx Active ZUI context.
    void    ZUIEndContextMenu(ZUIContext* ctx);

    /// @brief Dropdown combo box.
    ///
    /// @p preview_label is shown in the collapsed button.
    /// Add ZUIComboItem / ZUISelectable items inside, then call ZUIEndCombo.
    /// @param ctx Active ZUI context.
    /// @return true while the dropdown is open.
    bool    ZUIBeginCombo(ZUIContext* ctx, const char* key, const char* preview_label, ZUISize w = ZFill());
    /// @brief Close the combo opened by ZUIBeginCombo.
    /// @param ctx Active ZUI context.
    void    ZUIEndCombo(ZUIContext* ctx);

    /// @brief Horizontal menu bar. Pair with ZUIEndMenuBar.
    bool    ZUIBeginMenuBar(ZUIContext* ctx);
    void    ZUIEndMenuBar(ZUIContext* ctx);

    /// @brief Menu button inside a menu bar — opens a popup column on click.
    bool    ZUIBeginMenu(ZUIContext* ctx, const char* label, bool enabled = true);
    void    ZUIEndMenu(ZUIContext* ctx);

    /// @brief Submenu item — renders like ZUIMenuItem but with a right-aligned › chevron.
    ///        Opens a popup to the right on hover, positioned at the item's right edge.
    ///        Pair with ZUIEndSubMenu.
    /// @param ctx Active ZUI context.
    /// @param icon Optional leading ZUIIcon index (-1 = none).
    bool    ZUIBeginSubMenu(ZUIContext* ctx, const char* label, bool enabled = true, int icon = -1);
    /// @brief Close the submenu opened by ZUIBeginSubMenu.
    /// @param ctx Active ZUI context.
    void    ZUIEndSubMenu(ZUIContext* ctx);

    /// @brief Open a modal dialog (dims background, cannot be dismissed by outside click).
    void    ZUIOpenModal(ZUIContext* ctx, const char* key);
    /// @brief Begin building the active modal dialog.
    /// @param ctx Active ZUI context.
    /// @return true while the modal is active.
    bool    ZUIBeginModal(ZUIContext* ctx, const char* key, const char* title);
    /// @brief Close the modal opened by ZUIBeginModal.
    /// @param ctx Active ZUI context.
    void    ZUIEndModal(ZUIContext* ctx);

    // Plot widgets

    /// @brief Line chart over @p count samples.
    /// @param v_scale_min Lower bound; FLT_MAX = auto-scale.
    /// @param v_scale_max Upper bound; FLT_MAX = auto-scale.
    void    ZUIPlotLines(ZUIContext* ctx, const char* key, const float* values, int count, float v_scale_min = 3.402823e+38f, float v_scale_max = 3.402823e+38f, const char* overlay_text = nullptr, ZUISize w = ZFill(), ZUISize h = ZPx(40.f));

    /// @brief Histogram over @p count samples. Same scale semantics as ZUIPlotLines.
    void    ZUIPlotHistogram(ZUIContext* ctx, const char* key, const float* values, int count, float v_scale_min = 3.402823e+38f, float v_scale_max = 3.402823e+38f, const char* overlay_text = nullptr, ZUISize w = ZFill(), ZUISize h = ZPx(40.f));

    // ZUITreeView — recursive tree widget

    /// @brief Per-instance configuration for ZUIBeginTreeView.
    struct ZUITreeViewConfig
    {
        float RowH     = 19.f; ///< Row height in logical px (FrameHeight)
        float IndentPx = 21.f; ///< Indent per depth level (IndentSpacing)
    };

    /// @brief Push a tree view scroll region.
    /// @param ctx Active ZUI context.
    /// @param cfg Layout configuration; nullptr uses defaults.
    /// @return The scroll container box.
    ZUIBox* ZUIBeginTreeView(ZUIContext* ctx, const char* key, ZUISize w = ZFill(), ZUISize h = ZFill(), const ZUITreeViewConfig* cfg = nullptr);
    /// @brief Close the tree view opened by ZUIBeginTreeView.
    /// @param ctx Active ZUI context.
    void    ZUIEndTreeView(ZUIContext* ctx);

    /// @brief Push an expandable tree node.
    ///
    /// If this returns true the node is expanded — add children, then
    /// always call ZUITreeViewEndNode.
    /// @param ctx Active ZUI context.
    /// @param selected    Tints the row background.
    /// @param icon_col    RGBA icon color; nullptr = no icon dot.
    /// @param initial_open Whether the node starts expanded.
    /// @return true when the node is expanded (content should be added).
    bool    ZUITreeViewBeginNode(ZUIContext* ctx, const char* label, bool selected, const float icon_col[4] = nullptr, bool initial_open = false);
    /// @brief Close the tree node opened by ZUITreeViewBeginNode.
    /// @param ctx Active ZUI context.
    void    ZUITreeViewEndNode(ZUIContext* ctx);

    /// @brief Leaf row (no expand arrow).
    /// @param ctx Active ZUI context.
    /// @return true when clicked.
    bool    ZUITreeViewLeaf(ZUIContext* ctx, const char* label, bool selected, const float icon_col[4] = nullptr);

    // ZUIDataTable — sortable, resizable data table

    /// @brief Flags controlling ZUIBeginDataTable behavior.
    enum ZUIDataTableFlags : uint32_t
    {
        ZUIDataTableFlags_None               = 0,      ///< No flags set.
        ZUIDataTableFlags_ProportionalResize = 1 << 0, ///< Rescale column widths proportionally when the panel is resized.
    };

    /// @brief Column descriptor for ZUIBeginDataTable.
    struct ZUIDataTableColumn
    {
        const char* Label     = nullptr; ///< Header label text (null-terminated).
        float       InitWidth = 0.f;     ///< Initial column width in px; 0 = 100 px default.
        float       MinWidth  = 0.f;     ///< Minimum resize floor; 0 = 30 px. Stretch columns use this to resist compression.
        bool        Sortable  = false;   ///< Show sort arrow on header click.
        bool        Resizable = false;   ///< Allow drag-resize on the column separator.
    };

    /// @brief Sort state returned by ZUIDataTableGetSortSpecs.
    struct ZUITableSortSpec
    {
        int  ColumnIndex = -1;    ///< Sorted column index; -1 = unsorted.
        bool Ascending   = true;  ///< true = ascending, false = descending.
        bool Changed     = false; ///< true the frame the sort spec changed.
    };

    /// @brief Begin a data table.
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    /// @param col_count Number of columns.
    /// @param cols Array of ZUIDataTableColumn descriptors.
    /// @return false if the table is off-screen (still call ZUIEndDataTable).
    bool                   ZUIBeginDataTable(ZUIContext* ctx, const char* key, int col_count, const ZUIDataTableColumn* cols, ZUISize h = ZFill(), uint32_t flags = ZUIDataTableFlags_None);

    /// @brief Render the sticky header row with labels and sort arrows.
    /// @note Must be called once before any ZUIDataTableNextRow calls.
    void                   ZUIDataTableHeadersRow(ZUIContext* ctx);

    /// @brief Advance to the next data row.
    /// @param ctx Active ZUI context.
    /// @param selected Tints the row with RowSelectedBg when true.
    /// @param identity Optional stable nonzero row identity; zero uses the visible row index.
    /// @return true if the row was clicked.
    bool                   ZUIDataTableNextRow(ZUIContext* ctx, bool selected = false, uint64_t identity = 0);

    /// Fixed logical height shared by emitted and virtualized data rows.
    [[nodiscard]] float    ZUIDataTableRowHeight();
    /// Predict a stable row key without emitting a box (for virtual-list focus).
    [[nodiscard]] uint64_t ZUIDataTableRowKey(const ZUIContext* ctx, uint64_t identity);
    /// Close the current cell/row and preserve count/height with one inert spacer.
    /// Skipped rows create no interaction or persistent widget state.
    void                   ZUIDataTableSkipRows(ZUIContext* ctx, uint32_t count);

    /// @brief Set the active column cell for the current row.
    void                   ZUIDataTableSetColumn(ZUIContext* ctx, int col);
    /// @brief End the data table opened by ZUIBeginDataTable.
    /// @param ctx Active ZUI context.
    void                   ZUIEndDataTable(ZUIContext* ctx);

    /// @return Current sort specification; Changed==true the frame a header was clicked.
    ZUITableSortSpec       ZUIDataTableGetSortSpecs(ZUIContext* ctx);

    /// @brief Full interaction signal for the current row — click, double-click, drag, scroll.
    /// Call any time after ZUIDataTableNextRow and before the next ZUIDataTableNextRow call.
    ZUISignal              ZUIDataTableRowSignal(ZUIContext* ctx);

    // ZUIGridView — icon grid for content browsers

    /// @brief Push an auto-wrapping icon grid.
    /// @param item_w Cell width in logical px.
    /// @param item_h Cell height in logical px.
    ZUIBox*                ZUIBeginGridView(ZUIContext* ctx, const char* key, float item_w, float item_h, ZUISize w = ZFill(), ZUISize h = ZFill());

    /// @brief Advance to the next grid cell.
    /// @param selected Tints the cell background.
    /// @return true when the cell is clicked.
    bool                   ZUIGridViewNextItem(ZUIContext* ctx, const char* item_key, bool selected = false);
    void                   ZUIGridViewEndItem(ZUIContext* ctx);
    void                   ZUIEndGridView(ZUIContext* ctx);

    // Drag-and-drop

    /// @brief Begin a drag source on @p box.
    ///
    /// When the box is held and the mouse has moved, records
    /// ctx->DragSourceKey and copies @p payload so the next ZUIAcceptDrop
    /// call can retrieve it.
    void                   ZUIBeginDragSource(ZUIContext* ctx, const ZUIBox* box, const char* payload, uint32_t payload_len, ZUIDragPayloadKind kind = ZUIDragPayloadKind::Opaque);

    /// @brief Accept a drop on @p box.
    ///
    /// Returns true only on the frame the drop fires for this box.
    /// @param out_buf Receives exact opaque bytes, or a null-terminated path; may be nullptr.
    /// @param out_size Capacity of @p out_buf.
    /// @param kind Receives the payload namespace; opaque/binary payloads are not filenames.
    /// Oversized payloads are rejected rather than truncated into a different filename.
    bool                   ZUIAcceptDrop(ZUIContext* ctx, const ZUIBox* box, char* out_buf, uint32_t out_size, ZUIDragPayloadKind* kind = nullptr);

    /// @brief Display a texture in a box.
    /// @param texture_index Bindless array slot (e.g. TextureHandle::Index).
    void                   ZUIImage(ZUIContext* ctx, const char* key, uint32_t texture_index, ZUISize w = ZFill(), ZUISize h = ZFill());

    /// @brief Single-line editable text field with full selection and undo/redo.
    ///
    /// Keyboard shortcuts: Shift+Arrow to select, Ctrl+A to select all,
    /// Ctrl+C/X/V for clipboard, Ctrl+Z/Y for undo/redo (8 levels).
    /// Mouse: click to place cursor, drag to select.
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    /// @param buf      Editable buffer.
    /// @param buf_size Capacity including the null terminator.
    /// @param width_px Field width in logical pixels.
    /// @return true if @p buf changed this frame.
    bool                   ZUITextField(ZUIContext* ctx, const char* key, char* buf, uint32_t buf_size, float width_px = 160.f);

    /// @brief Non-editable text using the same frame as ZUITextField. The returned box can optionally accept drops, without taking keyboard focus.
    ZUIBox*                ZUITextFieldDisplay(ZUIContext* ctx, const char* key, const char* text, float width_px, bool drop_target = false);

    /// @brief Search box — ZUITextField with a dim icon and placeholder text.
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    /// @param buf Buffer holding the current text.
    /// @param buf_size Size of @p buf in bytes.
    /// @param placeholder Shown when @p buf is empty.
    bool                   ZUISearchBox(ZUIContext* ctx, const char* key, char* buf, uint32_t buf_size, const char* placeholder = "Search...", ZUISize w = ZFill(), bool clear_button = false);

    /// @brief Thin invisible resize strip for manual splitter controls.
    ///
    /// @p horizontal = true → full-width 4 px tall (top/bottom split).
    /// @p horizontal = false → full-height 4 px wide (left/right split).
    /// While held, updates @p *value by DragDelta clamped to [min_v, max_v].
    /// @param ctx Active ZUI context.
    /// @param key Widget key string.
    /// @param value Pointer to the float value being resized.
    /// @param min_v Minimum allowed value.
    /// @param max_v Maximum allowed value.
    /// @param horizontal True for horizontal resize, false for vertical.
    /// @return true when actively dragging.
    bool                   ZUIResizeHandle(ZUIContext* ctx, const char* key, float* value, float min_v, float max_v, bool horizontal);

} // namespace ZEngine::UI
