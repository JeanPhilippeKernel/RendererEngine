#include <ZEngine/Rendering/TemporalJitter.h>
#include <cmath>

namespace ZEngine::Rendering
{
    namespace
    {
        constexpr uint32_t MaximumSequenceLength = 64;
        constexpr uint32_t HorizontalBase        = 2;
        constexpr uint32_t VerticalBase          = 3;
        constexpr uint32_t MatrixDimension       = 4;
        constexpr uint32_t HomogeneousRow        = 3;
        constexpr float    HalfPixel             = 0.5f;
        constexpr float    ClipExtent            = 2.f;

        float              RadicalInverse(uint32_t index, uint32_t base) noexcept
        {
            const float inverse_base = 1.f / static_cast<float>(base);
            float       result       = 0.f;
            float       place        = inverse_base;
            while (index)
            {
                result += static_cast<float>(index % base) * place;
                index  /= base;
                place  *= inverse_base;
            }
            return result;
        }
    } // namespace

    bool TemporalJitterSample(uint64_t sequence_index, uint32_t sequence_length, TemporalJitter* output) noexcept
    {
        if (!output || !sequence_length || sequence_length > MaximumSequenceLength)
        {
            return false;
        }
        const auto index = static_cast<uint32_t>(sequence_index % sequence_length) + 1u;
        *output          = {RadicalInverse(index, HorizontalBase) - HalfPixel, RadicalInverse(index, VerticalBase) - HalfPixel};
        return true;
    }

    bool ApplyTemporalJitter(const Core::Maths::Mat4f& projection, uint32_t width, uint32_t height, TemporalJitter jitter, Core::Maths::Mat4f* output) noexcept
    {
        if (!output || !width || !height || !std::isfinite(jitter.X) || !std::isfinite(jitter.Y) || std::abs(jitter.X) > HalfPixel || std::abs(jitter.Y) > HalfPixel)
        {
            return false;
        }
        const float dx        = (ClipExtent * jitter.X) / static_cast<float>(width);
        const float dy        = (ClipExtent * jitter.Y) / static_cast<float>(height);
        auto        candidate = projection;
        for (uint32_t column = 0; column < MatrixDimension; ++column)
        {
            for (uint32_t row = 0; row < MatrixDimension; ++row)
            {
                if (!std::isfinite(projection(row, column)))
                {
                    return false;
                }
            }
            candidate(0, column) += dx * projection(HomogeneousRow, column);
            candidate(1, column) += dy * projection(HomogeneousRow, column);
            if (!std::isfinite(candidate(0, column)) || !std::isfinite(candidate(1, column)))
            {
                return false;
            }
        }
        *output = candidate;
        return true;
    }
} // namespace ZEngine::Rendering
