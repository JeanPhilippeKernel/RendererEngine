#pragma once
#include <ZEngine/Core/Maths/Vec.h>
#include <ZEngine/Core/Memory/Allocator.h>
#include <ZEngine/Input/InputTypes.h>

struct GLFWwindow;

namespace ZEngine::Input
{
    struct InputManager
    {
        void                   Initialize(Core::Memory::ArenaAllocator* arena, uint32_t max_actions = kMaxActions);
        void                   Dispose();

        // Registration — call before first Poll.
        // Returns slot index [0, max_actions). Asserts if capacity exceeded.
        [[nodiscard]] uint32_t RegisterAction(const char* name, InputActionType type);
        [[nodiscard]] bool     CanRegisterActions(uint32_t count) const noexcept
        {
            return m_actions && count <= m_max_actions - m_action_count;
        }

        // Binding — may be called at any time; takes effect on next Poll.
        void                    BindKey(uint32_t slot, int glfw_key, float scale = 1.0f);
        void                    BindMouseButton(uint32_t slot, int glfw_mouse_button, float scale = 1.0f);
        // Binds the scroll wheel Y axis. Accumulates between Poll calls.
        void                    BindScrollAxis(uint32_t slot, float scale = 1.0f);

        // Per-frame update — call once per frame on the main thread, before camera Update.
        void                    Poll(GLFWwindow* window);

        // Scroll accumulator — written by the GLFW scroll callback, drained by Poll.
        // Called from GameWindow's scroll callback trampoline.
        void                    AccumulateScroll(double yoffset);

        /// @brief Accumulate a cursor callback until the next Poll().
        void                    AccumulateCursorPosition(double xpos, double ypos);

        /// @brief Discard movement caused by a cursor-mode transition.
        void                    ResetMouseDelta();

        /// @brief Set whether the native window may provide interactive input.
        /// @details Focus loss clears all sampled state so controls cannot latch while
        ///          the application is in the background.
        void                    SetWindowFocused(bool focused);
        /// @brief Return whether the native window currently accepts interactive input.
        bool                    IsWindowFocused() const;

        // Query — valid after Poll returns.
        const InputButtonState& GetButton(uint32_t slot) const;
        float                   GetAxis(uint32_t slot) const;
        Core::Maths::Vec2f      GetAxis2D(uint32_t slot) const;

        // Raw accessors — independent of the action map.
        Core::Maths::Vec2f      GetMouseDelta() const;    // logical pixels, this frame
        Core::Maths::Vec2f      GetMousePosition() const; // logical pixels, screen origin top-left
        float                   GetScrollDelta() const;   // scroll wheel Y this frame

        const InputFrame&       GetCurrentFrame() const;
        [[nodiscard]] uint64_t  Revision() const noexcept
        {
            return m_revision;
        }
        /// Mixed scroll/held axes cannot preserve impulse semantics across fixed steps.
        [[nodiscard]] bool CanRouteRuntimeActions() const noexcept;

    private:
        static uint32_t               FNV32(const char* str);
        void                          BumpRevision() noexcept;

        Core::Memory::ArenaAllocator* m_arena                     = nullptr;
        InputAction*                  m_actions                   = nullptr;
        uint32_t                      m_max_actions               = 0;
        uint32_t                      m_action_count              = 0;
        uint64_t                      m_revision                  = 0;

        InputFrame                    m_current                   = {};
        InputFrame                    m_prev                      = {};

        Core::Maths::Vec2f            m_mouse_pos                 = {};
        Core::Maths::Vec2f            m_last_mouse_pos            = {};
        Core::Maths::Vec2f            m_mouse_delta               = {};
        Core::Maths::Vec2f            m_pending_mouse_delta       = {};

        double                        m_scroll_accum              = 0.0;
        float                         m_scroll_delta              = 0.0f;

        // Per-slot scroll scale (non-zero only for slots bound with BindScrollAxis).
        float                         m_scroll_scale[kMaxActions] = {};

        // Cursor capture may synthesize a position update when modes change.
        bool                          m_rebase_mouse_position     = true;
        bool                          m_window_focused            = true;
    };

} // namespace ZEngine::Input
