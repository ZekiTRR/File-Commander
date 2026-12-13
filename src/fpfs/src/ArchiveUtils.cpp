#include "ArchiveUtils.h"

#include "fccore/NaturalCompare.h"

#include <QStringConverter>
#include <QStringList>

#include <array>
#include <limits>

namespace fc::detail {
namespace {

// CP437 bytes 0x80-0xFF -> Unicode (same mapping as Python's cp437 codec
// and the ZIP specification's default name encoding). Bytes below 0x80 are
// ASCII and pass through unchanged; 0xFF maps to U+00A0 NO-BREAK SPACE.
constexpr std::array<char16_t, 128> cp437HighTable{{
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7,
    0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA,
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4,
    0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
}};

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

QString decodeCp437Name(QByteArrayView raw)
{
    if (raw.isEmpty()) {
        return {};
    }
    QString text;
    text.reserve(raw.size());
    for (qsizetype i = 0; i < raw.size(); ++i) {
        const auto byte = static_cast<unsigned char>(raw[i]);
        text.append(QChar(byte < 0x80 ? static_cast<char16_t>(byte) : cp437HighTable[byte - 0x80]));
    }
    return text;
}

QString decodeArchiveName(QByteArrayView raw)
{
    if (raw.isEmpty()) {
        return {};
    }
    QStringDecoder decoder(QStringDecoder::Utf8);
    QString text = decoder.decode(raw);
    if (decoder.hasError()) {
        return decodeCp437Name(raw);
    }
    return text;
}

QString decodeArchiveName(QByteArrayView raw, bool utf8NameFlag)
{
    if (raw.isEmpty()) {
        return {};
    }
    if (utf8NameFlag) {
        return QString::fromUtf8(raw.data(), raw.size());
    }
    return decodeCp437Name(raw);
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
