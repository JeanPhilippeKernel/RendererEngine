#include <GLFW/glfw3.h>
#include <Tetragrama/Components/ZUI/ZUIComponent.h>
#include <Tetragrama/Layers/ZUILayer.h>
#include <ZEngine/Applications/AppRenderPipeline.h>
#include <ZEngine/Applications/GameApplication.h>
#include <ZEngine/Core/EventDispatcher.h>
#include <ZEngine/Engine.h>
#include <ZEngine/UI/ZUIContext.h>
#include <ZEngine/UI/ZUIInput.h>
#include <ZEngine/UI/ZUIWidgets.h>
#include <ZEngine/Windows/Events/KeyEvent.h>
#include <ZEngine/Windows/Events/MouseEvent.h>
#include <ZEngine/Windows/Events/TextInputEvent.h>
#include <ZEngine/Windows/Inputs/KeyCodeDefinition.h>
#include <algorithm>

using namespace ZEngine::Windows::Events;

namespace Tetragrama::Layers
{
    void ZUILayer::Initialize(ZEngine::Core::Memory::ArenaAllocator* arena, ZEngine::Applications::GameApplicationPtr app)
    {
        auto*      context     = app && app->RenderPipeline ? app->RenderPipeline->ZUICtx : nullptr;
        const bool initialized = InitializeForContext(arena, app, context, app ? app->CurrentWindow : nullptr);
        ZENGINE_VALIDATE_ASSERT(initialized, "Unable to initialize the editor ZUI layer")
        (void) initialized;
    }

    bool ZUILayer::InitializeForContext(ZEngine::Core::Memory::ArenaAllocator* arena, ZEngine::Applications::GameApplicationPtr app, ZEngine::UI::ZUIContext* context, ZEngine::Windows::CoreWindow* window)
    {
        if (!arena || !context || Arena || m_ctx || !arena->TryCreateSubArena(ZMega(4), &LocalArena, "EditorContext/ZUILayer"))
        {
            return false;
        }
        Arena      = arena;
        CurrentApp = app;
        m_ctx      = context;
        m_window   = window;
        return true;
    }

    void ZUILayer::Deinitialize()
    {
        (void) TryDeinitialize();
    }

    bool ZUILayer::TryDeinitialize()
    {
        if (m_component_count)
        {
            return false;
        }
        if (m_ctx)
        {
            ResetInput();
        }
        m_ctx             = nullptr;
        m_window          = nullptr;
        m_component_count = 0;
        for (auto& component : m_components)
        {
            component = nullptr;
        }
        CurrentApp = nullptr;
        Arena      = nullptr;
        LocalArena.Shutdown();
        return true;
    }

    bool ZUILayer::OnEvent(ZEngine::Core::CoreEvent& event)
    {
        if (event.GetType() == ZEngine::Core::EventType::WindowFocusLost || event.GetType() == ZEngine::Core::EventType::WindowMinimized)
        {
            ResetInput();
        }
        ZEngine::Core::EventDispatcher event_dispatcher(event);
        event_dispatcher.Dispatch<KeyPressedEvent>(std::bind(&ZUILayer::OnKeyPressed, this, std::placeholders::_1));
        event_dispatcher.Dispatch<KeyReleasedEvent>(std::bind(&ZUILayer::OnKeyReleased, this, std::placeholders::_1));
        event_dispatcher.Dispatch<MouseButtonPressedEvent>(std::bind(&ZUILayer::OnMouseButtonPressed, this, std::placeholders::_1));
        event_dispatcher.Dispatch<MouseButtonReleasedEvent>(std::bind(&ZUILayer::OnMouseButtonReleased, this, std::placeholders::_1));
        event_dispatcher.Dispatch<MouseButtonMovedEvent>(std::bind(&ZUILayer::OnMouseButtonMoved, this, std::placeholders::_1));
        event_dispatcher.Dispatch<MouseButtonWheelEvent>(std::bind(&ZUILayer::OnMouseButtonWheelMoved, this, std::placeholders::_1));
        event_dispatcher.Dispatch<TextInputEvent>(std::bind(&ZUILayer::OnTextInputRaised, this, std::placeholders::_1));
        return false;
    }

    void ZUILayer::ResetInput()
    {
        m_modifier_keys = 0;
        ZEngine::UI::ZUIFeedFocusLost(m_ctx);
    }

    void ZUILayer::Render(ZEngine::Rendering::Renderers::GraphicRenderer* const, ZEngine::Hardwares::CommandBuffer* const)
    {
        if (!m_ctx || m_component_count == 0)
        {
            return;
        }

        // Root box — fully opaque background covering the full swapchain surface.
        // This is critical: the scene render pass leaves bloom/HDR data in the
        // swapchain; without an opaque root the scene bleeds through semi-transparent
        // panel backgrounds. ImGui solves this the same way with its main DockSpace
        // window background.
        ZEngine::UI::ZUIBox* root = ZEngine::UI::ZUIBeginColumn(m_ctx, "##zui_root", ZEngine::UI::ZPx((float) m_ctx->ScreenW), ZEngine::UI::ZPx((float) m_ctx->ScreenH));
        root->Flags               = root->Flags | ZEngine::UI::ZUI_DrawBackground;
        root->EdgeSoftness        = 0.f;
        ZUIBoxSetColorArr(root, m_ctx->Theme.WindowBg); // WindowBg is now fully opaque

        for (uint32_t i = 0; i < m_component_count; ++i)
        {
            m_components[i]->BuildUI(m_ctx);
        }

        ZEngine::UI::ZUIEndColumn(m_ctx);
    }

    void ZUILayer::AddComponent(Components::ZUIComponent* cmp)
    {
        (void) TryAddComponent(cmp);
    }

    bool ZUILayer::TryAddComponent(Components::ZUIComponent* cmp)
    {
        if (!cmp)
        {
            return false;
        }
        for (uint32_t index = 0; index < m_component_count; ++index)
        {
            if (m_components[index] == cmp)
            {
                return false;
            }
        }
        if (m_component_count < kMaxComponents)
        {
            m_components[m_component_count++] = cmp;
            return true;
        }
        return false;
    }

    bool ZUILayer::RemoveComponent(Components::ZUIComponent* cmp)
    {
        if (!cmp)
        {
            return false;
        }
        for (uint32_t index = 0; index < m_component_count; ++index)
        {
            if (m_components[index] == cmp)
            {
                for (uint32_t next = index + 1; next < m_component_count; ++next)
                {
                    m_components[next - 1] = m_components[next];
                }
                m_components[--m_component_count] = nullptr;
                return true;
            }
        }
        return false;
    }

    bool ZUILayer::HasComponents() const
    {
        return m_component_count != 0;
    }

    void ZUILayer::UpdateModifiers(ZENGINE_KEYCODE key, bool pressed)
    {
        // Track each side separately: releasing one modifier must not cancel
        // another that is still held. CtrlDown is ZUI's shortcut modifier;
        // macOS also accepts Command for native text editing and color undo.
        uint8_t mask = 0;
        switch (key)
        {
            case ZENGINE_KEY_LEFT_CONTROL:
                mask = 1u << 0;
                break;
            case ZENGINE_KEY_RIGHT_CONTROL:
                mask = 1u << 1;
                break;
            case ZENGINE_KEY_LEFT_SHIFT:
                mask = 1u << 2;
                break;
            case ZENGINE_KEY_RIGHT_SHIFT:
                mask = 1u << 3;
                break;
            case ZENGINE_KEY_LEFT_ALT:
                mask = 1u << 4;
                break;
            case ZENGINE_KEY_RIGHT_ALT:
                mask = 1u << 5;
                break;
            case ZENGINE_KEY_LEFT_SUPER:
                mask = 1u << 6;
                break;
            case ZENGINE_KEY_RIGHT_SUPER:
                mask = 1u << 7;
                break;
            default:
                return;
        }
        if (pressed)
        {
            m_modifier_keys |= mask;
        }
        else
        {
            m_modifier_keys &= static_cast<uint8_t>(~mask);
        }
        constexpr uint8_t control_mask = 0x03;
#if defined(__APPLE__)
        constexpr uint8_t shortcut_mask = control_mask | 0xc0;
#else
        constexpr uint8_t shortcut_mask = control_mask;
#endif
        m_ctx->CtrlDown  = (m_modifier_keys & shortcut_mask) != 0;
        m_ctx->ShiftDown = (m_modifier_keys & 0x0c) != 0;
        m_ctx->AltDown   = (m_modifier_keys & 0x30) != 0;
    }

    bool ZUILayer::OnKeyPressed(KeyPressedEvent& e)
    {
        if (!m_ctx)
        {
            return false;
        }
        auto key = e.GetKeyCode();

        UpdateModifiers(key, true);
        const bool shortcut = m_ctx->CtrlDown && !m_ctx->AltDown;

        // Backspace (also starts key-repeat timer)
        if (key == ZENGINE_KEY_BACKSPACE)
        {
            m_ctx->BackspacePressed = true;
            m_ctx->BackspaceHeld    = true;
            m_ctx->KeyRepeatTimer   = 0.f;
        }

        // Tab / Shift+Tab: cycle focus between interactive widgets
        if (key == ZENGINE_KEY_TAB)
        {
            if (m_ctx->ShiftDown)
            {
                m_ctx->ShiftTabPressed = true;
            }
            else
            {
                m_ctx->TabPressed = true;
            }
        }
        // Escape: drop keyboard focus; Enter: confirm and drop focus
        if (key == ZENGINE_KEY_ESCAPE)
        {
            m_ctx->EscapePressed = true;
        }
        if (key == ZENGINE_KEY_ENTER || key == ZENGINE_KEY_KP_ENTER)
        {
            m_ctx->EnterPressed = true;
        }
        // Space: activate focused button (not Enter, which clears focus for text fields)
        if (key == ZENGINE_KEY_SPACE && !m_ctx->CtrlDown && !m_ctx->AltDown)
        {
            m_ctx->SpacePressed = true;
        }

        // Arrow keys for drag-float nudge / text cursor / combo navigation
        if (key == ZENGINE_KEY_UP)
        {
            m_ctx->ArrowUpPressed = true;
        }
        if (key == ZENGINE_KEY_DOWN)
        {
            m_ctx->ArrowDownPressed = true;
        }
        if (key == ZENGINE_KEY_LEFT)
        {
            m_ctx->ArrowLeftPressed = true;
        }
        if (key == ZENGINE_KEY_RIGHT)
        {
            m_ctx->ArrowRightPressed = true;
        }
        if (key == ZENGINE_KEY_HOME)
        {
            m_ctx->HomePressed = true;
        }
        if (key == ZENGINE_KEY_END)
        {
            m_ctx->EndPressed = true;
        }
        if (key == ZENGINE_KEY_F2)
        {
            m_ctx->F2Pressed = true;
        }
        if (key == ZENGINE_KEY_DELETE)
        {
            m_ctx->DeletePressed    = true;
            m_ctx->DeleteHeld       = true;
            m_ctx->ArrowRepeatTimer = 0.f;
        }
        if (key == ZENGINE_KEY_LEFT)
        {
            m_ctx->ArrowLeftHeld    = true;
            m_ctx->ArrowRepeatTimer = 0.f;
        }
        if (key == ZENGINE_KEY_RIGHT)
        {
            m_ctx->ArrowRightHeld   = true;
            m_ctx->ArrowRepeatTimer = 0.f;
        }
        if (key == ZENGINE_KEY_UP)
        {
            m_ctx->ArrowUpHeld      = true;
            m_ctx->ArrowRepeatTimer = 0.f;
        }
        if (key == ZENGINE_KEY_DOWN)
        {
            m_ctx->ArrowDownHeld    = true;
            m_ctx->ArrowRepeatTimer = 0.f;
        }

        if (shortcut && key == ZEngine::Windows::Inputs::GlfwKey::KEY_C)
        {
            m_ctx->CtrlCPressed = true;
        }
        if (shortcut && key == ZEngine::Windows::Inputs::GlfwKey::KEY_X)
        {
            m_ctx->CtrlXPressed = true;
        }
        if (shortcut && key == ZEngine::Windows::Inputs::GlfwKey::KEY_A)
        {
            m_ctx->CtrlAPressed = true;
        }
        if (shortcut && !m_ctx->ShiftDown && key == ZEngine::Windows::Inputs::GlfwKey::KEY_Z)
        {
            m_ctx->CtrlZPressed = true;
        }
        if (shortcut && (key == ZEngine::Windows::Inputs::GlfwKey::KEY_Y || (m_ctx->ShiftDown && key == ZEngine::Windows::Inputs::GlfwKey::KEY_Z)))
        {
            m_ctx->CtrlYPressed = true;
        }

        // Ctrl+Backspace → delete word before cursor
        if (shortcut && key == ZENGINE_KEY_BACKSPACE)
        {
            m_ctx->CtrlBackspacePressed = true;
        }

        // Clipboard paste: Ctrl+V → inject clipboard text into TextInput
        if (shortcut && key == ZEngine::Windows::Inputs::GlfwKey::KEY_V)
        {
            if (m_window)
            {
                auto*       native = m_window->GetNativeWindow();
                const char* clip   = glfwGetClipboardString(native);
                if (clip)
                {
                    size_t length = 0;
                    while (length < sizeof(m_ctx->TextInput) && clip[length])
                    {
                        ++length;
                    }
                    ZEngine::UI::ZUIFeedText(m_ctx, std::string_view(clip, length));
                }
            }
        }

        return false;
    }

    bool ZUILayer::OnKeyReleased(KeyReleasedEvent& e)
    {
        if (!m_ctx)
        {
            return false;
        }
        auto key = e.GetKeyCode();
        UpdateModifiers(key, false);
        if (key == ZENGINE_KEY_BACKSPACE)
        {
            m_ctx->BackspaceHeld  = false;
            m_ctx->KeyRepeatTimer = 0.f;
        }
        if (key == ZENGINE_KEY_LEFT)
        {
            m_ctx->ArrowLeftHeld = false;
        }
        if (key == ZENGINE_KEY_RIGHT)
        {
            m_ctx->ArrowRightHeld = false;
        }
        if (key == ZENGINE_KEY_UP)
        {
            m_ctx->ArrowUpHeld = false;
        }
        if (key == ZENGINE_KEY_DOWN)
        {
            m_ctx->ArrowDownHeld = false;
        }
        if (key == ZENGINE_KEY_DELETE)
        {
            m_ctx->DeleteHeld = false;
        }
        return false;
    }

    bool ZUILayer::OnMouseButtonPressed(MouseButtonPressedEvent& e)
    {
        if (!m_ctx)
        {
            return false;
        }
        int btn = (int) e.GetButton();
        ZEngine::UI::ZUIFeedMouseButton(m_ctx, btn, true);
        return false;
    }

    bool ZUILayer::OnMouseButtonReleased(MouseButtonReleasedEvent& e)
    {
        if (!m_ctx)
        {
            return false;
        }
        int btn = (int) e.GetButton();
        ZEngine::UI::ZUIFeedMouseButton(m_ctx, btn, false);
        return false;
    }

    bool ZUILayer::OnMouseButtonMoved(MouseButtonMovedEvent& e)
    {
        if (!m_ctx)
        {
            return false;
        }
        // GLFW cursor positions are in window coordinates.  Convert them into
        // the DPI-independent coordinate space used by ZUI layout and rendering.
        m_ctx->MousePos[0] = (float) e.GetPosX() * m_ctx->InputScale[0];
        m_ctx->MousePos[1] = (float) e.GetPosY() * m_ctx->InputScale[1];
        return false;
    }

    bool ZUILayer::OnMouseButtonWheelMoved(MouseButtonWheelEvent& e)
    {
        // Limit each event so trackpad momentum cannot overshoot UI controls.
        ZEngine::UI::ZUIFeedScroll(m_ctx, static_cast<float>(std::clamp(e.GetOffetY(), -1.0, 1.0)));
        return false;
    }

    bool ZUILayer::OnTextInputRaised(TextInputEvent& e)
    {
        if (!m_ctx)
        {
            return false;
        }
        // Shortcut keys may also produce character events (including native
        // Command shortcuts). Never insert those letters into the active field.
        // Ctrl+Alt remains text-producing for AltGr layouts on Windows/Linux;
        // macOS uses Option for text and Command/Control for shortcuts.
#if defined(__APPLE__)
        const bool shortcut = m_ctx->CtrlDown;
#else
        const bool shortcut = m_ctx->CtrlDown && !m_ctx->AltDown;
#endif
        if (shortcut)
        {
            return false;
        }
        ZEngine::UI::ZUIFeedText(m_ctx, e.GetText());
        return false;
    }
} // namespace Tetragrama::Layers
