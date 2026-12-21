#pragma once
#include <ZEngine/Gameplay/LuaActionMap.h>
#include <ZEngine/Input/InputManager.h>
#include <ZEngine/Windows/Inputs/KeyCodeDefinition.h>

namespace ZEngine::Gameplay
{
    // Register the bounded physical keys at host startup, never while a
    // candidate world is being prepared alongside a running world. The world
    // owns only its logical action map and samples the routed fixed-step frame.
    struct LuaKeyboardActions
    {
        static constexpr uint32_t KeyCount = static_cast<uint32_t>(LuaKey::Count);
        using Values                       = Core::Containers::FixedArray<LuaActionValue, MaxLuaActions>;

        [[nodiscard]] bool Ready() const noexcept
        {
            return Bound;
        }

        [[nodiscard]] bool Bind(Input::InputManager& input)
        {
            if (Bound || !input.CanRegisterActions(KeyCount))
            {
                return false;
            }
            constexpr Core::Containers::FixedArray<int, 5> extra_keys{
                {
                 static_cast<int>(ZENGINE_KEY_LEFT),
                 static_cast<int>(ZENGINE_KEY_RIGHT),
                 static_cast<int>(ZENGINE_KEY_UP),
                 static_cast<int>(ZENGINE_KEY_DOWN),
                 static_cast<int>(ZENGINE_KEY_SPACE),
                 }
            };
            constexpr uint32_t Letters = static_cast<uint32_t>(LuaKey::Z) + 1;
            static_assert(Letters + extra_keys.size() == KeyCount);
            static_assert(static_cast<int>(ZENGINE_KEY_Z) - static_cast<int>(ZENGINE_KEY_A) + 1 == Letters);
            for (uint32_t key = 0; key < KeyCount; ++key)
            {
                // InputManager addresses registrations by slot, not by name.
                Slots[key] = input.RegisterAction("lua.keyboard", Input::InputActionType::Button);
                input.BindKey(Slots[key], key < Letters ? static_cast<int>(ZENGINE_KEY_A) + static_cast<int>(key) : extra_keys[key - Letters]);
            }
            Bound = true;
            return true;
        }

        [[nodiscard]] Input::InputButtonState Read(LuaKey key, const Input::InputFrame* frame) const noexcept
        {
            const auto index = static_cast<uint32_t>(key);
            if (!Bound || !frame || index >= KeyCount || Slots[index] >= frame->ActionCount || Slots[index] >= Input::kMaxActions)
            {
                return {};
            }
            return frame->ButtonStates[Slots[index]];
        }

        template <typename ReadKey>
        static void Sample(const LuaActionMap& map, ReadKey read, Values& values) noexcept
        {
            for (size_t i = 0; i < map.Count; ++i)
            {
                const auto& action   = map.Entries[i];
                const auto  positive = read(action.Positive);
                const bool  button   = action.Negative == LuaKey::Unbound;
                values[i]            = {
                    .Name        = action.Name.data(),
                    .Axis        = button ? 0.f : static_cast<float>(positive.Held) - static_cast<float>(read(action.Negative).Held),
                    .JustPressed = button && positive.JustDown,
                    .IsButton    = button,
                };
            }
        }

    private:
        Core::Containers::FixedArray<uint32_t, KeyCount> Slots = {};
        bool                                             Bound = false;
    };
} // namespace ZEngine::Gameplay
