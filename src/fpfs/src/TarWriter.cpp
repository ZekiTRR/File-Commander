#include "ArchiveBackend.h"

#include "fccore/PathUtils.h"

#include "miniz.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <windows.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fc::detail {
namespace {

struct SourceFile
{
    QString diskPath;
    QString archiveName; // '/' separated, directories end with '/'
    bool isDirectory = false;
};

bool isReparsePoint(const QString& path)
{
    const QString win32Path = toWin32Path(path);
    const DWORD attributes = GetFileAttributesW(reinterpret_cast<LPCWSTR>(win32Path.utf16()));
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

std::expected<void, QString> collectSources(const QString& sourcePath, const QString& archiveName,
                                            const QString& archivePath, bool recursive,
                                            std::vector<SourceFile>& files)
{
    if (isReparsePoint(sourcePath))
    {
        return {};
    }
    const QFileInfo info(sourcePath);
    if (info.isDir())
    {
        const QString dirName = archiveName.endsWith(u'/') ? archiveName : archiveName + u'/';
        files.push_back({sourcePath, dirName, true});
        if (!recursive)
        {
            return {};
        }
        const QFileInfoList children =
            QDir(sourcePath).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                                           QDir::Name);
        const QString cleanArchivePath = QDir::cleanPath(QFileInfo(archivePath).absoluteFilePath());
        for (const QFileInfo& child : children)
        {
            if (QDir::cleanPath(child.absoluteFilePath()).compare(cleanArchivePath, Qt::CaseInsensitive) == 0)
            {
                continue;
            }
            if (auto result = collectSources(child.absoluteFilePath(), dirName + child.fileName(), archivePath,
                                             true, files);
                !result)
            {
                return result;
            }
        }
        return {};
    }
    if (info.isFile())
    {
        files.push_back({sourcePath, archiveName, false});
    }
    return {};
}

// Sink for tar bytes: plain file, or gzip-deflated stream. The vendored
// miniz only supports raw/zlib streams (no gzip wrapper), so the gzip
// header/trailer are framed manually around a raw deflate stream.
class TarSink
{
public:
    explicit TarSink(QFile& file, bool gzip, int compressionLevel)
        : m_file(file)
        , m_gzip(gzip)
    {
        if (m_gzip)
        {
            const int level = compressionLevel < 0 ? -1 : std::clamp(compressionLevel, 0, 9);
            if (mz_deflateInit2(&m_stream, level, MZ_DEFLATED, -15, 8, MZ_DEFAULT_STRATEGY) != MZ_OK)
            {
                m_initFailed = true;
                return;
            }
            m_deflating = true;
            const std::array<unsigned char, 10> header{0x1f, 0x8b, 0x08, 0x00, 0, 0, 0, 0, 0x00, 0x03};
            if (m_file.write(reinterpret_cast<const char*>(header.data()),
                             static_cast<qint64>(header.size()))
                != static_cast<qint64>(header.size()))
            {
                m_initFailed = true;
            }
        }
    }
    ~TarSink()
    {
        if (m_deflating)
        {
            mz_deflateEnd(&m_stream);
        }
    }

    std::expected<void, QString> write(const QByteArray& data)
    {
        if (m_initFailed)
        {
            return std::unexpected(QStringLiteral("Compression failed"));
        }
        if (!m_deflating)
        {
            if (m_file.write(data) != data.size())
            {
                return std::unexpected(QStringLiteral("Cannot write archive: %1").arg(m_file.errorString()));
            }
            return {};
        }
        m_crc = mz_crc32(m_crc, reinterpret_cast<const unsigned char*>(data.constData()),
                         static_cast<size_t>(data.size()));
        m_totalIn += static_cast<std::uint64_t>(data.size());
        m_stream.next_in = reinterpret_cast<unsigned char*>(const_cast<char*>(data.constData()));
        m_stream.avail_in = static_cast<mz_uint>(data.size());
        std::array<unsigned char, 65536> out{};
        while (m_stream.avail_in > 0)
        {
            m_stream.next_out = out.data();
            m_stream.avail_out = static_cast<mz_uint>(out.size());
            if (mz_deflate(&m_stream, MZ_NO_FLUSH) != MZ_OK)
            {
                return std::unexpected(QStringLiteral("Compression failed"));
            }
            const std::size_t produced = out.size() - m_stream.avail_out;
            if (produced > 0 && m_file.write(reinterpret_cast<const char*>(out.data()),
                                             static_cast<qint64>(produced))
                                     != static_cast<qint64>(produced))
            {
                return std::unexpected(QStringLiteral("Cannot write archive: %1").arg(m_file.errorString()));
            }
        }
        return {};
    }

    std::expected<void, QString> finish()
    {
        if (!m_deflating)
        {
            return {};
        }
        std::array<unsigned char, 65536> out{};
        m_stream.next_in = nullptr;
        m_stream.avail_in = 0;
        int result = MZ_OK;
        do
        {
            m_stream.next_out = out.data();
            m_stream.avail_out = static_cast<mz_uint>(out.size());
            result = mz_deflate(&m_stream, MZ_FINISH);
            const std::size_t produced = out.size() - m_stream.avail_out;
            if (produced > 0 && m_file.write(reinterpret_cast<const char*>(out.data()),
                                             static_cast<qint64>(produced))
                                     != static_cast<qint64>(produced))
            {
                return std::unexpected(QStringLiteral("Cannot write archive: %1").arg(m_file.errorString()));
            }
        } while (result != MZ_STREAM_END);
        m_deflating = false;
        mz_deflateEnd(&m_stream);
        // Gzip trailer: CRC-32 of the uncompressed data + ISIZE (mod 2^32),
        // both little-endian.
        std::array<char, 8> trailer{};
        const auto put32 = [&trailer](std::size_t offset, std::uint32_t value) {
            trailer[offset] = static_cast<char>(value & 0xff);
            trailer[offset + 1] = static_cast<char>((value >> 8) & 0xff);
            trailer[offset + 2] = static_cast<char>((value >> 16) & 0xff);
            trailer[offset + 3] = static_cast<char>((value >> 24) & 0xff);
        };
        put32(0, static_cast<std::uint32_t>(m_crc));
        put32(4, static_cast<std::uint32_t>(m_totalIn & 0xffffffffu));
        if (m_file.write(trailer.data(), static_cast<qint64>(trailer.size()))
            != static_cast<qint64>(trailer.size()))
        {
            return std::unexpected(QStringLiteral("Cannot write archive: %1").arg(m_file.errorString()));
        }
        return {};
    }

private:
    QFile& m_file;
    bool m_gzip = false;
    bool m_deflating = false;
    bool m_initFailed = false;
    mz_stream m_stream{};
    mz_ulong m_crc = 0;
    std::uint64_t m_totalIn = 0;
};

void putOctal(char* field, std::size_t fieldSize, std::uint64_t value)
{
    // UStar numeric fields: zero-padded octal, NUL/space terminated.
    std::snprintf(field, fieldSize, "%0*llo", static_cast<int>(fieldSize - 1),
                  static_cast<unsigned long long>(value));
}

bool tarNameFits(const QString& archiveName);

void finalizeTarHeader(std::array<char, 512>& header)
{
    // The chksum field holds spaces while summing (set by the caller).
    std::uint32_t sum = 0;
    for (const char ch : header)
    {
        sum += static_cast<unsigned char>(ch);
    }
    std::snprintf(header.data() + 148, 8, "%06o", sum);
    header[154] = '\0';
    header[155] = ' ';
}

std::array<char, 512> makeTarHeader(const SourceFile& file)
{
    std::array<char, 512> header{};
    header.fill('\0');

    const QByteArray nameUtf8 = file.archiveName.toUtf8();
    QString prefix;
    QString shortName = file.archiveName;
    if (nameUtf8.size() > 100 && tarNameFits(file.archiveName))
    {
        const qsizetype slash = file.archiveName.lastIndexOf(u'/', static_cast<qsizetype>(file.archiveName.size()) - 2);
        if (slash <= 0)
        {
            return header;
        }
        prefix = file.archiveName.left(slash);
        shortName = file.archiveName.mid(slash + 1);
    }
    // Names that do not fit ustar keep a truncated header name; the real
    // name travels in the preceding PAX extended header (see below).
    std::memcpy(header.data(), shortName.toUtf8().constData(),
                std::min<qsizetype>(shortName.toUtf8().size(), 100));
    putOctal(header.data() + 100, 8, file.isDirectory ? 0755 : 0644); // mode
    putOctal(header.data() + 108, 8, 0); // uid
    putOctal(header.data() + 116, 8, 0); // gid
    const qint64 size = file.isDirectory ? 0 : QFileInfo(file.diskPath).size();
    putOctal(header.data() + 124, 12, static_cast<std::uint64_t>(std::max<qint64>(size, 0)));
    const qint64 mtime = QFileInfo(file.diskPath).lastModified().toSecsSinceEpoch();
    putOctal(header.data() + 136, 12, static_cast<std::uint64_t>(std::max<qint64>(mtime, 0)));
    std::memset(header.data() + 148, ' ', 8); // chksum placeholder
    header[156] = file.isDirectory ? '5' : '0';
    std::memcpy(header.data() + 257, "ustar", 5);
    header[262] = '\0';
    header[263] = '0';
    header[264] = '0';
    putOctal(header.data() + 329, 8, 0); // devmajor
    putOctal(header.data() + 337, 8, 0); // devminor
    if (!prefix.isEmpty())
    {
        const QByteArray prefixUtf8 = prefix.toUtf8();
        std::memcpy(header.data() + 345, prefixUtf8.constData(),
                    std::min<qsizetype>(prefixUtf8.size(), 155));
    }
    finalizeTarHeader(header);
    return header;
}

QByteArray paxRecord(const QByteArray& content)
{
    // "<len> <content>\n" where len counts the whole record including itself.
    qsizetype length = content.size() + 2;
    while (true)
    {
        const qsizetype total = QString::number(length).size() + 1 + content.size() + 1;
        if (total == length)
        {
            break;
        }
        length = total;
    }
    return QByteArray::number(length) + ' ' + content + '\n';
}

struct PaxExtendedHeader
{
    std::array<char, 512> header{};
    QByteArray data;
};

// PAX extended header (typeflag 'x') carrying the full path (and fractional
// mtime) for entries whose names do not fit the ustar name/prefix fields.
std::optional<PaxExtendedHeader> makePaxExtendedHeader(const SourceFile& file)
{
    if (tarNameFits(file.archiveName))
    {
        return std::nullopt;
    }
    PaxExtendedHeader result;
    result.data = paxRecord(QByteArrayLiteral("path=") + file.archiveName.toUtf8());
    const QDateTime modified = QFileInfo(file.diskPath).lastModified();
    qint64 mtimeSeconds = 0;
    if (modified.isValid())
    {
        const qint64 msecs = modified.toMSecsSinceEpoch();
        mtimeSeconds = std::max<qint64>(msecs / 1000, 0);
        const qint64 millis = std::max<qint64>(msecs - mtimeSeconds * 1000, 0);
        const QByteArray mtimeValue =
            QStringLiteral("%1.%2").arg(mtimeSeconds).arg(millis, 3, 10, QLatin1Char('0')).toLatin1();
        result.data += paxRecord(QByteArrayLiteral("mtime=") + mtimeValue);
    }

    std::array<char, 512>& header = result.header;
    header.fill('\0');
    const QString leaf = QFileInfo(file.archiveName).fileName();
    const QByteArray paxName = (QStringLiteral("PaxHeaders/") + leaf).toUtf8();
    std::memcpy(header.data(), paxName.constData(), std::min<qsizetype>(paxName.size(), 100));
    putOctal(header.data() + 100, 8, 0644);
    putOctal(header.data() + 108, 8, 0);
    putOctal(header.data() + 116, 8, 0);
    putOctal(header.data() + 124, 12, static_cast<std::uint64_t>(result.data.size()));
    putOctal(header.data() + 136, 12, static_cast<std::uint64_t>(mtimeSeconds));
    std::memset(header.data() + 148, ' ', 8);
    header[156] = 'x';
    std::memcpy(header.data() + 257, "ustar", 5);
    header[262] = '\0';
    header[263] = '0';
    header[264] = '0';
    putOctal(header.data() + 329, 8, 0);
    putOctal(header.data() + 337, 8, 0);
    finalizeTarHeader(header);
    return result;
}

bool tarNameFits(const QString& archiveName)
{
    if (archiveName.toUtf8().size() <= 100)
    {
        return true;
    }
    const qsizetype slash = archiveName.lastIndexOf(u'/', static_cast<qsizetype>(archiveName.size()) - 2);
    if (slash <= 0)
    {
        return false;
    }
    return archiveName.left(slash).toUtf8().size() <= 155
           && archiveName.mid(slash + 1).toUtf8().size() <= 100;
}

} // namespace

std::expected<void, QString> createTarArchive(const QString& archivePath, const QStringList& sourcePaths, bool gzip,
                                              int compressionLevel, bool recursive)
{
    if (archivePath.trimmed().isEmpty())
    {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    if (QFileInfo::exists(archivePath))
    {
        return std::unexpected(QStringLiteral("Archive already exists: %1").arg(archivePath));
    }

    std::vector<SourceFile> files;
    for (const QString& source : sourcePaths)
    {
        const QFileInfo info(source);
        if (!info.exists())
        {
            return std::unexpected(QStringLiteral("Source does not exist: %1").arg(source));
        }
        if (info.fileName().isEmpty())
        {
            return std::unexpected(QStringLiteral("Cannot archive a drive or share root: %1").arg(source));
        }
        if (auto result = collectSources(info.absoluteFilePath(), info.fileName(), archivePath, recursive, files);
            !result)
        {
            return result;
        }
    }
    // Names that do not fit ustar are carried by PAX extended headers
    // (makePaxExtendedHeader), so no length rejection is needed here.

    QFile out(toWin32Path(archivePath));
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return std::unexpected(QStringLiteral("Cannot create archive %1: %2").arg(archivePath, out.errorString()));
    }
    TarSink sink(out, gzip, compressionLevel);

    const std::array<char, 512> zeroBlock{};
    for (const SourceFile& file : files)
    {
        if (const std::optional<PaxExtendedHeader> pax = makePaxExtendedHeader(file))
        {
            if (auto result = sink.write(QByteArray(pax->header.data(), pax->header.size())); !result)
            {
                return result;
            }
            if (auto result = sink.write(pax->data); !result)
            {
                return result;
            }
            const qsizetype paxPadding = (512 - (pax->data.size() % 512)) % 512;
            if (paxPadding > 0)
            {
                if (auto result = sink.write(QByteArray(paxPadding, '\0')); !result)
                {
                    return result;
                }
            }
        }
        const std::array<char, 512> header = makeTarHeader(file);
        if (auto result = sink.write(QByteArray(header.data(), header.size())); !result)
        {
            return result;
        }
        if (file.isDirectory)
        {
            continue;
        }
        QFile source(toWin32Path(file.diskPath));
        if (!source.open(QIODevice::ReadOnly))
        {
            return std::unexpected(QStringLiteral("Cannot open %1: %2").arg(file.diskPath, source.errorString()));
        }
        qint64 remaining = source.size();
        std::array<char, 65536> buffer{};
        while (remaining > 0)
        {
            const qint64 readBytes = source.read(buffer.data(), static_cast<qint64>(buffer.size()));
            if (readBytes <= 0)
            {
                break;
            }
            if (auto result = sink.write(QByteArray(buffer.data(), static_cast<qsizetype>(readBytes))); !result)
            {
                return result;
            }
            remaining -= readBytes;
        }
        const qint64 padding = (512 - (source.size() % 512)) % 512;
        if (padding > 0)
        {
            if (auto result = sink.write(QByteArray(static_cast<qsizetype>(padding), '\0')); !result)
            {
                return result;
            }
        }
    }
    if (auto result = sink.write(QByteArray(zeroBlock.data(), zeroBlock.size())); !result)
    {
        return result;
    }
    if (auto result = sink.write(QByteArray(zeroBlock.data(), zeroBlock.size())); !result)
    {
        return result;
    }
    return sink.finish();
}

} // namespace fc::detail
