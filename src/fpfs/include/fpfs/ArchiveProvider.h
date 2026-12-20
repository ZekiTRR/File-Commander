#pragma once

#include "fccore/CancelToken.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace fc {

// One entry (file or directory) inside an archive.
struct ArchiveEntry
{
    QString path;  // relative to archive root, '/' separators
    bool isDirectory = false;
    std::uint64_t size = 0; // uncompressed size
    std::int64_t modifiedTicks = 0;  // FILETIME ticks when available, else 0
    std::uint64_t compressedSize = 0; // stored size inside the archive (0 = unknown)
    std::uint32_t crc32 = 0; // CRC-32 of the uncompressed data (0 = unknown)
    bool isEncrypted = false;
    QString compressionMethod; // e.g. "deflate", "store", "lzma2" (empty = unknown)
    // Symbolic-link entries (ZIP Unix mode, TAR typeflag '2', ISO Rock Ridge
    // SL, libarchive AE_IFLNK). For a hard link (TAR typeflag '1') isSymlink
    // stays false and isHardlink is set instead; both store the link target
    // in symlinkTarget. symlinkTarget is filled at listing time when the
    // backend exposes it there (TAR, ISO, libarchive); for ZIP it stays
    // empty because the target is the entry payload, resolved on read.
    // For symlink entries size is the target text length when known.
    bool isSymlink = false;
    bool isHardlink = false;
    QString symlinkTarget;
    std::uint32_t unixMode = 0; // full mode_t when the format carries one (0 = unknown)
};

// A non-fatal problem found while opening or extracting an archive:
// an entry whose name cannot be represented safely, a link that could not
// be created, a timestamp that could not be applied, and so on. Entries
// are never dropped silently: they surface here (provider warnings() and
// ExtractReport::warnings).
struct ArchiveWarning
{
    QString path;   // archive-relative entry path, or the raw unsafe name when it has none
    QString reason; // human-readable explanation
};

// Progress snapshot reported while extracting or verifying.
struct ArchiveProgress
{
    QString currentPath;
    std::uint64_t bytesDone = 0;    // bytes streamed so far (whole operation)
    std::uint64_t bytesTotal = 0;   // sum of selected entry sizes (0 = unknown)
    std::uint64_t entriesDone = 0;
    std::uint64_t entriesTotal = 0;
    bool finished = false;
};

using ArchiveProgressCallback = std::function<void(const ArchiveProgress&)>;
// Sink for streamed entry data; returning an error aborts the stream.
using ArchiveChunkCallback = std::function<std::expected<void, QString>(const QByteArray&)>;

// What extractWithReport() does when the destination of an entry already
// exists. Overwrite keeps the historical behaviour (replace the entry).
enum class ExtractConflictPolicy
{
    Overwrite,
    Skip,
    AutoRename,
    Refuse
};

// Description of one extraction conflict, passed to
// ExtractOptions::resolveConflict when it is set.
struct ExtractConflict
{
    QString entryPath; // archive-relative path of the entry being extracted
    QString destination; // absolute destination path on disk
    bool entryIsDirectory = false;
    bool destinationIsDirectory = false;
    std::int64_t entryModifiedTicks = 0;       // FILETIME ticks (0 = unknown)
    std::int64_t destinationModifiedTicks = 0; // FILETIME ticks (0 = unknown)
};

// One line of the extraction undo journal. Created: the path did not exist
// before and was written. Replaced: the pre-existing entry at path was moved
// to backupPath before the new content was written. Restored: a Replaced
// entry was put back after the write failed, so its backup record is void.
struct ExtractJournalEntry
{
    enum class Kind
    {
        Created,
        Replaced,
        Restored
    };

    Kind kind = Kind::Created;
    QString path;
    QString backupPath;
    bool isDirectory = false;
};

// Options for the streaming extraction path (extractWithReport).
struct ExtractOptions
{
    CancelToken cancel;
    ArchiveProgressCallback progress;
    bool preserveTimestamps = true;  // restore entry mtime (files and directories)
    bool preserveAttributes = true;  // restore the read-only bit from the entry mode
    bool createSymlinks = true;      // false: symlinks are skipped with a warning, never written as regular files
    std::size_t chunkSizeBytes = 64 * 1024;
    // Conflict handling for destinations that already exist. The default
    // preserves the historical behaviour (replace whatever is there).
    ExtractConflictPolicy conflictPolicy = ExtractConflictPolicy::Overwrite;
    // Optional per-conflict override; when set it wins over conflictPolicy.
    std::function<ExtractConflictPolicy(const ExtractConflict&)> resolveConflict;
    // Optional undo journal sink (called on the extracting thread).
    std::function<void(const ExtractJournalEntry&)> journal;
};

// Result of a successful (possibly partial, warning-carrying) extraction.
struct ExtractReport
{
    std::vector<ArchiveWarning> warnings; // open-time warnings plus extraction warnings
    QStringList skippedPaths;             // extracted-selection entries not written (unsafe names, failed links)
    std::uint64_t entriesSkipped = 0;      // entries left untouched by a Skip conflict policy
    std::uint64_t entriesReplaced = 0;     // pre-existing entries moved aside (Overwrite)
    std::uint64_t filesExtracted = 0;
    std::uint64_t directoriesCreated = 0;
    std::uint64_t symlinksCreated = 0;
    std::uint64_t hardlinksCreated = 0;
    std::uint64_t bytesWritten = 0;
};

// Summary of one opened archive, for properties dialogs.
struct ArchiveInfo
{
    QString format; // "ZIP", "7Z", "TAR", ... (uppercase suffix/name)
    qsizetype entryCount = 0;
    std::uint64_t totalUncompressed = 0;
    std::uint64_t totalCompressed = 0; // sum of known compressed sizes
    bool anyEncrypted = false;
    bool hasCompressedSizes = false;
    bool isMultiVolume = false;        // split set (ZIP .z01/.zip.001, 7Z .001, ...)
    QStringList volumePaths;           // volume files in order, when known (empty for single-volume)
};

// Options for archive creation.
struct CreateArchiveOptions
{
    // Wcx routes creation through the packer-plugin bridge (WCX PackFiles).
    // It is also selected implicitly when wcxPlugin is non-empty, or as a
    // fallback for suffixes that match no built-in format or external
    // archiver definition and are claimed by a WCX plugin with PK_CAPS_NEW.
    enum class Format { Zip, Tar, TarGz, SevenZip, Wcx };
    Format format = Format::Zip;
    // -1 = default (ZIP: the configured "archives/zipCompressionLevel", 0..9,
    // default 6; other formats: the writer default), 0 = store, 1..9
    // (zip/tar.gz); clamped per format.
    int compressionLevel = -1;
    QString password; // empty = no encryption (ZIP only for now)
    bool recursive = true;
    // Multi-volume split size in bytes for 7Z (0 = single volume). When > 0
    // with Format::SevenZip, creation is routed through 7z.exe with
    // "-v<bytes>" even without a password, appending ".001", ".002", ... to
    // archivePath (e.g. "vol.7z" -> "vol.7z.001"; archivePath itself is not
    // written). Ignored by other formats (libarchive cannot write split
    // 7z volumes).
    std::uint64_t volumeSizeBytes = 0;
    // WCX plugin selector (DLL path, file name, base name or display name),
    // used when format == Format::Wcx or when set explicitly. Empty means
    // "pick the plugin that handles the target archive extension".
    QString wcxPlugin;
};

// Archive browser for ZIP, TAR, GZIP, ISO9660, CAB, RAR, 7Z, XZ and BZIP2
// archives.
//
// ZIP and TAR (including the TAR chained inside a .gz) are handled by the
// library itself; GZIP is inflated with miniz; ISO9660 is parsed directly; CAB
// uses the Windows FDI API; RAR requires unrar64.dll/unrar.dll next to the
// executable or on PATH (or a configured path); 7Z is read through vendored
// libarchive, except AES-encrypted or multi-volume (".7z.001", ...) content
// which needs 7z.exe (when found on PATH or in the usual install locations);
// XZ/BZIP2 are single-stream decompressors (liblzma/bzip2). ZIP, TAR and
// TAR.GZ can be written (see createArchive); 7Z creation goes through
// libarchive, or 7z.exe when a password is set or volumes are requested
// (CreateArchiveOptions::volumeSizeBytes > 0). Additionally, user-defined
// MultiArc-style external archivers (Settings key
// "archives/externalArchiversV1", command templates with %A/%F/%S/%P
// placeholders) provide browsing for further extensions and, when the
// definition has an "add" command, creation for them (routed by suffix
// before the Format switch, which is then ignored; a definition without
// "add" is read-only); built-in formats keep precedence over external
// definitions.
//
// Thread safety: an ArchiveProvider instance is not thread-safe; use it from
// one thread at a time. Separate instances may be used in parallel from
// different threads.
//
// Paths are always archive-relative with '/' separators. extract() writes a
// file to targetDirectory/<file name> and a directory subtree to
// targetDirectory/<archive-relative path>, and never writes outside
// targetDirectory.
class ArchiveProvider final
{
public:
    ~ArchiveProvider();
    ArchiveProvider(const ArchiveProvider&) = delete;
    ArchiveProvider& operator=(const ArchiveProvider&) = delete;

    // ".zip", ".tar", ".gz", ".tgz", ".xz", ".bz2", ".iso", ".cab", ".rar",
    // ".7z" and multi-volume 7z first-volume names ".7z.001" style
    // (case-insensitive); also true when a user-configured external archiver
    // definition ("archives/externalArchiversV1" in Settings) matches the
    // file's last suffix. Settings are re-read on every call.
    static bool isSupportedArchive(const QString& filePath);
    static std::expected<std::shared_ptr<ArchiveProvider>, QString> open(const QString& archivePath);
    // Same, with a password for encrypted archives (ZIP/RAR/7Z). The password
    // is kept only in memory by the provider instance.
    static std::expected<std::shared_ptr<ArchiveProvider>, QString> open(const QString& archivePath,
                                                                          const QString& password);

    // Creates a new archive at archivePath from sourcePaths (stored relative
    // to each source's parent; directories recursed into when
    // options.recursive). Fails when the file already exists. When the
    // suffix is not built-in and matches an external archiver definition,
    // creation goes through its "add" command instead (options.format and
    // options.recursive then have no effect) and fails as read-only when the
    // definition has no "add" command. When the suffix is not built-in and
    // matches no definition, an explicit error is returned.
    //
    // WCX (packer plugin) creation: an explicit options.format ==
    // Format::Wcx or a non-empty options.wcxPlugin takes precedence over
    // external archivers and built-in formats and calls the plugin bridge's
    // packFiles hook (PackFilesW/PackFiles). For suffixes that are neither
    // built-in nor claimed by an external archiver definition, a WCX plugin
    // supporting PK_CAPS_NEW is used as a fallback. WCX creation rejects a
    // non-empty options.password (encryption is not wired) and fails with a
    // clear error when no plugin can pack the target.
    //
    // ZIP creation at the default compression level (-1) uses
    // "archives/zipCompressionLevel" (0..9, default 6); when
    // "archives/verifyAfterCreate" is enabled, a successfully created
    // archive is reopened and verified before it is published: a verification
    // failure is reported as an error and leaves no file at archivePath.
    // Creation writes into a sibling temporary file and publishes it to
    // archivePath only after success.
    static std::expected<void, QString> createArchive(const QString& archivePath, const QStringList& sourcePaths,
                                                      const CreateArchiveOptions& options = {});

    // Summary (format, totals, encryption) of this archive.
    [[nodiscard]] ArchiveInfo info() const;
    // Reads every file entry fully to validate CRCs/checksums where the
    // format provides them. Returns the first failure encountered.
    [[nodiscard]] std::expected<void, QString> verify(const CancelToken& cancel = {}) const;
    // Same, streaming each entry through the chunked reader (entries are
    // not held in memory whole) and reporting progress.
    [[nodiscard]] std::expected<void, QString> verify(const ArchiveProgressCallback& progress,
                                                      const CancelToken& cancel = {}) const;
    [[nodiscard]] std::expected<void, QString> verifyWithProgress(const ArchiveProgressCallback& progress,
                                                                  const CancelToken& cancel = {}) const
    {
        return verify(progress, cancel);
    }

    // Legacy convenience wrappers, kept for source compatibility: no
    // in-tree caller uses them (grep over src/tests/apps shows only the
    // definitions in ZipWriter.cpp, where addToZip() calls createZip()).
    // Prefer createArchive() above; remove these declarations together with
    // their definitions when the wrappers are dropped for good.
    //
    // Creates a new ZIP archive containing sourcePaths, stored relative to each
    // source's parent directory. Directories are recursed into when recursive
    // is true (reparse points are never followed); directory entries end with
    // '/'. File modification times are preserved.
    static std::expected<void, QString> createZip(const QString& archivePath, const QStringList& sourcePaths,
                                                  bool recursive = true);

    // Appends sourcePaths to an existing ZIP archive; creates the archive when
    // it does not exist yet. Same naming rules as createZip().
    static std::expected<void, QString> addToZip(const QString& archivePath, const QStringList& sourcePaths,
                                                 bool recursive = true);

    // Replaces one file entry inside an existing archive by repacking: the
    // archive is extracted to a temporary directory, the entry is swapped
    // for replacementFilePath's content, and the archive is recreated in
    // its original format (ZIP, TAR, TAR.GZ or 7Z) and moved over the
    // original. Encrypted archives and read-only formats are refused.
    // Other entries keep their content (timestamps come from the
    // extraction, so they are repack-time values, not originals).
    [[nodiscard]] static std::expected<void, QString> repackArchiveEntry(const QString& archivePath,
                                                                          const QString& innerPath,
                                                                          const QString& replacementFilePath,
                                                                          const CancelToken& cancel = {});

    // --- Archive editing (rewrite to a temporary file, then atomic replace) --
    //
    // addFiles/deleteEntries/renameEntry rewrite the whole archive: entries
    // are streamed to a staging directory next to the archive, the change is
    // applied there, a new archive is written to a temporary file in the
    // same directory, verified, and atomically swapped over the original
    // (the original is kept as a backup until the swap succeeds). On any
    // failure the original file is left untouched.
    //
    // Supported targets: unencrypted single-volume ZIP, TAR, TAR.GZ and 7Z
    // (7Z is rewritten through libarchive, or 7z.exe when the original was
    // opened that way and is unencrypted). Entry timestamps survive the
    // rewrite (extraction restores them); symlink/hardlink entries are NOT
    // preserved as links by the rewrite (the writers do not emit links) —
    // a symlink whose target is also in the archive is extracted as a link
    // on disk and then skipped by the writers, so it disappears from the
    // rewritten archive; this is accepted and documented, not silent
    // data corruption of file contents. Encrypted archives, multi-volume
    // sets and read-only formats (RAR, CAB, ISO, single-file GZIP/XZ/BZIP2,
    // external archivers without an "add" command) fail with an explicit
    // error. For external archivers with an "add" command, addFiles()
    // delegates to that command (append semantics are the archiver's
    // business); deleteEntries()/renameEntry() always fail for them.
    //
    // addFiles() stores each disk source at the archive root under its base
    // name (recursing into directories), replacing an existing root entry of
    // the same name; to place a file into a subfolder, add it and then
    // renameEntry() it there. deleteEntries() removes files
    // or whole subtrees; every named entry must exist. renameEntry()
    // renames one file/subtree inside the archive; the new path must be a
    // safe archive-relative path and must not already exist.
    //
    // WCX archives: deleteEntries() calls the plugin's DeleteFiles hook when
    // a WCX plugin handling the path supports PK_CAPS_DELETE (the delete list
    // is built from the normalized archive-relative paths; directories carry
    // a trailing '/'); without PK_CAPS_DELETE it fails with an explicit
    // "not supported" error. addFiles() and renameEntry() are not supported
    // for WCX archives and return an explicit error instead of rewriting.
    [[nodiscard]] static std::expected<void, QString> addFiles(const QString& archivePath,
                                                               const QStringList& sourcePaths,
                                                               const CancelToken& cancel = {},
                                                               const ArchiveProgressCallback& progress = {});
    [[nodiscard]] static std::expected<void, QString> deleteEntries(const QString& archivePath,
                                                                    const QStringList& innerPaths,
                                                                    const CancelToken& cancel = {},
                                                                    const ArchiveProgressCallback& progress = {});
    [[nodiscard]] static std::expected<void, QString> renameEntry(const QString& archivePath,
                                                                  const QString& innerPath,
                                                                  const QString& newInnerPath,
                                                                  const CancelToken& cancel = {},
                                                                  const ArchiveProgressCallback& progress = {});

    [[nodiscard]] QString archivePath() const;
    [[nodiscard]] std::span<const ArchiveEntry> entries() const;
    // Non-fatal problems found while opening this archive (unsafe or
    // unreadable entries that were skipped, multi-volume notices, ...).
    // Never empty silently: skipped entries are always reported here.
    [[nodiscard]] std::span<const ArchiveWarning> warnings() const;
    // Immediate children of innerDirectory ("" = root), sorted with the
    // project natural order; implicit directories are synthesized.
    [[nodiscard]] std::vector<ArchiveEntry> list(const QString& innerDirectory) const;
    // Reads one entry fully into memory; refused when the uncompressed
    // size exceeds maxBytes (default 512 MiB; pass -1 for unlimited).
    [[nodiscard]] std::expected<QByteArray, QString> readFile(const QString& innerPath,
                                                              qsizetype maxBytes = 512 * 1024 * 1024) const;
    // Reads the [offset, offset+length) range of one entry. The result is
    // clamped to the entry size; an offset past the end yields an error.
    // Implemented on top of the chunked reader, so backends that stream
    // (ZIP, TAR, ISO, libarchive) never hold the whole entry in memory.
    [[nodiscard]] std::expected<QByteArray, QString> readRange(const QString& innerPath, std::uint64_t offset,
                                                               std::uint64_t length) const;
    // Streams one entry to callback in chunkSizeBytes pieces (starting at
    // offset; length < 0 streams to the end of the entry). The callback
    // returning an error, or cancellation via cancel, aborts the stream.
    // For a symlink whose target the backend knows at listing time the
    // streamed bytes are the target text; for ZIP symlinks they are the
    // entry payload, which is also the target text.
    [[nodiscard]] std::expected<void, QString> streamFile(const QString& innerPath,
                                                          const ArchiveChunkCallback& callback,
                                                          const CancelToken& cancel = {}, std::uint64_t offset = 0,
                                                          std::int64_t length = -1,
                                                          std::size_t chunkSizeBytes = 64 * 1024) const;
    // Alias of streamFile() with the same parameters.
    [[nodiscard]] std::expected<void, QString> readChunked(const QString& innerPath,
                                                           const ArchiveChunkCallback& callback,
                                                           const CancelToken& cancel = {}, std::uint64_t offset = 0,
                                                           std::int64_t length = -1,
                                                           std::size_t chunkSizeBytes = 64 * 1024) const
    {
        return streamFile(innerPath, callback, cancel, offset, length, chunkSizeBytes);
    }
    // Extracts a file, or a whole subtree for a directory, preserving relative structure.
    std::expected<void, QString> extract(const QString& innerPath, const QString& targetDirectory,
                                         const CancelToken& cancel = {}) const;
    // Streaming extraction with progress, cancellation, timestamp/attribute
    // preservation, symlink creation and a full report. Unsafe entry names
    // are skipped with an ArchiveWarning (and listed in skippedPaths)
    // instead of aborting the whole extraction; symlinks are created as
    // links (or warned about when creation fails/disabled) and are never
    // silently written as regular files holding the target text.
    std::expected<ExtractReport, QString> extractWithReport(const QString& innerPath,
                                                            const QString& targetDirectory,
                                                            const ExtractOptions& options = {}) const;

private:
    class Impl;
    explicit ArchiveProvider(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> m_impl;
};

namespace detail {

// Removes a file, link or directory tree (best effort), clearing read-only
// attributes first. Reparse points (symbolic links, junctions, mount points,
// ...) are never followed: only the link entry itself is removed, so content
// outside the tree is never touched. Used by ArchiveProvider's cleanup paths
// and exposed so tests can assert the reparse guard.
void removeTreeQuiet(const QString& path);

}  // namespace detail

}  // namespace fc
