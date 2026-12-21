#include <Tetragrama/Helpers/SearchPatternAlgorithm.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <cctype>

using namespace ZEngine::Core::Memory;
using namespace ZEngine::Core::Containers;
using namespace ZEngine::Helpers;

namespace Tetragrama::Helpers
{
    static int Lowercase(char value)
    {
        return std::tolower(static_cast<unsigned char>(value));
    }

    void KMPbuildTable(const char* pattern, ArrayView<size_t> lps)
    {
        const size_t length = secure_strlen(pattern);
        if (length == 0 || lps.size() < length)
        {
            return;
        }

        size_t prefix = 0;
        lps[0]        = 0;
        for (size_t i = 1; i < length; ++i)
        {
            while (prefix > 0 && Lowercase(pattern[i]) != Lowercase(pattern[prefix]))
            {
                prefix = lps[prefix - 1];
            }
            if (Lowercase(pattern[i]) == Lowercase(pattern[prefix]))
            {
                ++prefix;
            }
            lps[i] = prefix;
        }
    }

    bool KMPSearch(ArenaAllocator* arena, const char* text, const char* pattern)
    {
        const size_t text_length    = secure_strlen(text);
        const size_t pattern_length = secure_strlen(pattern);
        if (pattern_length == 0)
        {
            return true;
        }

        Array<size_t> lps = {};
        lps.init(arena, pattern_length, pattern_length);
        KMPbuildTable(pattern, lps);

        size_t text_index    = 0;
        size_t pattern_index = 0;
        while (text_index < text_length)
        {
            if (Lowercase(text[text_index]) == Lowercase(pattern[pattern_index]))
            {
                ++text_index;
                ++pattern_index;
            }
            if (pattern_index == pattern_length)
            {
                return true;
            }
            if (text_index < text_length && Lowercase(text[text_index]) != Lowercase(pattern[pattern_index]))
            {
                if (pattern_index != 0)
                {
                    pattern_index = lps[pattern_index - 1];
                }
                else
                {
                    ++text_index;
                }
            }
        }
        return false;
    }
} // namespace Tetragrama::Helpers
