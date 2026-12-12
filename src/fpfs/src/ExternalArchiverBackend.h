#pragma once

#include <QFileInfo>
#include <QString>
#include <QStringList>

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
//       "add":     "<command template>"    // optional, stored but not invoked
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
//   %S  source path (reserved for a future "add" wiring)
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
// captured fully in memory: ArchiveProvider::readFile caps by the listed
// entry size before calling the backend, while extract() goes through
// readFile(-1), so extraction of a large entry through this backend loads
// the whole entry into memory.
//
// External definitions are read-only in this increment: "test" and "add" are
// parsed and kept, but creation (and test-command verification) is not wired
// up, so createArchive() is unaffected.
inline constexpr char externalArchiversSettingsKey[] = "archives/externalArchiversV1";

struct ExternalArchiverDefinition
{
    QStringList extensions;  // normalized on load: lowercased, no leading '.'
    QString listCommand;
    QString extractCommand;
    QString testCommand;  // optional; not invoked yet
    QString addCommand;   // optional; not invoked yet (read-only for now)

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

}  // namespace fc::detail
