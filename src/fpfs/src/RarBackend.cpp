#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/Settings.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>

#include <windows.h>

#include <cstring>
#include <cwchar>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace fc::detail {
namespace {

// Minimal mirror of unrar's dll.hpp structures and constants. The structs are
// deliberately at least as large as the ones shipped with unrar so an older or
// newer unrar.dll can never write past them.

constexpr int rarSuccess = 0;
constexpr int rarEndArchive = 10;
constexpr int rarMissingPassword = 22;
constexpr int rarBadPassword = 24;

constexpr unsigned int rarOmList = 0;
constexpr unsigned int rarOmExtract = 1;

constexpr int rarSkip = 0;
constexpr int rarTest = 1;

constexpr unsigned int rarHeaderFlagDirectory = 0x20;
constexpr unsigned int rarHeaderFlagEncrypted = 0x04;

constexpr UINT ucmChangeVolume = 0;
constexpr UINT ucmProcessData = 1;
constexpr UINT ucmNeedPassword = 2;
constexpr UINT ucmChangeVolumeW = 3;
constexpr UINT ucmNeedPasswordW = 4;

using RarCallback = int(WINAPI*)(UINT message, LPARAM userData, LPARAM parameter1, LPARAM parameter2);

struct RarOpenArchiveDataEx
{
    char* arcName;
    wchar_t* arcNameW;
    unsigned int openMode;
    unsigned int openResult;
    char* commentBuffer;
    unsigned int commentBufferSize;
    unsigned int commentSize;
    unsigned int commentState;
    unsigned int flags;
    RarCallback callback;
    LPARAM userData;
    unsigned int opFlags;
    unsigned int reserved[32];
};

struct RarHeaderDataEx
{
    char arcName[1024];
    wchar_t arcNameW[1024];
    char fileName[1024];
    wchar_t fileNameW[1024];
    unsigned int flags;
    unsigned int packSize;
    unsigned int packSizeHigh;
    unsigned int unpSize;
    unsigned int unpSizeHigh;
    unsigned int hostOs;
    unsigned int fileCrc;
    unsigned int fileTime;
    unsigned int unpVersion;
    unsigned int method;
    unsigned int fileAttr;
    char* commentBuffer;
    unsigned int commentBufferSize;
    unsigned int commentSize;
    unsigned int commentState;
    unsigned int dictionarySize;
    unsigned int hashType;
    char hash[32];
    unsigned int redirectType;
    wchar_t* redirectName;
    unsigned int redirectNameSize;
    unsigned int directoryTarget;
    unsigned int mtimeLow;
    unsigned int mtimeHigh;
    unsigned int ctimeLow;
    unsigned int ctimeHigh;
    unsigned int atimeLow;
    unsigned int atimeHigh;
    unsigned int reserved[988];
};

using RarOpenArchiveExFn = HANDLE(WINAPI*)(RarOpenArchiveDataEx*);
using RarReadHeaderExFn = int(WINAPI*)(HANDLE, RarHeaderDataEx*);
using RarProcessFileFn = int(WINAPI*)(HANDLE, int, char*, char*);
using RarCloseArchiveFn = int(WINAPI*)(HANDLE);

struct RarReadContext
{
    QByteArray data;
    QByteArray password; // UTF-8 bytes for the narrow callback
    std::wstring passwordWide;
    QString archivePath;
    QString volumeError;
    int nextVolumeAttempt = 0;
    // Streaming mode (readChunked): data goes through the range filter to
    // the sink instead of accumulating; a sink/filter failure aborts the
    // callback with return 0 and is reported via sinkError.
    const ChunkSink* sink = nullptr;
    ChunkRangeFilter* rangeFilter = nullptr;
    const CancelToken* cancel = nullptr;
    QString sinkError;
};

// Candidate path for the next RAR volume after `attempt` successful volume
// changes (0 = the first continuation UnRAR asks for). Recognized schemes:
// ".rar" -> ".r00", ".r01", ...; ".rNN" increments; ".partN.rar"
// increments N; ".001" style increments the last number. Empty when the
// name matches none of them.
QString rarNextVolumeCandidate(const QString& archivePath, int attempt)
{
    const QFileInfo info(archivePath);
    const QString fileName = info.fileName();
    const QString directory = info.absolutePath();
    const auto withName = [&directory](const QString& name) { return directory + u'/' + name; };
    const auto digitsAtEnd = [&fileName](qsizetype count) {
        if (fileName.size() <= count) {
            return false;
        }
        for (qsizetype i = fileName.size() - count; i < fileName.size(); ++i) {
            if (!fileName[i].isDigit()) {
                return false;
            }
        }
        return true;
    };
    if (digitsAtEnd(3) && fileName.size() >= 4 && fileName[fileName.size() - 4] == u'.') {
        const int number = fileName.right(3).toInt() + attempt + 1;
        return withName(fileName.left(fileName.size() - 3) + QStringLiteral("%1").arg(number, 3, 10, QLatin1Char('0')));
    }
    if (digitsAtEnd(2) && fileName.size() >= 4 && fileName[fileName.size() - 4] == u'.' &&
        (fileName[fileName.size() - 3] == u'r' || fileName[fileName.size() - 3] == u'R')) {
        const int number = fileName.right(2).toInt() + attempt + 1;
        return withName(fileName.left(fileName.size() - 2) + QStringLiteral("%1").arg(number, 2, 10, QLatin1Char('0')));
    }
    const qsizetype partMarker = fileName.lastIndexOf(QStringLiteral(".part"), Qt::CaseInsensitive);
    if (partMarker >= 0) {
        qsizetype digitEnd = partMarker + 5;
        qsizetype digitStart = digitEnd;
        while (digitEnd < fileName.size() && fileName[digitEnd].isDigit()) {
            ++digitEnd;
        }
        if (digitEnd > digitStart && fileName.mid(digitEnd).compare(QStringLiteral(".rar"), Qt::CaseInsensitive) == 0) {
            const int width = static_cast<int>(digitEnd - digitStart);
            const int number = fileName.mid(digitStart, width).toInt() + attempt + 1;
            return withName(fileName.left(digitStart) +
                            QStringLiteral("%1").arg(number, width, 10, QLatin1Char('0')) + fileName.mid(digitEnd));
        }
    }
    if (info.suffix().compare(QStringLiteral("rar"), Qt::CaseInsensitive) == 0) {
        const QString stem = fileName.left(fileName.size() - 4);
        return withName(stem + QStringLiteral(".r%1").arg(attempt, 2, 10, QLatin1Char('0')));
    }
    return {};
}

int WINAPI rarReadCallback(UINT message, LPARAM userData, LPARAM parameter1, LPARAM parameter2)
{
    auto* context = reinterpret_cast<RarReadContext*>(userData);
    if (message == ucmProcessData) {
        if (context != nullptr) {
            if (context->sink != nullptr && context->rangeFilter != nullptr) {
                const QByteArray chunk(reinterpret_cast<const char*>(parameter1),
                                       static_cast<qsizetype>(parameter2));
                const CancelToken cancel = context->cancel != nullptr ? *context->cancel : CancelToken{};
                if (auto result = context->rangeFilter->push(chunk, *context->sink, cancel); !result) {
                    context->sinkError = result.error();
                    return 0; // abort UnRAR processing
                }
            } else {
                context->data.append(reinterpret_cast<const char*>(parameter1), static_cast<qsizetype>(parameter2));
            }
        }
        return 1;
    }
    if (message == ucmChangeVolumeW) {
        if (context == nullptr) {
            return -1;
        }
        const QString candidate = rarNextVolumeCandidate(context->archivePath, context->nextVolumeAttempt);
        auto* buffer = reinterpret_cast<wchar_t*>(parameter1);
        const auto capacity = static_cast<std::size_t>(parameter2);
        if (!candidate.isEmpty() && QFileInfo::exists(candidate) && buffer != nullptr && capacity > 0) {
            const std::wstring wide = candidate.toStdWString();
            const std::size_t count = capacity - 1 < wide.size() ? capacity - 1 : wide.size();
            std::memcpy(buffer, wide.data(), count * sizeof(wchar_t));
            buffer[count] = L'\0';
            ++context->nextVolumeAttempt;
            return 1;
        }
        context->volumeError =
            candidate.isEmpty()
                ? QStringLiteral("Multi-volume RAR: cannot determine next volume name for %1").arg(context->archivePath)
                : QStringLiteral("Multi-volume RAR: missing next volume %1 (for %2)").arg(candidate, context->archivePath);
        return -1;
    }
    if (message == ucmChangeVolume) {
        if (context == nullptr) {
            return -1;
        }
        const QString candidate = rarNextVolumeCandidate(context->archivePath, context->nextVolumeAttempt);
        auto* buffer = reinterpret_cast<char*>(parameter1);
        const auto capacity = static_cast<std::size_t>(parameter2);
        if (!candidate.isEmpty() && QFileInfo::exists(candidate) && buffer != nullptr && capacity > 0) {
            const QByteArray encoded = candidate.toUtf8();
            const std::size_t count =
                capacity - 1 < static_cast<std::size_t>(encoded.size())
                    ? capacity - 1
                    : static_cast<std::size_t>(encoded.size());
            std::memcpy(buffer, encoded.constData(), count);
            buffer[count] = '\0';
            ++context->nextVolumeAttempt;
            return 1;
        }
        context->volumeError =
            candidate.isEmpty()
                ? QStringLiteral("Multi-volume RAR: cannot determine next volume name for %1").arg(context->archivePath)
                : QStringLiteral("Multi-volume RAR: missing next volume %1 (for %2)").arg(candidate, context->archivePath);
        return -1;
    }
    if (message == ucmNeedPasswordW && context != nullptr && !context->passwordWide.empty()) {
        auto* buffer = reinterpret_cast<wchar_t*>(parameter1);
        const auto capacity = static_cast<std::size_t>(parameter2);
        if (buffer != nullptr && capacity > 0) {
            const std::size_t count =
                capacity - 1 < context->passwordWide.size() ? capacity - 1 : context->passwordWide.size();
            std::memcpy(buffer, context->passwordWide.data(), count * sizeof(wchar_t));
            buffer[count] = L'\0';
            return 1;
        }
        return 0;
    }
    if (message == ucmNeedPassword && context != nullptr && !context->password.isEmpty()) {
        auto* buffer = reinterpret_cast<char*>(parameter1);
        const auto capacity = static_cast<std::size_t>(parameter2);
        if (buffer != nullptr && capacity > 0) {
            const std::size_t passwordSize = static_cast<std::size_t>(context->password.size());
            const std::size_t count = capacity - 1 < passwordSize ? capacity - 1 : passwordSize;
            std::memcpy(buffer, context->password.constData(), count);
            buffer[count] = '\0';
            return 1;
        }
        return 0;
    }
    return 0;
}

class RarApi
{
public:
    ~RarApi()
    {
        if (m_module != nullptr) {
            FreeLibrary(m_module);
        }
    }

    RarApi() = default;
    RarApi(const RarApi&) = delete;
    RarApi& operator=(const RarApi&) = delete;

    std::expected<void, QString> load()
    {
        // Search order (portable first): next to the executable
        // (unrar64.dll for current UnRAR, unrar.dll legacy), then the
        // explicitly configured path, then PATH.
        QStringList candidates;
        const QString exeDir = QCoreApplication::applicationDirPath();
        candidates.append(QDir(exeDir).filePath(QStringLiteral("unrar64.dll")));
        candidates.append(QDir(exeDir).filePath(QStringLiteral("unrar.dll")));
        const QString configured =
            Settings::instance().value(QStringLiteral("archives/unrarPath")).toString();
        if (!configured.isEmpty()) {
            candidates.append(configured);
        }
        candidates.append(QStringLiteral("unrar64.dll"));
        candidates.append(QStringLiteral("unrar.dll"));
        for (const QString& candidate : candidates) {
            m_module = LoadLibraryW(reinterpret_cast<LPCWSTR>(candidate.utf16()));
            if (m_module != nullptr) {
                break;
            }
        }
        if (m_module == nullptr) {
            return std::unexpected(QStringLiteral("unrar64.dll not found: RAR support requires unrar64.dll "
                                                  "(UnRAR) next to the executable, on PATH, or configured in "
                                                  "Settings (archives/unrarPath)"));
        }
        m_openArchiveEx = reinterpret_cast<RarOpenArchiveExFn>(GetProcAddress(m_module, "RAROpenArchiveEx"));
        m_readHeaderEx = reinterpret_cast<RarReadHeaderExFn>(GetProcAddress(m_module, "RARReadHeaderEx"));
        m_processFile = reinterpret_cast<RarProcessFileFn>(GetProcAddress(m_module, "RARProcessFile"));
        m_closeArchive = reinterpret_cast<RarCloseArchiveFn>(GetProcAddress(m_module, "RARCloseArchive"));
        if (m_openArchiveEx == nullptr || m_readHeaderEx == nullptr || m_processFile == nullptr ||
            m_closeArchive == nullptr) {
            return std::unexpected(QStringLiteral("unrar.dll is missing the required RAR archive functions"));
        }
        return {};
    }

    [[nodiscard]] RarOpenArchiveExFn openArchiveEx() const { return m_openArchiveEx; }
    [[nodiscard]] RarReadHeaderExFn readHeaderEx() const { return m_readHeaderEx; }
    [[nodiscard]] RarProcessFileFn processFile() const { return m_processFile; }
    [[nodiscard]] RarCloseArchiveFn closeArchive() const { return m_closeArchive; }

private:
    HMODULE m_module = nullptr;
    RarOpenArchiveExFn m_openArchiveEx = nullptr;
    RarReadHeaderExFn m_readHeaderEx = nullptr;
    RarProcessFileFn m_processFile = nullptr;
    RarCloseArchiveFn m_closeArchive = nullptr;
};

class RarArchiveHandle
{
public:
    RarArchiveHandle(RarCloseArchiveFn close, HANDLE handle) : m_close(close), m_handle(handle) {}
    ~RarArchiveHandle()
    {
        if (m_handle != nullptr && m_close != nullptr) {
            m_close(m_handle);
        }
    }
    RarArchiveHandle(const RarArchiveHandle&) = delete;
    RarArchiveHandle& operator=(const RarArchiveHandle&) = delete;
    [[nodiscard]] HANDLE get() const { return m_handle; }
    [[nodiscard]] HANDLE release()
    {
        const HANDLE handle = m_handle;
        m_handle = nullptr;
        return handle;
    }

private:
    RarCloseArchiveFn m_close;
    HANDLE m_handle;
};

QString rarName(const RarHeaderDataEx& header)
{
    const int wideLength = static_cast<int>(wcsnlen(header.fileNameW, std::size(header.fileNameW)));
    if (wideLength > 0) {
        return QString::fromWCharArray(header.fileNameW, wideLength);
    }
    const char* narrow = header.fileName;
    if (narrow[0] == '\\') {
        ++narrow;
    }
    return decodeArchiveName(QByteArrayView(narrow, static_cast<qsizetype>(std::strlen(narrow))));
}

std::int64_t rarModifiedTicks(const RarHeaderDataEx& header)
{
    FILETIME local{};
    if (!DosDateTimeToFileTime(HIWORD(header.fileTime), LOWORD(header.fileTime), &local)) {
        return 0;
    }
    FILETIME utc{};
    if (!LocalFileTimeToFileTime(&local, &utc)) {
        return 0;
    }
    return (static_cast<std::int64_t>(utc.dwHighDateTime) << 32) | utc.dwLowDateTime;
}

HANDLE openRarHandle(const RarApi& api, const QString& archivePath, unsigned int mode, RarCallback callback,
                     LPARAM userData, unsigned int& openResult)
{
    RarOpenArchiveDataEx data{};
    std::wstring widePath = archivePath.toStdWString();
    data.arcNameW = widePath.data();
    data.openMode = mode;
    data.callback = callback;
    data.userData = userData;
    const HANDLE handle = api.openArchiveEx()(&data);
    openResult = data.openResult;
    return handle;
}

QString rarErrorText(int code)
{
    switch (code) {
    case 11:
        return QStringLiteral("out of memory");
    case 12:
        return QStringLiteral("bad archive data");
    case 13:
        return QStringLiteral("not a RAR archive");
    case 14:
        return QStringLiteral("unknown archive format");
    case 15:
        return QStringLiteral("cannot open archive file");
    case 18:
        return QStringLiteral("cannot read archive file");
    case rarMissingPassword:
        return QStringLiteral("archive is password protected");
    case rarBadPassword:
        return QStringLiteral("wrong password");
    default:
        return QStringLiteral("RAR error %1").arg(code);
    }
}

class RarBackend final : public ArchiveBackend
{
public:
    RarBackend(QString archivePath, QString password)
        : m_archivePath(std::move(archivePath))
        , m_password(std::move(password))
    {
    }

    std::expected<void, QString> init(std::vector<BackendEntry>& entries,
                                      std::vector<ArchiveWarning>* warnings = nullptr)
    {
        const std::expected<void, QString> loaded = m_api.load();
        if (!loaded) {
            return loaded;
        }
        RarReadContext listContext;
        listContext.password = m_password.toUtf8();
        listContext.passwordWide = m_password.toStdWString();
        listContext.archivePath = m_archivePath;
        unsigned int openResult = 0;
        RarArchiveHandle handle(m_api.closeArchive(),
                                openRarHandle(m_api, m_archivePath, rarOmList, &rarReadCallback,
                                              reinterpret_cast<LPARAM>(&listContext), openResult));
        if (handle.get() == nullptr) {
            return std::unexpected(
                QStringLiteral("Cannot open RAR archive %1: %2").arg(m_archivePath, rarErrorText(static_cast<int>(openResult))));
        }

        std::uint32_t index = 0;
        char emptyPath[] = "";
        for (;;) {
            RarHeaderDataEx header{};
            const int result = m_api.readHeaderEx()(handle.get(), &header);
            if (result == rarEndArchive) {
                break;
            }
            if (result != rarSuccess) {
                return std::unexpected(
                    QStringLiteral("Cannot read RAR archive %1: %2").arg(m_archivePath, rarErrorText(result)));
            }
            const QString rawName = rarName(header);
            const bool isDirectory = (header.flags & rarHeaderFlagDirectory) != 0 || rawName.endsWith(u'/');
            const std::optional<QString> normalized = normalizeArchivePath(rawName);
            if (normalized && !normalized->isEmpty()) {
                BackendEntry item;
                item.entry.path = *normalized;
                item.entry.isDirectory = isDirectory;
                item.entry.size = isDirectory ? 0
                                             : (static_cast<std::uint64_t>(header.unpSize) |
                                                (static_cast<std::uint64_t>(header.unpSizeHigh) << 32U));
                item.entry.modifiedTicks = rarModifiedTicks(header);
                item.entry.compressedSize =
                    static_cast<std::uint64_t>(header.packSize) | (static_cast<std::uint64_t>(header.packSizeHigh) << 32U);
                item.entry.crc32 = header.fileCrc;
                item.entry.isEncrypted = (header.flags & rarHeaderFlagEncrypted) != 0;
                item.entry.compressionMethod = QStringLiteral("rar-%1").arg(header.method, 0, 16);
                item.location.entryIndex = index;
                entries.push_back(std::move(item));
            } else if (warnings != nullptr) {
                warnings->push_back({rawName, QStringLiteral("Unsafe or empty RAR entry name skipped")});
            }
            const int skipped = m_api.processFile()(handle.get(), rarSkip, emptyPath, nullptr);
            if (skipped != rarSuccess) {
                if (!listContext.volumeError.isEmpty()) {
                    return std::unexpected(listContext.volumeError);
                }
                return std::unexpected(
                    QStringLiteral("Cannot read RAR archive %1: %2").arg(m_archivePath, rarErrorText(skipped)));
            }
            ++index;
        }
        return {};
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        RarReadContext context;
        context.password = m_password.toUtf8();
        context.passwordWide = m_password.toStdWString();
        context.archivePath = m_archivePath;
        unsigned int openResult = 0;
        RarArchiveHandle handle(m_api.closeArchive(),
                                openRarHandle(m_api, m_archivePath, rarOmExtract, &rarReadCallback,
                                              reinterpret_cast<LPARAM>(&context), openResult));
        if (handle.get() == nullptr) {
            return std::unexpected(
                QStringLiteral("Cannot open RAR archive %1: %2").arg(m_archivePath, rarErrorText(static_cast<int>(openResult))));
        }

        std::uint32_t index = 0;
        char emptyPath[] = "";
        for (;;) {
            RarHeaderDataEx header{};
            const int result = m_api.readHeaderEx()(handle.get(), &header);
            if (result != rarSuccess) {
                return std::unexpected(
                    QStringLiteral("Cannot read RAR archive %1: %2").arg(m_archivePath, rarErrorText(result)));
            }
            if ((header.flags & rarHeaderFlagEncrypted) != 0 && index == location.entryIndex
                && m_password.isEmpty()) {
                return std::unexpected(QStringLiteral("RAR entry is password protected: %1").arg(m_archivePath));
            }
            if (index == location.entryIndex) {
                const int processed = m_api.processFile()(handle.get(), rarTest, emptyPath, nullptr);
                if (processed != rarSuccess) {
                    if (!context.volumeError.isEmpty()) {
                        return std::unexpected(context.volumeError);
                    }
                    return std::unexpected(
                        QStringLiteral("Cannot extract RAR entry: %1").arg(rarErrorText(processed)));
                }
                return context.data;
            }
            const int skipped = m_api.processFile()(handle.get(), rarSkip, emptyPath, nullptr);
            if (skipped != rarSuccess) {
                if (!context.volumeError.isEmpty()) {
                    return std::unexpected(context.volumeError);
                }
                return std::unexpected(
                    QStringLiteral("Cannot read RAR archive %1: %2").arg(m_archivePath, rarErrorText(skipped)));
            }
            ++index;
        }
    }

    // Streaming read: UnRAR's ProcessData callback forwards each chunk
    // through the range filter to the sink as it is decompressed, so the
    // entry is never accumulated whole. UnRAR still scans from the start
    // (its API is sequential); aborting via sink/cancel returns 0 from the
    // callback, which UnRAR reports as a processing failure — translated
    // back to the sink's own error here.
    std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                             std::int64_t length, std::size_t /*chunkSize*/, const ChunkSink& sink,
                                             const CancelToken& cancel) const override
    {
        if (!sink) {
            return std::unexpected(QStringLiteral("Chunk sink is required"));
        }
        RarReadContext context;
        context.password = m_password.toUtf8();
        context.passwordWide = m_password.toStdWString();
        context.archivePath = m_archivePath;
        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        context.sink = &sink;
        context.rangeFilter = &filter;
        context.cancel = &cancel;
        unsigned int openResult = 0;
        RarArchiveHandle handle(m_api.closeArchive(),
                                openRarHandle(m_api, m_archivePath, rarOmExtract, &rarReadCallback,
                                              reinterpret_cast<LPARAM>(&context), openResult));
        if (handle.get() == nullptr) {
            return std::unexpected(
                QStringLiteral("Cannot open RAR archive %1: %2").arg(m_archivePath, rarErrorText(static_cast<int>(openResult))));
        }
        std::uint32_t index = 0;
        char emptyPath[] = "";
        for (;;) {
            if (cancel.isCancelled()) {
                return std::unexpected(QStringLiteral("Reading cancelled"));
            }
            RarHeaderDataEx header{};
            const int result = m_api.readHeaderEx()(handle.get(), &header);
            if (result != rarSuccess) {
                if (!context.volumeError.isEmpty()) {
                    return std::unexpected(context.volumeError);
                }
                return std::unexpected(
                    QStringLiteral("Cannot read RAR archive %1: %2").arg(m_archivePath, rarErrorText(result)));
            }
            if ((header.flags & rarHeaderFlagEncrypted) != 0 && index == location.entryIndex &&
                m_password.isEmpty()) {
                return std::unexpected(QStringLiteral("RAR entry is password protected: %1").arg(m_archivePath));
            }
            if (index == location.entryIndex) {
                const int processed = m_api.processFile()(handle.get(), rarTest, emptyPath, nullptr);
                if (!context.sinkError.isEmpty()) {
                    return std::unexpected(context.sinkError);
                }
                if (processed != rarSuccess) {
                    if (!context.volumeError.isEmpty()) {
                        return std::unexpected(context.volumeError);
                    }
                    return std::unexpected(
                        QStringLiteral("Cannot extract RAR entry: %1").arg(rarErrorText(processed)));
                }
                return {};
            }
            const int skipped = m_api.processFile()(handle.get(), rarSkip, emptyPath, nullptr);
            if (skipped != rarSuccess) {
                if (!context.volumeError.isEmpty()) {
                    return std::unexpected(context.volumeError);
                }
                return std::unexpected(
                    QStringLiteral("Cannot read RAR archive %1: %2").arg(m_archivePath, rarErrorText(skipped)));
            }
            ++index;
        }
    }

private:
    QString m_archivePath;
    QString m_password;
    RarApi m_api;
};

}  // namespace

std::expected<OpenedArchive, QString> openRarArchive(const QString& archivePath, const QString& password)
{
    auto backend = std::make_unique<RarBackend>(archivePath, password);
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->init(opened.entries, &opened.warnings);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
