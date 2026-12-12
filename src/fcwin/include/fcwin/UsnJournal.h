#pragma once

#include <QHash>
#include <QString>
#include <QtGlobal>

#include <cstdint>
#include <optional>
#include <vector>

namespace fc::win {

// One USN journal record (USN_RECORD_V2). fileRef is the 64-bit NTFS file
// reference number of the changed entry; parentRef is the file reference
// number of its parent directory, on the same volume.
struct UsnRecord
{
    std::uint64_t fileRef = 0;
    std::uint64_t parentRef = 0;
    QString name; // base name of the entry (UTF-16 from the journal)
    std::uint32_t reason = 0; // USN_REASON_* mask from the record
    std::uint32_t attributes = 0; // FILE_ATTRIBUTE_* from the record
};

// Result of querying or reading an NTFS USN journal. ok is false when the
// journal is missing/disabled, the volume cannot be opened, the requested
// USN range is no longer available, or a record limit was exceeded; callers
// must treat ok == false as "no usable information" and fall back to a full
// scan. nextUsn is the journal's nextUsnId captured at query time (changes
// after that point get USNs >= nextUsn, so storing it as a watermark is
// safe). journalId identifies one journal incarnation: it changes when the
// journal is deleted/recreated. volumeSerial is the volume's serial number
// (BY_HANDLE_FILE_INFORMATION.dwVolumeSerialNumber of the volume root).
struct UsnQueryResult
{
    bool ok = false;
    std::uint64_t nextUsn = 0;
    std::uint64_t journalId = 0;
    std::uint32_t volumeSerial = 0;
    std::vector<UsnRecord> records;
};

// Volume-qualified file reference: the 64-bit file index on one volume.
// Serial + index together form a stable key ("<serial>:<index>").
struct VolumeFileRef
{
    quint32 volumeSerial = 0;
    quint64 index = 0;

    bool operator==(const VolumeFileRef&) const noexcept = default;

    [[nodiscard]] QString toKey() const;
};

inline size_t qHash(const VolumeFileRef& ref, size_t seed = 0) noexcept
{
    return ::qHash(ref.volumeSerial, seed) ^ ::qHash(ref.index, seed + 1);
}

// Decimal "<volumeSerial>:<index>" key, as stored in index dirs tables.
[[nodiscard]] QString volumeFileRefKey(quint32 volumeSerial, quint64 index);

// Queries the USN journal of the volume at volumeRootPath (e.g. "C:/")
// without reading records: fills ok, nextUsn, journalId and volumeSerial.
// Blocking I/O; call from a worker thread.
[[nodiscard]] UsnQueryResult queryUsnJournal(const QString& volumeRootPath);

// Reads all USN records with USN >= fromUsn from the volume at
// volumeRootPath, in journal order. Reading stops with ok == false once
// more than 200k records would be collected, forcing the caller to fall
// back to a full scan instead of processing an unbounded backlog.
// Blocking I/O; call from a worker thread.
[[nodiscard]] UsnQueryResult readUsnSince(const QString& volumeRootPath, std::uint64_t fromUsn);

// File reference (index + volume serial) of path, via
// GetFileInformationByHandle. std::nullopt on any failure.
[[nodiscard]] std::optional<VolumeFileRef> volumeFileReferenceOf(const QString& path);

// Just the 64-bit file index portion of volumeFileReferenceOf(path).
[[nodiscard]] std::optional<std::uint64_t> fileReferenceOf(const QString& path);

} // namespace fc::win
