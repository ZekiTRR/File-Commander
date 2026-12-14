#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <QVariant>

namespace fc {

// One Total Commander setting that has a FileCommander equivalent.
// currentValue is read from fc::Settings at scan time (invalid when the
// setting has never been stored), newValue is the converted TC value.
// note is a short human-readable comment describing the conversion applied.
struct TcSettingChange
{
    QString tcSource;       // e.g. "Wincmd.ini [Configuration] ShowHiddenSystem"
    QString fcKey;          // e.g. "behavior/showHidden"
    QVariant currentValue;  // value currently in fc::Settings
    QVariant newValue;
    QString note;
};

struct TcImportScanResult
{
    QList<TcSettingChange> changes;
    // Human-readable TC keys without an FC equivalent, grouped per section
    // ("[Configuration] AlwaysToRoot, AutoUpdateCheck"). TC keys that are
    // known to be inapplicable (plugins, histories, resolution-specific
    // layout, paths into the TC installation, ...) are not listed.
    QStringList unmapped;
    QStringList warnings;
};

// Imports Total Commander settings from Wincmd.ini.
//
// Only semantically equivalent settings are mapped; see the mapping table
// in the .cpp for the conversion notes. TC values are often numeric flags
// (0/1/2/3), not booleans, so each mapping has an explicit converter.
//
// Paths that point into the Total Commander installation
// (%COMMANDER_PATH%, %commander_exe%, or the directory holding
// Wincmd.ini) are never imported into FC path settings: they would
// reference TC's own editor/viewer/icon libraries. Such keys are skipped
// with a warning instead.
//
// TC-internal data (histories, session state, button bar cache,
// resolution-specific layout sections, plugin configuration) is ignored.
// Usercmd.ini and .BAR files are handled by the toolbar importer
// (importTcBarFile), not here.
class TcSettingsImport final
{
public:
    // Reads wincmdIniPath (UTF-16 or UTF-8/ANSI, as written by TC) and
    // returns the mappable changes plus unmapped keys and warnings.
    // Does not modify any settings.
    [[nodiscard]] static TcImportScanResult scan(const QString& wincmdIniPath);

    // Copies the active profile INI (Settings::profileSettingsPath(
    // activeProfile())) to "<same name>.bak-YYYYMMDD-HHMMSS" and returns
    // the backup path (empty on failure).
    [[nodiscard]] static QString backupActiveProfile();

    // Applies only changes whose newValue differs from currentValue
    // (both the value captured by scan() and the live settings value are
    // checked); returns the applied count. Syncs the settings file once
    // when anything was written.
    static int apply(const QList<TcSettingChange>& changes);
};

}  // namespace fc
