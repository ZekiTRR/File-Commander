#pragma once

#include <QIcon>
#include <QString>

namespace fc {

class IconResolver
{
public:
    [[nodiscard]] static QString resolvePath(const QString& path, const QString& baseDirectory);

    [[nodiscard]] static QIcon resolve(const QString& explicitPath,
                                       int iconIndex,
                                       const QIcon& actionIcon,
                                       const QString& targetPath,
                                       const QString& baseDirectory,
                                       int logicalSize,
                                       qreal devicePixelRatio,
                                       const QIcon& fallback = QIcon());

    [[nodiscard]] static QIcon withWarning(const QIcon& icon, int logicalSize, qreal devicePixelRatio);
};

} // namespace fc
