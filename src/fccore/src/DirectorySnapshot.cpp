#include "fccore/DirectorySnapshot.h"

#include <cassert>

namespace fc {

DirectorySnapshot::DirectorySnapshot(std::vector<Entry> entries, std::vector<char16_t> names)
    : m_entries(std::move(entries))
    , m_names(std::move(names))
{
}

std::span<const Entry> DirectorySnapshot::entries() const noexcept
{
    return m_entries;
}

std::size_t DirectorySnapshot::size() const noexcept
{
    return m_entries.size();
}

QStringView DirectorySnapshot::name(const Entry& entry) const noexcept
{
    const auto offset = static_cast<std::size_t>(entry.nameOffset);
    const auto length = static_cast<std::size_t>(entry.nameLength);
    assert(offset + length <= m_names.size());
    return QStringView(m_names.data() + offset, static_cast<qsizetype>(length));
}

QStringView DirectorySnapshot::nameAt(std::size_t index) const noexcept
{
    assert(index < m_entries.size());
    return name(m_entries[index]);
}

} // namespace fc
