#include "fcwin/PluginSdk.h"

#include "fcwin/PeInspector.h"
#include "fccore/Settings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <initializer_list>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace fc::win {
namespace {

// IMAGE_FILE_DLL / IMAGE_FILE_MACHINE_* values (kept numeric so this file
// does not need <windows.h> in the shared helpers).
constexpr quint16 kImageFileDll = 0x2000;
constexpr quint16 kMachineUnknown = 0x0000;
constexpr quint16 kMachineI386 = 0x014c;
constexpr quint16 kMachineAmd64 = 0x8664;
constexpr quint16 kMachineArm64 = 0xaa64;

QString machineNameFor(quint16 machine)
{
    switch (machine)
    {
    case kMachineUnknown:
        return QStringLiteral("unknown (0x0000)");
    case kMachineI386:
        return QStringLiteral("I386");
    case kMachineAmd64:
        return QStringLiteral("AMD64");
    case kMachineArm64:
        return QStringLiteral("ARM64");
    default:
        return QStringLiteral("unknown (0x%1)").arg(machine, 4, 16, QChar(u'0')).toUpper();
    }
}

PluginPeInfo peInfoFrom(const QString& dllPath, const PeFileInfo& info)
{
    PluginPeInfo pe;
    pe.isPe = info.isPe;
    pe.is64Bit = info.is64;
    pe.machine = info.machine;
    pe.machineName = machineNameFor(info.machine);
    pe.isDll = info.isPe && (info.fileHeader.characteristics & kImageFileDll) != 0;

    if (!info.isPe)
    {
        pe.error = QStringLiteral("'%1' is not a PE file").arg(dllPath);
        if (!info.notes.isEmpty())
        {
            pe.error += QStringLiteral(": %1").arg(info.notes.constFirst());
        }
    }
    else if (!pe.isDll)
    {
        pe.error = QStringLiteral("'%1' is a PE executable, not a DLL").arg(dllPath);
    }
    return pe;
}

#if defined(_M_X64)
constexpr quint16 kHostMachine = kMachineAmd64;
constexpr bool kHostIs64Bit = true;
#elif defined(_M_IX86)
constexpr quint16 kHostMachine = kMachineI386;
constexpr bool kHostIs64Bit = false;
#elif defined(_M_ARM64)
constexpr quint16 kHostMachine = kMachineArm64;
constexpr bool kHostIs64Bit = true;
#else
constexpr quint16 kHostMachine = sizeof(void*) == 8 ? kMachineAmd64 : kMachineI386;
constexpr bool kHostIs64Bit = sizeof(void*) == 8;
#endif

// Empty return = the image can be loaded into this process arch-wise.
QString hostMismatchReason(const QString& dllPath, const PluginPeInfo& pe)
{
    if (!pe.error.isEmpty() && !pe.isPe)
    {
        return pe.error;
    }
    if (!pe.isDll)
    {
        return pe.error.isEmpty() ? QStringLiteral("'%1' is not a DLL").arg(dllPath) : pe.error;
    }
    if (pe.is64Bit != kHostIs64Bit)
    {
        return QStringLiteral("'%1' is a %2-bit plugin (machine %3) and cannot be loaded into this %4-bit process")
            .arg(dllPath)
            .arg(pe.is64Bit ? QStringLiteral("64") : QStringLiteral("32"))
            .arg(pe.machineName)
            .arg(kHostIs64Bit ? QStringLiteral("64") : QStringLiteral("32"));
    }
    if (pe.machine != kHostMachine)
    {
        return QStringLiteral("'%1' is a %2 plugin and cannot be loaded into this %3 process")
            .arg(dllPath, pe.machineName, machineNameFor(kHostMachine));
    }
    return {};
}

// Export requirement groups per kind: a group is satisfied when any of
// its alternatives is exported; the first entry is the preferred name
// reported in requiredExports / missingExports.
const std::vector<std::vector<QString>>& requiredExportGroups(PluginKind kind)
{
    using Group = std::vector<QString>;
    static const std::vector<Group> wdxGroups = {
        Group{QStringLiteral("ContentGetValueW"), QStringLiteral("ContentGetValue")}};
    static const std::vector<Group> wlxGroups = {Group{QStringLiteral("ListLoadW"), QStringLiteral("ListLoad")}};
    static const std::vector<Group> wcxGroups = {
        Group{QStringLiteral("OpenArchiveW"), QStringLiteral("OpenArchive")},
        Group{QStringLiteral("ReadHeaderExW"), QStringLiteral("ReadHeaderEx"), QStringLiteral("ReadHeaderW"),
              QStringLiteral("ReadHeader")},
        Group{QStringLiteral("ProcessFileW"), QStringLiteral("ProcessFile")},
        Group{QStringLiteral("CloseArchive")}};
    static const std::vector<Group> wfxGroups = {
        Group{QStringLiteral("FsInitW"), QStringLiteral("FsInit")},
        Group{QStringLiteral("FsFindFirstW"), QStringLiteral("FsFindFirst")},
        Group{QStringLiteral("FsFindNextW"), QStringLiteral("FsFindNext")},
        Group{QStringLiteral("FsFindClose")},
        Group{QStringLiteral("FsGetFileW"), QStringLiteral("FsGetFile")},
        // Read-only WFX plugins may omit FsPutFile; WfxPluginHost::load()
        // does not require it, but probe reports it as missing so the UI
        // can show that the filesystem is read-only.
        Group{QStringLiteral("FsPutFileW"), QStringLiteral("FsPutFile")}};
    switch (kind)
    {
    case PluginKind::Wdx:
        return wdxGroups;
    case PluginKind::Wlx:
        return wlxGroups;
    case PluginKind::Wcx:
        return wcxGroups;
    case PluginKind::Wfx:
        return wfxGroups;
    }
    return wdxGroups;
}

QString knownDllsKey(PluginKind kind)
{
    return pluginKindSettingsGroup(kind) + QStringLiteral("/dlls");
}

QString enabledDllsKey(PluginKind kind)
{
    return pluginKindSettingsGroup(kind) + QStringLiteral("/enabledDlls");
}

// Path comparison key: separator- and case-insensitive, "a/./b" == "a/b".
QString pathKey(const QString& path)
{
    return QDir::cleanPath(path.trimmed());
}

bool listContainsPath(const QStringList& list, const QString& path)
{
    const QString wanted = pathKey(path);
    for (const QString& candidate : list)
    {
        if (pathKey(candidate).compare(wanted, Qt::CaseInsensitive) == 0)
        {
            return true;
        }
    }
    return false;
}

QStringList cleanedList(const QStringList& list)
{
    QStringList result;
    for (const QString& entry : list)
    {
        const QString trimmed = entry.trimmed();
        if (!trimmed.isEmpty() && !listContainsPath(result, trimmed))
        {
            result.append(trimmed);
        }
    }
    return result;
}

QStringList readPathList(const QString& key)
{
    return cleanedList(Settings::instance().value(key).toStringList());
}

void writePathList(const QString& key, const QStringList& list)
{
    Settings::instance().setValue(key, list);
    Settings::instance().sync();
}

QStringList withPathAdded(QStringList list, const QString& path)
{
    if (!path.trimmed().isEmpty() && !listContainsPath(list, path))
    {
        list.append(path.trimmed());
    }
    return list;
}

QStringList withoutPath(QStringList list, const QString& path)
{
    QStringList result;
    for (const QString& entry : list)
    {
        if (pathKey(entry).compare(pathKey(path), Qt::CaseInsensitive) != 0)
        {
            result.append(entry);
        }
    }
    return result;
}

bool hostMatchesName(const QString& dllPath, const QString& name)
{
    const QFileInfo info(dllPath);
    return name.compare(info.fileName(), Qt::CaseInsensitive) == 0
           || name.compare(info.baseName(), Qt::CaseInsensitive) == 0
           || pathKey(name).compare(pathKey(dllPath), Qt::CaseInsensitive) == 0;
}

// Default plugin INI next to the DLL: "<dll folder>/<complete base name>.ini".
QString defaultIniPathFor(const QString& dllPath)
{
    const QFileInfo info(dllPath);
    const QString baseName = info.completeBaseName();
    const QString directory = info.absolutePath();
    return directory.isEmpty() ? baseName + QStringLiteral(".ini")
                               : QDir(directory).filePath(baseName + QStringLiteral(".ini"));
}

QString loadFailureMessage(PluginKind kind, const QString& dllPath, const QString& loadError)
{
    if (!loadError.isEmpty())
    {
        return loadError;
    }
    return pluginKindName(kind) + QStringLiteral(" plugin '") + dllPath + QStringLiteral("' failed to load");
}

QString attemptKey(PluginKind kind, const QString& dllPath)
{
    return QString::number(static_cast<int>(kind)) + QLatin1Char(':') + pathKey(dllPath);
}

// --- pluginst.inf parsing ------------------------------------------------

QString decodeManifestBytes(const QByteArray& raw)
{
    const auto fromUtf16Units = [](const QByteArray& bytes) -> QString {
        QByteArray copy = bytes;
        if (copy.size() % 2 != 0)
        {
            copy.chop(1);
        }
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(copy.constData()),
                                  static_cast<qsizetype>(copy.size() / 2));
    };

    if (raw.size() >= 2)
    {
        const auto b0 = static_cast<unsigned char>(raw.at(0));
        const auto b1 = static_cast<unsigned char>(raw.at(1));
        if (b0 == 0xFF && b1 == 0xFE)
        {
            return fromUtf16Units(raw.mid(2));
        }
        if (b0 == 0xFE && b1 == 0xFF)
        {
            QByteArray swapped = raw.mid(2);
            if (swapped.size() % 2 != 0)
            {
                swapped.chop(1);
            }
            for (qsizetype i = 0; i + 1 < swapped.size(); i += 2)
            {
                const char left = swapped.at(i);
                swapped[i] = swapped.at(i + 1);
                swapped[i + 1] = left;
            }
            return fromUtf16Units(swapped);
        }
        if (raw.size() >= 3 && b0 == 0xEF && b1 == 0xBB && static_cast<unsigned char>(raw.at(2)) == 0xBF)
        {
            return QString::fromUtf8(raw.constData() + 3, static_cast<qsizetype>(raw.size() - 3));
        }
    }

    const QString utf8 = QString::fromUtf8(raw);
    if (!utf8.contains(QChar(0xFFFD)))
    {
        return utf8;
    }
    return QString::fromLocal8Bit(raw);
}

PluginstInf parsePluginstText(const QString& text)
{
    PluginstInf inf;
    bool inPluginSection = false;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (QString line : lines)
    {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char(';')) || line.startsWith(QLatin1Char('#')))
        {
            continue;
        }
        if (line.startsWith(QLatin1Char('[')))
        {
            const qsizetype close = line.indexOf(QLatin1Char(']'));
            const QString section = (close > 0 ? line.mid(1, close - 1) : line.mid(1)).trimmed();
            inPluginSection = section.compare(QStringLiteral("plugininstall"), Qt::CaseInsensitive) == 0;
            continue;
        }
        if (!inPluginSection)
        {
            continue;
        }
        const qsizetype separator = line.indexOf(QLatin1Char('='));
        if (separator <= 0)
        {
            continue;
        }
        const QString key = line.left(separator).trimmed().toLower();
        const QString value = line.mid(separator + 1).trimmed();
        if (key == QStringLiteral("description"))
        {
            inf.description = value;
        }
        else if (key == QStringLiteral("type"))
        {
            inf.type = value.toLower();
        }
        else if (key == QStringLiteral("file"))
        {
            inf.file = value;
        }
        else if (key == QStringLiteral("file64"))
        {
            inf.file64 = value;
        }
        else if (key == QStringLiteral("file32"))
        {
            inf.file32 = value;
        }
        else if (key == QStringLiteral("defaultdir"))
        {
            inf.defaultDir = value;
        }
        else if (key == QStringLiteral("defaultextension"))
        {
            inf.defaultExtension = value;
        }
        else if (key == QStringLiteral("extension") && inf.defaultExtension.isEmpty())
        {
            inf.defaultExtension = value;
        }
        else if (key == QStringLiteral("version"))
        {
            inf.version = value;
        }
    }
    return inf;
}

std::expected<PluginstInf, QString> readManifestFile(const QString& manifestPath)
{
    QFile file(manifestPath);
    if (!file.open(QIODevice::ReadOnly))
    {
        return std::unexpected(QStringLiteral("cannot read '%1': %2")
                                   .arg(QDir::toNativeSeparators(manifestPath), file.errorString()));
    }
    return parsePluginstText(decodeManifestBytes(file.readAll()));
}

QString manifestFilePathIn(const QString& directory)
{
    return QDir(directory).filePath(QStringLiteral("pluginst.inf"));
}

QString manifestFileName(const QString& value)
{
    return QFileInfo(QDir::fromNativeSeparators(value.trimmed())).fileName();
}

// True when `candidateName` is the x64/x86 sibling naming variant of
// `listedName`: X.wlx -> X.wlx64 / X64.wlx, X.dll -> X.dll64 / X64.dll.
bool isSiblingFileNameOf(const QString& listedName, const QString& candidateName)
{
    const QFileInfo listed(listedName);
    const QString base = listed.completeBaseName();
    const QString suffix = listed.suffix();
    QStringList names;
    const auto addName = [&names](const QString& name) {
        if (!name.isEmpty() && !names.contains(name, Qt::CaseInsensitive))
        {
            names.append(name);
        }
    };
    if (!suffix.isEmpty())
    {
        addName(base + QLatin1Char('.') + suffix + QStringLiteral("64"));
        addName(base + QStringLiteral("64.") + suffix);
    }
    addName(base + QStringLiteral("64.dll"));
    addName(base + QStringLiteral(".dll64"));
    return names.contains(candidateName, Qt::CaseInsensitive);
}

bool manifestNamesDll(const PluginstInf& inf, const QString& dllPath)
{
    const QString fileName = QFileInfo(dllPath).fileName();
    bool anyListed = false;
    for (const QString& value : {inf.file, inf.file64, inf.file32})
    {
        const QString trimmed = value.trimmed();
        if (trimmed.isEmpty())
        {
            continue;
        }
        anyListed = true;
        const QString listed = manifestFileName(trimmed);
        if (listed.compare(fileName, Qt::CaseInsensitive) == 0
            || isSiblingFileNameOf(listed, fileName) || isSiblingFileNameOf(fileName, listed))
        {
            return true;
        }
    }
    return !anyListed;
}

// Absolute path candidates for a relative manifest file entry: the entry
// as written, then its bare file name in the manifest folder.
QStringList resolvedManifestCandidates(const QDir& baseDir, const QString& value)
{
    const QString relative = QDir::fromNativeSeparators(value.trimmed());
    if (relative.isEmpty())
    {
        return {};
    }
    const QFileInfo listed(relative);
    QStringList result;
    if (listed.isAbsolute())
    {
        result.append(QFileInfo(relative).absoluteFilePath());
        return result;
    }
    const QString direct = QFileInfo(baseDir.filePath(relative)).absoluteFilePath();
    result.append(direct);
    const QString fallback = QFileInfo(baseDir.filePath(listed.fileName())).absoluteFilePath();
    if (fallback.compare(direct, Qt::CaseInsensitive) != 0)
    {
        result.append(fallback);
    }
    return result;
}

QStringList siblingCandidatePaths(const QString& dllPath)
{
    const QFileInfo info(dllPath);
    const QString directory = info.absolutePath();
    const QString baseName = info.completeBaseName();
    const QString suffix = info.suffix();
    QStringList names;
    const auto addName = [&names](const QString& name) {
        if (!name.isEmpty() && !names.contains(name, Qt::CaseInsensitive))
        {
            names.append(name);
        }
    };
    if (!suffix.isEmpty())
    {
        // TC convention: append "64" to the extension (X.wlx -> X.wlx64).
        addName(baseName + QLatin1Char('.') + suffix + QStringLiteral("64"));
        // Alternative: insert "64" before the extension (X.wlx -> X64.wlx).
        addName(baseName + QStringLiteral("64.") + suffix);
    }
    // Generic .dll variants for any extension / no extension.
    addName(baseName + QStringLiteral("64.dll"));
    addName(baseName + QStringLiteral(".dll64"));

    QStringList paths;
    for (const QString& name : names)
    {
        paths.append(directory.isEmpty() ? name : QDir(directory).filePath(name));
    }
    paths.removeAll(QString());
    return paths;
}

QString siblingMatchingHost(const QString& dllPath)
{
    for (const QString& candidate : siblingCandidatePaths(dllPath))
    {
        if (QFileInfo(candidate).isFile() && checkPluginBitness(candidate, nullptr))
        {
            return QFileInfo(candidate).absoluteFilePath();
        }
    }
    return {};
}

QStringList extensionTokens(const QString& raw)
{
    QStringList result;
    QString current;
    const auto flush = [&result, &current]() {
        QString token = current.trimmed();
        current.clear();
        while (token.startsWith(QLatin1Char('*')) || token.startsWith(QLatin1Char('.')))
        {
            token.remove(0, 1);
        }
        token = token.toLower();
        if (!token.isEmpty() && token != QStringLiteral("*") && !result.contains(token))
        {
            result.append(token);
        }
    };
    for (const QChar ch : raw)
    {
        if (ch == QLatin1Char(',') || ch == QLatin1Char(';') || ch.isSpace())
        {
            flush();
        }
        else
        {
            current.append(ch);
        }
    }
    flush();
    return result;
}

std::optional<PluginKind> pluginKindFromManifestType(const QString& type)
{
    const QString normalized = type.trimmed().toLower();
    if (normalized == QStringLiteral("wlx") || normalized == QStringLiteral("wlx64"))
    {
        return PluginKind::Wlx;
    }
    if (normalized == QStringLiteral("wdx") || normalized == QStringLiteral("wdx64"))
    {
        return PluginKind::Wdx;
    }
    if (normalized == QStringLiteral("wcx") || normalized == QStringLiteral("wcx64"))
    {
        return PluginKind::Wcx;
    }
    if (normalized == QStringLiteral("wfx") || normalized == QStringLiteral("wfx64"))
    {
        return PluginKind::Wfx;
    }
    return std::nullopt;
}

} // namespace

QString pluginKindName(PluginKind kind)
{
    switch (kind)
    {
    case PluginKind::Wdx:
        return QStringLiteral("WDX");
    case PluginKind::Wlx:
        return QStringLiteral("WLX");
    case PluginKind::Wcx:
        return QStringLiteral("WCX");
    case PluginKind::Wfx:
        return QStringLiteral("WFX");
    }
    return QStringLiteral("WDX");
}

QString pluginKindSettingsGroup(PluginKind kind)
{
    return QStringLiteral("plugins/") + pluginKindName(kind).toLower();
}

QStringList configuredPluginPaths(PluginKind kind)
{
    return readPathList(knownDllsKey(kind));
}

QStringList enabledPluginPaths(PluginKind kind)
{
    return readPathList(enabledDllsKey(kind));
}

std::expected<PluginstInf, QString> readPluginstInf(const QString& path)
{
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty())
    {
        return std::unexpected(QStringLiteral("pluginst.inf path is empty"));
    }

    const QFileInfo info(trimmed);
    if (info.exists() && info.isDir())
    {
        const QString manifest = manifestFilePathIn(info.absoluteFilePath());
        if (!QFileInfo::exists(manifest))
        {
            return std::unexpected(QStringLiteral("pluginst.inf not found in '%1'")
                                       .arg(QDir::toNativeSeparators(info.absoluteFilePath())));
        }
        return readManifestFile(manifest);
    }

    const bool looksLikeInf = info.fileName().compare(QStringLiteral("pluginst.inf"), Qt::CaseInsensitive) == 0
                              || info.suffix().compare(QStringLiteral("inf"), Qt::CaseInsensitive) == 0;
    if (looksLikeInf)
    {
        if (!info.exists() || !info.isFile())
        {
            return std::unexpected(QStringLiteral("'%1' does not exist")
                                       .arg(QDir::toNativeSeparators(info.absoluteFilePath())));
        }
        return readManifestFile(info.absoluteFilePath());
    }

    // A plugin DLL (or any other file/path): look for pluginst.inf next to
    // it, then in the parent folder.
    const QString directory = info.absolutePath();
    const QString sibling = manifestFilePathIn(directory);
    if (QFileInfo::exists(sibling))
    {
        return readManifestFile(sibling);
    }
    const QString parentDirectory = QDir::cleanPath(directory + QStringLiteral("/.."));
    if (parentDirectory != directory)
    {
        const QString parentManifest = manifestFilePathIn(parentDirectory);
        if (QFileInfo::exists(parentManifest))
        {
            auto parsed = readManifestFile(parentManifest);
            if (parsed.has_value() && !manifestNamesDll(*parsed, trimmed))
            {
                QStringList listedNames;
                for (const QString& value : {parsed->file, parsed->file64, parsed->file32})
                {
                    if (!value.trimmed().isEmpty())
                    {
                        listedNames.append(value.trimmed());
                    }
                }
                return std::unexpected(QStringLiteral("pluginst.inf in '%1' names '%2', not '%3'")
                                           .arg(QDir::toNativeSeparators(parentDirectory),
                                                listedNames.join(QStringLiteral(", ")),
                                                QFileInfo(trimmed).fileName()));
            }
            return parsed;
        }
    }
    return std::unexpected(
        QStringLiteral("pluginst.inf not found for '%1'").arg(QDir::toNativeSeparators(trimmed)));
}

QString pluginDescription(const QString& dllPath)
{
    if (dllPath.trimmed().isEmpty())
    {
        return {};
    }
    const auto inf = readPluginstInf(dllPath);
    return inf.has_value() ? inf->description : QString();
}

std::optional<QString> chosenPluginFile(const PluginstInf& inf, const QString& baseDirectory, QString* error)
{
    const QString trimmedBase = baseDirectory.trimmed();
    const QDir baseDir(trimmedBase.isEmpty() ? QDir::currentPath() : trimmedBase);
    QStringList failures;

    const auto tryEntry = [&baseDir, &failures](const QString& keyName,
                                                const QString& value) -> std::optional<QString> {
        if (value.trimmed().isEmpty())
        {
            return std::nullopt;
        }
        QString path;
        for (const QString& candidate : resolvedManifestCandidates(baseDir, value))
        {
            if (QFileInfo(candidate).isFile())
            {
                path = candidate;
                break;
            }
        }
        if (path.isEmpty())
        {
            failures.append(QStringLiteral("'%1=' names '%2', but the file was not found in '%3'")
                                .arg(keyName, value.trimmed(), QDir::toNativeSeparators(baseDir.absolutePath())));
            return std::nullopt;
        }
        if (checkPluginBitness(path, nullptr))
        {
            return path;
        }
        QString reason;
        (void)checkPluginBitness(path, &reason);
        const PluginPeInfo pe = inspectPluginPe(path);
        if (pe.isPe && pe.isDll)
        {
            // Wrong architecture: look for an x64/x86 sibling next to the
            // listed DLL (X.wlx64 / X64.wlx / X.dll64 / X64.dll).
            const QString sibling = siblingMatchingHost(path);
            if (!sibling.isEmpty())
            {
                return sibling;
            }
            failures.append(QStringLiteral("%1 (no compatible %2-bit sibling was found next to it)")
                                .arg(reason, kHostIs64Bit ? QStringLiteral("64") : QStringLiteral("32")));
        }
        else
        {
            failures.append(reason.isEmpty() ? pe.error : reason);
        }
        return std::nullopt;
    };

    const std::pair<const char*, const QString*> order[] = {
        {"file64", &inf.file64},
        {"file", &inf.file},
        {"file32", &inf.file32},
    };
    // 64-bit host: file64 first. 32-bit host: file32 first, then file;
    // file64 is only considered when it is actually a 32-bit DLL (PE check).
    const int order64[] = {0, 1, 2};
    const int order32[] = {2, 1, 0};
    const int* orderIndices = kHostIs64Bit ? order64 : order32;
    for (int index = 0; index < 3; ++index)
    {
        const auto& entry = order[orderIndices[index]];
        if (auto chosen = tryEntry(QString::fromLatin1(entry.first), *entry.second))
        {
            return chosen;
        }
    }

    if (error != nullptr)
    {
        *error = failures.join(QStringLiteral("; "));
    }
    return std::nullopt;
}

QString pluginFileForHost(const QString& dllPath, QString* error)
{
    const QString trimmed = dllPath.trimmed();
    if (trimmed.isEmpty())
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("plugin path is empty");
        }
        return {};
    }
    const QFileInfo info(trimmed);
    if (!info.isFile())
    {
        if (error != nullptr)
        {
            *error = QStringLiteral("'%1' does not exist").arg(QDir::toNativeSeparators(trimmed));
        }
        return {};
    }
    QString reason;
    if (checkPluginBitness(trimmed, &reason))
    {
        return info.absoluteFilePath();
    }
    const PluginPeInfo pe = inspectPluginPe(trimmed);
    if (pe.isPe && pe.isDll)
    {
        const QString sibling = siblingMatchingHost(info.absoluteFilePath());
        if (!sibling.isEmpty())
        {
            return sibling;
        }
        if (error != nullptr)
        {
            *error = QStringLiteral("%1 (no compatible %2-bit sibling was found next to it)")
                         .arg(reason, kHostIs64Bit ? QStringLiteral("64") : QStringLiteral("32"));
        }
        return {};
    }
    if (error != nullptr)
    {
        *error = reason.isEmpty() ? pe.error : reason;
    }
    return {};
}

std::optional<PluginKind> detectPluginKindFromExports(const QString& dllPath)
{
    if (dllPath.trimmed().isEmpty() || !QFileInfo::exists(dllPath))
    {
        return std::nullopt;
    }
    const auto info = inspectPeFile(dllPath);
    if (!info.has_value() || !info->isPe)
    {
        return std::nullopt;
    }
    const quint16 characteristics = info->fileHeader.present ? info->fileHeader.characteristics
                                                             : info->characteristics;
    if ((characteristics & kImageFileDll) == 0)
    {
        return std::nullopt;
    }

    QSet<QString> exportSet;
    for (const PeExportFunction& function : info->exports)
    {
        if (!function.name.isEmpty())
        {
            exportSet.insert(function.name);
        }
    }
    const auto hasAny = [&exportSet](std::initializer_list<const char*> names) {
        for (const char* name : names)
        {
            if (exportSet.contains(QString::fromLatin1(name)))
            {
                return true;
            }
        }
        return false;
    };

    // Priority when several signatures match: WLX, WDX, WCX, WFX.
    if (hasAny({"ListLoadW", "ListLoad"}))
    {
        return PluginKind::Wlx;
    }
    if (hasAny({"ContentGetValueW", "ContentGetValue", "ContentGetSupportedFieldW",
                "ContentGetSupportedField"}))
    {
        return PluginKind::Wdx;
    }
    if (hasAny({"OpenArchiveW", "OpenArchive"}) && hasAny({"ProcessFileW", "ProcessFile"}))
    {
        return PluginKind::Wcx;
    }
    if (hasAny({"FsInitW", "FsInit"}) && hasAny({"FsFindFirstW", "FsFindFirst"}))
    {
        return PluginKind::Wfx;
    }
    return std::nullopt;
}

PluginPeInfo inspectPluginPe(const QString& dllPath)
{
    PluginPeInfo pe;
    if (!QFileInfo::exists(dllPath))
    {
        pe.error = QStringLiteral("'%1' does not exist").arg(dllPath);
        pe.machineName = machineNameFor(pe.machine);
        return pe;
    }
    const auto info = inspectPeFile(dllPath);
    if (!info.has_value())
    {
        pe.error = QStringLiteral("cannot read plugin file '%1': %2").arg(dllPath, info.error());
        pe.machineName = machineNameFor(pe.machine);
        return pe;
    }
    return peInfoFrom(dllPath, *info);
}

bool checkPluginBitness(const QString& dllPath, QString* error)
{
    const PluginPeInfo pe = inspectPluginPe(dllPath);
    const QString reason = hostMismatchReason(dllPath, pe);
    if (!reason.isEmpty())
    {
        if (error != nullptr)
        {
            *error = reason;
        }
        return false;
    }
    return true;
}

PluginProbeResult probePlugin(const QString& dllPath, PluginKind kind)
{
    PluginProbeResult result;
    result.kind = kind;
    result.dllPath = dllPath;

    if (!QFileInfo::exists(dllPath))
    {
        result.pe.error = QStringLiteral("'%1' does not exist").arg(dllPath);
        result.pe.machineName = machineNameFor(result.pe.machine);
        result.error = result.pe.error;
        return result;
    }

    const auto info = inspectPeFile(dllPath);
    if (!info.has_value())
    {
        result.pe.error = QStringLiteral("cannot read plugin file '%1': %2").arg(dllPath, info.error());
        result.pe.machineName = machineNameFor(result.pe.machine);
        result.error = result.pe.error;
        return result;
    }

    result.pe = peInfoFrom(dllPath, *info);
    result.error = result.pe.error;
    result.bitnessOk = hostMismatchReason(dllPath, result.pe).isEmpty();

    QSet<QString> exportSet;
    for (const PeExportFunction& function : info->exports)
    {
        if (!function.name.isEmpty())
        {
            result.exports.append(function.name);
            exportSet.insert(function.name);
        }
    }

    for (const auto& group : requiredExportGroups(kind))
    {
        if (group.empty())
        {
            continue;
        }
        result.requiredExports.append(group.front());
        bool satisfied = false;
        for (const QString& alternative : group)
        {
            if (exportSet.contains(alternative))
            {
                satisfied = true;
                break;
            }
        }
        if (!satisfied)
        {
            result.missingExports.append(group.front());
        }
    }
    result.hasRequiredExports = result.missingExports.isEmpty() && result.pe.isPe && result.pe.isDll;
    return result;
}

// --- PluginManager -------------------------------------------------------

PluginManager::~PluginManager()
{
    unloadAll();
}

void PluginManager::unloadAll()
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    const QList<void*> openChildren = m_openViewers.keys();
    for (void* child : openChildren)
    {
        closeViewer(child);
    }
    for (std::unique_ptr<WdxPluginHost>& host : m_wdxHosts)
    {
        host->unload();
    }
    m_wdxHosts.clear();
    for (std::unique_ptr<WlxPluginHost>& host : m_wlxHosts)
    {
        host->unload();
    }
    m_wlxHosts.clear();
    for (std::unique_ptr<WcxPluginHost>& host : m_wcxHosts)
    {
        host->unload();
    }
    m_wcxHosts.clear();
    for (std::unique_ptr<WfxPluginHost>& host : m_wfxHosts)
    {
        host->unload();
    }
    m_wfxHosts.clear();
    m_wcxExtensionCache.clear();
    for (QSet<QString>& attempted : m_loadAttempted)
    {
        attempted.clear();
    }
    m_loadErrors.clear();
}

bool PluginManager::loadEnabled(QString* error)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    unloadAll(); // recursive lock

    QString wdxError;
    QString wlxError;
    const bool wdxOk = ensureLoadedLocked(PluginKind::Wdx, &wdxError);
    const bool wlxOk = ensureLoadedLocked(PluginKind::Wlx, &wlxError);

    QStringList failures;
    if (!wdxError.isEmpty())
    {
        failures.append(wdxError);
    }
    if (!wlxError.isEmpty())
    {
        failures.append(wlxError);
    }
    if (error != nullptr)
    {
        *error = failures.join(QStringLiteral("; "));
    }
    return wdxOk && wlxOk;
}

bool PluginManager::ensurePluginsLoaded(PluginKind kind, QString* error)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    return ensureLoadedLocked(kind, error);
}

bool PluginManager::ensureLoadedLocked(PluginKind kind, QString* error)
{
    QStringList failures;
    const int kindIndex = static_cast<int>(kind);
    const auto isLoadedPath = [this, kind](const QString& path) {
        switch (kind)
        {
        case PluginKind::Wdx:
            return wdxHost(path) != nullptr;
        case PluginKind::Wlx:
            return wlxHost(path) != nullptr;
        case PluginKind::Wcx:
            return wcxHostForDll(path) != nullptr;
        case PluginKind::Wfx:
            return wfxHostForDll(path) != nullptr;
        }
        return false;
    };

    for (const QString& dllPath : enabledPluginPaths(kind))
    {
        if (isLoadedPath(dllPath))
        {
            continue;
        }
        const QString key = pathKey(dllPath);
        if (m_loadAttempted.at(kindIndex).contains(key))
        {
            const QString previous = m_loadErrors.value(attemptKey(kind, dllPath));
            if (!previous.isEmpty())
            {
                failures.append(previous);
            }
            continue;
        }
        m_loadAttempted.at(kindIndex).insert(key);

        bool loaded = false;
        QString loadError;
        switch (kind)
        {
        case PluginKind::Wdx: {
            auto host = std::make_unique<WdxPluginHost>();
            loaded = host->load(dllPath, &loadError);
            if (loaded)
            {
                m_wdxHosts.push_back(std::move(host));
            }
            break;
        }
        case PluginKind::Wlx: {
            auto host = std::make_unique<WlxPluginHost>();
            loaded = host->load(dllPath, &loadError);
            if (loaded)
            {
                m_wlxHosts.push_back(std::move(host));
            }
            break;
        }
        case PluginKind::Wcx: {
            m_wcxExtensionCache.remove(key);
            auto host = std::make_unique<WcxPluginHost>();
            loaded = host->load(dllPath, defaultIniPathFor(dllPath), &loadError);
            if (loaded)
            {
                m_wcxHosts.push_back(std::move(host));
            }
            break;
        }
        case PluginKind::Wfx: {
            auto host = std::make_unique<WfxPluginHost>();
            loaded = host->load(dllPath, defaultIniPathFor(dllPath), &loadError);
            if (loaded)
            {
                m_wfxHosts.push_back(std::move(host));
            }
            break;
        }
        }
        if (loaded)
        {
            m_loadErrors.remove(attemptKey(kind, dllPath));
        }
        else
        {
            const QString message = loadFailureMessage(kind, dllPath, loadError);
            m_loadErrors.insert(attemptKey(kind, dllPath), message);
            failures.append(message);
        }
    }

    if (error != nullptr)
    {
        *error = failures.join(QStringLiteral("; "));
    }
    return failures.isEmpty();
}

void PluginManager::clearAttemptState(PluginKind kind, const QString& dllPath)
{
    m_loadAttempted.at(static_cast<int>(kind)).remove(pathKey(dllPath));
    m_loadErrors.remove(attemptKey(kind, dllPath));
}

bool PluginManager::isLoaded(PluginKind kind, const QString& dllPath) const
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    switch (kind)
    {
    case PluginKind::Wdx:
        return wdxHost(dllPath) != nullptr;
    case PluginKind::Wlx:
        return wlxHost(dllPath) != nullptr;
    case PluginKind::Wcx:
        return wcxHostForDll(dllPath) != nullptr;
    case PluginKind::Wfx:
        return wfxHostForDll(dllPath) != nullptr;
    }
    return false;
}

QList<PluginEntry> PluginManager::configuredPlugins(PluginKind kind, bool probe) const
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    QList<PluginEntry> entries;
    const QStringList enabled = enabledPluginPaths(kind);
    for (const QString& dllPath : configuredPluginPaths(kind))
    {
        PluginEntry entry;
        entry.kind = kind;
        entry.dllPath = dllPath;
        entry.name = QFileInfo(dllPath).baseName();
        entry.enabled = listContainsPath(enabled, dllPath);
        entry.loaded = isLoaded(kind, dllPath);
        if (probe)
        {
            const PluginProbeResult probed = probePlugin(dllPath, kind);
            QStringList problems;
            if (!probed.error.isEmpty())
            {
                problems.append(probed.error);
            }
            if (!probed.bitnessOk && probed.pe.isPe && probed.pe.isDll)
            {
                QString bitnessError;
                (void)checkPluginBitness(dllPath, &bitnessError);
                if (!bitnessError.isEmpty())
                {
                    problems.append(bitnessError);
                }
            }
            if (!probed.missingExports.isEmpty())
            {
                problems.append(QStringLiteral("missing exports: %1").arg(probed.missingExports.join(QStringLiteral(", "))));
            }
            entry.error = problems.join(QStringLiteral("; "));
        }
        entries.append(std::move(entry));
    }
    return entries;
}

void PluginManager::addPluginPath(PluginKind kind, const QString& dllPath, bool enabled)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    const QString trimmed = dllPath.trimmed();
    if (trimmed.isEmpty())
    {
        return;
    }
    writePathList(knownDllsKey(kind), withPathAdded(configuredPluginPaths(kind), trimmed));
    if (enabled)
    {
        writePathList(enabledDllsKey(kind), withPathAdded(enabledPluginPaths(kind), trimmed));
    }
    clearAttemptState(kind, trimmed);
}

void PluginManager::setPluginEnabled(PluginKind kind, const QString& dllPath, bool enabled)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    const QString trimmed = dllPath.trimmed();
    if (trimmed.isEmpty())
    {
        return;
    }
    writePathList(knownDllsKey(kind), withPathAdded(configuredPluginPaths(kind), trimmed));
    QStringList enabledList = enabledPluginPaths(kind);
    enabledList = enabled ? withPathAdded(enabledList, trimmed) : withoutPath(enabledList, trimmed);
    writePathList(enabledDllsKey(kind), enabledList);
    clearAttemptState(kind, trimmed);
}

bool PluginManager::setPluginEnabledAndApply(PluginKind kind, const QString& dllPath, bool enabled, QString* error)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    setPluginEnabled(kind, dllPath, enabled); // recursive lock; also clears attempt state

    const QString trimmed = dllPath.trimmed();
    if (trimmed.isEmpty())
    {
        return true;
    }
    if (!enabled)
    {
        switch (kind)
        {
        case PluginKind::Wdx:
            unloadHost(wdxHost(dllPath));
            break;
        case PluginKind::Wlx:
            unloadHost(wlxHost(dllPath));
            break;
        case PluginKind::Wcx:
            unloadHost(wcxHostForDll(dllPath));
            if (!trimmed.isEmpty())
            {
                m_wcxExtensionCache.remove(pathKey(trimmed));
            }
            break;
        case PluginKind::Wfx:
            unloadHost(wfxHostForDll(dllPath));
            break;
        }
        return true;
    }

    QString ensureError;
    (void)ensureLoadedLocked(kind, &ensureError);
    if (isLoaded(kind, trimmed))
    {
        return true;
    }
    if (error != nullptr)
    {
        const QString specific = m_loadErrors.value(attemptKey(kind, trimmed));
        if (!specific.isEmpty())
        {
            *error = specific;
        }
        else if (!ensureError.isEmpty())
        {
            *error = ensureError;
        }
        else
        {
            *error = loadFailureMessage(kind, trimmed, QString());
        }
    }
    return false;
}

void PluginManager::removePluginPath(PluginKind kind, const QString& dllPath)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    writePathList(knownDllsKey(kind), withoutPath(configuredPluginPaths(kind), dllPath));
    writePathList(enabledDllsKey(kind), withoutPath(enabledPluginPaths(kind), dllPath));
    clearAttemptState(kind, dllPath);
    switch (kind)
    {
    case PluginKind::Wdx:
        unloadHost(wdxHost(dllPath));
        break;
    case PluginKind::Wlx:
        unloadHost(wlxHost(dllPath));
        break;
    case PluginKind::Wcx:
        unloadHost(wcxHostForDll(dllPath));
        m_wcxExtensionCache.remove(pathKey(dllPath));
        break;
    case PluginKind::Wfx:
        unloadHost(wfxHostForDll(dllPath));
        break;
    }
}

WdxPluginHost* PluginManager::wdxHost(const QString& pluginName) const
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    if (pluginName.isEmpty())
    {
        return m_wdxHosts.empty() ? nullptr : m_wdxHosts.at(0).get();
    }
    for (const std::unique_ptr<WdxPluginHost>& host : m_wdxHosts)
    {
        if (hostMatchesName(host->dllPath(), pluginName))
        {
            return host.get();
        }
    }
    return nullptr;
}

WlxPluginHost* PluginManager::wlxHost(const QString& dllPath) const
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    for (const std::unique_ptr<WlxPluginHost>& host : m_wlxHosts)
    {
        if (pathKey(host->dllPath()).compare(pathKey(dllPath), Qt::CaseInsensitive) == 0)
        {
            return host.get();
        }
    }
    return nullptr;
}

WcxPluginHost* PluginManager::wcxHostForDll(const QString& dllPath) const
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    const QString wanted = pathKey(dllPath);
    for (const std::unique_ptr<WcxPluginHost>& host : m_wcxHosts)
    {
        if (pathKey(host->dllPath()).compare(wanted, Qt::CaseInsensitive) == 0)
        {
            return host.get();
        }
    }
    return nullptr;
}

WfxPluginHost* PluginManager::wfxHostForDll(const QString& dllPath) const
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    const QString wanted = pathKey(dllPath);
    for (const std::unique_ptr<WfxPluginHost>& host : m_wfxHosts)
    {
        if (pathKey(host->dllPath()).compare(wanted, Qt::CaseInsensitive) == 0)
        {
            return host.get();
        }
    }
    return nullptr;
}

const std::vector<std::unique_ptr<WcxPluginHost>>& PluginManager::wcxHosts() const noexcept
{
    PluginManager* self = const_cast<PluginManager*>(this);
    (void)self->ensurePluginsLoaded(PluginKind::Wcx);
    return m_wcxHosts;
}

const std::vector<std::unique_ptr<WfxPluginHost>>& PluginManager::wfxHosts() const noexcept
{
    PluginManager* self = const_cast<PluginManager*>(this);
    (void)self->ensurePluginsLoaded(PluginKind::Wfx);
    return m_wfxHosts;
}

QStringList PluginManager::wcxExtensionsForLocked(const QString& dllPath) const
{
    const QString key = pathKey(dllPath);
    const auto cached = m_wcxExtensionCache.constFind(key);
    if (cached != m_wcxExtensionCache.constEnd())
    {
        return cached.value();
    }

    QStringList extensions;
    const QFileInfo info(dllPath);
    const QString directory = info.absolutePath();
    QStringList candidates;
    candidates.append(manifestFilePathIn(directory));
    const QString parentDirectory = QDir::cleanPath(directory + QStringLiteral("/.."));
    if (parentDirectory != directory)
    {
        candidates.append(manifestFilePathIn(parentDirectory));
    }
    for (qsizetype index = 0; index < candidates.size(); ++index)
    {
        const QString& manifest = candidates.at(index);
        if (!QFileInfo::exists(manifest))
        {
            continue;
        }
        const auto parsed = readManifestFile(manifest);
        if (!parsed.has_value())
        {
            continue;
        }
        if (index > 0 && !manifestNamesDll(*parsed, dllPath))
        {
            continue;
        }
        extensions = extensionTokens(parsed->defaultExtension);
        break;
    }
    m_wcxExtensionCache.insert(key, extensions);
    return extensions;
}

WcxPluginHost* PluginManager::wcxHostForFile(const QString& archivePath)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    (void)ensureLoadedLocked(PluginKind::Wcx, nullptr);

    const QString fileName = QFileInfo(archivePath).fileName();
    if (fileName.isEmpty())
    {
        return nullptr;
    }
    for (const std::unique_ptr<WcxPluginHost>& hostPtr : m_wcxHosts)
    {
        WcxPluginHost* host = hostPtr.get();
        if (host == nullptr || !host->isLoaded())
        {
            continue;
        }
        if (host->hasCanYouHandle() || !host->detectString().isEmpty())
        {
            if (host->canHandleFile(archivePath))
            {
                return host;
            }
            continue;
        }
        // No CanYouHandleThisFile and no detect string: match only by the
        // defaultExtension/extension list from pluginst.inf (no plugin
        // calls on the hot search path).
        const QStringList extensions = wcxExtensionsForLocked(host->dllPath());
        for (const QString& extension : extensions)
        {
            if (!extension.isEmpty()
                && fileName.endsWith(QStringLiteral(".") + extension, Qt::CaseInsensitive))
            {
                return host;
            }
        }
    }
    return nullptr;
}

WfxPluginHost* PluginManager::wfxHost(const QString& pluginName)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    (void)ensureLoadedLocked(PluginKind::Wfx, nullptr);
    if (m_wfxHosts.empty())
    {
        return nullptr;
    }
    const QString name = pluginName.trimmed();
    if (name.isEmpty())
    {
        return m_wfxHosts.front().get();
    }
    for (const std::unique_ptr<WfxPluginHost>& host : m_wfxHosts)
    {
        if (hostMatchesName(host->dllPath(), name))
        {
            return host.get();
        }
    }
    return nullptr;
}

std::expected<QVariant, QString> PluginManager::wdxValueForFile(const QString& pluginName, const QString& fieldName,
                                                                const QString& filePath) const
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    const auto valueFromHost = [&fieldName, &filePath](WdxPluginHost* host) -> std::expected<QVariant, QString> {
        const QList<WdxField> fields = host->supportedFields();
        for (qsizetype index = 0; index < fields.size(); ++index)
        {
            if (fields.at(index).name.compare(fieldName, Qt::CaseInsensitive) == 0)
            {
                return host->valueForFile(filePath, static_cast<int>(index));
            }
        }
        QStringList available;
        for (const WdxField& field : fields)
        {
            available.append(field.name);
        }
        return std::unexpected(
            QStringLiteral("WDX plugin '%1' has no field '%2' (available: %3)")
                .arg(host->dllPath(), fieldName,
                     available.isEmpty() ? QStringLiteral("(none)") : available.join(QStringLiteral(", "))));
    };

    if (!pluginName.isEmpty())
    {
        WdxPluginHost* host = wdxHost(pluginName);
        if (host == nullptr)
        {
            return std::unexpected(QStringLiteral("no loaded WDX plugin matches '%1'").arg(pluginName));
        }
        return valueFromHost(host);
    }

    QStringList failures;
    for (const std::unique_ptr<WdxPluginHost>& host : m_wdxHosts)
    {
        auto value = valueFromHost(host.get());
        if (value.has_value())
        {
            return value;
        }
        failures.append(value.error());
    }
    if (failures.isEmpty())
    {
        return std::unexpected(QStringLiteral("no WDX plugin is loaded"));
    }
    return std::unexpected(QStringLiteral("no loaded WDX plugin provides field '%1': %2")
                               .arg(fieldName, failures.join(QStringLiteral("; "))));
}

void* PluginManager::loadViewerWithPlugins(void* parentHwnd, const QString& filePath, bool showBorder,
                                           WlxPluginHost** usedHost, QString* error, bool darkMode)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    QStringList failures;
    const auto tryHost = [&](const std::unique_ptr<WlxPluginHost>& host) -> void* {
        QString hostError;
        void* child = host->loadViewer(parentHwnd, filePath, showBorder, &hostError, darkMode);
        if (child != nullptr)
        {
            m_openViewers.insert(child, host.get());
            if (usedHost != nullptr)
            {
                *usedHost = host.get();
            }
            return child;
        }
        failures.append(hostError.isEmpty()
                            ? QStringLiteral("WLX plugin '%1' declined '%2'").arg(host->dllPath(), filePath)
                            : hostError);
        return nullptr;
    };

    // Pass 1: hosts with a non-empty detect string that matches the file.
    // Hosts whose detect string does not match are skipped without calling
    // ListLoad and their mismatch is recorded in the aggregated error.
    for (const std::unique_ptr<WlxPluginHost>& host : m_wlxHosts)
    {
        if (host == nullptr || host->detectString().isEmpty())
        {
            continue;
        }
        if (!host->matchesFile(filePath))
        {
            failures.append(QStringLiteral("WLX plugin '%1' detect string does not match '%2'")
                                .arg(host->dllPath(), filePath));
            continue;
        }
        if (void* child = tryHost(host))
        {
            return child;
        }
    }

    // Pass 2: hosts without a detect string (match every file). Only
    // offered to existing directories so catch-all plugins (e.g.
    // VisualSpace, which displays folders) never hijack ordinary files.
    if (!filePath.isEmpty() && QFileInfo(filePath).isDir())
    {
        for (const std::unique_ptr<WlxPluginHost>& host : m_wlxHosts)
        {
            if (host == nullptr || !host->detectString().isEmpty())
            {
                continue;
            }
            if (void* child = tryHost(host))
            {
                return child;
            }
        }
    }

    if (error != nullptr)
    {
        *error = failures.isEmpty() ? QStringLiteral("no WLX plugin is loaded")
                                    : failures.join(QStringLiteral("; "));
    }
    return nullptr;
}

const QHash<void*, WlxPluginHost*>& PluginManager::openViewers() const noexcept
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    for (auto it = m_openViewers.begin(); it != m_openViewers.end();)
    {
        if (it.key() == nullptr || !::IsWindow(static_cast<HWND>(it.key())))
        {
            it = m_openViewers.erase(it);
        }
        else
        {
            ++it;
        }
    }
    return m_openViewers;
}

void PluginManager::forgetViewer(void* childHwnd)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    if (childHwnd != nullptr)
    {
        m_openViewers.remove(childHwnd);
    }
}

bool PluginManager::hasViewerPluginForPath(const QString& path, bool includeCatchAll) const
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    PluginManager* self = const_cast<PluginManager*>(this);
    (void)self->ensureLoadedLocked(PluginKind::Wlx, nullptr);
    if (path.isEmpty())
    {
        return false;
    }
    for (const std::unique_ptr<WlxPluginHost>& host : m_wlxHosts)
    {
        if (host == nullptr || !host->isLoaded())
        {
            continue;
        }
        if (host->detectString().isEmpty())
        {
            if (includeCatchAll)
            {
                return true;
            }
            continue;
        }
        if (host->matchesFile(path))
        {
            return true;
        }
    }
    return false;
}

void PluginManager::closeViewer(void* childHwnd)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    auto it = m_openViewers.find(childHwnd);
    if (it == m_openViewers.end())
    {
        return;
    }
    WlxPluginHost* host = it.value();
    m_openViewers.erase(it);
    // Never hand a stale HWND to ListCloseWindow: the plugin may have
    // destroyed its own window (or the whole window is already gone).
    if (host != nullptr && childHwnd != nullptr && ::IsWindow(static_cast<HWND>(childHwnd)))
    {
        host->closeViewer(childHwnd);
    }
}

void PluginManager::closeViewersOf(WlxPluginHost* host)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    if (host == nullptr)
    {
        return;
    }
    QList<void*> owned;
    for (auto it = m_openViewers.constBegin(); it != m_openViewers.constEnd(); ++it)
    {
        if (it.value() == host)
        {
            owned.append(it.key());
        }
    }
    for (void* child : owned)
    {
        if (child != nullptr && ::IsWindow(static_cast<HWND>(child)))
        {
            host->closeViewer(child);
        }
        m_openViewers.remove(child);
    }
}

void PluginManager::unloadHost(WdxPluginHost* host)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    if (host == nullptr)
    {
        return;
    }
    for (int index = 0; index < m_wdxHosts.size(); ++index)
    {
        if (m_wdxHosts.at(index).get() == host)
        {
            auto owned = std::move(m_wdxHosts[index]);
            owned->unload();
            m_wdxHosts.erase(m_wdxHosts.begin() + index);
            return;
        }
    }
}

void PluginManager::unloadHost(WcxPluginHost* host)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    if (host == nullptr)
    {
        return;
    }
    for (int index = 0; index < m_wcxHosts.size(); ++index)
    {
        if (m_wcxHosts.at(index).get() == host)
        {
            m_wcxExtensionCache.remove(pathKey(host->dllPath()));
            auto owned = std::move(m_wcxHosts[index]);
            owned->unload();
            m_wcxHosts.erase(m_wcxHosts.begin() + index);
            return;
        }
    }
}

void PluginManager::unloadHost(WfxPluginHost* host)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    if (host == nullptr)
    {
        return;
    }
    for (int index = 0; index < m_wfxHosts.size(); ++index)
    {
        if (m_wfxHosts.at(index).get() == host)
        {
            auto owned = std::move(m_wfxHosts[index]);
            owned->unload();
            m_wfxHosts.erase(m_wfxHosts.begin() + index);
            return;
        }
    }
}

PluginManager& sharedPluginManager()
{
    static PluginManager manager;
    static bool loadAttempted = false;
    if (!loadAttempted)
    {
        loadAttempted = true;
        (void)manager.loadEnabled(); // errors ignored: plugins are optional
    }
    return manager;
}

void PluginManager::unloadHost(WlxPluginHost* host)
{
    std::lock_guard<QRecursiveMutex> lock(m_mutex);
    if (host == nullptr)
    {
        return;
    }
    closeViewersOf(host);
    for (int index = 0; index < m_wlxHosts.size(); ++index)
    {
        if (m_wlxHosts.at(index).get() == host)
        {
            auto owned = std::move(m_wlxHosts[index]);
            owned->unload();
            m_wlxHosts.erase(m_wlxHosts.begin() + index);
            return;
        }
    }
}

} // namespace fc::win
