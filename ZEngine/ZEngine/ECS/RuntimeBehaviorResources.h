#pragma once
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string_view>

namespace ZEngine::ECS
{
    // Borrowed only for Prepare. The producer owns the objects and their data;
    // each backend validates the resource type before interpreting the pointer.
    struct RuntimeBehaviorResources
    {
        std::string_view Type  = {};
        const void*      Data  = nullptr;
        size_t           Count = 0;

        template <typename T>
        [[nodiscard]] bool Read(std::string_view expected, std::span<const T>& output) const noexcept
        {
            if (expected.empty())
            {
                return false;
            }
            if (Type.empty() && !Data && !Count)
            {
                output = {};
                return true;
            }
            if (Type != expected || (!Data && Count) || (Data && reinterpret_cast<std::uintptr_t>(Data) % alignof(T) != 0) || Count > (std::numeric_limits<size_t>::max)() / sizeof(T))
            {
                return false;
            }
            output = {static_cast<const T*>(Data), Count};
            return true;
        }
    };
} // namespace ZEngine::ECS
