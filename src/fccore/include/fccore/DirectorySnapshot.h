#pragma once

#include "fccore/Entry.h"

#include <QString>
#include <QStringView>

#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace fc {

// Immutable directory listing. Names are stored in a flat UTF-16 arena so that
// views can be handed to the UI without any per-row allocation.
class DirectorySnapshot final
{
public:
    DirectorySnapshot(std::vector<Entry> entries, std::vector<char16_t> names);

    DirectorySnapshot(const DirectorySnapshot&) = delete;
    DirectorySnapshot& operator=(const DirectorySnapshot&) = delete;
    DirectorySnapshot(DirectorySnapshot&&) = delete;
    DirectorySnapshot& operator=(DirectorySnapshot&&) = delete;

    [[nodiscard]] std::span<const Entry> entries() const noexcept;
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] QStringView name(const Entry& entry) const noexcept;
    [[nodiscard]] QStringView nameAt(std::size_t index) const noexcept;

private:
    std::vector<Entry> m_entries;
    std::vector<char16_t> m_names;
};

using DirectorySnapshotPtr = std::shared_ptr<const DirectorySnapshot>;

} // namespace fc
