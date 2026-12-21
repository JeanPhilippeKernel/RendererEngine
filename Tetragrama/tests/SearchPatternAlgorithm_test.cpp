#include <Tetragrama/Helpers/SearchPatternAlgorithm.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <gtest/gtest.h>

TEST(SearchPatternAlgorithmTest, MatchesCaseInsensitivelyAndHandlesRepeatedPrefixes)
{
    ZEngine::Core::Memory::MemoryManager memory         = {};
    constexpr auto                       TestArenaBytes = ZMega(8);
    memory.Initialize(TestArenaBytes, {});
    auto* arena = &memory.MainArena;
    EXPECT_TRUE(Tetragrama::Helpers::KMPSearch(arena, "ababcABABc", "ABABC"));
    EXPECT_TRUE(Tetragrama::Helpers::KMPSearch(arena, "anything", ""));
    EXPECT_FALSE(Tetragrama::Helpers::KMPSearch(arena, "ababa", "ababac"));
    EXPECT_FALSE(Tetragrama::Helpers::KMPSearch(arena, "", "a"));
    memory.Shutdown();
}
