#pragma once

#include "fpfs/ArchiveProvider.h"

#include <QFileInfo>
#include <QString>
#include <QStringList>

#include <expected>
#include <optional>
#include <vector>

namespace fc::detail {

// MultiArc-style external archiver support (generic, command-template based).
//
// Definitions live in Settings under "archives/externalArchiversV1" as a JSON
// string holding an array of objects:
//
//   [
//     {
//       "extensions": ["xyz", "abc"],
//       "list":    "<command template>",
//       "extract": "<command template>",
//       "test":    "<command template>",   // optional, stored but not invoked
//       "add":     "<command template>"    // optional; invoked to create archives
//     }
//   ]
//
// "extensions" entries are matched case-insensitively against the archived
// file's last suffix (a leading '.' on an entry is tolerated and stripped).
// Definitions with no extensions, no "list" command, or no "extract" command
// are ignored when the settings are loaded.
//
// Command templates are plain command lines. Before execution the
// placeholders below are substituted (each wrapped in double quotes, so
// templates must NOT quote the placeholders themselves) and the result is
// split with QProcess::splitCommand:
//
//   %A  archive path
//   %F  inner file path (extract only; the path exactly as listed)
//   %D  destination directory (reserved; the extract-to-directory variant is
//       not implemented, extraction always captures %F to stdout)
//   %S  source path (add only; absolute path of one source, files and
//       directories alike — see creation below)
//   %P  password (add only; the quoted CreateArchiveOptions::password, or ""
//       when unset. Always "" for list/extract)
//
// Listing protocol: the list command (%A substituted) must print UTF-8 lines
//
//   <innerPath>\t<size>\t<mtimeUnixSeconds>\t<attributes?>
//
// with directory entries ending in '/'. Parsing is tolerant: blank lines and
// lines starting with '#' are skipped, as are entries whose path cannot be
// normalized; unparseable size/mtime fields become 0 and the attributes field
// is ignored. An empty listing with exit code 0 is a valid empty archive; a
// non-zero exit code fails the open.
//
// Extraction: the extract command (%A and %F substituted) must write the
// entry's raw bytes to stdout; stderr/exit code signal failure. stdout is
// captured fully in memory (this backend does not override the chunked
// reader, so streamFile()/extract() also go through the whole-entry read):
// ArchiveProvider::readFile caps by the listed entry size before calling
// the backend, while extraction of a large entry through this backend loads
// the whole entry into memory.
//
// Creation: when the archive path's suffix is not built-in and matches a
// definition with a non-empty "add" command, ArchiveProvider::createArchive()
// routes to createExternalArchiverArchive() instead of the Format switch
// (CreateArchiveOptions::format is then ignored). The add template is invoked
// once per source path with %A/%S/%P substituted (%A and %S absolute); a
// directory source is passed as-is — whether and how it is recursed into (and
// whether it becomes a trailing-'/' entry) is the archiver's business, so
// CreateArchiveOptions::recursive has no effect here, nor do compression
// level/volume size (there is no placeholder for them). A matching definition
// without an "add" command makes creation fail as read-only. "test" is still
// parsed and kept but not invoked.
inline constexpr char externalArchiversSettingsKey[] = "archives/externalArchiversV1";

struct ExternalArchiverDefinition
{
    QStringList extensions;  // normalized on load: lowercased, no leading '.'
    QString listCommand;
    QString extractCommand;
    QString testCommand;  // optional; not invoked yet
    QString addCommand;   // optional; empty makes the format read-only

    // True when the file's last suffix (case-insensitive) is listed. Defined
    // extensions are normalized on the fly, so a leading '.' or upper case in
    // a hand-built definition still matches.
    [[nodiscard]] bool matches(const QString& filePath) const
    {
        const QString suffix = QFileInfo(filePath).suffix().toLower();
        if (suffix.isEmpty())
        {
            return false;
        }
        for (const QString& extension : extensions)
        {
            QString normalized = extension.trimmed().toLower();
            if (normalized.startsWith(u'.'))
            {
                normalized.remove(0, 1);
            }
            if (normalized == suffix)
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool isUsableForReading() const
    {
        return !extensions.isEmpty() && !listCommand.trimmed().isEmpty() && !extractCommand.trimmed().isEmpty();
    }
};

// Parses "archives/externalArchiversV1" from Settings (read fresh on every
// call; no caching). Unusable definitions (see above) are dropped.
[[nodiscard]] std::vector<ExternalArchiverDefinition> loadExternalArchiverDefinitions();

// First loaded definition whose extensions match the file's last suffix.
[[nodiscard]] std::optional<ExternalArchiverDefinition> findExternalArchiverDefinition(const QString& filePath);

// Creates an archive through the matching definition's "add" command (looked
// up fresh from Settings, like findExternalArchiverDefinition()): the template
// runs once per source path with %A (archive, absolute), %S (source, absolute)
// and %P (options.password) substituted, waiting up to 120 s per invocation.
// Fails when no definition matches, when the definition has no "add" command
// (read-only), when a source does not exist, when an invocation exits
// non-zero (error carries its first stderr/stdout line), or when the archiver
// exits 0 without creating the archive file. options.recursive,
// compressionLevel and volumeSizeBytes are ignored (recursion is the
// archiver's business; there is no placeholder for them).
[[nodiscard]] std::expected<void, QString> createExternalArchiverArchive(const QString& archivePath,
                                                                         const QStringList& sourcePaths,
                                                                         const CreateArchiveOptions& options);

}  // namespace fc::detail
