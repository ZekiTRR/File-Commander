#pragma once

#include <cstdint>

namespace fc {

enum class EntryKind : std::uint8_t
{
    File,
    Directory,
    Symlink,
    Other,
};

struct FileTimes
{
    std::int64_t creation = 0;
    std::int64_t modified = 0;
    std::int64_t accessed = 0;
};

// Compact per-item record. Names live in the owning snapshot's string arena,
// referenced by (nameOffset, nameLength) in UTF-16 code units.
struct Entry
{
    std::uint64_t size = 0;
    FileTimes times;
    std::uint32_t attributes = 0;
    std::uint32_t nameOffset = 0;
    std::uint16_t nameLength = 0;
    EntryKind kind = EntryKind::File;

    [[nodiscard]] constexpr bool isDirectory() const noexcept
    {
        return kind == EntryKind::Directory;
    }
};

static_assert(sizeof(Entry) <= 64, "Entry must stay cache-friendly");

} // namespace fc
