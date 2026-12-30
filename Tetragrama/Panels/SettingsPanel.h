#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <ZEngine/Rendering/RendererSettings.h>
#include <ZEngine/UI/ZUIPanel.h>

namespace Tetragrama::Layers
{
    struct ZUILayer;
}

namespace Tetragrama::Panels
{
    struct SettingsPanel : ZEngine::UI::ZUIPanelView
    {
        SettingsPanel()
        {
            Title   = "Engine Settings";
            Visible = false;
        }

        void                          BuildContent(ZEngine::UI::ZUIContext* ctx, float* rect) override;
        void                          DiscardRendererDraft();
        Tetragrama::Layers::ZUILayer* ParentLayer       = nullptr;
        ZEngine::UI::ZUIPanelManager* ShellPanelManager = nullptr;

    private:
        friend struct SettingsPanelTestAccess;
        static constexpr size_t                                        SkySectionCount          = 11;
        static constexpr size_t                                        ThemeSectionCount        = 2;

        uint64_t                                                       m_settings_epoch         = 0;
        int                                                            m_settings_page          = 0;
        ZEngine::Core::Containers::FixedArray<bool, SkySectionCount>   m_sky_sections           = {true, true, false, false, false, false, false, false, false, false, true};
        ZEngine::Core::Containers::FixedArray<bool, ThemeSectionCount> m_theme_sections         = {true, true};
        ZEngine::Rendering::RendererSettings                           m_renderer_draft         = {};
        float                                                          m_renderer_jitter_slider = 0.f;
        bool                                                           m_renderer_section       = true;
        bool                                                           m_fxaa_section           = true;
        bool                                                           m_taa_section            = true;
        bool                                                           m_shadows_section        = false;
        bool                                                           m_renderer_initialized   = false;
        bool                                                           m_renderer_dirty         = false;
        bool                                                           m_renderer_save_failed   = false;
    };
} // namespace Tetragrama::Panels
