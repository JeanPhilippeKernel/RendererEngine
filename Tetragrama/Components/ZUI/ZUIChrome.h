#pragma once
#include <ZEngine/UI/ZUIPanel.h>
#include <ZEngine/UI/ZUIWidgets.h>

namespace Tetragrama::Components::Chrome
{
    // Row heights of the editor chrome, from the Figma frame "3D game engine editor" (3:2503).
    static constexpr float kMenuBarH   = 28.f;
    static constexpr float kSceneTabsH = 30.f;
    static constexpr float kToolbarH   = 42.f;
    static constexpr float kStatusBarH = 26.f;
    static constexpr float kTopH       = kMenuBarH + kSceneTabsH + kToolbarH; // 100

    /// @brief Actions requested by the main toolbar this frame.
    struct ToolbarResult
    {
        bool SaveScene     = false;
        bool OpenSettings  = false;
        bool NewCollection = false; ///< Add menu: create an empty collection actor
        bool NewActor      = false; ///< Add menu: create an empty actor
        bool Play          = false;
        bool Pause         = false;
        bool Stop          = false;
        bool Step          = false;
    };

    struct ToolbarPlayState
    {
        bool        CanPlay  = false;
        bool        CanPause = false;
        bool        CanStop  = false;
        bool        CanStep  = false;
        const char* Label    = "Edit";
        const char* Error    = nullptr;
    };

    /// @brief Document tab bar, directly under the menu bar: one tab per view of the viewport slot.
    /// @param panels     Panel manager owning the viewport slot (its tabs are listed and driven from here).
    /// @param scene_name Title shown on the viewport (scene) tab.
    /// @param dirty      Appends '*' to the scene tab when the scene has unsaved changes.
    void          BuildSceneTabs(ZEngine::UI::ZUIContext* ctx, ZEngine::UI::ZUIPanelManager* panels, const char* scene_name, bool dirty);

    /// @brief Main editor toolbar (42 px): save, mode/add/script/cinematic menus, transport, source control, settings.
    /// Controls without an engine feature behind them are drawn but inert.
    ToolbarResult BuildMainToolbar(ZEngine::UI::ZUIContext* ctx, const ToolbarPlayState& play = {});
} // namespace Tetragrama::Components::Chrome
