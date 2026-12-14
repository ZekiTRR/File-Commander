#include "fcwin/UsnJournal.h"

#include "fccore/PathUtils.h"

#include <windows.h>
#include <winioctl.h>

#include <cstddef>
#include <memory>
#include <vector>

namespace fc::win {
namespace {

struct HandleDeleter
{
    void operator()(void* handle) const noexcept
    {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(handle);
        }
    }
};

using UniqueHandle = std::unique_ptr<void, HandleDeleter>;

// Hard cap on records collected by one readUsnSince() call. Beyond this the
// caller falls back to a full scan rather than replaying an unbounded
// backlog of (mostly irrelevant) volume-wide changes.
constexpr std::size_t kMaxRecords = 200000;
constexpr DWORD kReadChunkBytes = 256 * 1024;

UniqueHandle openHandle(const QString& path, DWORD access)
{
    const QString winPath = toWin32Path(path);
    HANDLE raw = CreateFileW(reinterpret_cast<LPCWSTR>(winPath.utf16()),
                             access,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr,
                             OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                             nullptr);
    if (raw == INVALID_HANDLE_VALUE)
    {
        return UniqueHandle{};
    }
    return UniqueHandle(raw);
}

std::uint32_t volumeSerialOf(HANDLE handle) noexcept
{
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileInformationByHandle(handle, &info) != FALSE)
    {
        return info.dwVolumeSerialNumber;
    }
    return 0;
}

// Fills journal identity fields of result from an open volume handle.
// Returns false when there is no usable journal (missing/disabled).
bool queryJournal(HANDLE handle, UsnQueryResult& result)
{
    USN_JOURNAL_DATA_V0 journal{};
    DWORD bytesReturned = 0;
    const BOOL ok = DeviceIoControl(handle,
                                     FSCTL_QUERY_USN_JOURNAL,
                                     nullptr,
                                     0,
                                     &journal,
                                     sizeof(journal),
                                     &bytesReturned,
                                     nullptr);
    if (ok == FALSE || bytesReturned < sizeof(journal))
    {
        return false;
    }
    if (journal.MaximumSize == 0 || journal.NextUsn == 0)
    {
        return false; // journal disabled
    }
    result.nextUsn = static_cast<std::uint64_t>(journal.NextUsn);
    result.journalId = static_cast<std::uint64_t>(journal.UsnJournalID);
    result.volumeSerial = volumeSerialOf(handle);
    return true;
}

} // namespace

QString volumeFileRefKey(quint32 volumeSerial, quint64 index)
{
    return QStringLiteral("%1:%2")
        .arg(QString::number(static_cast<uint>(volumeSerial)))
        .arg(QString::number(static_cast<qulonglong>(index)));
}

QString VolumeFileRef::toKey() const
{
    return volumeFileRefKey(volumeSerial, index);
}

UsnQueryResult queryUsnJournal(const QString& volumeRootPath)
{
    UsnQueryResult result;
    const UniqueHandle handle = openHandle(volumeRootPath, GENERIC_READ);
    if (!handle)
    {
        return result;
    }
    result.ok = queryJournal(handle.get(), result);
    if (!result.ok)
    {
        result.nextUsn = 0;
        result.journalId = 0;
        result.volumeSerial = 0;
    }
    return result;
}

UsnQueryResult readUsnSince(const QString& volumeRootPath, std::uint64_t fromUsn)
{
    UsnQueryResult result;
    const UniqueHandle handle = openHandle(volumeRootPath, GENERIC_READ);
    if (!handle)
    {
        return result;
    }

    // Capture the journal identity/watermark before reading. Records added
    // after this query carry USNs >= result.nextUsn, so returning this
    // nextUsn (rather than re-querying at the end) can never skip a change
    // that was not read here.
    USN_JOURNAL_DATA_V0 journal{};
    DWORD bytesReturned = 0;
    const BOOL queried = DeviceIoControl(handle.get(),
                                          FSCTL_QUERY_USN_JOURNAL,
                                          nullptr,
                                          0,
                                          &journal,
                                          sizeof(journal),
                                          &bytesReturned,
                                          nullptr);
    if (queried == FALSE || bytesReturned < sizeof(journal) || journal.MaximumSize == 0
        || journal.NextUsn == 0)
    {
        return result; // missing/disabled journal
    }
    result.nextUsn = static_cast<std::uint64_t>(journal.NextUsn);
    result.journalId = static_cast<std::uint64_t>(journal.UsnJournalID);
    result.volumeSerial = volumeSerialOf(handle.get());

    if (fromUsn > result.nextUsn || fromUsn < static_cast<std::uint64_t>(journal.LowestValidUsn))
    {
        return result; // requested range is gone: force fallback
    }
    if (fromUsn == result.nextUsn)
    {
        result.ok = true;
        return result;
    }

    std::vector<BYTE> buffer(kReadChunkBytes);
    std::uint64_t cursor = fromUsn;
    while (true)
    {
        READ_USN_JOURNAL_DATA_V1 request{};
        request.StartUsn = static_cast<USN>(cursor);
        request.ReasonMask = 0xFFFFFFFFu;
        request.ReturnOnlyOnClose = FALSE;
        // Bounded wait (100 ns units: 1 s) so a read started exactly at the
        // journal end cannot block the worker indefinitely.
        request.Timeout = 10000000;
        request.BytesToWaitFor = 0;
        request.UsnJournalID = journal.UsnJournalID;
        request.MinMajorVersion = 2;
        request.MaxMajorVersion = 2;

        DWORD chunkBytes = 0;
        const BOOL read = DeviceIoControl(handle.get(),
                                           FSCTL_READ_USN_JOURNAL,
                                           &request,
                                           sizeof(request),
                                           buffer.data(),
                                           kReadChunkBytes,
                                           &chunkBytes,
                                           nullptr);
        if (read == FALSE)
        {
            if (GetLastError() == ERROR_HANDLE_EOF)
            {
                break; // reached the current end of the journal
            }
            result.records.clear();
            return result; // ok stays false: caller falls back
        }
        if (chunkBytes == 0)
        {
            break;
        }
        if (chunkBytes > kReadChunkBytes)
        {
            result.records.clear();
            return result;
        }

        std::uint64_t lastEnd = cursor;
        // FSCTL_READ_USN_JOURNAL prefixes the returned buffer with the next
        // USN (8 bytes); the records start after it.
        DWORD offset = sizeof(USN);
        bool malformed = chunkBytes < sizeof(USN);
        while (offset < chunkBytes)
        {
            if (chunkBytes - offset < sizeof(USN_RECORD_V2))
            {
                malformed = true;
                break;
            }
            const auto* record = reinterpret_cast<const USN_RECORD_V2*>(buffer.data() + offset);
            const DWORD recordLength = record->RecordLength;
            if (recordLength < sizeof(USN_RECORD_V2) || recordLength > chunkBytes - offset
                || record->MajorVersion != 2)
            {
                malformed = true;
                break;
            }
            const WORD nameLength = record->FileNameLength;
            const WORD nameOffset = record->FileNameOffset;
            if (nameLength % sizeof(wchar_t) != 0 || nameOffset < offsetof(USN_RECORD_V2, FileName)
                || static_cast<DWORD>(nameOffset) + nameLength > recordLength)
            {
                malformed = true;
                break;
            }

            UsnRecord parsed;
            parsed.fileRef = static_cast<std::uint64_t>(record->FileReferenceNumber);
            parsed.parentRef = static_cast<std::uint64_t>(record->ParentFileReferenceNumber);
            parsed.reason = record->Reason;
            parsed.attributes = record->FileAttributes;
            const auto* name =
                reinterpret_cast<const char16_t*>(buffer.data() + offset + nameOffset);
            parsed.name = QString::fromUtf16(name, static_cast<qsizetype>(nameLength / sizeof(wchar_t)));
            result.records.push_back(std::move(parsed));
            if (result.records.size() > kMaxRecords)
            {
                result.records.clear();
                return result; // ok stays false: caller falls back
            }

            lastEnd = static_cast<std::uint64_t>(record->Usn) + recordLength;
            offset += recordLength;
        }
        if (malformed)
        {
            result.records.clear();
            return result;
        }
        if (offset == sizeof(USN))
        {
            break; // only the USN header came back: the journal is drained
        }
        if (lastEnd <= cursor)
        {
            result.records.clear();
            return result;
        }
        if (chunkBytes < kReadChunkBytes)
        {
            break; // drained everything currently available
        }
        cursor = lastEnd;
    }

    result.ok = true;
    return result;
}

std::optional<VolumeFileRef> volumeFileReferenceOf(const QString& path)
{
    if (path.isEmpty())
    {
        return std::nullopt;
    }
    const UniqueHandle handle = openHandle(path, 0);
    if (!handle)
    {
        return std::nullopt;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileInformationByHandle(handle.get(), &info) == FALSE)
    {
        return std::nullopt;
    }
    VolumeFileRef ref;
    ref.volumeSerial = info.dwVolumeSerialNumber;
    ref.index = (static_cast<quint64>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    return ref;
}

std::optional<std::uint64_t> fileReferenceOf(const QString& path)
{
    const auto ref = volumeFileReferenceOf(path);
    if (!ref)
    {
        return std::nullopt;
    }
    return ref->index;
}

} // namespace fc::win
