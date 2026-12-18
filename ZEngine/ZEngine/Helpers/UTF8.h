#pragma once
#include <ZEngine/ZEngineDef.h>
#include <cstddef>
#include <cstdint>

namespace ZEngine::Helpers
{
    // Decode one non-NUL scalar. Zero bytes consumed means invalid or incomplete input.
    [[nodiscard]] inline size_t DecodeUTF8(cstring text, size_t size, uint32_t& codepoint)
    {
        if (!text || !size)
        {
            return 0;
        }
        const auto first = static_cast<uint8_t>(text[0]);
        if (first > 0 && first < 0x80)
        {
            codepoint = first;
            return 1;
        }

        uint32_t value   = 0;
        uint32_t minimum = 0;
        size_t   count   = 0;
        if (first >= 0xc2 && first <= 0xdf)
        {
            value   = first & 0x1fu;
            minimum = 0x80;
            count   = 2;
        }
        else if (first >= 0xe0 && first <= 0xef)
        {
            value   = first & 0x0fu;
            minimum = 0x800;
            count   = 3;
        }
        else if (first >= 0xf0 && first <= 0xf4)
        {
            value   = first & 0x07u;
            minimum = 0x10000;
            count   = 4;
        }
        if (!count || count > size)
        {
            return 0;
        }
        for (size_t i = 1; i < count; ++i)
        {
            const auto next = static_cast<uint8_t>(text[i]);
            if ((next & 0xc0u) != 0x80u)
            {
                return 0;
            }
            value = (value << 6) | (next & 0x3fu);
        }
        if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff))
        {
            return 0;
        }
        codepoint = value;
        return count;
    }

    [[nodiscard]] inline size_t EncodeUTF8(uint32_t codepoint, char (&bytes)[4])
    {
        if (!codepoint || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff))
        {
            return 0;
        }
        if (codepoint < 0x80)
        {
            bytes[0] = static_cast<char>(codepoint);
            return 1;
        }
        const size_t      size   = codepoint < 0x800 ? 2 : codepoint < 0x10000 ? 3 : 4;
        constexpr uint8_t lead[] = {0, 0, 0xc0, 0xe0, 0xf0};
        for (size_t index = size - 1; index > 0; --index)
        {
            bytes[index]   = static_cast<char>(0x80 | (codepoint & 0x3f));
            codepoint    >>= 6;
        }
        bytes[0] = static_cast<char>(lead[size] | codepoint);
        return size;
    }

    // Path callers additionally reject C0/C1 controls, without normalizing Unicode.
    [[nodiscard]] inline bool IsValidUTF8(cstring text, size_t size, bool allow_controls = true)
    {
        if (!text && size)
        {
            return false;
        }
        for (size_t offset = 0; offset < size;)
        {
            uint32_t     codepoint = 0;
            const size_t count     = DecodeUTF8(text + offset, size - offset, codepoint);
            if (!count || (!allow_controls && (codepoint < 0x20 || (codepoint >= 0x7f && codepoint <= 0x9f))))
            {
                return false;
            }
            offset += count;
        }
        return true;
    }
} // namespace ZEngine::Helpers
