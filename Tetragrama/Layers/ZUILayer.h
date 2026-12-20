#pragma once
#include <ZEngine/Applications/Layer.h>
#include <ZEngine/Windows/Inputs/IInputEventCallback.h>

namespace ZEngine::UI
{
    struct ZUIContext;
}
namespace Tetragrama::Components
{
    struct ZUIComponent;
}

namespace Tetragrama::Layers
{
    struct ZUILayer : public ZEngine::Applications::Layer, public ZEngine::Windows::Inputs::IKeyboardEventCallback, public ZEngine::Windows::Inputs::IMouseEventCallback, public ZEngine::Windows::Inputs::ITextInputEventCallback
    {
        ZUILayer(cstring name = "ZUI Layer") : ZEngine::Applications::Layer(name) {}

        void               Initialize(ZEngine::Core::Memory::ArenaAllocator* arena, ZEngine::Applications::GameApplicationPtr app) override;
        /// Bind this layer to one window's context. The context and app remain
        /// externally owned and must outlive the layer's event handling.
        [[nodiscard]] bool InitializeForContext(ZEngine::Core::Memory::ArenaAllocator* arena, ZEngine::Applications::GameApplicationPtr app, ZEngine::UI::ZUIContext* context, ZEngine::Windows::CoreWindow* window = nullptr);
        void               Deinitialize() override;
        /// Detach callbacks and retire component-owned resources first. Refuses
        /// to invalidate this layer's arena while components are attached.
        [[nodiscard]] bool TryDeinitialize();

        bool               OnEvent(ZEngine::Core::CoreEvent& event) override;
        void               Update(ZEngine::Core::TimeStep dt) override {}
        void               Render(ZEngine::Rendering::Renderers::GraphicRenderer* const, ZEngine::Hardwares::CommandBuffer* const) override;

        bool               OnKeyPressed(ZEngine::Windows::Events::KeyPressedEvent&) override;
        bool               OnKeyReleased(ZEngine::Windows::Events::KeyReleasedEvent&) override;

        bool               OnMouseButtonPressed(ZEngine::Windows::Events::MouseButtonPressedEvent&) override;
        bool               OnMouseButtonReleased(ZEngine::Windows::Events::MouseButtonReleasedEvent&) override;
        bool               OnMouseButtonMoved(ZEngine::Windows::Events::MouseButtonMovedEvent&) override;
        bool               OnMouseButtonWheelMoved(ZEngine::Windows::Events::MouseButtonWheelEvent&) override;

        bool               OnTextInputRaised(ZEngine::Windows::Events::TextInputEvent&) override;

        void               AddComponent(Components::ZUIComponent* cmp);
        [[nodiscard]] bool TryAddComponent(Components::ZUIComponent* cmp);
        [[nodiscard]] bool RemoveComponent(Components::ZUIComponent* cmp);
        [[nodiscard]] bool HasComponents() const;
        /// Retire physical input and both modifier sides, preserving widget state.
        void               ResetInput();

    private:
        friend struct ZUILayerInputTestAccess;
        void                          UpdateModifiers(ZENGINE_KEYCODE key, bool pressed);

        static constexpr uint32_t     kMaxComponents               = 32;
        ZEngine::UI::ZUIContext*      m_ctx                        = nullptr;
        ZEngine::Windows::CoreWindow* m_window                     = nullptr;
        Components::ZUIComponent*     m_components[kMaxComponents] = {};
        uint32_t                      m_component_count            = 0;
        uint8_t                       m_modifier_keys              = 0;
    };
    ZDEFINE_PTR(ZUILayer);
} // namespace Tetragrama::Layers
