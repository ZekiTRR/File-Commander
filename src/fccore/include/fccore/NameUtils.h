#pragma once

#include <QStringView>

namespace fc {

// Text after the last dot; empty for dot-less names and dotfiles (".gitignore").
[[nodiscard]] inline QStringView extensionOf(QStringView name) noexcept
{
    const qsizetype dot = name.lastIndexOf(u'.');
    if (dot <= 0 || dot + 1 >= name.size())
    {
        return {};
    }
    return name.sliced(dot + 1);
}

} // namespace fc
