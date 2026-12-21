#pragma once
#include <ZEngine/Core/Containers/FixedArray.h>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace ZEngine::Gameplay
{
    inline constexpr size_t MaxBehaviorNameBytes = 63;
    inline constexpr size_t MaxLuaActions        = 16;

    enum class LuaKey : uint8_t
    {
        A = 0,
        R = 17,
        Z = 25,
        Left,
        Right,
        Up,
        Down,
        Space,
        Count,
        Unbound = Count,
    };

    inline constexpr Core::Containers::FixedArray<std::string_view, 5> LuaSpecialKeyLabels{
        {"Left", "Right", "Up", "Down", "Space"}
    };

    [[nodiscard]] constexpr LuaKey ParseLuaKey(std::string_view text) noexcept
    {
        if (text.size() == 1 && text.front() >= 'A' && text.front() <= 'Z')
        {
            return static_cast<LuaKey>(text.front() - 'A');
        }
        for (size_t i = 0; i < LuaSpecialKeyLabels.size(); ++i)
        {
            if (text == LuaSpecialKeyLabels[i])
            {
                return static_cast<LuaKey>(i + static_cast<size_t>(LuaKey::Left));
            }
        }
        return LuaKey::Unbound;
    }

    [[nodiscard]] constexpr std::string_view LuaKeyLabel(LuaKey key) noexcept
    {
        constexpr std::string_view Letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
        const auto                 index   = static_cast<size_t>(key);
        if (index < Letters.size())
        {
            return Letters.substr(index, 1);
        }
        if (index < static_cast<size_t>(LuaKey::Count))
        {
            return LuaSpecialKeyLabels[index - Letters.size()];
        }
        return {};
    }

    struct LuaActionDeclaration
    {
        Core::Containers::FixedArray<char, MaxBehaviorNameBytes + 1> Name     = {};
        LuaKey                                                       Positive = LuaKey::Unbound;
        LuaKey                                                       Negative = LuaKey::Unbound; // A single positive key means a button edge.
    };

    struct LuaActionMap
    {
        Core::Containers::FixedArray<LuaActionDeclaration, MaxLuaActions> Entries = {};
        size_t                                                            Count   = 0;

        [[nodiscard]] const LuaActionDeclaration*                         Find(std::string_view name) const noexcept
        {
            for (size_t i = 0; i < Count; ++i)
            {
                if (name == Entries[i].Name.data())
                {
                    return &Entries[i];
                }
            }
            return nullptr;
        }
    };

    struct LuaActionValue
    {
        const char* Name        = nullptr;
        float       Axis        = 0.f;
        bool        JustPressed = false;
        bool        IsButton    = false;
    };
} // namespace ZEngine::Gameplay
