#include "fcwin/PluginSdk.h"

#include "fcwin/PeInspector.h"
#include "fccore/Settings.h"

#include <QDir>
#include <QFileInfo>
#include <QSet>

#include <type_traits>
#include <utility>
#include <vector>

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
    static const std::vector<Group> wcxGroups = {Group{QStringLiteral("PackFiles")},
                                                 Group{QStringLiteral("UnpackFiles")},
                                                 Group{QStringLiteral("CanPackFile")}};
    static const std::vector<Group> wfxGroups = {
        Group{QStringLiteral("FsInit")},
        Group{QStringLiteral("FsFindFirstW"), QStringLiteral("FsFindFirst")},
        Group{QStringLiteral("FsFindNextW"), QStringLiteral("FsFindNext")},
        Group{QStringLiteral("FsFindClose")},
        Group{QStringLiteral("FsGetFileW"), QStringLiteral("FsGetFile")},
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
}

bool PluginManager::loadEnabled(QString* error)
{
    unloadAll();

    QStringList failures;
    const auto loadAll = [&failures](PluginKind kind, auto& hosts) {
        using Host = typename std::decay_t<decltype(hosts)>::value_type::element_type;
        for (const QString& dllPath : enabledPluginPaths(kind))
        {
            auto host = std::make_unique<Host>();
            QString loadError;
            if (host->load(dllPath, &loadError))
            {
                hosts.push_back(std::move(host));
            }
            else
            {
                failures.append(loadError.isEmpty() ? pluginKindName(kind) + QStringLiteral(" plugin '")
                                                                                              + dllPath
                                                                                              + QStringLiteral("' failed to load")
                                                    : loadError);
            }
        }
    };
    loadAll(PluginKind::Wdx, m_wdxHosts);
    loadAll(PluginKind::Wlx, m_wlxHosts);

    if (error != nullptr)
    {
        *error = failures.join(QStringLiteral("; "));
    }
    return failures.isEmpty();
}

bool PluginManager::isLoaded(PluginKind kind, const QString& dllPath) const
{
    switch (kind)
    {
    case PluginKind::Wdx:
        return wdxHost(dllPath) != nullptr;
    case PluginKind::Wlx:
        return wlxHost(dllPath) != nullptr;
    case PluginKind::Wcx:
    case PluginKind::Wfx:
        return false; // probe-only kinds have no runtime host yet
    }
    return false;
}

QList<PluginEntry> PluginManager::configuredPlugins(PluginKind kind, bool probe) const
{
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
}

void PluginManager::setPluginEnabled(PluginKind kind, const QString& dllPath, bool enabled)
{
    const QString trimmed = dllPath.trimmed();
    if (trimmed.isEmpty())
    {
        return;
    }
    writePathList(knownDllsKey(kind), withPathAdded(configuredPluginPaths(kind), trimmed));
    QStringList enabledList = enabledPluginPaths(kind);
    enabledList = enabled ? withPathAdded(enabledList, trimmed) : withoutPath(enabledList, trimmed);
    writePathList(enabledDllsKey(kind), enabledList);
}

bool PluginManager::setPluginEnabledAndApply(PluginKind kind, const QString& dllPath, bool enabled, QString* error)
{
    setPluginEnabled(kind, dllPath, enabled);

    if (!enabled)
    {
        if (kind == PluginKind::Wdx)
        {
            unloadHost(wdxHost(dllPath));
        }
        else if (kind == PluginKind::Wlx)
        {
            unloadHost(wlxHost(dllPath));
        }
        return true;
    }

    switch (kind)
    {
    case PluginKind::Wcx:
    case PluginKind::Wfx:
        return true; // persisted; no runtime host to load yet
    case PluginKind::Wdx: {
        if (wdxHost(dllPath) != nullptr)
        {
            return true;
        }
        auto host = std::make_unique<WdxPluginHost>();
        if (!host->load(dllPath, error))
        {
            return false;
        }
        m_wdxHosts.push_back(std::move(host));
        return true;
    }
    case PluginKind::Wlx: {
        if (wlxHost(dllPath) != nullptr)
        {
            return true;
        }
        auto host = std::make_unique<WlxPluginHost>();
        if (!host->load(dllPath, error))
        {
            return false;
        }
        m_wlxHosts.push_back(std::move(host));
        return true;
    }
    }
    return true;
}

void PluginManager::removePluginPath(PluginKind kind, const QString& dllPath)
{
    writePathList(knownDllsKey(kind), withoutPath(configuredPluginPaths(kind), dllPath));
    writePathList(enabledDllsKey(kind), withoutPath(enabledPluginPaths(kind), dllPath));
    if (kind == PluginKind::Wdx)
    {
        unloadHost(wdxHost(dllPath));
    }
    else if (kind == PluginKind::Wlx)
    {
        unloadHost(wlxHost(dllPath));
    }
}

WdxPluginHost* PluginManager::wdxHost(const QString& pluginName) const
{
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
    for (const std::unique_ptr<WlxPluginHost>& host : m_wlxHosts)
    {
        if (pathKey(host->dllPath()).compare(pathKey(dllPath), Qt::CaseInsensitive) == 0)
        {
            return host.get();
        }
    }
    return nullptr;
}

std::expected<QVariant, QString> PluginManager::wdxValueForFile(const QString& pluginName, const QString& fieldName,
                                                                const QString& filePath) const
{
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
                                           WlxPluginHost** usedHost, QString* error)
{
    QStringList failures;
    for (const std::unique_ptr<WlxPluginHost>& host : m_wlxHosts)
    {
        QString hostError;
        void* child = host->loadViewer(parentHwnd, filePath, showBorder, &hostError);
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
    }
    if (error != nullptr)
    {
        *error = failures.isEmpty() ? QStringLiteral("no WLX plugin is loaded")
                                    : failures.join(QStringLiteral("; "));
    }
    return nullptr;
}

void PluginManager::closeViewer(void* childHwnd)
{
    auto it = m_openViewers.find(childHwnd);
    if (it == m_openViewers.end())
    {
        return;
    }
    WlxPluginHost* host = it.value();
    m_openViewers.erase(it);
    if (host != nullptr)
    {
        host->closeViewer(childHwnd);
    }
}

void PluginManager::closeViewersOf(WlxPluginHost* host)
{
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
        host->closeViewer(child);
        m_openViewers.remove(child);
    }
}

void PluginManager::unloadHost(WdxPluginHost* host)
{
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
