#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"

#include <QDir>
#include <QFileInfo>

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

struct CabContext
{
    QString cabinetPath;
    bool extracting = false;
    QString targetPath;
    QByteArray extractedData;
    std::vector<QString> entryNames;  // normalized paths in cabinet order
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
    UNREFERENCED_PARAMETER(pszFile);
    UNREFERENCED_PARAMETER(oflag);
    UNREFERENCED_PARAMETER(pmode);
    const CabContext* context = activeContext;
    if (context == nullptr) {
        return -1;
    }
    const QString path = toWin32Path(context->cabinetPath);
    const HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr,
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

QString decodeCabName(const char* text)
{
    if (text == nullptr || *text == '\0') {
        return {};
    }
    return decodeArchiveName(QByteArrayView(text, static_cast<qsizetype>(std::strlen(text))));
}

FNFDINOTIFY(cabNotify)
{
    CabContext* context = static_cast<CabContext*>(pfdin->pv);
    if (context == nullptr) {
        return 0;
    }
    switch (fdint) {
    case fdintCABINET_INFO:
        return 0;
    case fdintPARTIAL_FILE:
        return 0;  // continuation from a previous cabinet; nothing to do for a single cabinet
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
    case fdintNEXT_CABINET:
        return -1;  // spanned cabinets are not supported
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
        const std::expected<void, QString> result = runCopy(context, false, {});
        if (!result) {
            return result;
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
        return {};
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        if (location.entryIndex >= m_entryNames.size()) {
            return std::unexpected(QStringLiteral("CAB entry index out of range"));
        }
        CabContext context;
        const std::expected<void, QString> result = runCopy(context, true, m_entryNames[location.entryIndex]);
        if (!result) {
            return std::unexpected(result.error());
        }
        return context.extractedData;
    }

private:
    std::expected<void, QString> runCopy(CabContext& context, bool extracting, const QString& target) const
    {
        context.cabinetPath = m_archivePath;
        context.extracting = extracting;
        context.targetPath = target;

        ERF error{};
        HFDI fdi = FDICreate(cabAlloc, cabFree, cabOpen, cabRead, cabWrite, cabClose, cabSeek, cpuUNKNOWN, &error);
        if (fdi == nullptr) {
            return std::unexpected(
                QStringLiteral("Cannot initialize cabinet support: %1").arg(fdiErrorText(error)));
        }
        ScopedCabContext scoped(context);

        const QFileInfo info(m_archivePath);
        const QByteArray cabinetName = info.fileName().toUtf8();
        const QByteArray cabinetPath = QDir::toNativeSeparators(info.absolutePath()).toUtf8();
        const BOOL copied = FDICopy(fdi, const_cast<char*>(cabinetName.constData()),
                                    const_cast<char*>(cabinetPath.constData()), 0, cabNotify, nullptr, &context);
        const QString errorText = fdiErrorText(error);
        FDIDestroy(fdi);
        if (!copied) {
            return std::unexpected(QStringLiteral("Cannot read CAB archive %1: %2")
                                       .arg(m_archivePath,
                                            errorText.isEmpty() ? QStringLiteral("corrupt cabinet or unsupported "
                                                                                 "spanned cabinet")
                                                                : errorText));
        }
        return {};
    }

    QString m_archivePath;
    std::vector<QString> m_entryNames;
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
