#pragma once
#include <cstdint>

namespace ZEngine::Rendering
{
    /// Editor visualization of the scene; it does not alter authored materials.
    enum class SceneViewMode : uint32_t
    {
        Lit   = 0,
        Unlit = 1,
    };
} // namespace ZEngine::Rendering
