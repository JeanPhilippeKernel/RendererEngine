#include <ZEngine/Core/Containers/UnorderedHashMap.h>
#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>

using ZEngine::Core::Containers::EntryState;
using ZEngine::Core::Containers::HashEntry;

namespace
{
    struct PreviousHashEntryLayout // NOLINT(clang-analyzer-optin.performance.Padding): baseline for the previous layout.
    {
        uint32_t   Key   = 0;
        uint64_t   Value = 0;
        EntryState State = EntryState::Empty;
    };

    constexpr std::size_t OverAlignment = 32;

    struct NarrowKey
    {
        std::byte Bytes[OverAlignment] = {};
    };

    struct alignas(OverAlignment) OverAlignedValue
    {
        std::byte Bytes[OverAlignment] = {};
    };

    struct PreviousOverAlignedLayout // NOLINT(clang-analyzer-optin.performance.Padding): baseline for the previous layout.
    {
        NarrowKey        Key   = {};
        OverAlignedValue Value = {};
        EntryState       State = EntryState::Empty;
    };
} // namespace

TEST(HashEntryLayoutTest, StateFitsBesideNarrowKey)
{
    using Entry       = HashEntry<uint32_t, uint64_t>;
    const Entry entry = {};
    EXPECT_EQ(entry.state, EntryState::Empty);
    EXPECT_LE(sizeof(Entry), sizeof(PreviousHashEntryLayout));
    if constexpr (alignof(uint64_t) > alignof(uint32_t))
    {
        EXPECT_LT(sizeof(Entry), sizeof(PreviousHashEntryLayout));
    }
}

TEST(HashEntryLayoutTest, OverAlignedValueDoesNotIncreaseEntrySize)
{
    using Entry = HashEntry<NarrowKey, OverAlignedValue>;
    EXPECT_LE(sizeof(Entry), sizeof(PreviousOverAlignedLayout));
}
