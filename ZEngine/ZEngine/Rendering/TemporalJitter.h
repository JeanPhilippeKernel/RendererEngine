#pragma once
#include <ZEngine/Core/Maths/Matrix.h>
#include <cstdint>

namespace ZEngine::Rendering
{
    struct TemporalJitter
    {
        float X = 0.f;
        float Y = 0.f;
    };

    // Sequence indices count successfully submitted frames, not update ticks.
    // Invalid input preserves output. Offsets are in render-resolution pixels.
    [[nodiscard]] bool TemporalJitterSample(uint64_t sequence_index, uint32_t sequence_length, TemporalJitter* output) noexcept;

    // Shifts clip-space X/Y by the requested pixel offset for perspective and
    // orthographic projections alike. The input projection remains unmodified.
    [[nodiscard]] bool ApplyTemporalJitter(const Core::Maths::Mat4f& projection, uint32_t width, uint32_t height, TemporalJitter jitter, Core::Maths::Mat4f* output) noexcept;
} // namespace ZEngine::Rendering
