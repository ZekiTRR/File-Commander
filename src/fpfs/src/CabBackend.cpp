#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QSet>

#include <windows.h>

#include <fdi.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>

namespace fc::detail {
namespace {

// Sentinel "file handle" returned from the FDI notification callback when a
// file is being extracted into memory instead of to disk.
constexpr INT_PTR memoryFileHandle = static_cast<INT_PTR>(0x4D454D);

// Upper bound on cabinets visited for one spanned set (loop guard).
constexpr std::size_t maxCabinetCount = 64;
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
};

// FDI file callbacks carry no user data, so the active context is tracked per
// thread for the duration of one FDICopy() call.
thread_local CabContext* activeContext = nullptr;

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
    return bytesRead;
}

FNWRITE(cabWrite)
{
    if (hf == memoryFileHandle) {
        CabContext* context = activeContext;
        if (context == nullptr) {
            return 0;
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

class CabBackend final : public ArchiveBackend
{
public:
    std::expected<void, QString> init(const QString& archivePath, std::vector<BackendEntry>& entries)
    {
        m_archivePath = archivePath;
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
        m_entryNames = std::move(context.entryNames);
        m_entryCabinetPaths = std::move(context.entryCabinetPaths);
        return {};
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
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
        const QByteArray cabinetPath = QDir::toNativeSeparators(info.absolutePath()).toUtf8();
        const BOOL copied = FDICopy(fdi, const_cast<char*>(cabinetName.constData()),
                                    const_cast<char*>(cabinetPath.constData()), 0, cabNotify, nullptr, &context);
        const QString errorText = fdiErrorText(error);
        FDIDestroy(fdi);
        if (!copied) {
            QString message = context.nextCabinetError;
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

    QString m_archivePath;
    std::vector<QString> m_entryNames;
    std::vector<QString> m_entryCabinetPaths;
};

}  // namespace

std::expected<OpenedArchive, QString> openCabArchive(const QString& archivePath)
{
    auto backend = std::make_unique<CabBackend>();
    OpenedArchive opened;
    const std::expected<void, QString> result = backend->init(archivePath, opened.entries);
    if (!result) {
        return std::unexpected(result.error());
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
