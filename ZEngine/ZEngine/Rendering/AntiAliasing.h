#pragma once
#include <cstdint>

namespace ZEngine::Rendering
{
    enum class AntiAliasing : uint32_t
    {
        None,
        Fxaa,
        Taa
    };
} // namespace ZEngine::Rendering
