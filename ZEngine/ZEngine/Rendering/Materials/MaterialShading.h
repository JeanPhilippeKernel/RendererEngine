#pragma once
#include <cstdint>

namespace ZEngine::Rendering::Materials
{
    enum class ShadingModel : uint32_t
    {
        Lit   = 0,
        Unlit = 1,
    };
} // namespace ZEngine::Rendering::Materials
