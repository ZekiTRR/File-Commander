#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>

namespace fc {

// One user template set for the multi-rename tool. Field-for-field mirror of
// Double Commander's TMultiRenamePreset (fmultirename.pas): separate name and
// extension masks with their own case styles, find/replace options, counter
// settings and rename-log settings. Mask syntax is the DC/TC bracket syntax:
//
//   [N] [N1:3] [N2,4] [N-2]  original name without extension (ranges as in
//                            DC's sReplaceXX: single char, from:length, from:to,
//                            negative indices count from the end)
//   [E] ...                  original extension, same range forms
//   [C] [C12]                counter (start, start+interval*index, zero-padded
//                            to the preset width); [C12] overrides the start
//   [P] [P-1] [P2]           path components of the parent directory
//   [A]                      full path with invalid characters replaced by '_'
//   [G]                      new GUID, braced, uppercase
//   [V] [V:name]             variable: prompted once per name, then reused
//   [=provider.field]       file function (EXIF/shell/version/...) resolved
//                            by the caller-provided callback
//   [yyyy-MM-dd hh:mm:ss]    any other bracket content is a date/time format
//                            applied to the file modification time, using
//                            Delphi-style tokens (yyyy yy MM M dd d hh h
//                            nn/mm minutes, ss s)
//
// The legacy FileCommander %-tokens keep working as aliases inside masks:
// %n name, %e extension, %c counter, %d current date (ISO), %p parent folder
// name, %% a literal percent sign.
struct MultiRenamePreset
{
    QString name; // preset display name (empty for the working copy)
    QString nameMask = QStringLiteral("[N]");
    QString extMask = QStringLiteral("[E]");
    int nameStyle = 0; // 0 none, 1 UPPER, 2 lower, 3 First word, 4 Every Word
    int extStyle = 0;
    QString find;
    QString replace;
    bool replaceExtension = true;
    bool regExp = false;
    bool useSubstitutions = false;
    bool caseSensitive = false;
    bool onlyFirst = false;
    qint64 counterStart = 1;
    qint64 counterInterval = 1;
    int counterWidth = 1; // zero-pad width for [C]; 0 = no padding
    bool logEnabled = false;
    QString logFile;
    bool logAppend = false;

    [[nodiscard]] bool operator==(const MultiRenamePreset& other) const = default;
    [[nodiscard]] QJsonObject toJson() const;
    [[nodiscard]] static MultiRenamePreset fromJson(const QJsonObject& object);
};

// Everything the engine needs to know about one file being renamed.
struct MultiRenameItem
{
    QString path; // full path (native separators)
    QString name; // file name only
    QDateTime modified; // modification time in local time (may be invalid)
    QDateTime creation; // creation time in local time (may be invalid)
    QDateTime lastAccess; // last access time in local time (may be invalid)
    std::uint64_t size = 0;
    std::uint32_t attributes = 0; // FILE_ATTRIBUTE_* bits (for [=DC().GETFILEATTR])
    bool isDirectory = false;
};

// Caller-provided environment for mask expansion.
struct MultiRenameContext
{
    // [V] variables: prompted values are cached here by the engine.
    QHash<QString, QString> variables;
    // Asks the user for a variable value; nullopt aborts the computation.
    std::function<std::optional<QString>(const QString& variableName)> promptVariable;
    // Resolves [=expr] file functions (expr without the leading '=').
    // Returns an empty string for unknown fields.
    std::function<QString(const QString& path, const QString& expr)> fileFunction;
};

// Pure multi-rename computation, ported from Double Commander's
// TfrmMultiRename (FreshText pipeline): expand name/ext masks -> join ->
// find&replace -> apply name/ext case styles -> validate.
class MultiRenameEngine final
{
public:
    struct Result
    {
        QString newName;
        QString error; // non-empty when computation failed (bad regex, cancelled variable, invalid name)
        bool changed = false;
        [[nodiscard]] bool ok() const { return error.isEmpty(); }
    };

    [[nodiscard]] static Result computeName(const MultiRenameItem& item, int index,
                                            const MultiRenamePreset& preset, MultiRenameContext& context);

    // DC case styles: 0 unchanged, 1 UPPERCASE, 2 lowercase,
    // 3 First letter of first word uppercase (rest lowercase),
    // 4 first letter of every word uppercase (rest lowercase).
    [[nodiscard]] static QString applyStyle(const QString& input, int style);

    // Formats a date/time with Delphi-style tokens (see the token table
    // above). Returns the raw format unchanged for invalid date times.
    [[nodiscard]] static QString formatFileDateTime(const QDateTime& dateTime, const QString& format);

    // Windows file-name validation (empty, reserved names, illegal chars).
    // Returns a user-facing problem description, or an empty string if valid.
    [[nodiscard]] static QString validateName(const QString& name);
};

} // namespace fc
