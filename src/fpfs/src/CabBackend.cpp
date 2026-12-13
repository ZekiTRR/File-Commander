#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include "miniz.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSet>

#include <windows.h>

#include <fdi.h>

#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>

namespace fc::detail {
namespace {

// Sentinel "file handle" returned from the FDI notification callback when a
// file is being extracted into memory instead of to disk.
constexpr INT_PTR memoryFileHandle = static_cast<INT_PTR>(0x4D454D);

// Upper bound on cabinets visited for one spanned set (loop guard against
// cyclic next-cabinet chains; real spanned sets stay far below this).
constexpr std::size_t maxCabinetCount = 1024;
// Size of the fdintNEXT_CABINET psz3 path buffer, including the NUL.
constexpr qsizetype cabinetPathBufferSize = 256;

struct CabContext
{
    QString cabinetPath;
    QString currentCabinetPath;   // cabinet FDI is opening now (spanned sets advance it)
    QString cabinetDirectory;     // directory holding cabinetPath; continuations live there too
    bool extracting = false;
    QString targetPath;
    QByteArray extractedData;
    std::vector<QString> entryNames;         // normalized paths in cabinet order
    std::vector<QString> entryCabinetPaths;  // parallel to entryNames: cabinet each entry starts in
    QString nextCabinetName;                 // first fdintCABINET_INFO psz1 of the current FDICopy pass
    bool seenCabinetInfo = false;
    QString nextCabinetError;                // set when fdintNEXT_CABINET aborts the copy
    QSet<QString> visitedCabinetPaths;       // normalized (absolute, case-folded) cabinet paths
    std::vector<ArchiveWarning> warnings;    // unsafe entry names skipped during listing
    // Streaming extraction (readChunked): when set, cabWrite forwards each
    // chunk through the range filter instead of accumulating extractedData.
    const ChunkSink* chunkSink = nullptr;
    ChunkRangeFilter* rangeFilter = nullptr;
    const CancelToken* cancel = nullptr;
    QString sinkError;
};

// FDI file callbacks carry no user data, so the active context is tracked per
// thread for the duration of one FDICopy() call.
thread_local CabContext* activeContext = nullptr;

// Env-gated diagnostics for FDI callback troubleshooting (FC_CAB_DEBUG=1).
bool cabDebugEnabled()
{
    static const bool enabled = [] {
        char* value = nullptr;
        std::size_t length = 0;
        _dupenv_s(&value, &length, "FC_CAB_DEBUG");
        const bool on = value != nullptr && value[0] != '\0';
        std::free(value);
        return on;
    }();
    return enabled;
}

class ScopedCabContext
{
public:
    explicit ScopedCabContext(CabContext& context) { activeContext = &context; }
    ~ScopedCabContext() { activeContext = nullptr; }
    ScopedCabContext(const ScopedCabContext&) = delete;
    ScopedCabContext& operator=(const ScopedCabContext&) = delete;
};

QString decodeCabName(const char* text)
{
    if (text == nullptr || *text == '\0') {
        return {};
    }
    return decodeArchiveName(QByteArrayView(text, static_cast<qsizetype>(std::strlen(text))));
}

QString normalizedCabinetKey(const QString& path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toCaseFolded();
}

QString joinCabinetPath(const QString& directory, const QString& cabinetName)
{
    if (QFileInfo(cabinetName).isAbsolute()) {
        return QDir::cleanPath(cabinetName);
    }
    return QDir::cleanPath(QDir(directory).filePath(cabinetName));
}

// FDI concatenates the fdintNEXT_CABINET psz3 buffer with psz1; keep the
// directory in psz3 (256 bytes incl. NUL) with a trailing separator.
bool writeCabinetPathBuffer(char* buffer, const QString& directory)
{
    if (buffer == nullptr) {
        return false;
    }
    QString path = QDir::toNativeSeparators(directory);
    if (!path.isEmpty() && !path.endsWith(u'\\')) {
        path += u'\\';
    }
    const QByteArray encoded = path.toUtf8();
    if (encoded.size() >= cabinetPathBufferSize) {
        return false;
    }
    std::memcpy(buffer, encoded.constData(), static_cast<std::size_t>(encoded.size()) + 1);
    return true;
}

FNALLOC(cabAlloc)
{
    return std::malloc(cb);
}

FNFREE(cabFree)
{
    std::free(pv);
}

FNOPEN(cabOpen)
{
    UNREFERENCED_PARAMETER(oflag);
    UNREFERENCED_PARAMETER(pmode);
    const CabContext* context = activeContext;
    if (context == nullptr) {
        return -1;
    }
    // FDI passes the fully qualified cabinet path it wants opened (the
    // FDICopy path/name for the first cabinet, psz3+psz1 for spanned
    // continuations). Prefer it when it names a real file; fall back to the
    // tracked cabinet path when it does not (e.g. a spill-file request).
    QString path = context->currentCabinetPath;
    if (path.isEmpty()) {
        path = context->cabinetPath;
    }
    if (pszFile != nullptr && pszFile[0] != '\0' && pszFile[0] != '*') {
        const QString requestedPath = decodeCabName(pszFile);
        if (!requestedPath.isEmpty() && QFileInfo(requestedPath).isFile()) {
            path = requestedPath;
        }
    }
    if (cabDebugEnabled()) {
        std::fprintf(stderr, "[cabOpen] psz=%s chosen=%s\n", pszFile ? pszFile : "(null)",
                     path.toUtf8().constData());
    }
    const QString win32Path = toWin32Path(path);
    const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return -1;
    }
    return reinterpret_cast<INT_PTR>(handle);
}

FNREAD(cabRead)
{
    if (hf == 0 || hf == memoryFileHandle) {
        return 0;
    }
    DWORD bytesRead = 0;
    if (!ReadFile(reinterpret_cast<HANDLE>(hf), pv, cb, &bytesRead, nullptr)) {
        return 0;
    }
    if (cabDebugEnabled()) {
        LARGE_INTEGER pos{};
        LARGE_INTEGER cur{};
        cur.QuadPart = 0;
        if (SetFilePointerEx(reinterpret_cast<HANDLE>(hf), cur, &pos, FILE_CURRENT)) {
            std::fprintf(stderr, "[cabRead] hf=%lld cb=%u got=%u posAfter=%lld first=%02X %02X %02X %02X\n",
                         static_cast<long long>(hf), static_cast<unsigned>(cb),
                         static_cast<unsigned>(bytesRead), static_cast<long long>(pos.QuadPart),
                         cb > 0 ? static_cast<const unsigned char*>(pv)[0] : 0,
                         cb > 1 ? static_cast<const unsigned char*>(pv)[1] : 0,
                         cb > 2 ? static_cast<const unsigned char*>(pv)[2] : 0,
                         cb > 3 ? static_cast<const unsigned char*>(pv)[3] : 0);
        }
    }
    return bytesRead;
}

FNWRITE(cabWrite)
{
    if (hf == memoryFileHandle) {
        CabContext* context = activeContext;
        if (context == nullptr) {
            return 0;
        }
        if (context->chunkSink != nullptr && context->rangeFilter != nullptr) {
            const CancelToken cancel = context->cancel != nullptr ? *context->cancel : CancelToken{};
            if (auto result = context->rangeFilter->push(
                    QByteArray(static_cast<const char*>(pv), static_cast<qsizetype>(cb)), *context->chunkSink, cancel);
                !result) {
                context->sinkError = result.error();
                return 0;
            }
            return cb;
        }
        context->extractedData.append(static_cast<const char*>(pv), static_cast<qsizetype>(cb));
        return cb;
    }
    DWORD bytesWritten = 0;
    if (!WriteFile(reinterpret_cast<HANDLE>(hf), pv, cb, &bytesWritten, nullptr)) {
        return 0;
    }
    return bytesWritten;
}

FNCLOSE(cabClose)
{
    if (hf == memoryFileHandle || hf == 0) {
        return 0;
    }
    return CloseHandle(reinterpret_cast<HANDLE>(hf)) ? 0 : -1;
}

FNSEEK(cabSeek)
{
    if (hf == memoryFileHandle || hf == 0) {
        return 0;
    }
    LARGE_INTEGER distance;
    distance.QuadPart = dist;
    LARGE_INTEGER newPosition{};
    const DWORD method = seektype == SEEK_SET ? FILE_BEGIN : (seektype == SEEK_END ? FILE_END : FILE_CURRENT);
    if (!SetFilePointerEx(reinterpret_cast<HANDLE>(hf), distance, &newPosition, method)) {
        return -1;
    }
    if (cabDebugEnabled()) {
        std::fprintf(stderr, "[cabSeek] hf=%lld dist=%d type=%d newPos=%lld\n",
                     static_cast<long long>(hf), static_cast<int>(dist), static_cast<int>(seektype),
                     static_cast<long long>(newPosition.QuadPart));
    }
    return static_cast<long>(newPosition.QuadPart);
}

FNFDINOTIFY(cabNotify)
{
    CabContext* context = static_cast<CabContext*>(pfdin->pv);
    if (context == nullptr) {
        return 0;
    }
    switch (fdint) {
    case fdintCABINET_INFO: {
        // psz1 = next cabinet name (empty on the last cabinet), psz2 = next
        // disk, psz3 = cabinet path, setID/iCabinet = this cabinet. Only the
        // first notification of a pass describes the cabinet passed to
        // FDICopy; later ones describe continuations FDI opened itself and
        // must not overwrite the next cabinet of the starting cabinet.
        if (!context->seenCabinetInfo) {
            context->seenCabinetInfo = true;
            context->nextCabinetName = decodeCabName(pfdin->psz1);
        }
        return 0;
    }
    case fdintPARTIAL_FILE:
        return 0;  // file continued from a previous cabinet; already listed by that cabinet's pass
    case fdintCOPY_FILE: {
        const QString directory = decodeCabName(pfdin->psz2);
        const QString name = decodeCabName(pfdin->psz1);
        const QString rawPath = directory.isEmpty() ? name : directory + u'/' + name;
        const std::optional<QString> normalized = normalizeArchivePath(rawPath);
        if (!normalized || normalized->isEmpty()) {
            context->warnings.push_back({rawPath, QStringLiteral("Unsafe or empty CAB entry name skipped")});
            return 0;  // skip unsafe or empty names
        }
        if (!context->extracting) {
            context->entryNames.push_back(*normalized);
            const QString entryCabinet = context->currentCabinetPath.isEmpty() ? context->cabinetPath
                                                                                : context->currentCabinetPath;
            context->entryCabinetPaths.push_back(entryCabinet);
            return 0;  // listing pass: skip the payload
        }
        if (*normalized == context->targetPath) {
            context->extractedData.clear();
            return memoryFileHandle;
        }
        return 0;
    }
    case fdintCLOSE_FILE_INFO:
        cabClose(pfdin->hf);
        return TRUE;
    case fdintNEXT_CABINET: {
        // psz1 = next cabinet name (must not be modified), psz2 = next disk,
        // psz3 = 256-byte path buffer FDI concatenates with psz1, fdie set
        // when FDI is re-asking after rejecting the previous cabinet.
        // Continuations are expected next to the current cabinet; there is
        // no disk prompt, so abort instead of letting FDI re-ask forever.
        const QString directory =
            context->cabinetDirectory.isEmpty() ? QFileInfo(context->cabinetPath).absolutePath()
                                                : context->cabinetDirectory;
        const QString nextName = decodeCabName(pfdin->psz1);
        const QString nextPath = nextName.isEmpty() ? QString() : joinCabinetPath(directory, nextName);
        if (cabDebugEnabled()) {
            std::fprintf(stderr, "[cabNext] psz1=%s psz2=%s psz3in=%s fdie=%d next=%s\n",
                         pfdin->psz1 ? pfdin->psz1 : "(null)", pfdin->psz2 ? pfdin->psz2 : "(null)",
                         pfdin->psz3 ? pfdin->psz3 : "(null)", static_cast<int>(pfdin->fdie),
                         nextPath.toUtf8().constData());
        }
        if (pfdin->fdie != FDIERROR_NONE || nextPath.isEmpty()) {
            context->nextCabinetError = nextPath.isEmpty()
                                            ? QStringLiteral("missing spanned cabinet in %1").arg(directory)
                                            : QStringLiteral("wrong or missing spanned cabinet %1").arg(nextPath);
            return -1;
        }
        const QString key = normalizedCabinetKey(nextPath);
        if (context->visitedCabinetPaths.contains(key)) {
            context->nextCabinetError = QStringLiteral("spanned cabinet loop at %1").arg(nextPath);
            return -1;
        }
        if (context->visitedCabinetPaths.size() >= static_cast<qsizetype>(maxCabinetCount)) {
            context->nextCabinetError = QStringLiteral("too many spanned cabinets, expected %1").arg(nextPath);
            return -1;
        }
        if (!QFileInfo(nextPath).isFile()) {
            context->nextCabinetError = QStringLiteral("missing spanned cabinet %1").arg(nextPath);
            return -1;
        }
        context->visitedCabinetPaths.insert(key);
        context->currentCabinetPath = nextPath;
        if (!writeCabinetPathBuffer(pfdin->psz3, directory)) {
            context->nextCabinetError = QStringLiteral("spanned cabinet path too long %1").arg(nextPath);
            return -1;
        }
        return 0;
    }
    case fdintENUMERATE:
        return 0;
    }
    return 0;
}

QString fdiErrorText(const ERF& error)
{
    if (!error.fError) {
        return {};
    }
    return QStringLiteral("FDI error %1 (type %2)").arg(error.erfOper).arg(error.erfType);
}

// --- Manual cabinet parser -------------------------------------------------
// FDI's spanned-set handling proved unreliable through callbacks (it fails
// mid-folder with MDI_FAIL on valid makecab spanning sets), so extraction
// parses CFHEADER/CFFOLDER/CFFILE/CFDATA directly and inflates MSZIP
// folders itself. FDI remains as a fallback for shapes the manual parser
// declines (multi-folder spanned sets, LZX/Quantum compression).

struct ManualFolder
{
    std::uint32_t declaredData = 0; // CFFOLDER.cbData (unreliable when spanned)
    std::uint16_t type = 0;         // compression type (low nibble used here)
};

struct ManualCabFile
{
    QString name; // decoded, not yet normalized
    std::uint64_t size = 0;
    std::uint64_t folderOffset = 0;
    std::uint16_t folderIndexRaw = 0;
    std::int64_t modifiedTicks = 0;
};

// One CFDATA payload located inside a cabinet file on disk. The manual
// parser records segment locations instead of copying payload bytes, so a
// cabinet file is never loaded whole into memory (no artificial size cap).
struct DataSegment
{
    QString cabinetPath;
    qint64 offset = 0;
    qsizetype size = 0;
};

struct ManualCabinet
{
    QString nextCabinetName;
    std::vector<ManualFolder> folders;
    std::vector<ManualCabFile> files;
    std::vector<DataSegment> dataSegments; // CFDATA payloads in file order
};

// Appends one on-disk segment to a folder stream (streaming copy).
bool appendSegmentBytes(QByteArray& out, const DataSegment& segment)
{
    QFile file(toWin32Path(segment.cabinetPath));
    if (!file.open(QIODevice::ReadOnly) || !file.seek(segment.offset)) {
        return false;
    }
    std::array<char, 64 * 1024> buffer{};
    qsizetype remaining = segment.size;
    while (remaining > 0) {
        const qsizetype piece = std::min<qsizetype>(remaining, static_cast<qsizetype>(buffer.size()));
        const qint64 got = file.read(buffer.data(), piece);
        if (got != piece) {
            return false;
        }
        out.append(buffer.data(), got);
        remaining -= piece;
    }
    return true;
}

std::uint16_t readU16(const QByteArray& bytes, qsizetype offset)
{
    return static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset]))
           | (static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset + 1])) << 8);
}

std::uint32_t readU32(const QByteArray& bytes, qsizetype offset)
{
    return static_cast<std::uint32_t>(readU16(bytes, offset))
           | (static_cast<std::uint32_t>(readU16(bytes, offset + 2)) << 16);
}

std::int64_t dosDateTimeToTicks(std::uint16_t date, std::uint16_t time)
{
    const int day = date & 0x1F;
    const int month = (date >> 5) & 0x0F;
    const int year = ((date >> 9) & 0x1F) + 1980;
    const int second = (time & 0x1F) * 2;
    const int minute = (time >> 5) & 0x3F;
    const int hour = (time >> 11) & 0x1F;
    const QDateTime dateTime(QDate(year, month, day), QTime(hour, minute, second), QTimeZone::utc());
    if (!dateTime.isValid())
    {
        return 0;
    }
    return (dateTime.toMSecsSinceEpoch() + 11644473600000LL) * 10000LL;
}

// Parses one cabinet file directly from disk (positioned reads; CFDATA
// payloads become DataSegments, never copied bytes), so cabinet size is
// bounded by the format and the filesystem, not by an artificial cap.
// Returns false on any malformed field; the caller reports the archive as
// unreadable.
bool parseCabinet(const QString& cabinetPath, ManualCabinet& cabinet)
{
    constexpr qint64 fixedHeaderSize = 36;
    QFile file(toWin32Path(cabinetPath));
    if (!file.open(QIODevice::ReadOnly))
    {
        return false;
    }
    const qint64 fileSize = file.size();
    if (fileSize < fixedHeaderSize)
    {
        return false;
    }
    const auto bytesAt = [&file](qint64 at, qsizetype count) -> QByteArray {
        if (!file.seek(at)) {
            return {};
        }
        return file.read(count);
    };
    const QByteArray fixed = bytesAt(0, static_cast<qsizetype>(fixedHeaderSize));
    if (fixed.size() != fixedHeaderSize || fixed.left(4) != QByteArrayLiteral("MSCF"))
    {
        return false;
    }
    const std::uint32_t headerEnd = readU32(fixed, 16); // offset of CFFILE array start
    const std::uint16_t folderCount = readU16(fixed, 26);
    const std::uint16_t fileCount = readU16(fixed, 28);
    const std::uint16_t flags = readU16(fixed, 30);

    qint64 offset = fixedHeaderSize;
    const auto readStringText = [&](QString* out) -> bool {
        if (!file.seek(offset)) {
            return false;
        }
        QByteArray text;
        for (;;) {
            char c = '\0';
            if (file.read(&c, 1) != 1) {
                return false;
            }
            ++offset;
            if (c == '\0') {
                break;
            }
            text.append(c);
        }
        if (out != nullptr) {
            *out = decodeArchiveName(QByteArrayView(text.constData(), text.size()));
        }
        return true;
    };
    const auto readString = [&]() -> bool { return readStringText(nullptr); };

    QString nextName;
    if ((flags & 0x0001) != 0) // PREV_CABINET: szCabinetPrev, szDiskPrev
    {
        if (!readString() || !readString())
        {
            return false;
        }
    }
    if ((flags & 0x0002) != 0) // NEXT_CABINET: szCabinetNext, szDiskNext
    {
        if (!readStringText(&nextName))
        {
            return false;
        }
        if (!readString())
        {
            return false;
        }
    }
    std::uint8_t folderReserve = 0;
    std::uint8_t dataReserve = 0;
    if ((flags & 0x0004) != 0) // RESERVE_PRESENT
    {
        const QByteArray reserve = bytesAt(offset, 4);
        if (reserve.size() != 4)
        {
            return false;
        }
        const std::uint16_t headerReserve = readU16(reserve, 0);
        folderReserve = static_cast<std::uint8_t>(reserve[2]);
        dataReserve = static_cast<std::uint8_t>(reserve[3]);
        offset += 4 + headerReserve;
    }
    cabinet.nextCabinetName = nextName;

    if (folderCount == 0 || offset > headerEnd || static_cast<qint64>(headerEnd) > fileSize)
    {
        return false;
    }
    const qint64 folderEntrySize =
        folderCount > 0 ? static_cast<qint64>((headerEnd - offset) / folderCount) : 0;
    if (folderEntrySize < 6)
    {
        return false;
    }
    for (std::uint16_t index = 0; index < folderCount; ++index)
    {
        const QByteArray folderBytes = bytesAt(offset, 6);
        if (folderBytes.size() != 6)
        {
            return false;
        }
        ManualFolder folder;
        folder.declaredData = readU32(folderBytes, 0);
        folder.type = readU16(folderBytes, 4);
        cabinet.folders.push_back(folder);
        offset += folderEntrySize;
    }
    (void)folderReserve;

    for (std::uint16_t index = 0; index < fileCount; ++index)
    {
        if (offset + 16 > fileSize)
        {
            return false;
        }
        const QByteArray fileBytes = bytesAt(offset, 16);
        if (fileBytes.size() != 16)
        {
            return false;
        }
        ManualCabFile entry;
        entry.size = readU32(fileBytes, 0);
        entry.folderOffset = readU32(fileBytes, 4);
        entry.folderIndexRaw = readU16(fileBytes, 8);
        entry.modifiedTicks = dosDateTimeToTicks(readU16(fileBytes, 12), readU16(fileBytes, 10));
        offset += 16;
        if (!readStringText(&entry.name))
        {
            return false;
        }
        cabinet.files.push_back(entry);
    }

    const qint64 dataHeaderSize = 8 + dataReserve;
    while (offset + dataHeaderSize <= fileSize)
    {
        const QByteArray dataHeader = bytesAt(offset, static_cast<qsizetype>(dataHeaderSize < 6 ? 6 : dataHeaderSize));
        if (dataHeader.size() < 6)
        {
            return false;
        }
        const std::uint16_t blockSize = readU16(dataHeader, 4);
        const qint64 payloadOffset = offset + dataHeaderSize;
        if (payloadOffset + blockSize > fileSize)
        {
            return false;
        }
        cabinet.dataSegments.push_back(DataSegment{cabinetPath, payloadOffset, blockSize});
        offset = payloadOffset + blockSize;
    }
    return offset == fileSize;
}

// Inflates one MSZIP folder stream: a sequence of 'CK'-signed raw-deflate
// blocks (the deflate stream itself terminates each block).
std::expected<QByteArray, QString> inflateMszipFolder(const QByteArray& stream)
{
    QByteArray output;
    qsizetype pos = 0;
    while (pos < stream.size())
    {
        if (stream.size() - pos < 2 || stream[pos] != 'C' || stream[pos + 1] != 'K')
        {
            return std::unexpected(QStringLiteral("Corrupt MSZIP folder"));
        }
        mz_stream inflateStream{};
        if (mz_inflateInit2(&inflateStream, -15) != MZ_OK)
        {
            return std::unexpected(QStringLiteral("Cannot initialize decompressor"));
        }
        inflateStream.next_in = reinterpret_cast<unsigned char*>(
            const_cast<char*>(stream.constData() + pos + 2));
        inflateStream.avail_in =
            static_cast<mz_uint>(stream.size() - pos - 2);
        std::array<unsigned char, 65536> buffer{};
        int result = MZ_OK;
        while (result == MZ_OK)
        {
            inflateStream.next_out = buffer.data();
            inflateStream.avail_out = static_cast<mz_uint>(buffer.size());
            result = mz_inflate(&inflateStream, MZ_NO_FLUSH);
            const std::size_t produced = buffer.size() - inflateStream.avail_out;
            if (produced > 0)
            {
                output.append(reinterpret_cast<const char*>(buffer.data()),
                              static_cast<qsizetype>(produced));
            }
            if (result != MZ_OK && result != MZ_STREAM_END)
            {
                mz_inflateEnd(&inflateStream);
                return std::unexpected(QStringLiteral("MSZIP decompression failed"));
            }
        }
        const qsizetype consumed =
            static_cast<qsizetype>(inflateStream.total_in);
        mz_inflateEnd(&inflateStream);
        pos += 2 + consumed;
    }
    return output;
}

class CabBackend final : public ArchiveBackend
{
public:
    std::expected<void, QString> init(const QString& archivePath, std::vector<BackendEntry>& entries,
                                      std::vector<ArchiveWarning>* warnings = nullptr)
    {
        m_archivePath = archivePath;
        switch (initManual(archivePath, entries, warnings))
        {
        case ManualInit::Ok:
            return {};
        case ManualInit::Error:
            return std::unexpected(m_manualError);
        case ManualInit::Unsupported:
            return initFdi(archivePath, entries, warnings);
        }
        return std::unexpected(QStringLiteral("Cannot read CAB archive %1").arg(archivePath));
    }

private:
    enum class ManualInit
    {
        Ok,
        Unsupported,
        Error,
    };

    ManualInit initManual(const QString& archivePath, std::vector<BackendEntry>& entries,
                          std::vector<ArchiveWarning>* warnings)
    {
        const QString directory = QFileInfo(archivePath).absolutePath();
        std::vector<ManualCabinet> cabinets;
        QSet<QString> visited;
        QString currentPath = archivePath;
        while (true)
        {
            const QString key = normalizedCabinetKey(currentPath);
            if (visited.contains(key))
            {
                m_manualError = QStringLiteral("spanned cabinet loop at %1").arg(currentPath);
                return ManualInit::Error;
            }
            visited.insert(key);
            if (!QFileInfo::exists(currentPath))
            {
                m_manualError = QStringLiteral("missing spanned cabinet %1").arg(currentPath);
                return ManualInit::Error;
            }
            ManualCabinet cabinet;
            if (!parseCabinet(currentPath, cabinet))
            {
                m_manualError = QStringLiteral("invalid cabinet file %1").arg(currentPath);
                return ManualInit::Error;
            }
            const bool last = cabinet.nextCabinetName.isEmpty();
            QString nextName = cabinet.nextCabinetName;
            cabinets.push_back(std::move(cabinet));
            if (last)
            {
                break;
            }
            if (cabinets.size() >= maxCabinetCount)
            {
                m_manualError = QStringLiteral("too many spanned cabinets");
                return ManualInit::Error;
            }
            currentPath = joinCabinetPath(directory, nextName);
            if (!QFileInfo(currentPath).isFile())
            {
                m_manualError = QStringLiteral("missing spanned cabinet %1").arg(currentPath);
                return ManualInit::Error;
            }
        }

        const bool spanned = cabinets.size() > 1;
        const std::size_t folderCount = cabinets.front().folders.size();
        for (const ManualFolder& folder : cabinets.front().folders)
        {
            const std::uint16_t type = static_cast<std::uint16_t>(folder.type & 0x000F);
            if (type > 1) // only stored (0) and MSZIP (1) are handled manually
            {
                return ManualInit::Unsupported;
            }
        }
        if (spanned && folderCount != 1)
        {
            return ManualInit::Unsupported;
        }

        m_folderStreams.assign(folderCount, QByteArray{});
        m_folderTypes.reserve(folderCount);
        for (const ManualFolder& folder : cabinets.front().folders)
        {
            m_folderTypes.push_back(static_cast<std::uint16_t>(folder.type & 0x000F));
        }
        if (folderCount == 1)
        {
            for (const ManualCabinet& cabinet : cabinets)
            {
                for (const DataSegment& segment : cabinet.dataSegments)
                {
                    if (!appendSegmentBytes(m_folderStreams.front(), segment))
                    {
                        m_manualError = QStringLiteral("cannot read cabinet data in %1").arg(archivePath);
                        return ManualInit::Error;
                    }
                }
            }
        }
        else
        {
            // Single cabinet: CFDATA payloads lay out folder by folder and
            // CFFOLDER.cbData is the folder's compressed size there.
            std::size_t folderIndex = 0;
            std::uint64_t remaining = cabinets.front().folders.front().declaredData;
            for (const DataSegment& segment : cabinets.front().dataSegments)
            {
                qsizetype taken = 0;
                while (taken < segment.size && folderIndex < folderCount)
                {
                    const qsizetype chunk = static_cast<qsizetype>(
                        std::min<std::uint64_t>(remaining, static_cast<std::uint64_t>(segment.size - taken)));
                    const DataSegment piece{segment.cabinetPath, segment.offset + taken, chunk};
                    if (!appendSegmentBytes(m_folderStreams[folderIndex], piece))
                    {
                        m_manualError = QStringLiteral("cannot read cabinet data in %1").arg(archivePath);
                        return ManualInit::Error;
                    }
                    taken += chunk;
                    remaining -= static_cast<std::uint64_t>(chunk);
                    if (remaining == 0 && folderIndex + 1 < folderCount)
                    {
                        ++folderIndex;
                        remaining = cabinets.front().folders[folderIndex].declaredData;
                    }
                }
            }
        }

        QSet<QString> seen;
        for (const ManualCabinet& cabinet : cabinets)
        {
            for (const ManualCabFile& file : cabinet.files)
            {
                const std::optional<QString> normalized = normalizeArchivePath(file.name);
                if (!normalized || normalized->isEmpty())
                {
                    if (warnings != nullptr)
                    {
                        warnings->push_back({file.name, QStringLiteral("Unsafe or empty CAB entry name skipped")});
                    }
                    continue;
                }
                if (seen.contains(*normalized))
                {
                    if (warnings != nullptr)
                    {
                        warnings->push_back({*normalized, QStringLiteral("Duplicate CAB entry name skipped")});
                    }
                    continue;
                }
                seen.insert(*normalized);
                int folderIndex = 0;
                if (file.folderIndexRaw < 0xFFFC)
                {
                    folderIndex = file.folderIndexRaw;
                }
                else if (!cabinet.folders.empty())
                {
                    folderIndex = static_cast<int>(cabinet.folders.size()) - 1;
                }
                if (folderIndex < 0 || static_cast<std::size_t>(folderIndex) >= m_folderStreams.size())
                {
                    m_manualError = QStringLiteral("corrupt cabinet %1: bad folder index").arg(archivePath);
                    return ManualInit::Error;
                }
                BackendEntry item;
                item.entry.path = *normalized;
                item.entry.isDirectory = false;
                item.entry.size = file.size;
                item.entry.modifiedTicks = file.modifiedTicks;
                item.location.entryIndex = static_cast<std::uint32_t>(m_manualFiles.size());
                entries.push_back(item);
                m_manualFiles.push_back(ManualFileInfo{*normalized, file.size, file.folderOffset, folderIndex});
            }
        }

        m_inflatedFolders.assign(m_folderStreams.size(), std::nullopt);
        m_useManual = true;
        return ManualInit::Ok;
    }

    std::expected<QByteArray, QString> readManual(const EntryLocation& location) const
    {
        if (location.entryIndex >= m_manualFiles.size())
        {
            return std::unexpected(QStringLiteral("CAB entry index out of range"));
        }
        const ManualFileInfo& file = m_manualFiles[location.entryIndex];
        std::optional<QByteArray>& cache = m_inflatedFolders[static_cast<std::size_t>(file.folder)];
        if (!cache)
        {
            if (m_folderTypes[static_cast<std::size_t>(file.folder)] == 0)
            {
                cache = m_folderStreams[static_cast<std::size_t>(file.folder)];
            }
            else
            {
                auto inflated = inflateMszipFolder(m_folderStreams[static_cast<std::size_t>(file.folder)]);
                if (!inflated)
                {
                    return std::unexpected(inflated.error());
                }
                cache = *inflated;
            }
        }
        if (file.uoff + file.size > static_cast<std::uint64_t>(cache->size()))
        {
            return std::unexpected(QStringLiteral("CAB entry extends past its folder"));
        }
        return cache->sliced(static_cast<qsizetype>(file.uoff), static_cast<qsizetype>(file.size));
    }

    std::expected<void, QString> initFdi(const QString& archivePath, std::vector<BackendEntry>& entries,
                                         std::vector<ArchiveWarning>* warnings)
    {
        CabContext context;
        // FDICopy only reports files starting in the cabinet it is given, so
        // walk a spanned set one cabinet per pass (fdintCABINET_INFO names
        // the next cabinet) until the last cabinet reports none.
        QString startCabinetPath = archivePath;
        bool firstCabinet = true;
        while (true) {
            if (context.visitedCabinetPaths.contains(normalizedCabinetKey(startCabinetPath))) {
                return std::unexpected(QStringLiteral("Cannot read CAB archive %1: spanned cabinet loop at %2")
                                           .arg(m_archivePath, startCabinetPath));
            }
            if (!firstCabinet && !QFileInfo(startCabinetPath).isFile()) {
                return std::unexpected(QStringLiteral("Cannot read CAB archive %1: missing spanned cabinet %2")
                                           .arg(m_archivePath, startCabinetPath));
            }
            const std::expected<void, QString> result = runCopy(context, false, {}, startCabinetPath);
            if (!result) {
                return result;
            }
            firstCabinet = false;
            if (context.nextCabinetName.isEmpty()) {
                break;
            }
            const QString nextCabinetPath = joinCabinetPath(context.cabinetDirectory, context.nextCabinetName);
            if (context.visitedCabinetPaths.size() >= static_cast<qsizetype>(maxCabinetCount)) {
                return std::unexpected(
                    QStringLiteral("Cannot read CAB archive %1: too many spanned cabinets, expected %2")
                        .arg(m_archivePath, nextCabinetPath));
            }
            startCabinetPath = nextCabinetPath;
        }
        entries.reserve(context.entryNames.size());
        for (std::size_t index = 0; index < context.entryNames.size(); ++index) {
            BackendEntry item;
            item.entry.path = context.entryNames[index];
            item.entry.isDirectory = false;
            item.location.entryIndex = static_cast<std::uint32_t>(index);
            entries.push_back(std::move(item));
        }
        if (warnings != nullptr) {
            warnings->insert(warnings->end(), context.warnings.begin(), context.warnings.end());
        }
        m_entryNames = std::move(context.entryNames);
        m_entryCabinetPaths = std::move(context.entryCabinetPaths);
        return {};
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        if (m_useManual) {
            return readManual(location);
        }
        if (location.entryIndex >= m_entryNames.size()) {
            return std::unexpected(QStringLiteral("CAB entry index out of range"));
        }
        CabContext context;
        // Start in the cabinet the entry starts in; FDI then follows spanned
        // continuations through fdintNEXT_CABINET while writing the file.
        QString startCabinetPath = m_archivePath;
        if (location.entryIndex < m_entryCabinetPaths.size() && !m_entryCabinetPaths[location.entryIndex].isEmpty()) {
            startCabinetPath = m_entryCabinetPaths[location.entryIndex];
        }
        const std::expected<void, QString> result =
            runCopy(context, true, m_entryNames[location.entryIndex], startCabinetPath);
        if (!result) {
            return std::unexpected(result.error());
        }
        return context.extractedData;
    }

    // Manual path: the folder is inflated into the cache on first use and
    // the range is sliced from it (base-class behaviour). FDI path: chunks
    // stream from cabWrite through the range filter to the sink, so the
    // entry is never accumulated whole.
    std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                             std::int64_t length, std::size_t chunkSize, const ChunkSink& sink,
                                             const CancelToken& cancel) const override
    {
        if (m_useManual) {
            return ArchiveBackend::readChunked(location, offset, length, chunkSize, sink, cancel);
        }
        if (!sink) {
            return std::unexpected(QStringLiteral("Chunk sink is required"));
        }
        if (location.entryIndex >= m_entryNames.size()) {
            return std::unexpected(QStringLiteral("CAB entry index out of range"));
        }
        CabContext context;
        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        context.chunkSink = &sink;
        context.rangeFilter = &filter;
        context.cancel = &cancel;
        QString startCabinetPath = m_archivePath;
        if (location.entryIndex < m_entryCabinetPaths.size() && !m_entryCabinetPaths[location.entryIndex].isEmpty()) {
            startCabinetPath = m_entryCabinetPaths[location.entryIndex];
        }
        if (auto result = runCopy(context, true, m_entryNames[location.entryIndex], startCabinetPath); !result) {
            return result;
        }
        return {};
    }

private:
    std::expected<void, QString> runCopy(CabContext& context, bool extracting, const QString& target,
                                         const QString& startCabinetPath) const
    {
        context.cabinetPath = startCabinetPath;
        context.currentCabinetPath = startCabinetPath;
        context.cabinetDirectory = QFileInfo(startCabinetPath).absolutePath();
        context.extracting = extracting;
        context.targetPath = target;
        context.nextCabinetName.clear();
        context.seenCabinetInfo = false;
        context.nextCabinetError.clear();
        context.visitedCabinetPaths.insert(normalizedCabinetKey(startCabinetPath));

        ERF error{};
        HFDI fdi = FDICreate(cabAlloc, cabFree, cabOpen, cabRead, cabWrite, cabClose, cabSeek, cpuUNKNOWN, &error);
        if (fdi == nullptr) {
            return std::unexpected(
                QStringLiteral("Cannot initialize cabinet support: %1").arg(fdiErrorText(error)));
        }
        ScopedCabContext scoped(context);

        const QFileInfo info(startCabinetPath);
        const QByteArray cabinetName = info.fileName().toUtf8();
        // FDICopy concatenates pszPath with pszCabinet verbatim, so the
        // directory must end with a separator.
        QString cabinetDirText = QDir::toNativeSeparators(info.absolutePath());
        if (!cabinetDirText.endsWith(u'\\'))
        {
            cabinetDirText += u'\\';
        }
        const QByteArray cabinetPath = cabinetDirText.toUtf8();
        const BOOL copied = FDICopy(fdi, const_cast<char*>(cabinetName.constData()),
                                    const_cast<char*>(cabinetPath.constData()), 0, cabNotify, nullptr, &context);
        const QString errorText = fdiErrorText(error);
        FDIDestroy(fdi);
        if (!copied) {
            QString message = context.sinkError;
            if (message.isEmpty()) {
                message = context.nextCabinetError;
            }
            if (message.isEmpty()) {
                message = errorText;
            }
            if (message.isEmpty()) {
                message = QStringLiteral("corrupt cabinet");
            }
            return std::unexpected(QStringLiteral("Cannot read CAB archive %1: %2").arg(m_archivePath, message));
        }
        return {};
    }

    struct ManualFileInfo
    {
        QString name;
        std::uint64_t size = 0;
        std::uint64_t uoff = 0;
        int folder = 0;
    };

    QString m_archivePath;
    std::vector<QString> m_entryNames;
    std::vector<QString> m_entryCabinetPaths;
    // Manual-parser state (used when m_useManual is set).
    bool m_useManual = false;
    QString m_manualError;
    std::vector<ManualFileInfo> m_manualFiles;
    std::vector<QByteArray> m_folderStreams;
    std::vector<std::uint16_t> m_folderTypes;
    mutable std::vector<std::optional<QByteArray>> m_inflatedFolders;
};

}  // namespace

std::expected<OpenedArchive, QString> openCabArchive(const QString& archivePath)
{
    auto backend = std::make_unique<CabBackend>();
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->init(archivePath, opened.entries, &opened.warnings);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
