#include "fcui/PlaceholderExpander.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QHash>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QProcess>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QTimer>
#include <QUuid>
#include <QVector>

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#endif

namespace fc::placeholders {
namespace {

// ---------------------------------------------------------------------------
// Small string/path helpers (pure string operations: panel paths in tests
// and in the app are not required to exist on disk).
// ---------------------------------------------------------------------------

QString temporaryPath(const QString& suffix = QStringLiteral("tmp"))
{
    return QDir(QDir::tempPath()).filePath(
        QStringLiteral("fc_list_%1_%2.%3").arg(QCoreApplication::applicationPid())
            .arg(QUuid::createUuid().toString(QUuid::WithoutBraces), suffix));
}

bool isPathSeparator(QChar ch)
{
    return ch == u'/' || ch == u'\\';
}

bool isDriveRootAt(const QString& path, int endExclusive)
{
    // path[0..endExclusive) is "C:" (the separator after it is kept).
    return endExclusive == 2 && path.size() >= 2 && path.at(1) == u':';
}

QString trimTrailingSeparators(const QString& path)
{
    QString result = path;
    while (result.size() > 1 && isPathSeparator(result.at(result.size() - 1)))
    {
        if (isDriveRootAt(result, result.size() - 1))
        {
            break; // keep "C:\"
        }
        if (result.size() == 2 && result.at(0) == u'\\' && result.at(1) == u'\\')
        {
            break; // keep UNC prefix "\\"
        }
        result.chop(1);
    }
    return result;
}

int lastSeparatorIndex(const QString& path)
{
    for (int i = path.size() - 1; i >= 0; --i)
    {
        if (isPathSeparator(path.at(i)))
        {
            return i;
        }
    }
    return -1;
}

QString fileNameOf(const QString& path)
{
    const QString trimmed = trimTrailingSeparators(path);
    const int sep = lastSeparatorIndex(trimmed);
    if (sep < 0)
    {
        return trimmed;
    }
    return trimmed.mid(sep + 1);
}

QString directoryOf(const QString& path)
{
    const QString trimmed = trimTrailingSeparators(path);
    const int sep = lastSeparatorIndex(trimmed);
    if (sep < 0)
    {
        return {};
    }
    if (sep == 0)
    {
        return trimmed.left(1);
    }
    QString result = trimmed.left(sep);
    if (isDriveRootAt(trimmed, sep))
    {
        result += trimmed.at(sep); // "C:" + '\' -> "C:\"
    }
    return result;
}

QString lastComponentOf(const QString& path)
{
    return fileNameOf(path);
}

// Splits a file name at its last dot (leading-dot names have no extension),
// mirroring Double Commander's SplitIntoNameAndExtension: the extension is
// the text after the dot (no dot included).
void splitNameAndExtension(const QString& fileName, QString& stem, QString& extension)
{
    if (fileName == QStringLiteral(".") || fileName == QStringLiteral(".."))
    {
        stem = fileName;
        extension.clear();
        return;
    }
    const int dot = fileName.lastIndexOf(u'.');
    if (dot > 0)
    {
        stem = fileName.left(dot);
        extension = fileName.mid(dot + 1);
    }
    else
    {
        stem = fileName;
        extension.clear();
    }
}

QString driveOf(const QString& path)
{
    if (path.size() >= 2 && path.at(0).isLetter() && path.at(1) == u':')
    {
        return path.left(2);
    }
    QStringList parts;
    for (const QString& part : path.split(QChar(u'/'), Qt::SkipEmptyParts))
    {
        for (const QString& sub : part.split(QChar(u'\\'), Qt::SkipEmptyParts))
        {
            parts.append(sub);
        }
    }
    if (parts.size() >= 2 && (path.startsWith(QStringLiteral("\\\\")) || path.startsWith(QStringLiteral("//"))))
    {
        return QStringLiteral("\\\\%1\\%2").arg(parts.at(0), parts.at(1));
    }
    return {};
}

QString joinPath(const QString& directory, const QString& name)
{
    if (directory.isEmpty())
    {
        return name;
    }
    if (isPathSeparator(directory.at(directory.size() - 1)))
    {
        return directory + name;
    }
    const QChar sep = (directory.contains(u'\\') && !directory.contains(u'/')) ? u'\\' : u'/';
    return directory + sep + name;
}

QString relativeTo(const QString& directory, const QString& filePath)
{
    if (directory.isEmpty())
    {
        return filePath;
    }
    const QString dir = trimTrailingSeparators(directory);
    if (filePath.size() > dir.size() && filePath.startsWith(dir, Qt::CaseInsensitive))
    {
        const QChar boundary = filePath.at(dir.size());
        if (isPathSeparator(boundary) || isDriveRootAt(dir, dir.size()))
        {
            const QString rest = filePath.mid(dir.size());
            int first = 0;
            while (first < rest.size() && isPathSeparator(rest.at(first)))
            {
                ++first;
            }
            const QString relative = rest.mid(first);
            return relative.isEmpty() ? QStringLiteral(".") : relative;
        }
    }
    if (QFileInfo(dir).isAbsolute() && QFileInfo(filePath).isAbsolute())
    {
        return QDir(dir).relativeFilePath(filePath);
    }
    return filePath;
}

enum class TrailingMode
{
    Default,
    On,
    Off
};

QString applyTrailingMode(const QString& value, TrailingMode mode)
{
    if (mode == TrailingMode::On)
    {
        if (!value.isEmpty() && !isPathSeparator(value.at(value.size() - 1)))
        {
            const QChar separator = value.contains(u'\\') && !value.contains(u'/') ? u'\\' : u'/';
            return value + separator;
        }
        return value;
    }
    if (mode == TrailingMode::Off)
    {
        return trimTrailingSeparators(value);
    }
    return value;
}

QString quoteValue(const QString& value)
{
    return QStringLiteral("\"%1\"").arg(QString(value).replace(QStringLiteral("\""), QStringLiteral("\\\"")));
}

QString wrapValue(const QString& value, const QString& prefix, const QString& postfix)
{
    return prefix + value + postfix;
}

void removeFiles(const QStringList& paths)
{
    for (const QString& path : paths)
    {
        QFile::remove(path);
    }
}

// All invocations share a lease, so even shared capture files survive the
// last consumer. A failed handle/wait registration leaves deletion to TTL.
struct TemporaryFiles
{
    QStringList paths;
    std::atomic_bool ttlOnly{false};

    ~TemporaryFiles()
    {
        if (!ttlOnly.load())
        {
            removeFiles(paths);
        }
    }
};

using TemporaryLease = std::shared_ptr<TemporaryFiles>;

struct TemporaryRegistry
{
    std::mutex mutex;
    QHash<QString, std::weak_ptr<TemporaryFiles>> active;
};

TemporaryRegistry& temporaryRegistry()
{
    // OS callbacks can outlive application/static QObject teardown.
    static auto* registry = new TemporaryRegistry;
    return *registry;
}

void trackTemporaryFiles(const TemporaryLease& lease)
{
    auto& registry = temporaryRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    for (const QString& path : lease->paths)
    {
        registry.active.insert(QDir::fromNativeSeparators(path), lease);
    }
}

void sweepTemporaryFiles()
{
    const QRegularExpression pattern(
        QStringLiteral("^fc_list_([0-9]+)_[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\\.(tmp|bat)$"));
    const QDateTime cutoff = QDateTime::currentDateTimeUtc().addSecs(-30 * 60);
    auto& registry = temporaryRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    for (auto it = registry.active.begin(); it != registry.active.end();)
    {
        it = it.value().expired() ? registry.active.erase(it) : std::next(it);
    }
    const QFileInfoList entries = QDir(QDir::tempPath()).entryInfoList(
        {QStringLiteral("fc_list_*.tmp"), QStringLiteral("fc_list_*.bat")}, QDir::Files | QDir::NoSymLinks);
    for (const QFileInfo& entry : entries)
    {
        const auto match = pattern.match(entry.fileName());
        if (!match.hasMatch() || entry.lastModified().toUTC() >= cutoff ||
            registry.active.contains(QDir::fromNativeSeparators(entry.absoluteFilePath())))
        {
            continue;
        }
#ifdef Q_OS_WIN
        const DWORD owner = match.captured(1).toUInt();
        if (owner != 0 && owner != GetCurrentProcessId())
        {
            HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, owner);
            if (process != nullptr)
            {
                const bool alive = WaitForSingleObject(process, 0) != WAIT_OBJECT_0;
                CloseHandle(process);
                if (alive)
                {
                    continue;
                }
            }
            else if (GetLastError() == ERROR_ACCESS_DENIED)
            {
                continue; // Another live owner may be elevated.
            }
        }
#endif
        QFile::remove(entry.absoluteFilePath());
    }
}

#ifdef Q_OS_WIN
struct ProcessWait
{
    std::mutex mutex;
    HANDLE process = nullptr;
    HANDLE wait = nullptr;
    bool grace = false;
    TemporaryLease lease;

    ~ProcessWait()
    {
        if (process != nullptr)
        {
            CloseHandle(process);
        }
    }
};

void retainUntilExit(HANDLE process, const TemporaryLease& lease, bool grace = false);

VOID CALLBACK processExited(PVOID context, BOOLEAN)
{
    auto* registration = static_cast<ProcessWait*>(context);
    // Registration holds the gate until RegisterWait has published hWait.
    std::unique_lock<std::mutex> lock(registration->mutex);
    UnregisterWaitEx(registration->wait, nullptr);
    const bool needsGrace = !registration->grace;
    const TemporaryLease lease = registration->lease;
    lock.unlock();
    if (needsGrace)
    {
        // A never-signalled event turns the same OS wait pool into a timer.
        retainUntilExit(CreateEventW(nullptr, TRUE, FALSE, nullptr), lease, true);
    }
    delete registration;
}

void retainUntilExit(HANDLE process, const TemporaryLease& lease, bool grace)
{
    if (process == nullptr)
    {
        lease->ttlOnly.store(true);
        return;
    }
    auto registration = std::make_unique<ProcessWait>();
    registration->process = process;
    registration->grace = grace;
    registration->lease = lease;
    std::unique_lock<std::mutex> lock(registration->mutex);
    if (!RegisterWaitForSingleObject(&registration->wait, process, processExited, registration.get(),
                                     grace ? 30000 : INFINITE, WT_EXECUTEONLYONCE))
    {
        lease->ttlOnly.store(true);
        lock.unlock();
        return;
    }
    auto* published = registration.release();
    lock.unlock();
    Q_UNUSED(published);
}
#endif

// Quotes a value for a cmd.exe command line. cmd has no reliable escape for
// a quote inside a quoted argument, but "" is parsed back to one quote by the
// CRT, and doubling % is required in batch files. Newlines cannot be
// represented at all and are dropped.
QString quoteForCommandLine(const QString& arg, bool inBatchFile)
{
    QString value = arg;
    value.remove(u'\r');
    value.remove(u'\n');
    if (inBatchFile)
    {
        value.replace(QStringLiteral("%"), QStringLiteral("%%"));
    }
    value.replace(QStringLiteral("\""), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(value);
}

// The command itself may be a cmd builtin ("echo", "start"), which must not
// be quoted, so it keeps the old conditional quoting. Arguments are always
// quoted: an unquoted "a&calc&b.txt" would execute calc.
QString quoteCommandForCommandLine(const QString& arg, bool inBatchFile)
{
    QString value = arg;
    if (inBatchFile)
    {
        value.replace(QStringLiteral("%"), QStringLiteral("%%"));
    }
    const bool needsQuoting = value.isEmpty() || value.contains(u' ') || value.contains(u'\t') ||
                              value.contains(u'"') || value.contains(u'\n');
    if (!needsQuoting)
    {
        return value;
    }
    value.remove(u'\r');
    value.remove(u'\n');
    value.replace(QStringLiteral("\""), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(value);
}

QString buildCommandLine(const QString& command, const QStringList& args, bool inBatchFile)
{
    QStringList parts;
    parts.append(quoteCommandForCommandLine(command, inBatchFile));
    for (const QString& arg : args)
    {
        parts.append(quoteForCommandLine(arg, inBatchFile));
    }
    return parts.join(QStringLiteral(" "));
}

// ---------------------------------------------------------------------------
// Windows helpers: DOS 8.3 names and system directories.
// ---------------------------------------------------------------------------

QString shortPathName(const QString& longPath)
{
    if (longPath.isEmpty())
    {
        return {};
    }
#ifdef Q_OS_WIN
    const std::wstring wide = longPath.toStdWString();
    DWORD needed = GetShortPathNameW(wide.c_str(), nullptr, 0);
    while (needed > 0)
    {
        std::wstring buffer(needed, L'\0');
        const DWORD written = GetShortPathNameW(wide.c_str(), buffer.data(), needed);
        if (written == 0)
        {
            break;
        }
        if (written < needed)
        {
            buffer.resize(written);
            return QString::fromStdWString(buffer);
        }
        needed = written; // buffer too small; retry with the reported size
    }
#endif
    return longPath; // fallback to the long name
}

QString windowsDirectoryPath()
{
#ifdef Q_OS_WIN
    std::wstring buffer(32768, L'\0');
    const UINT length = GetWindowsDirectoryW(buffer.data(), static_cast<UINT>(buffer.size()));
    if (length > 0 && length < buffer.size())
    {
        buffer.resize(length);
        return QString::fromStdWString(buffer);
    }
#endif
    const QString env = qEnvironmentVariable("WINDIR");
    return env.isEmpty() ? QStringLiteral("C:\\Windows") : env;
}

QString systemDirectoryPath()
{
#ifdef Q_OS_WIN
    std::wstring buffer(32768, L'\0');
    const UINT length = GetSystemDirectoryW(buffer.data(), static_cast<UINT>(buffer.size()));
    if (length > 0 && length < buffer.size())
    {
        buffer.resize(length);
        return QString::fromStdWString(buffer);
    }
#endif
    const QString root = qEnvironmentVariable("SystemRoot");
    return root.isEmpty() ? windowsDirectoryPath() + QStringLiteral("\\System32")
                          : root + QStringLiteral("\\System32");
}

QString comspecPath()
{
    const QString comspec = qEnvironmentVariable("COMSPEC");
    return comspec.isEmpty() ? QStringLiteral("cmd.exe") : comspec;
}

// qEnvironmentVariable only takes a const char* name in Qt6, so go through
// the byte-array getter for runtime-built names. Empty when unset.
QString environmentValue(const QString& name)
{
    const QByteArray key = name.toLocal8Bit();
    const QByteArray value = qgetenv(key.constData());
    return QString::fromLocal8Bit(value.constData(), value.size());
}

// ---------------------------------------------------------------------------
// Panel sources.
// ---------------------------------------------------------------------------

struct PanelSource
{
    QString directory;
    QStringList selectedPaths;
    QString cursorPath;
};

PanelSource activePanel(const Context& ctx)
{
    return {ctx.activeDirectory, ctx.selectedPaths, ctx.cursorPath};
}

PanelSource otherPanel(const Context& ctx)
{
    return {ctx.otherDirectory, ctx.otherSelectedPaths, ctx.otherCursorPath};
}

PanelSource leftPanel(const Context& ctx)
{
    return {ctx.leftDirectory, ctx.leftSelectedPaths, ctx.leftCursorPath};
}

PanelSource rightPanel(const Context& ctx)
{
    return {ctx.rightDirectory, ctx.rightSelectedPaths, ctx.rightCursorPath};
}

bool panelIsEmpty(const PanelSource& panel)
{
    return panel.directory.isEmpty() && panel.selectedPaths.isEmpty() && panel.cursorPath.isEmpty();
}

QStringList effectivePaths(const PanelSource& panel)
{
    if (!panel.selectedPaths.isEmpty())
    {
        return panel.selectedPaths;
    }
    if (!panel.cursorPath.isEmpty())
    {
        return QStringList{panel.cursorPath};
    }
    return {};
}

QVector<PanelSource> resolveSourcePanels(QChar suffix, const Context& ctx)
{
    switch (suffix.unicode())
    {
    case u'l':
        return {leftPanel(ctx)};
    case u'r':
        return {rightPanel(ctx)};
    case u't':
        return {otherPanel(ctx)};
    case u'b': {
        const PanelSource left = leftPanel(ctx);
        const PanelSource right = rightPanel(ctx);
        if (panelIsEmpty(left) && panelIsEmpty(right))
        {
            return {activePanel(ctx), otherPanel(ctx)};
        }
        return {left, right};
    }
    case u'p':
        return {activePanel(ctx), otherPanel(ctx)};
    case u's':
    default:
        return {activePanel(ctx)};
    }
}

struct SourceFile
{
    QString path;
    QString panelDirectory;
};

QVector<SourceFile> effectiveSourceFiles(const QVector<PanelSource>& panels)
{
    QVector<SourceFile> result;
    for (const PanelSource& panel : panels)
    {
        for (const QString& path : effectivePaths(panel))
        {
            result.append({path, panel.directory});
        }
    }
    return result;
}

QVector<SourceFile> cursorSourceFiles(const QVector<PanelSource>& panels)
{
    QVector<SourceFile> result;
    for (const PanelSource& panel : panels)
    {
        if (!panel.cursorPath.isEmpty())
        {
            result.append({panel.cursorPath, panel.directory});
        }
    }
    return result;
}

QString firstPanelDirectory(const QVector<PanelSource>& panels)
{
    for (const PanelSource& panel : panels)
    {
        if (!panel.directory.isEmpty())
        {
            return panel.directory;
        }
    }
    return {};
}

// ---------------------------------------------------------------------------
// Token parsing shared by expand() and containsPerItemVariables().
// ---------------------------------------------------------------------------

bool isVariableLetter(QChar ch)
{
    switch (ch.unicode())
    {
    case u'f':
    case u'd':
    case u'z':
    case u'o':
    case u'e':
    case u'v':
    case u'a':
    case u'n':
    case u'p':
    case u't':
    case u'D':
    case u'Z':
    case u'A':
    case u'F':
    case u'L':
    case u'R':
    case u'P':
    case u'T':
    case u'N':
        return true;
    default:
        return false;
    }
}

bool isPerItemLetter(QChar ch)
{
    switch (ch.unicode())
    {
    case u'f':
    case u'd':
    case u'z':
    case u'o':
    case u'e':
    case u'v':
    case u'a':
        return true;
    default:
        return false;
    }
}

bool isPanelSuffix(QChar ch)
{
    return ch == u'l' || ch == u'r' || ch == u's' || ch == u't' || ch == u'b' || ch == u'p';
}

// Scans "%NAME%" / "#NAME#" at indicatorPos. NAME must be at least two
// [A-Za-z0-9_] characters followed by the same indicator character.
bool scanEnvironmentVariable(const QString& text, int indicatorPos, QChar indicator, int& closePos,
                             QString& name)
{
    int pos = indicatorPos + 1;
    const int start = pos;
    while (pos < text.size())
    {
        const QChar ch = text.at(pos);
        const bool isNameChar = (ch >= u'A' && ch <= u'Z') || (ch >= u'a' && ch <= u'z') ||
                                (ch >= u'0' && ch <= u'9') || ch == u'_';
        if (!isNameChar)
        {
            break;
        }
        ++pos;
    }
    if (pos - start >= 2 && pos < text.size() && text.at(pos) == indicator)
    {
        closePos = pos;
        name = text.mid(start, pos - start);
        return true;
    }
    return false;
}

struct TokenSpec
{
    QChar letter = u'\0';
    bool hasSuffix = false;
    QChar suffix = u's';
    bool hasIndex = false;
    int index = 0;
    QString prefix;
    QString postfix;
    bool utf8 = false;
    bool utf16 = false;
    bool quoteLines = false;
    int endPos = 0; // first position after the token
};

bool parseBraceGroup(const QString& text, int pos, QString& content, int& nextPos)
{
    if (pos >= text.size() || text.at(pos) != u'{')
    {
        return false;
    }
    const int close = text.indexOf(u'}', pos + 1);
    if (close < 0)
    {
        content = text.mid(pos + 1);
        nextPos = text.size();
        return true;
    }
    content = text.mid(pos + 1, close - pos - 1);
    nextPos = close + 1;
    return true;
}

// Parses encoding/suffix/digits/prefix-postfix following a variable letter
// at letterPos. Encoding [UWQ]+ is consumed greedily right after %F/%L/%R,
// before the panel suffix, as in Double Commander.
[[nodiscard]] TokenSpec parseTokenAfterLetter(const QString& text, int letterPos, QChar letter)
{
    TokenSpec spec;
    spec.letter = letter;
    int pos = letterPos + 1;

    if (letter == u'F' || letter == u'L' || letter == u'R')
    {
        while (pos < text.size() &&
               (text.at(pos) == u'U' || text.at(pos) == u'W' || text.at(pos) == u'Q'))
        {
            if (text.at(pos) == u'U')
            {
                spec.utf8 = true;
            }
            else if (text.at(pos) == u'W')
            {
                spec.utf16 = true;
            }
            else
            {
                spec.quoteLines = true;
            }
            ++pos;
        }
    }

    if (pos < text.size() && isPanelSuffix(text.at(pos)))
    {
        spec.hasSuffix = true;
        spec.suffix = text.at(pos);
        ++pos;
    }

    if (pos < text.size() && text.at(pos).isDigit())
    {
        spec.hasIndex = true;
        long long value = 0;
        while (pos < text.size() && text.at(pos).isDigit())
        {
            value = value * 10 + (text.at(pos).unicode() - u'0');
            if (value > 100000000)
            {
                value = 100000001;
            }
            ++pos;
        }
        spec.index = static_cast<int>(value);
    }

    QString group;
    int nextPos = pos;
    if (parseBraceGroup(text, pos, group, nextPos))
    {
        spec.prefix = group;
        pos = nextPos;
        if (parseBraceGroup(text, pos, group, nextPos))
        {
            spec.postfix = group;
            pos = nextPos;
        }
    }

    spec.endPos = pos;
    return spec;
}

// ---------------------------------------------------------------------------
// Salamander $(...) variables.
// ---------------------------------------------------------------------------

QString compareFileForPanel(const QString& panelDirectory, const QString& cursorFileName)
{
    if (panelDirectory.isEmpty() || cursorFileName.isEmpty())
    {
        return {};
    }
    return joinPath(panelDirectory, cursorFileName);
}

// Returns nullopt for unknown variable names (they pass through literally).
[[nodiscard]] std::optional<QString> salamanderValue(const QString& rawName, const Context& ctx)
{
    const QString name = rawName.trimmed().toLower();
    const QStringList effActive = effectivePaths(activePanel(ctx));
    const QString activeFile = effActive.isEmpty() ? QString{} : effActive.first();
    const QString activeDir = ctx.activeDirectory;

    if (name == QStringLiteral("name"))
    {
        return fileNameOf(activeFile);
    }
    if (name == QStringLiteral("fullname"))
    {
        return activeFile;
    }
    if (name == QStringLiteral("path"))
    {
        const QString dir = directoryOf(activeFile);
        return dir.isEmpty() ? activeDir : dir;
    }
    if (name == QStringLiteral("drive"))
    {
        return driveOf(activeFile.isEmpty() ? activeDir : activeFile);
    }
    if (name == QStringLiteral("dosname"))
    {
        return activeFile.isEmpty() ? QString{} : fileNameOf(shortPathName(activeFile));
    }
    if (name == QStringLiteral("dospath"))
    {
        if (!activeFile.isEmpty())
        {
            const QString dir = directoryOf(shortPathName(activeFile));
            return dir.isEmpty() ? shortPathName(activeDir) : dir;
        }
        return shortPathName(activeDir);
    }
    if (name == QStringLiteral("dosfullname"))
    {
        return activeFile.isEmpty() ? QString{} : shortPathName(activeFile);
    }
    if (name == QStringLiteral("dosfullpath"))
    {
        return shortPathName(activeDir);
    }
    if (name == QStringLiteral("doswindir"))
    {
        return shortPathName(windowsDirectoryPath());
    }
    if (name == QStringLiteral("dossysdir"))
    {
        return shortPathName(systemDirectoryPath());
    }
    if (name == QStringLiteral("windir"))
    {
        return windowsDirectoryPath();
    }
    if (name == QStringLiteral("sysdir"))
    {
        return systemDirectoryPath();
    }
    if (name == QStringLiteral("saldir"))
    {
        return QCoreApplication::instance() != nullptr ? QCoreApplication::applicationDirPath() : QString{};
    }
    if (name == QStringLiteral("namepart") || name == QStringLiteral("extpart"))
    {
        QString stem;
        QString ext;
        splitNameAndExtension(fileNameOf(activeFile), stem, ext);
        return name == QStringLiteral("namepart") ? stem : ext;
    }
    if (name == QStringLiteral("dosnamepart") || name == QStringLiteral("dosextpart"))
    {
        const QString dosName = activeFile.isEmpty() ? QString{} : fileNameOf(shortPathName(activeFile));
        QString stem;
        QString ext;
        splitNameAndExtension(dosName, stem, ext);
        return name == QStringLiteral("dosnamepart") ? stem : ext;
    }
    if (name == QStringLiteral("fullpath") || name == QStringLiteral("fullpathactive"))
    {
        return activeDir;
    }
    if (name == QStringLiteral("fullpathinactive"))
    {
        return ctx.otherDirectory;
    }
    if (name == QStringLiteral("fullpathleft"))
    {
        return ctx.leftDirectory;
    }
    if (name == QStringLiteral("fullpathright"))
    {
        return ctx.rightDirectory;
    }
    if (name == QStringLiteral("listofselectednames"))
    {
        QStringList items;
        for (const QString& path : effActive)
        {
            const QString itemName = fileNameOf(path);
            items.append(itemName.contains(u' ') || itemName.contains(u'\t') ? quoteValue(itemName) : itemName);
        }
        return items.join(QStringLiteral(" "));
    }
    if (name == QStringLiteral("listofselectedfullname") || name == QStringLiteral("listofselectedfullnames"))
    {
        QStringList items;
        for (const QString& path : effActive)
        {
            items.append(path.contains(u' ') || path.contains(u'\t') ? quoteValue(path) : path);
        }
        return items.join(QStringLiteral(" "));
    }

    // Compare variables: file with the (active) cursor file name in the
    // directory of the named panel.
    QString panelDirectory;
    bool isCompare = false;
    bool isDirectoryVariant = false;
    const auto panelForSuffix = [&ctx](const QString& suffix, bool& known) {
        known = true;
        if (suffix == QStringLiteral("left"))
        {
            return ctx.leftDirectory;
        }
        if (suffix == QStringLiteral("right"))
        {
            return ctx.rightDirectory;
        }
        if (suffix == QStringLiteral("active"))
        {
            return ctx.activeDirectory;
        }
        if (suffix == QStringLiteral("inactive"))
        {
            return ctx.otherDirectory;
        }
        known = false;
        return QString{};
    };
    bool suffixKnown = false;
    if (name.startsWith(QStringLiteral("fileordirtocompare")))
    {
        panelDirectory = panelForSuffix(name.mid(QStringLiteral("fileordirtocompare").size()), suffixKnown);
        isCompare = suffixKnown;
    }
    else if (name.startsWith(QStringLiteral("filetocompare")))
    {
        panelDirectory = panelForSuffix(name.mid(QStringLiteral("filetocompare").size()), suffixKnown);
        isCompare = suffixKnown;
    }
    else if (name.startsWith(QStringLiteral("dirtocompare")))
    {
        panelDirectory = panelForSuffix(name.mid(QStringLiteral("dirtocompare").size()), suffixKnown);
        isCompare = suffixKnown;
        isDirectoryVariant = true;
    }
    if (isCompare)
    {
        QString cursorName = fileNameOf(ctx.cursorPath);
        if (cursorName.isEmpty())
        {
            cursorName = fileNameOf(activeFile);
        }
        const QString compareFile = compareFileForPanel(panelDirectory, cursorName);
        if (isDirectoryVariant)
        {
            return compareFile.isEmpty() ? QString{} : panelDirectory;
        }
        return compareFile;
    }

    return std::nullopt;
}

bool isSalamanderPerItemName(const QString& rawName)
{
    const QString name = rawName.trimmed().toLower();
    static const QStringList perItemNames = {
        QStringLiteral("name"),       QStringLiteral("fullname"),   QStringLiteral("path"),
        QStringLiteral("dosname"),    QStringLiteral("dospath"),    QStringLiteral("dosfullname"),
        QStringLiteral("dosfullpath"), QStringLiteral("namepart"),  QStringLiteral("extpart"),
        QStringLiteral("dosnamepart"), QStringLiteral("dosextpart"),
    };
    return perItemNames.contains(name);
}

// ---------------------------------------------------------------------------
// Expansion engine.
// ---------------------------------------------------------------------------

struct ExpandState
{
    QChar indicator = u'%';
    bool quoteOn = true;
    TrailingMode trailing = TrailingMode::Default;
    bool confirm = false;
    bool dryRun = false;
    bool rawListPaths = false;
    QString error;
    QStringList tempFiles;
};

QString createListFile(const QStringList& lines, const TokenSpec& spec, ExpandState& state)
{
    if (state.dryRun)
    {
        return QStringLiteral("<fc-list-%1%2%3%4>")
            .arg(spec.letter).arg(spec.utf16 ? QStringLiteral("-utf16") :
                                 spec.utf8 ? QStringLiteral("-utf8") : QStringLiteral("-local"))
            .arg(spec.hasSuffix ? QString(spec.suffix) : QString{})
            .arg(spec.quoteLines ? QStringLiteral("-quoted") : QString{});
    }
    QByteArray content;
    const auto encodeLine = [&spec](const QString& line) {
        QByteArray encoded;
        if (spec.utf16)
        {
            for (int i = 0; i < line.size(); ++i)
            {
                const char16_t ch = line.at(i).unicode();
                encoded.append(static_cast<char>(ch & 0xFF));
                encoded.append(static_cast<char>((ch >> 8) & 0xFF));
            }
        }
        else if (spec.utf8)
        {
            encoded = line.toUtf8();
        }
        else
        {
            encoded = line.toLocal8Bit();
        }
        return encoded;
    };
    const QByteArray lineEnding = spec.utf16 ? QByteArray("\r\0\n\0", 4) : QByteArray("\r\n");

    if (spec.utf16)
    {
        content.append(static_cast<char>(0xFF));
        content.append(static_cast<char>(0xFE));
    }
    for (int i = 0; i < lines.size(); ++i)
    {
        if (i > 0)
        {
            content += lineEnding;
        }
        content += encodeLine(lines.at(i));
    }

    QFile file(temporaryPath());
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
    {
        state.error = QStringLiteral("Failed to create list temp file: %1").arg(file.errorString());
        return {};
    }
    if (file.write(content) != content.size() || !file.flush())
    {
        state.error = QStringLiteral("Failed to write list temp file: %1").arg(file.errorString());
        file.close();
        file.remove();
        return {};
    }
    file.close();
    const QString nativePath = QDir::toNativeSeparators(file.fileName());
    state.tempFiles.append(nativePath);
    return nativePath;
}

struct ChosenFiles
{
    QVector<SourceFile> files;
    bool outOfRange = false;
};

ChosenFiles chooseFiles(const TokenSpec& spec, const QVector<PanelSource>& panels)
{
    ChosenFiles chosen;
    if (spec.hasIndex)
    {
        if (spec.index == 0)
        {
            chosen.files = cursorSourceFiles(panels);
            chosen.outOfRange = chosen.files.isEmpty();
        }
        else
        {
            const QVector<SourceFile> effective = effectiveSourceFiles(panels);
            if (spec.index >= 1 && spec.index <= effective.size())
            {
                chosen.files.append(effective.at(spec.index - 1));
            }
            else
            {
                chosen.outOfRange = true;
            }
        }
    }
    else
    {
        const QVector<SourceFile> effective = effectiveSourceFiles(panels);
        if (!effective.isEmpty())
        {
            chosen.files.append(effective.first());
        }
    }
    return chosen;
}

QString transformSingleFile(QChar letter, const SourceFile& file, const ExpandState& state)
{
    const QString name = fileNameOf(file.path);
    switch (letter.unicode())
    {
    case u'f':
    case u'a':
        return file.path;
    case u'o': {
        QString stem;
        QString ext;
        splitNameAndExtension(name, stem, ext);
        return stem;
    }
    case u'e': {
        QString stem;
        QString ext;
        splitNameAndExtension(name, stem, ext);
        return ext; // Double Commander: extension text after the last dot
    }
    case u'd': {
        QString dir = directoryOf(file.path);
        if (dir.isEmpty())
        {
            dir = file.panelDirectory;
        }
        return applyTrailingMode(dir, state.trailing);
    }
    case u'z': {
        QString dir = directoryOf(file.path);
        if (dir.isEmpty())
        {
            dir = file.panelDirectory;
        }
        return applyTrailingMode(lastComponentOf(dir), state.trailing);
    }
    case u'v':
        return relativeTo(file.panelDirectory, file.path);
    default:
        return {};
    }
}

QString computeVariable(const TokenSpec& spec, const Context& ctx, ExpandState& state)
{
    const QChar letter = spec.letter;
    const QChar sourceCode = spec.hasSuffix ? spec.suffix : u's';

    // List variables %F/%L/%R.
    if (letter == u'F' || letter == u'L' || letter == u'R')
    {
        const QVector<PanelSource> panels = resolveSourcePanels(sourceCode, ctx);
        QStringList lines;
        for (int panelIndex = 0; panelIndex < panels.size(); ++panelIndex)
        {
            const PanelSource& panel = panels.at(panelIndex);
            QStringList panelLines;
            for (const QString& path : effectivePaths(panel))
            {
                QString line;
                if (letter == u'F')
                {
                    line = fileNameOf(path);
                }
                else if (letter == u'R')
                {
                    line = relativeTo(panel.directory, path);
                }
                else
                {
                    line = path;
                }
                line = wrapValue(line, spec.prefix, spec.postfix);
                if (spec.quoteLines)
                {
                    line = QStringLiteral("\"%1\"").arg(line);
                }
                panelLines.append(line);
            }
            if (panelIndex > 0 && !lines.isEmpty() && !panelLines.isEmpty())
            {
                lines.append(QString{});
            }
            lines.append(panelLines);
        }
        const QString path = createListFile(lines, spec, state);
        if (path.isEmpty())
        {
            return {};
        }
        return state.quoteOn && !state.rawListPaths ? quoteValue(path) : path;
    }

    // %n / %N: whole effective list (or the indexed/cursor file).
    if (letter == u'n' || letter == u'N')
    {
        const QVector<PanelSource> panels = resolveSourcePanels(sourceCode, ctx);
        QVector<SourceFile> files;
        if (spec.hasIndex)
        {
            files = chooseFiles(spec, panels).files;
        }
        else
        {
            files = effectiveSourceFiles(panels);
        }
        QStringList items;
        for (const SourceFile& file : files)
        {
            const QString wrapped = wrapValue(file.path, spec.prefix, spec.postfix);
            items.append(state.quoteOn ? quoteValue(wrapped) : wrapped);
        }
        return items.join(QStringLiteral(" "));
    }

    // Directory variables. %p/%P and %D/%Z/%A default to the active panel,
    // %t/%T defaults to the other panel; an explicit suffix overrides.
    if (letter == u'p' || letter == u'P' || letter == u't' || letter == u'T' || letter == u'D' ||
        letter == u'Z' || letter == u'A')
    {
        const bool defaultOther = (letter == u't' || letter == u'T');
        const QChar code = spec.hasSuffix ? spec.suffix : (defaultOther ? u't' : u's');
        const QVector<PanelSource> panels = resolveSourcePanels(code, ctx);
        QStringList values;
        for (const PanelSource& panel : panels)
        {
            const QString raw = (letter == u'Z') ? lastComponentOf(panel.directory) : panel.directory;
            if (raw.isEmpty())
            {
                continue;
            }
            values.append(wrapValue(applyTrailingMode(raw, state.trailing), spec.prefix, spec.postfix));
        }
        return values.join(QStringLiteral(" "));
    }

    // Single-file variables f/d/z/o/e/v/a.
    {
        const QVector<PanelSource> panels = resolveSourcePanels(sourceCode, ctx);
        const ChosenFiles chosen = chooseFiles(spec, panels);
        if (!chosen.files.isEmpty())
        {
            QStringList values;
            for (const SourceFile& file : chosen.files)
            {
                values.append(wrapValue(transformSingleFile(letter, file, state), spec.prefix, spec.postfix));
            }
            return values.join(QStringLiteral(" "));
        }
        // %d/%z fall back to the source panel directory when no file is
        // effective (but not for an explicit out-of-range index).
        if (!spec.hasIndex && (letter == u'd' || letter == u'z'))
        {
            const QString dir = firstPanelDirectory(panels);
            if (!dir.isEmpty())
            {
                const QString raw = (letter == u'd') ? dir : lastComponentOf(dir);
                return wrapValue(applyTrailingMode(raw, state.trailing), spec.prefix, spec.postfix);
            }
        }
        return {};
    }
}

QString expandString(const QString& text, const Context& ctx, ExpandState& state)
{
    QString output;
    output.reserve(text.size());

    for (int i = 0; i < text.size();)
    {
        const QChar ch = text.at(i);

        if (ch == u'{')
        {
            const int close = text.indexOf(u'}', i + 1);
            if (close >= 0)
            {
                const QString alias = text.mid(i + 1, close - i - 1).toLower();
                std::optional<QString> value;
                const QStringList files = effectivePaths(activePanel(ctx));
                const QString first = files.isEmpty() ? QString{} : files.first();
                if (alias == QStringLiteral("filepath")) value = first;
                else if (alias == QStringLiteral("file")) value = fileNameOf(first);
                else if (alias == QStringLiteral("file|noext") || alias == QStringLiteral("ext"))
                {
                    QString stem, ext;
                    splitNameAndExtension(fileNameOf(first), stem, ext);
                    value = alias == QStringLiteral("ext") ? ext : stem;
                }
                else if (alias == QStringLiteral("sourcepath") || alias == QStringLiteral("destpath"))
                {
                    value = applyTrailingMode(alias == QStringLiteral("sourcepath") ? ctx.activeDirectory :
                                                                                     ctx.otherDirectory,
                                              TrailingMode::On);
                }
                else if (alias == QStringLiteral("allfilepath") || alias == QStringLiteral("filelist") ||
                         alias == QStringLiteral("filelist|name"))
                {
                    TokenSpec spec;
                    spec.letter = alias == QStringLiteral("allfilepath") ? u'n' :
                                  alias == QStringLiteral("filelist|name") ? u'F' : u'L';
                    spec.utf8 = true;
                    if (spec.letter == u'n')
                    {
                        ExpandState aliasState = state;
                        aliasState.quoteOn = false;
                        value = computeVariable(spec, ctx, aliasState);
                        state.tempFiles = aliasState.tempFiles;
                        state.error = aliasState.error;
                    }
                    else
                    {
                        // Alias list paths are scalar argv values, never user quotes.
                        ExpandState aliasState = state;
                        aliasState.quoteOn = false;
                        value = computeVariable(spec, ctx, aliasState);
                        state.tempFiles = aliasState.tempFiles;
                        state.error = aliasState.error;
                    }
                }
                if (value.has_value())
                {
                    output += *value;
                    i = close + 1;
                    continue;
                }
            }
        }

        // Salamander $(...) and $[ENV], always active.
        if (ch == u'$' && i + 1 < text.size() && (text.at(i + 1) == u'(' || text.at(i + 1) == u'['))
        {
            const bool isParen = text.at(i + 1) == u'(';
            const QChar closeChar = isParen ? u')' : u']';
            const int close = text.indexOf(closeChar, i + 2);
            if (close < 0)
            {
                output += ch;
                ++i;
                continue;
            }
            const QString inside = text.mid(i + 2, close - (i + 2));
            if (!isParen)
            {
                output += state.dryRun ? QStringLiteral("<env:%1>").arg(inside.trimmed()) :
                                         environmentValue(inside.trimmed());
            }
            else
            {
                QString varName = inside;
                int width = 0;
                const int colon = inside.indexOf(u':');
                if (colon >= 0)
                {
                    varName = inside.left(colon);
                    bool ok = false;
                    const int parsed = inside.mid(colon + 1).toInt(&ok);
                    if (ok && parsed > 0)
                    {
                        width = parsed;
                    }
                }
                const std::optional<QString> value = salamanderValue(varName, ctx);
                if (!value.has_value())
                {
                    output += text.mid(i, close - i + 1); // unknown: literal
                }
                else
                {
                    QString result = *value;
                    if (width > result.size())
                    {
                        result += QString(static_cast<int>(width - result.size()), u' ');
                    }
                    output += result;
                }
            }
            i = close + 1;
            continue;
        }

        if (ch != state.indicator)
        {
            output += ch;
            ++i;
            continue;
        }

        if (i + 1 >= text.size())
        {
            output += ch;
            ++i;
            continue;
        }
        const QChar next = text.at(i + 1);

        // Indicator switching: %# (% -> #) and #% (# -> %).
        if ((state.indicator == u'%' && next == u'#') || (state.indicator == u'#' && next == u'%'))
        {
            state.indicator = (state.indicator == u'%') ? u'#' : u'%';
            i += 2;
            continue;
        }
        // Doubled indicator is a literal indicator character.
        if (next == state.indicator)
        {
            output += state.indicator;
            i += 2;
            continue;
        }
        // Environment variable, before single-letter variables.
        {
            int closePos = -1;
            QString envName;
            if (scanEnvironmentVariable(text, i, state.indicator, closePos, envName))
            {
                output += state.dryRun ? QStringLiteral("<env:%1>").arg(envName) : environmentValue(envName);
                i = closePos + 1;
                continue;
            }
        }
        if (next == u'?')
        {
            state.confirm = true;
            i += 2;
            continue;
        }
        if (next == u'"' || next == u'/')
        {
            bool digitConsumed = false;
            bool on = true;
            if (i + 2 < text.size() && (text.at(i + 2) == u'0' || text.at(i + 2) == u'1'))
            {
                on = text.at(i + 2) == u'1';
                digitConsumed = true;
            }
            if (next == u'"')
            {
                state.quoteOn = on;
            }
            else
            {
                state.trailing = on ? TrailingMode::On : TrailingMode::Off;
            }
            i += digitConsumed ? 3 : 2;
            continue;
        }
        if (next == u'[')
        {
            const int close = text.indexOf(u']', i + 2);
            if (close < 0)
            {
                output += ch;
                ++i;
                continue;
            }
            const QString content = text.mid(i + 2, close - (i + 2));
            const int semi = content.indexOf(u';');
            // With a ';' this is a prompt: expand() substitutes the default
            // (launch() substitutes the user's input). Without, the message.
            const QString nested = semi >= 0 ? content.mid(semi + 1) : content;
            output += expandString(nested, ctx, state);
            i = close + 1;
            continue;
        }
        if (next == u'<')
        {
            // %<...> shell capture is executed by launch(); expand() deliberately
            // leaves the whole token (including any variables inside it) literal.
            const int close = text.indexOf(u'>', i + 2);
            if (close < 0)
            {
                output += ch;
                ++i;
            }
            else
            {
                output += text.mid(i, close - i + 1);
                i = close + 1;
            }
            continue;
        }
        if (isVariableLetter(next))
        {
            const TokenSpec spec = parseTokenAfterLetter(text, i + 1, next);
            output += computeVariable(spec, ctx, state);
            i = spec.endPos;
            continue;
        }

        // Unknown token: pass the indicator through unchanged.
        output += ch;
        ++i;
    }
    return output;
}

// ---------------------------------------------------------------------------
// launch() helpers.
// ---------------------------------------------------------------------------

ExpansionResult expandForInvocation(const QString& text, const Context& ctx, bool dryRun)
{
    ExpandState state;
    state.dryRun = dryRun;
    state.rawListPaths = true;
    ExpansionResult result;
    result.text = expandString(text, ctx, state);
    result.tempFiles = state.tempFiles;
    result.confirm = state.confirm;
    result.error = state.error;
    return result;
}

struct PreprocessState
{
    bool confirm = false;
    bool aborted = false;
    QString error;
    QStringList tempFiles;
};

bool runShellCapture(const QString& expandedCommand, PreprocessState& state, QString& outputPath)
{
    QProcess process;
    process.setProgram(comspecPath());
    process.setArguments({QStringLiteral("/C"), expandedCommand});
    process.start();
    if (!process.waitForStarted(-1) || process.error() != QProcess::UnknownError)
    {
        // waitForStarted also fails when the process died instantly; check state.
        if (process.state() == QProcess::NotRunning && process.error() == QProcess::FailedToStart)
        {
            state.error = QStringLiteral("Failed to start \"%1\": %2").arg(comspecPath(), process.errorString());
            return false;
        }
    }
    process.waitForFinished(-1);
    const QByteArray captured = process.readAllStandardOutput();

    QFile file(temporaryPath());
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
    {
        state.error = QStringLiteral("Failed to create capture temp file");
        return false;
    }
    if (file.write(captured) != captured.size() || !file.flush())
    {
        file.close();
        file.remove();
        state.error = QStringLiteral("Failed to write capture temp file");
        return false;
    }
    file.close();
    const QString nativePath = QDir::toNativeSeparators(file.fileName());
    state.tempFiles.append(nativePath);
    outputPath = nativePath;
    return true;
}

bool preprocessTemplate(const QString& input, const Context& ctx, const LaunchOptions& options,
                        PreprocessState& state, QString& output)
{
    const auto expandCollecting = [&ctx, &state](const QString& part) {
        const ExpansionResult result = expandForInvocation(part, ctx, false);
        state.tempFiles.append(result.tempFiles);
        if (!result.error.isEmpty()) state.error = result.error;
        return result.text;
    };

    output.clear();
    output.reserve(input.size());
    QChar indicator = u'%';

    for (int i = 0; i < input.size();)
    {
        const QChar ch = input.at(i);

        // Salamander tokens pass through untouched (expanded later).
        if (ch == u'$' && i + 1 < input.size() && (input.at(i + 1) == u'(' || input.at(i + 1) == u'['))
        {
            const QChar closeChar = input.at(i + 1) == u'(' ? u')' : u']';
            const int close = input.indexOf(closeChar, i + 2);
            if (close < 0)
            {
                output += ch;
                ++i;
                continue;
            }
            output += input.mid(i, close - i + 1);
            i = close + 1;
            continue;
        }

        if (ch != indicator)
        {
            output += ch;
            ++i;
            continue;
        }
        if (i + 1 >= input.size())
        {
            output += ch;
            ++i;
            continue;
        }
        const QChar next = input.at(i + 1);

        if ((indicator == u'%' && next == u'#') || (indicator == u'#' && next == u'%'))
        {
            output += ch;
            output += next;
            indicator = (indicator == u'%') ? u'#' : u'%';
            i += 2;
            continue;
        }
        if (next == indicator)
        {
            output += ch;
            output += next;
            i += 2;
            continue;
        }
        {
            int closePos = -1;
            QString envName;
            if (scanEnvironmentVariable(input, i, indicator, closePos, envName))
            {
                output += input.mid(i, closePos - i + 1);
                i = closePos + 1;
                continue;
            }
        }
        if (next == u'?')
        {
            state.confirm = true;
            i += 2;
            continue;
        }
        if (next == u'[')
        {
            const int close = input.indexOf(u']', i + 2);
            if (close < 0)
            {
                output += ch;
                ++i;
                continue;
            }
            const QString content = input.mid(i + 2, close - (i + 2));
            const int semi = content.indexOf(u';');
            const QString message = expandCollecting(semi >= 0 ? content.left(semi) : content);
            if (!state.error.isEmpty()) return false;
            if (semi >= 0)
            {
                const QString defaultValue = expandCollecting(content.mid(semi + 1));
                if (!state.error.isEmpty()) return false;
                if (QApplication::instance() == nullptr)
                {
                    state.aborted = true;
                    state.error = QStringLiteral("Input prompt requires a GUI application");
                    return false;
                }
                bool ok = false;
                const QString entered = QInputDialog::getText(options.parent, QStringLiteral("Input"), message,
                                                              QLineEdit::Normal, defaultValue, &ok);
                if (!ok)
                {
                    state.aborted = true;
                    state.error = QStringLiteral("Input cancelled");
                    return false;
                }
                output += entered;
            }
            else if (QApplication::instance() != nullptr)
            {
                QMessageBox::information(options.parent, QStringLiteral("Information"), message);
            }
            i = close + 1;
            continue;
        }
        if (next == u'<')
        {
            const int close = input.indexOf(u'>', i + 2);
            if (close < 0)
            {
                output += ch;
                ++i;
                continue;
            }
            const QString inner = input.mid(i + 2, close - (i + 2));
            const QString expandedInner = expandCollecting(inner);
            if (!state.error.isEmpty()) return false;
            QString outputPath;
            if (!runShellCapture(expandedInner, state, outputPath))
            {
                state.aborted = true;
                return false;
            }
            output += outputPath;
            i = close + 1;
            continue;
        }

        // Everything else (variables, toggles, unknowns) is left for expand().
        output += ch;
        ++i;
    }
    return true;
}

struct ExpandedInvocation
{
    QString command;
    QStringList arguments;
    QString workingDirectory;
};

struct EffectiveDirectives
{
    LoopMode loopMode = LoopMode::Auto;
    int runMode = 0;
    bool preserveSelection = false;
    bool admin = false;
    bool hidden = false;
    bool keep = false;
    bool textRunMode = false;
};

QString normalizedDirective(QString value)
{
    value = value.trimmed();
    if (value.startsWith(u'@')) value.remove(0, 1);
    return value.toLower();
}

QString quoteWindowsArgument(const QString& argument)
{
    QString quoted = QStringLiteral("\"");
    int backslashes = 0;
    for (const QChar ch : argument)
    {
        if (ch == u'\\')
        {
            ++backslashes;
            continue;
        }
        if (ch == u'\"')
        {
            quoted += QString(backslashes * 2 + 1, u'\\');
            quoted += ch;
        }
        else
        {
            quoted += QString(backslashes, u'\\');
            quoted += ch;
        }
        backslashes = 0;
    }
    quoted += QString(backslashes * 2, u'\\');
    quoted += u'\"';
    return quoted;
}

QString buildWindowsCommandLine(const QString& program, const QStringList& arguments)
{
    QStringList words;
    words.append(quoteWindowsArgument(program));
    for (const QString& argument : arguments) words.append(quoteWindowsArgument(argument));
    return words.join(u' ');
}

bool hasSuffixInsensitive(const QString& path, const QString& suffix)
{
    return path.endsWith(suffix, Qt::CaseInsensitive);
}

void applyDirective(EffectiveDirectives& state, const QString& raw)
{
    const QString directive = normalizedDirective(raw);
    if (directive == QStringLiteral("perfile")) state.loopMode = LoopMode::PerFile;
    else if (directive == QStringLiteral("once")) state.loopMode = LoopMode::Once;
    else if (directive == QStringLiteral("nodeselect")) state.preserveSelection = true;
    else if (directive == QStringLiteral("admin")) state.admin = true;
    else if (directive == QStringLiteral("hidden"))
    {
        state.hidden = true;
        state.keep = false;
    }
    else if (directive == QStringLiteral("keep"))
    {
        state.keep = true;
        state.hidden = false;
    }
}

int resolvedRunMode(const EffectiveDirectives& directives)
{
    if (directives.admin) return 4;
    if (directives.hidden) return 3;
    if (directives.keep) return 1;
    return directives.runMode;
}

void stripTextDirectives(QString& text, EffectiveDirectives& state)
{
    int offset = 0;
    bool foundDirective = false;
    while (offset < text.size())
    {
        while (offset < text.size() && text.at(offset).isSpace()) ++offset;
        if (offset >= text.size() || text.at(offset) != u'@') break;
        int tokenEnd = offset + 1;
        while (tokenEnd < text.size() && !text.at(tokenEnd).isSpace()) ++tokenEnd;
        const QString token = text.mid(offset, tokenEnd - offset);
        const QString name = normalizedDirective(token);
        if (name != QStringLiteral("perfile") && name != QStringLiteral("once") &&
            name != QStringLiteral("nodeselect") && name != QStringLiteral("admin") &&
            name != QStringLiteral("hidden") && name != QStringLiteral("keep")) break;
        if (name == QStringLiteral("admin") || name == QStringLiteral("hidden") || name == QStringLiteral("keep"))
        {
            // Textual execution directives override stored execution options.
            // Within the text, elevation takes precedence over hiding.
            if (!state.textRunMode)
            {
                state.admin = false;
                state.hidden = false;
                state.keep = false;
                state.runMode = 0;
            }
            state.textRunMode = true;
        }
        applyDirective(state, name);
        foundDirective = true;
        offset = tokenEnd;
    }
    if (foundDirective) text.remove(0, offset);
}

bool containsBatchVariables(const QStringList& texts)
{
    for (const QString& text : texts)
    {
        QChar indicator = u'%';
        for (int i = 0; i < text.size();)
        {
            const QChar ch = text.at(i);
            if (ch == u'{')
            {
                const int close = text.indexOf(u'}', i + 1);
                if (close >= 0)
                {
                    const QString alias = text.mid(i + 1, close - i - 1).toLower();
                    if (alias == QStringLiteral("allfilepath") || alias == QStringLiteral("filelist") ||
                        alias == QStringLiteral("filelist|name")) return true;
                    i = close + 1;
                    continue;
                }
            }
            if (ch == u'$' && i + 1 < text.size() && (text.at(i + 1) == u'(' || text.at(i + 1) == u'['))
            {
                const bool isParen = text.at(i + 1) == u'(';
                const int close = text.indexOf(isParen ? u')' : u']', i + 2);
                if (close >= 0)
                {
                    const QString name = text.mid(i + 2, close - i - 2).section(u':', 0, 0).trimmed().toLower();
                    if (isParen && (name == QStringLiteral("listofselectednames") ||
                                    name == QStringLiteral("listofselectedfullname") ||
                                    name == QStringLiteral("listofselectedfullnames"))) return true;
                    i = close + 1;
                    continue;
                }
            }
            if (ch != indicator || i + 1 >= text.size()) { ++i; continue; }
            const QChar next = text.at(i + 1);
            if ((indicator == u'%' && next == u'#') || (indicator == u'#' && next == u'%'))
            {
                indicator = next;
                i += 2;
                continue;
            }
            if (next == indicator) { i += 2; continue; }
            int close = -1;
            QString name;
            if (scanEnvironmentVariable(text, i, indicator, close, name)) { i = close + 1; continue; }
            if (next == u'<')
            {
                close = text.indexOf(u'>', i + 2);
                i = close < 0 ? i + 2 : close + 1;
                continue;
            }
            if (next == u'"' || next == u'/')
            {
                i += 2;
                if (i < text.size() && (text.at(i) == u'0' || text.at(i) == u'1')) ++i;
                continue;
            }
            if (isVariableLetter(next))
            {
                if (next == u'n' || next == u'N' || next == u'F' || next == u'L' || next == u'R') return true;
                i = parseTokenAfterLetter(text, i + 1, next).endPos;
                continue;
            }
            i += next == u'[' ? 2 : 1;
        }
    }
    return false;
}

QList<Context> planContexts(const QString& command, const QStringList& arguments, const QString& directory,
                           LoopMode mode, const Context& context)
{
    const QStringList files = effectivePaths(activePanel(context));
    QStringList templates{command};
    templates.append(arguments);
    if (!directory.isEmpty()) templates.append(directory);
    const bool perItem = containsPerItemVariables(templates);
    const bool batch = containsBatchVariables(templates);
    const bool loop = mode == LoopMode::PerFile || (mode == LoopMode::Auto && perItem && !batch);
    QList<Context> result;
    if (loop)
    {
        for (const QString& file : files)
        {
            Context one = context;
            one.selectedPaths = QStringList{file};
            one.cursorPath = file;
            result.append(one);
        }
    }
    else result.append(context);
    return result;
}

QList<ExpandedInvocation> makePlan(const QString& command, const QStringList& arguments, const QString& directory,
                                    const EffectiveDirectives& directives, const Context& context, bool dryRun,
                                    QStringList* tempFiles, bool validateDirectory, QString* error)
{
    QList<ExpandedInvocation> result;
    QString expansionError;
    if (error != nullptr) error->clear();
    for (const Context& invocationContext : planContexts(command, arguments, directory, directives.loopMode, context))
    {
        ExpandedInvocation invocation;
        const auto expandPart = [dryRun, tempFiles, &expansionError, &invocationContext](const QString& part) {
            if (!expansionError.isEmpty()) return QString{};
            const ExpansionResult expanded = expandForInvocation(part, invocationContext, dryRun);
            if (tempFiles != nullptr) tempFiles->append(expanded.tempFiles);
            expansionError = expanded.error;
            return expanded.text;
        };
        invocation.command = expandPart(command).trimmed();
        for (const QString& argument : arguments) invocation.arguments.append(expandPart(argument));
        const QString expandedDirectory = directory.isEmpty() ? QString{} : expandPart(directory);
        if (!expansionError.isEmpty())
        {
            if (error != nullptr) *error = expansionError;
            return {};
        }
        if (invocation.command.isEmpty())
        {
            if (error != nullptr) *error = QStringLiteral("Empty command after placeholder expansion");
            return {};
        }
        invocation.workingDirectory = expandedDirectory.isEmpty() ? invocationContext.activeDirectory : expandedDirectory;
        if (validateDirectory && !invocation.workingDirectory.isEmpty() && !QFileInfo(invocation.workingDirectory).isDir())
            invocation.workingDirectory.clear();
        result.append(invocation);
    }
    return result;
}

bool runQProcess(const QString& program, const QStringList& arguments, const QString& workingDirectory,
                 bool waitForExit, QString& errorOut, bool* startedOut = nullptr
#ifdef Q_OS_WIN
                 , HANDLE* processHandle = nullptr, const QString& nativeCommandLine = {}
#endif
                 )
{
    if (startedOut != nullptr) *startedOut = false;
#ifdef Q_OS_WIN
    if (processHandle != nullptr) *processHandle = nullptr;
#endif
    if (program.trimmed().isEmpty())
    {
        errorOut = QStringLiteral("Empty program to launch");
        return false;
    }
    if (!waitForExit
#ifdef Q_OS_WIN
        || processHandle != nullptr || !nativeCommandLine.isEmpty()
#endif
        )
    {
#ifdef Q_OS_WIN
        const QString commandLine = nativeCommandLine.isEmpty() ? buildWindowsCommandLine(program, arguments)
                                                                : nativeCommandLine;
        std::wstring mutableLine = commandLine.toStdWString();
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        const std::wstring cwd = workingDirectory.toStdWString();
        if (!CreateProcessW(nullptr, mutableLine.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
                            nullptr, cwd.empty() ? nullptr : cwd.c_str(), &startup, &process))
        {
            errorOut = QStringLiteral("Failed to start \"%1\" (OS error %2)")
                           .arg(program).arg(static_cast<qulonglong>(GetLastError()));
            return false;
        }
        CloseHandle(process.hThread);
        if (startedOut != nullptr) *startedOut = true;
        bool completedSuccessfully = true;
        if (waitForExit)
        {
            DWORD exitCode = 0;
            completedSuccessfully = WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                                    GetExitCodeProcess(process.hProcess, &exitCode) && exitCode == 0;
            if (!completedSuccessfully)
                errorOut = QStringLiteral("\"%1\" failed (exit code %2)").arg(program).arg(exitCode);
        }
        if (processHandle != nullptr) *processHandle = process.hProcess;
        else CloseHandle(process.hProcess);
        return completedSuccessfully;
#else
        if (!QProcess::startDetached(program, arguments, workingDirectory))
        {
            errorOut = QStringLiteral("Failed to start \"%1\"").arg(program);
            return false;
        }
        if (startedOut != nullptr) *startedOut = true;
        return true;
#endif
    }
    QProcess process;
    process.setProgram(program);
    process.setArguments(arguments);
    if (!workingDirectory.isEmpty())
    {
        process.setWorkingDirectory(workingDirectory);
    }
    process.start();
    if (!process.waitForStarted(-1))
    {
        errorOut = QStringLiteral("Failed to start \"%1\": %2").arg(program, process.errorString());
        return false;
    }
    if (startedOut != nullptr) *startedOut = true;
    process.waitForFinished(-1);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    {
        errorOut = QStringLiteral("\"%1\" failed (exit code %2)").arg(program).arg(process.exitCode());
        return false;
    }
    return true;
}

bool launchViaShellExecute(const ExpandedInvocation& invocation, bool elevated, bool hidden, bool waitForExit,
                           QString& errorOut, bool* startedOut = nullptr
#ifdef Q_OS_WIN
                           , HANDLE* processHandle = nullptr
#endif
                           )
{
    if (startedOut != nullptr) *startedOut = false;
#ifdef Q_OS_WIN
    if (processHandle != nullptr) *processHandle = nullptr;
    QString executionFile = invocation.command;
    const std::wstring shortcutFileName = invocation.command.toStdWString();
    QStringList quotedArgs;
    QString shortcutArguments;
    QString shortcutWorkingDirectory;
    if (hasSuffixInsensitive(invocation.command, QStringLiteral(".lnk")))
    {
        const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IShellLinkW* shortcut = nullptr;
        IPersistFile* persist = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&shortcut))))
        {
            if (SUCCEEDED(shortcut->QueryInterface(IID_PPV_ARGS(&persist))) &&
                SUCCEEDED(persist->Load(shortcutFileName.c_str(), STGM_READ)))
            {
                std::wstring buffer(32768, L'\0');
                WIN32_FIND_DATAW findData{};
                if (SUCCEEDED(shortcut->GetPath(buffer.data(), static_cast<int>(buffer.size()), &findData, 0)) &&
                    buffer.front() != L'\0')
                {
                    executionFile = QString::fromWCharArray(buffer.data());
                }
                if (SUCCEEDED(shortcut->GetArguments(buffer.data(), static_cast<int>(buffer.size()))))
                {
                    const size_t length = std::char_traits<wchar_t>::length(buffer.c_str());
                    if (length > 0) shortcutArguments = QString::fromWCharArray(buffer.data(), static_cast<int>(length));
                }
                if (invocation.workingDirectory.isEmpty() &&
                    SUCCEEDED(shortcut->GetWorkingDirectory(buffer.data(), static_cast<int>(buffer.size()))))
                {
                    // Use the shortcut's own working directory if caller did not override it.
                    const size_t length = std::char_traits<wchar_t>::length(buffer.c_str());
                    if (length > 0)
                    {
                        const std::wstring workingDir(buffer.data(), length);
                        // lpDirectory points at a local std::wstring below.
                        const QString shortcutDirectory = QString::fromStdWString(workingDir);
                        if (!shortcutDirectory.isEmpty())
                        {
                            // Preserve lifetime until ShellExecuteExW completes.
                            shortcutWorkingDirectory = shortcutDirectory;
                        }
                    }
                }
            }
            if (persist != nullptr) persist->Release();
            shortcut->Release();
        }
        if (SUCCEEDED(initialized)) CoUninitialize();
    }
    const std::wstring fileName = executionFile.toStdWString();
    for (const QString& arg : invocation.arguments)
    {
        quotedArgs.append(quoteWindowsArgument(arg));
    }
    QString parametersText = shortcutArguments;
    if (!quotedArgs.isEmpty())
    {
        if (!parametersText.isEmpty()) parametersText += u' ';
        parametersText += quotedArgs.join(QStringLiteral(" "));
    }
    const std::wstring parameters = parametersText.toStdWString();
    const QString workingDirectory = invocation.workingDirectory.isEmpty() ? shortcutWorkingDirectory
                                                                            : invocation.workingDirectory;
    const std::wstring directory = workingDirectory.toStdWString();

    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.lpVerb = elevated ? L"runas" : nullptr;
    info.lpFile = fileName.c_str();
    info.lpParameters = parameters.empty() ? nullptr : parameters.c_str();
    info.lpDirectory = directory.empty() ? nullptr : directory.c_str();
    info.nShow = hidden ? SW_HIDE : SW_SHOWNORMAL;
    if (waitForExit || processHandle != nullptr)
    {
        info.fMask = SEE_MASK_NOCLOSEPROCESS;
    }
    if (!ShellExecuteExW(&info))
    {
        errorOut = QStringLiteral("Failed to launch \"%1\" (OS error %2)")
                       .arg(invocation.command)
                       .arg(static_cast<qlonglong>(GetLastError()));
        return false;
    }
    if (startedOut != nullptr) *startedOut = true;
    if (info.hProcess != nullptr)
    {
        bool ok = true;
        if (waitForExit)
        {
            DWORD exitCode = 0;
            if (WaitForSingleObject(info.hProcess, INFINITE) != WAIT_OBJECT_0 ||
                !GetExitCodeProcess(info.hProcess, &exitCode) || exitCode != 0)
            {
                errorOut = QStringLiteral("\"%1\" failed (exit code %2)")
                               .arg(invocation.command)
                               .arg(static_cast<qlonglong>(exitCode));
                ok = false;
            }
        }
        if (processHandle != nullptr)
        {
            *processHandle = info.hProcess;
        }
        else CloseHandle(info.hProcess);
        return ok;
    }
    return true;
#else
    Q_UNUSED(elevated);
    Q_UNUSED(hidden);
    return runQProcess(invocation.command, invocation.arguments, invocation.workingDirectory, waitForExit, errorOut,
                       startedOut);
#endif
}

bool launchInTerminal(const ExpandedInvocation& invocation, bool stayOpen, bool waitForExit, QString& errorOut,
                      bool* startedOut = nullptr
#ifdef Q_OS_WIN
                      , HANDLE* processHandle = nullptr
#endif
                      )
{
    if (startedOut != nullptr) *startedOut = false;
#ifdef Q_OS_WIN
    if (processHandle != nullptr) *processHandle = nullptr;
#endif
    const QString words = buildCommandLine(invocation.command, invocation.arguments, false);
    if (waitForExit)
    {
        // wt is a broker, not the consumer. Wait on the actual executable
        // (or a terminating cmd /C for scripts), preserving its exit code and
        // HANDLE for exit-plus-grace cleanup. Waiting takes priority over /K.
        if (hasSuffixInsensitive(invocation.command, QStringLiteral(".bat")) ||
            hasSuffixInsensitive(invocation.command, QStringLiteral(".cmd")))
        {
#ifdef Q_OS_WIN
            const QString commandLine = quoteWindowsArgument(comspecPath()) + QStringLiteral(" /D /S /C \"") +
                                        words + u'"';
            return runQProcess(comspecPath(),
                               {QStringLiteral("/D"), QStringLiteral("/S"), QStringLiteral("/C"), words},
                               invocation.workingDirectory, true, errorOut, startedOut, processHandle,
                               commandLine);
#else
            return runQProcess(comspecPath(),
                               {QStringLiteral("/D"), QStringLiteral("/S"), QStringLiteral("/C"), words},
                               invocation.workingDirectory, true, errorOut, startedOut);
#endif
        }
        return runQProcess(invocation.command, invocation.arguments, invocation.workingDirectory, true, errorOut,
                           startedOut
#ifdef Q_OS_WIN
                           , processHandle
#endif
                           );
    }

    const QString wtExecutable = QStandardPaths::findExecutable(QStringLiteral("wt"));
    if (!wtExecutable.isEmpty())
    {
        QStringList wtArgs;
        if (!invocation.workingDirectory.isEmpty())
        {
            wtArgs << QStringLiteral("-d") << invocation.workingDirectory;
        }
        wtArgs << QStringLiteral("--");
        if (stayOpen)
        {
            // Windows Terminal closes its tab when the command exits, so wrap
            // the command in cmd /K to actually stay open (the /K fallback path
            // below does the same without wt).
            wtArgs << comspecPath() << QStringLiteral("/D") << QStringLiteral("/S") << QStringLiteral("/K") << words;
        }
        else if (hasSuffixInsensitive(invocation.command, QStringLiteral(".bat")) ||
                 hasSuffixInsensitive(invocation.command, QStringLiteral(".cmd")))
        {
            wtArgs << comspecPath() << QStringLiteral("/D") << QStringLiteral("/S") << QStringLiteral("/C")
                   << words;
        }
        else
        {
            // Close-after: run the program directly; wt closes when it exits.
            wtArgs << invocation.command;
            wtArgs.append(invocation.arguments);
        }
        return runQProcess(wtExecutable, wtArgs, {}, waitForExit, errorOut, startedOut
#ifdef Q_OS_WIN
                           // wt may hand off to an existing window and exit before
                           // the actual consumer. Its handle cannot own list files.
                           , nullptr
#endif
                           );
    }
    return runQProcess(comspecPath(), {QStringLiteral("/D"), QStringLiteral("/S"),
                                      stayOpen ? QStringLiteral("/K") : QStringLiteral("/C"), words},
                       invocation.workingDirectory,
                       waitForExit, errorOut, startedOut
#ifdef Q_OS_WIN
                       , processHandle, quoteWindowsArgument(comspecPath()) + QStringLiteral(" /D /S ") +
                           (stayOpen ? QStringLiteral("/K") : QStringLiteral("/C")) +
                           QStringLiteral(" \"") + words + u'"'
#endif
                       );
}

QString createBatchFile(const QList<ExpandedInvocation>& invocations, QString& errorOut)
{
    QStringList lines;
    lines.append(QStringLiteral("@echo off"));
    lines.append(QStringLiteral("setlocal DisableDelayedExpansion"));
    lines.append(QStringLiteral("chcp 65001 >nul"));
    lines.append(QStringLiteral("set \"fc_toolbar_result=0\""));
    for (const ExpandedInvocation& invocation : invocations)
    {
        if (invocation.command.isEmpty())
        {
            continue;
        }
        const bool hasDirectory = !invocation.workingDirectory.isEmpty();
        if (hasDirectory)
        {
            const QString quotedDirectory =
                QStringLiteral("\"%1\"")
                    .arg(QString(invocation.workingDirectory).replace(QStringLiteral("%"), QStringLiteral("%%"))
                             .replace(QStringLiteral("\""), QStringLiteral("\"\"")));
            lines.append(QStringLiteral("@pushd %1 || exit /b 1").arg(quotedDirectory));
        }
        lines.append(QStringLiteral("call %1").arg(buildCommandLine(invocation.command, invocation.arguments, true)));
        // popd and later commands must not turn an earlier failure into success.
        lines.append(QStringLiteral("if not \"%errorlevel%\"==\"0\" set \"fc_toolbar_result=%errorlevel%\""));
        if (hasDirectory)
        {
            lines.append(QStringLiteral("@popd"));
        }
    }

    lines.append(QStringLiteral("exit /b %fc_toolbar_result%"));

    QFile file(temporaryPath(QStringLiteral("bat")));
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
    {
        errorOut = QStringLiteral("Failed to create batch temp file");
        return {};
    }
    const QByteArray content = (lines.join(QStringLiteral("\r\n")) + QStringLiteral("\r\n")).toUtf8();
    if (file.write(content) != content.size() || !file.flush())
    {
        file.close();
        file.remove();
        errorOut = QStringLiteral("Failed to write batch temp file");
        return {};
    }
    file.close();
    return QDir::toNativeSeparators(file.fileName());
}

bool launchBatchFile(const QString& batchPath, const QString& workingDirectory,
                    int runMode, bool waitForExit, QString& errorOut, bool* startedOut = nullptr
#ifdef Q_OS_WIN
                    , HANDLE* processHandle = nullptr
#endif
                    )
{
    if (startedOut != nullptr) *startedOut = false;
#ifdef Q_OS_WIN
    if (processHandle != nullptr) *processHandle = nullptr;
    if (runMode == 1 || runMode == 2)
    {
        ExpandedInvocation terminalInvocation;
        terminalInvocation.command = batchPath;
        terminalInvocation.workingDirectory = workingDirectory;
        return launchInTerminal(terminalInvocation, runMode == 1, waitForExit, errorOut, startedOut, processHandle);
    }
    const std::wstring fileName = comspecPath().toStdWString();
    const QString shellSwitch = runMode == 1 ? QStringLiteral("/K") : QStringLiteral("/C");
    const std::wstring commandLine =
        (quoteCommandForCommandLine(comspecPath(), false) + QStringLiteral(" /D /S %1 \"\"%2\"\"")
             .arg(shellSwitch, batchPath)).toStdWString();
    const std::wstring directory = workingDirectory.toStdWString();
    if (runMode == 3 || runMode == 4)
    {
        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOCLOSEPROCESS;
        info.lpVerb = runMode == 4 ? L"runas" : nullptr;
        info.lpFile = fileName.c_str();
        const QString parameters = QStringLiteral("/D /S %1 \"\"%2\"\"").arg(shellSwitch, batchPath);
        const std::wstring nativeParameters = parameters.toStdWString();
        info.lpParameters = nativeParameters.c_str();
        info.lpDirectory = directory.empty() ? nullptr : directory.c_str();
        info.nShow = runMode == 3 ? SW_HIDE : SW_SHOWNORMAL;
        if (!ShellExecuteExW(&info))
        {
            errorOut = QStringLiteral("Failed to launch batch file (OS error %1)")
                           .arg(static_cast<qulonglong>(GetLastError()));
            return false;
        }
        if (startedOut != nullptr) *startedOut = true;
        if (info.hProcess == nullptr) return true;
        if (waitForExit)
        {
            DWORD exitCode = 0;
            const bool ok = WaitForSingleObject(info.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                            GetExitCodeProcess(info.hProcess, &exitCode) && exitCode == 0;
            if (!ok) errorOut = QStringLiteral("Batch command failed (exit code %1)").arg(exitCode);
            if (processHandle != nullptr) *processHandle = info.hProcess;
            else CloseHandle(info.hProcess);
            return ok;
        }
        if (processHandle != nullptr) *processHandle = info.hProcess;
        else CloseHandle(info.hProcess);
        return true;
    }

    std::wstring mutableCommandLine = commandLine;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(fileName.c_str(), mutableCommandLine.data(), nullptr, nullptr, FALSE,
                        CREATE_UNICODE_ENVIRONMENT, nullptr, directory.empty() ? nullptr : directory.c_str(),
                        &startup, &process))
    {
        errorOut = QStringLiteral("Failed to start batch command (OS error %1)")
                       .arg(static_cast<qulonglong>(GetLastError()));
        return false;
    }
    CloseHandle(process.hThread);
    if (startedOut != nullptr) *startedOut = true;
    if (waitForExit)
    {
        DWORD exitCode = 0;
        const bool ok = WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                        GetExitCodeProcess(process.hProcess, &exitCode) && exitCode == 0;
        if (!ok) errorOut = QStringLiteral("Batch command failed (exit code %1)").arg(exitCode);
        if (processHandle != nullptr) *processHandle = process.hProcess;
        else CloseHandle(process.hProcess);
        return ok;
    }
    if (processHandle != nullptr) *processHandle = process.hProcess;
    else CloseHandle(process.hProcess);
    return true;
#else
    Q_UNUSED(batchPath);
    Q_UNUSED(workingDirectory);
    Q_UNUSED(runMode);
    Q_UNUSED(waitForExit);
    errorOut = QStringLiteral("Batch commands are only supported on Windows");
    return false;
#endif
}

} // namespace

ExpansionResult expand(const QString& text, const Context& ctx)
{
    return expand(text, ctx, false);
}

ExpansionResult expand(const QString& text, const Context& ctx, bool dryRun)
{
    ExpandState state;
    state.dryRun = dryRun;
    ExpansionResult result;
    result.text = expandString(text, ctx, state);
    result.tempFiles = state.tempFiles;
    result.confirm = state.confirm;
    result.error = state.error;
    return result;
}

bool containsPerItemVariables(const QStringList& texts)
{
    for (const QString& text : texts)
    {
        QChar indicator = u'%';
        for (int i = 0; i < text.size();)
        {
            const QChar ch = text.at(i);

            if (ch == u'{')
            {
                const int close = text.indexOf(u'}', i + 1);
                if (close >= 0)
                {
                    const QString alias = text.mid(i + 1, close - i - 1).toLower();
                    if (alias == QStringLiteral("filepath") || alias == QStringLiteral("file") ||
                        alias == QStringLiteral("file|noext") || alias == QStringLiteral("ext"))
                    {
                        return true;
                    }
                    i = close + 1;
                    continue;
                }
            }

            if (ch == u'$' && i + 1 < text.size() && (text.at(i + 1) == u'(' || text.at(i + 1) == u'['))
            {
                const bool isParen = text.at(i + 1) == u'(';
                const QChar closeChar = isParen ? u')' : u']';
                const int close = text.indexOf(closeChar, i + 2);
                if (close < 0)
                {
                    ++i;
                    continue;
                }
                if (isParen)
                {
                    const QString inside = text.mid(i + 2, close - (i + 2));
                    const int colon = inside.indexOf(u':');
                    const QString varName = colon >= 0 ? inside.left(colon) : inside;
                    if (isSalamanderPerItemName(varName))
                    {
                        return true;
                    }
                }
                i = close + 1;
                continue;
            }

            if (ch != indicator)
            {
                ++i;
                continue;
            }
            if (i + 1 >= text.size())
            {
                break;
            }
            const QChar next = text.at(i + 1);
            if ((indicator == u'%' && next == u'#') || (indicator == u'#' && next == u'%'))
            {
                indicator = (indicator == u'%') ? u'#' : u'%';
                i += 2;
                continue;
            }
            if (next == indicator)
            {
                i += 2;
                continue;
            }
            {
                int closePos = -1;
                QString envName;
                if (scanEnvironmentVariable(text, i, indicator, closePos, envName))
                {
                    i = closePos + 1;
                    continue;
                }
            }
            if (next == u'?')
            {
                i += 2;
                continue;
            }
            if (next == u'"' || next == u'/')
            {
                i += 2;
                if (i < text.size() && (text.at(i) == u'0' || text.at(i) == u'1'))
                {
                    ++i;
                }
                continue;
            }
            if (next == u'[')
            {
                // Variables inside %[...] are expanded by expand(), so scan on.
                i += 2;
                continue;
            }
            if (next == u'<')
            {
                const int close = text.indexOf(u'>', i + 2);
                i = close < 0 ? i + 2 : close + 1;
                continue;
            }
            if (isVariableLetter(next))
            {
                if (isPerItemLetter(next))
                {
                    return true;
                }
                const TokenSpec spec = parseTokenAfterLetter(text, i + 1, next);
                i = std::max(spec.endPos, i + 1);
                continue;
            }
            ++i;
        }
    }
    return false;
}

void initializeTemporaryFileCleanup()
{
    static std::atomic_bool initialized{false};
    if (initialized.exchange(true)) return;
    sweepTemporaryFiles();
    if (QCoreApplication::instance() != nullptr)
    {
        auto* timer = new QTimer(QCoreApplication::instance());
        timer->setInterval(20 * 60 * 1000);
        QObject::connect(timer, &QTimer::timeout, timer, [] { sweepTemporaryFiles(); });
        timer->start();
    }
}

PreviewResult previewLaunch(const QString& commandTemplate, const QStringList& argumentTemplates,
                            const LaunchOptions& options, const Context& ctx)
{
    PreviewResult result;
    EffectiveDirectives directives;
    directives.loopMode = options.loopMode;
    directives.runMode = options.runMode;
    for (const QString& directive : options.directives) applyDirective(directives, directive);
    QString command = commandTemplate;
    stripTextDirectives(command, directives);
    QStringList arguments = argumentTemplates;
    for (QString& argument : arguments) stripTextDirectives(argument, directives);
    result.preserveSelection = directives.preserveSelection;
    QString directory = options.workingDirectory;
    QString planError;
    const QList<ExpandedInvocation> plan = makePlan(command, arguments, directory, directives, ctx, true, nullptr,
                                                     false, &planError);
    result.error = planError;
    if (!planError.isEmpty()) return result;
    for (const ExpandedInvocation& invocation : plan)
    {
        PreviewInvocation preview{invocation.command, invocation.arguments, invocation.workingDirectory};
        if (hasSuffixInsensitive(preview.command, QStringLiteral(".bat")) ||
            hasSuffixInsensitive(preview.command, QStringLiteral(".cmd")))
        {
            const QString commandLine = buildCommandLine(preview.command, preview.arguments, false);
            preview.command = comspecPath();
            preview.arguments = {QStringLiteral("/D"), QStringLiteral("/S"),
                                 resolvedRunMode(directives) == 1 ? QStringLiteral("/K") : QStringLiteral("/C"),
                                 commandLine};
        }
        result.invocations.append(preview);
    }
    result.invocationCount = result.invocations.size();
    result.preserveSelection = directives.preserveSelection;
    return result;
}

LaunchResult launchDetailed(const QString& commandTemplate, const QStringList& argumentTemplates,
                            const LaunchOptions& options, const Context& ctx)
{
    initializeTemporaryFileCleanup();
    LaunchResult result;
    EffectiveDirectives directives;
    directives.loopMode = options.loopMode;
    directives.runMode = options.runMode;
    for (const QString& directive : options.directives) applyDirective(directives, directive);
    QString commandSource = commandTemplate;
    stripTextDirectives(commandSource, directives);
    QStringList argumentSources = argumentTemplates;
    for (QString& argument : argumentSources) stripTextDirectives(argument, directives);
    result.preserveSelection = directives.preserveSelection;
    QString directorySource = options.workingDirectory;
    const QString defaultDirectoryTemplate = directorySource.trimmed();
    const bool useShortcutWorkingDirectory = defaultDirectoryTemplate.isEmpty() ||
        defaultDirectoryTemplate.compare(QStringLiteral("%P"), Qt::CaseInsensitive) == 0 ||
        defaultDirectoryTemplate.compare(QStringLiteral("%p"), Qt::CaseInsensitive) == 0 ||
        defaultDirectoryTemplate.compare(QStringLiteral("{sourcepath}"), Qt::CaseInsensitive) == 0;

    PreprocessState preprocess;
    LaunchOptions effectiveOptions = options;
    effectiveOptions.runMode = resolvedRunMode(directives);
    effectiveOptions.loopMode = directives.loopMode;
    effectiveOptions.directives.clear();
    QString command;
    QStringList arguments;
    QString directory;
    const auto fail = [&result, &preprocess](const QString& error, bool cancelled = false) {
        removeFiles(preprocess.tempFiles);
        result.error = error;
        result.cancelled = cancelled;
        return result;
    };
    if (!preprocessTemplate(commandSource, ctx, effectiveOptions, preprocess, command))
        return fail(preprocess.error.isEmpty() ? QStringLiteral("Launch cancelled") : preprocess.error,
                    preprocess.error == QStringLiteral("Input cancelled"));
    for (const QString& argumentSource : argumentSources)
    {
        QString argument;
        if (!preprocessTemplate(argumentSource, ctx, effectiveOptions, preprocess, argument))
            return fail(preprocess.error.isEmpty() ? QStringLiteral("Launch cancelled") : preprocess.error,
                        preprocess.error == QStringLiteral("Input cancelled"));
        arguments.append(argument);
    }
    if (!directorySource.isEmpty() && !preprocessTemplate(directorySource, ctx, effectiveOptions, preprocess, directory))
        return fail(preprocess.error.isEmpty() ? QStringLiteral("Launch cancelled") : preprocess.error,
                    preprocess.error == QStringLiteral("Input cancelled"));

    if (preprocess.confirm && QApplication::instance() != nullptr)
    {
        effectiveOptions.workingDirectory = directory;
        const PreviewResult preview = previewLaunch(command, arguments, effectiveOptions, ctx);
        if (!preview.error.isEmpty()) return fail(preview.error);
        result.invocationCount = preview.invocationCount;
        QStringList lines;
        for (const PreviewInvocation& invocation : preview.invocations)
            lines.append(buildWindowsCommandLine(invocation.command, invocation.arguments));
        const QString question = preview.invocationCount > 1
            ? QStringLiteral("Run %1 commands?\n\n%2").arg(preview.invocationCount).arg(lines.join(u'\n'))
            : QStringLiteral("Run command?\n\n%1").arg(lines.join(u'\n'));
        if (QMessageBox::question(options.parent, QStringLiteral("Confirm"),
                                  question) != QMessageBox::Yes)
        {
            removeFiles(preprocess.tempFiles);
            result.success = true;
            result.cancelled = true;
            result.preserveSelection = directives.preserveSelection;
            return result;
        }
    }

    QStringList tempFiles = preprocess.tempFiles;
    QString planningError;
    QList<ExpandedInvocation> invocations = makePlan(command, arguments, directory, directives, ctx, false,
                                                      &tempFiles, true, &planningError);
    if (!planningError.isEmpty())
    {
        removeFiles(tempFiles);
        result.error = planningError;
        return result;
    }
    result.invocationCount = invocations.size();
    result.preserveSelection = directives.preserveSelection;
    if (invocations.isEmpty())
    {
        removeFiles(tempFiles);
        result.success = true;
        return result;
    }
    for (const ExpandedInvocation& invocation : invocations)
    {
        if (invocation.command.isEmpty())
        {
            removeFiles(tempFiles);
            result.error = QStringLiteral("Empty command after placeholder expansion");
            return result;
        }
    }

    TemporaryLease lease = std::make_shared<TemporaryFiles>();
    lease->paths = tempFiles;
    trackTemporaryFiles(lease);
    if (effectiveOptions.throughShell)
    {
        QString batchError;
        const QString batchPath = createBatchFile(invocations, batchError);
        if (batchPath.isEmpty())
        {
            removeFiles(tempFiles);
            result.error = batchError;
            return result;
        }
        lease->paths.append(batchPath);
        {
            auto& registry = temporaryRegistry();
            std::lock_guard<std::mutex> lock(registry.mutex);
            registry.active.insert(QDir::fromNativeSeparators(batchPath), lease);
        }
        QString error;
        bool started = false;
        const int batchRunMode = (effectiveOptions.runMode == 0 && !effectiveOptions.closeShell)
                                     ? 1 : effectiveOptions.runMode;
#ifdef Q_OS_WIN
        HANDLE process = nullptr;
        const bool ok = launchBatchFile(batchPath, {}, batchRunMode, effectiveOptions.waitForExit,
                                        error, &started, &process);
        if (process != nullptr) retainUntilExit(process, lease);
        else if (started) lease->ttlOnly.store(true);
#else
        const bool ok = launchBatchFile(batchPath, {}, batchRunMode, effectiveOptions.waitForExit,
                                        error, &started);
        if (started) lease->ttlOnly.store(true);
#endif
        result.started = started;
        result.success = ok;
        result.error = error;
        return result;
    }

    bool allOk = true;
    for (const ExpandedInvocation& invocation : invocations)
    {
        QString error;
        bool ok = true;
        bool started = false;
#ifdef Q_OS_WIN
        HANDLE process = nullptr;
#endif
        const bool shortcut = hasSuffixInsensitive(invocation.command, QStringLiteral(".lnk"));
        const bool batchCommand = hasSuffixInsensitive(invocation.command, QStringLiteral(".bat")) ||
                                  hasSuffixInsensitive(invocation.command, QStringLiteral(".cmd"));
        if (batchCommand)
        {
            QString batchError;
            const QString batchPath = createBatchFile({invocation}, batchError);
            if (batchPath.isEmpty())
            {
                error = batchError;
                ok = false;
            }
            else
            {
                lease->paths.append(batchPath);
                {
                    auto& registry = temporaryRegistry();
                    std::lock_guard<std::mutex> lock(registry.mutex);
                    registry.active.insert(QDir::fromNativeSeparators(batchPath), lease);
                }
                ok = launchBatchFile(batchPath, invocation.workingDirectory,
                                 effectiveOptions.runMode, effectiveOptions.waitForExit, error, &started
#ifdef Q_OS_WIN
                                 , &process
#endif
                                 );
            }
        }
        else if (shortcut)
        {
            // Let the Windows shell resolve the target and preserve native
            // shortcut arguments/workdir while retaining a process HANDLE.
            ExpandedInvocation shortcutInvocation = invocation;
            if (useShortcutWorkingDirectory) shortcutInvocation.workingDirectory.clear();
            ok = launchViaShellExecute(shortcutInvocation, effectiveOptions.runMode == 4,
                                       effectiveOptions.runMode == 3, effectiveOptions.waitForExit, error, &started
#ifdef Q_OS_WIN
                                       , &process
#endif
                                       );
        }
        else switch (effectiveOptions.runMode)
        {
        case 3:
            ok = launchViaShellExecute(invocation, false, true, effectiveOptions.waitForExit, error, &started
#ifdef Q_OS_WIN
                                       , &process
#endif
                                       );
            break;
        case 4:
            ok = launchViaShellExecute(invocation, true, false, effectiveOptions.waitForExit, error, &started
#ifdef Q_OS_WIN
                                       , &process
#endif
                                       );
            break;
        case 1:
            ok = launchInTerminal(invocation, true, effectiveOptions.waitForExit, error, &started
#ifdef Q_OS_WIN
                                  , &process
#endif
                                  );
            break;
        case 2:
            ok = launchInTerminal(invocation, false, effectiveOptions.waitForExit, error, &started
#ifdef Q_OS_WIN
                                  , &process
#endif
                                  );
            break;
        default:
            ok = runQProcess(invocation.command, invocation.arguments, invocation.workingDirectory,
                             effectiveOptions.waitForExit, error, &started
#ifdef Q_OS_WIN
                             , &process
#endif
                             );
            break;
        }
#ifdef Q_OS_WIN
        if (process != nullptr) retainUntilExit(process, lease);
        else if (started) lease->ttlOnly.store(true);
#else
        if (started) lease->ttlOnly.store(true);
#endif
        result.started = result.started || started;
        if (!ok && result.error.isEmpty()) result.error = error;
        allOk = allOk && ok;
    }
    result.success = allOk;
    return result;
}

bool launch(const QString& commandTemplate, const QStringList& argumentTemplates, const LaunchOptions& options,
            const Context& ctx, QString* error)
{
    const LaunchResult result = launchDetailed(commandTemplate, argumentTemplates, options, ctx);
    if (error != nullptr) *error = result.error;
    return result.success;
}

} // namespace fc::placeholders
