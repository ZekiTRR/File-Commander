#include "ArchiveUtils.h"

#include "fccore/NaturalCompare.h"

#include <QStringConverter>
#include <QStringList>

#include <limits>

namespace fc::detail {
namespace {

constexpr std::int64_t unixEpochFiletimeSeconds = 11'644'473'600LL;
constexpr std::int64_t ticksPerSecond = 10'000'000LL;

bool isReservedDeviceName(const QString& component)
{
    QString stem = component.section(u'.', 0, 0);
    while (!stem.isEmpty() && (stem.back() == u' ' || stem.back() == u'.')) {
        stem.chop(1);
    }
    stem = stem.toUpper();
    if (stem == QStringLiteral("CON") || stem == QStringLiteral("PRN") || stem == QStringLiteral("AUX") ||
        stem == QStringLiteral("NUL")) {
        return true;
    }
    if (stem.size() == 4 && (stem.startsWith(QStringLiteral("COM")) || stem.startsWith(QStringLiteral("LPT"))) &&
        stem[3] >= u'1' && stem[3] <= u'9') {
        return true;
    }
    return false;
}

}  // namespace

std::optional<QString> normalizeArchivePath(const QString& rawPath, bool allowEmpty)
{
    QString path = rawPath;
    path.replace(u'\\', u'/');
    for (;;) {
        if (path.startsWith(QStringLiteral("./"))) {
            path.remove(0, 2);
            continue;
        }
        if (path.startsWith(u'/')) {
            path.remove(0, 1);
            continue;
        }
        break;
    }

    if (path.size() >= 2 && path[1] == u':') {
        return std::nullopt;  // drive-relative or drive-absolute
    }

    QStringList components;
    const QStringList parts = path.split(u'/');
    for (const QString& part : parts) {
        if (part.isEmpty() || part == QStringLiteral(".")) {
            continue;
        }
        if (part == QStringLiteral("..")) {
            return std::nullopt;
        }
        components.push_back(part);
    }

    const QString normalized = components.join(u'/');
    if (normalized.isEmpty() && !allowEmpty) {
        return std::nullopt;
    }
    return normalized;
}

QString decodeArchiveName(QByteArrayView raw)
{
    if (raw.isEmpty()) {
        return {};
    }
    QStringDecoder decoder(QStringDecoder::Utf8);
    QString text = decoder.decode(raw);
    if (decoder.hasError()) {
        return QString::fromLocal8Bit(raw.data(), raw.size());
    }
    return text;
}

std::int64_t filetimeTicksFromUnixSeconds(std::int64_t seconds) noexcept
{
    if (seconds < -unixEpochFiletimeSeconds) {
        return 0;
    }
    constexpr std::int64_t maxSeconds =
        std::numeric_limits<std::int64_t>::max() / ticksPerSecond - unixEpochFiletimeSeconds;
    if (seconds > maxSeconds) {
        return 0;
    }
    return (seconds + unixEpochFiletimeSeconds) * ticksPerSecond;
}

bool archiveEntryLess(const ArchiveEntry& lhs, const ArchiveEntry& rhs) noexcept
{
    const int natural = naturalCompare(lhs.path, rhs.path);
    if (natural != 0) {
        return natural < 0;
    }
    return lhs.path < rhs.path;
}

bool isSafeRelativePath(const QString& path)
{
    if (path.isEmpty()) {
        return false;
    }
    const QStringList parts = path.split(u'/');
    for (const QString& part : parts) {
        if (part.isEmpty() || part == QStringLiteral(".") || part == QStringLiteral("..")) {
            return false;
        }
        if (part.contains(u':')) {
            return false;
        }
        if (isReservedDeviceName(part)) {
            return false;
        }
        if (part.endsWith(u' ') || part.endsWith(u'.')) {
            return false;
        }
    }
    return true;
}

}  // namespace fc::detail
