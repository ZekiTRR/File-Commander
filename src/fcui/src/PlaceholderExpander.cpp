#include "fcui/PlaceholderExpander.h"

#include "fccore/Settings.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <QVector>

#include <algorithm>
#include <optional>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace fc::placeholders {
namespace {

// ---------------------------------------------------------------------------
// Small string/path helpers (pure string operations: panel paths in tests
// and in the app are not required to exist on disk).
// ---------------------------------------------------------------------------

// Exe-local temp template (portable policy: the system temp directory is
// never used for this application's own files).
QString exeTempTemplate(const QString& name)
{
    const QString base = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    QDir().mkpath(base);
    return QDir(base).filePath(name);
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
            return value + u'\\';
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
    QStringList tempFiles;
};

QString createListFile(const QStringList& lines, const TokenSpec& spec, ExpandState& state)
{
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

    QTemporaryFile file(exeTempTemplate(QStringLiteral("fc-placeholder-list.XXXXXX.lst")));
    file.setAutoRemove(false);
    if (!file.open())
    {
        return {};
    }
    file.write(content);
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
        return state.quoteOn ? quoteValue(path) : path;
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
                output += environmentValue(inside.trimmed());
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
                output += environmentValue(envName);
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

struct PreprocessState
{
    bool confirm = false;
    bool aborted = false;
    QString error;
    QStringList tempFiles;
};

bool runShellCapture(const QString& expandedCommand, PreprocessState& state, QString& quotedPath)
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

    QTemporaryFile file(exeTempTemplate(QStringLiteral("fc-placeholder-capture.XXXXXX.txt")));
    file.setAutoRemove(false);
    if (!file.open())
    {
        state.error = QStringLiteral("Failed to create capture temp file");
        return false;
    }
    file.write(captured);
    file.close();
    const QString nativePath = QDir::toNativeSeparators(file.fileName());
    state.tempFiles.append(nativePath);
    quotedPath = quoteValue(nativePath);
    return true;
}

bool preprocessTemplate(const QString& input, const Context& ctx, const LaunchOptions& options,
                        PreprocessState& state, QString& output)
{
    const auto expandCollecting = [&ctx, &state](const QString& part) {
        const ExpansionResult result = expand(part, ctx);
        state.tempFiles.append(result.tempFiles);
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
            if (semi >= 0)
            {
                const QString defaultValue = expandCollecting(content.mid(semi + 1));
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
            QString quotedPath;
            if (!runShellCapture(expandedInner, state, quotedPath))
            {
                state.aborted = true;
                return false;
            }
            output += quotedPath;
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

bool runQProcess(const QString& program, const QStringList& arguments, const QString& workingDirectory,
                 bool waitForExit, QString& errorOut)
{
    if (program.trimmed().isEmpty())
    {
        errorOut = QStringLiteral("Empty program to launch");
        return false;
    }
    if (!waitForExit)
    {
        if (!QProcess::startDetached(program, arguments, workingDirectory))
        {
            errorOut = QStringLiteral("Failed to start \"%1\"").arg(program);
            return false;
        }
        return true;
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
    process.waitForFinished(-1);
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
    {
        errorOut = QStringLiteral("\"%1\" failed (exit code %2)").arg(program).arg(process.exitCode());
        return false;
    }
    return true;
}

bool launchViaShellExecute(const ExpandedInvocation& invocation, bool elevated, bool hidden, bool waitForExit,
                           QString& errorOut)
{
#ifdef Q_OS_WIN
    const std::wstring fileName = invocation.command.toStdWString();
    QStringList quotedArgs;
    for (const QString& arg : invocation.arguments)
    {
        quotedArgs.append(quoteForCommandLine(arg, false));
    }
    const std::wstring parameters = quotedArgs.join(QStringLiteral(" ")).toStdWString();
    const std::wstring directory = invocation.workingDirectory.toStdWString();

    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.lpVerb = elevated ? L"runas" : nullptr;
    info.lpFile = fileName.c_str();
    info.lpParameters = parameters.empty() ? nullptr : parameters.c_str();
    info.lpDirectory = directory.empty() ? nullptr : directory.c_str();
    info.nShow = hidden ? SW_HIDE : SW_SHOWNORMAL;
    if (waitForExit)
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
    if (info.hProcess != nullptr)
    {
        bool ok = true;
        if (waitForExit)
        {
            WaitForSingleObject(info.hProcess, INFINITE);
            DWORD exitCode = 0;
            if (GetExitCodeProcess(info.hProcess, &exitCode) && exitCode != 0)
            {
                errorOut = QStringLiteral("\"%1\" failed (exit code %2)")
                               .arg(invocation.command)
                               .arg(static_cast<qlonglong>(exitCode));
                ok = false;
            }
        }
        CloseHandle(info.hProcess);
        return ok;
    }
    return true;
#else
    Q_UNUSED(elevated);
    Q_UNUSED(hidden);
    errorOut = QStringLiteral("ShellExecute launch is only supported on Windows");
    return runQProcess(invocation.command, invocation.arguments, invocation.workingDirectory, waitForExit, errorOut);
#endif
}

bool launchInTerminal(const ExpandedInvocation& invocation, bool stayOpen, bool waitForExit, QString& errorOut)
{
    const QString words = buildCommandLine(invocation.command, invocation.arguments, false);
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
            wtArgs << comspecPath() << QStringLiteral("/K") << words;
        }
        else
        {
            // Close-after: run the program directly; wt closes when it exits.
            wtArgs << invocation.command;
            wtArgs.append(invocation.arguments);
        }
        return runQProcess(wtExecutable, wtArgs, {}, waitForExit, errorOut);
    }
    return runQProcess(comspecPath(), {stayOpen ? QStringLiteral("/K") : QStringLiteral("/C"), words}, {},
                       waitForExit, errorOut);
}

QString createBatchFile(const QList<ExpandedInvocation>& invocations, QString& errorOut)
{
    QStringList lines;
    lines.append(QStringLiteral("@echo off"));
    lines.append(QStringLiteral("chcp 65001 >nul"));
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
        if (hasDirectory)
        {
            lines.append(QStringLiteral("@popd"));
        }
    }

    QTemporaryFile file(exeTempTemplate(QStringLiteral("fc-placeholder-launch.XXXXXX.bat")));
    file.setAutoRemove(false);
    if (!file.open())
    {
        errorOut = QStringLiteral("Failed to create batch temp file");
        return {};
    }
    const QByteArray content = (lines.join(QStringLiteral("\r\n")) + QStringLiteral("\r\n")).toUtf8();
    file.write(content);
    file.close();
    return QDir::toNativeSeparators(file.fileName());
}

void scheduleFileRemoval(const QString& path, int delayMs)
{
    if (path.isEmpty())
    {
        return;
    }
    if (QCoreApplication::instance() != nullptr)
    {
        // A detached cmd.exe still has to open the .bat; remove it shortly
        // after start instead of racing the process creation.
        QTimer::singleShot(delayMs, QCoreApplication::instance(), [path] { QFile::remove(path); });
    }
    else
    {
        QFile::remove(path);
    }
}

} // namespace

ExpansionResult expand(const QString& text, const Context& ctx)
{
    ExpandState state;
    ExpansionResult result;
    result.text = expandString(text, ctx, state);
    result.tempFiles = state.tempFiles;
    result.confirm = state.confirm;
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

bool launch(const QString& commandTemplate, const QStringList& argumentTemplates, const LaunchOptions& options,
            const Context& ctx, QString* error)
{
    const auto setError = [error](const QString& message) {
        if (error != nullptr)
        {
            *error = message;
        }
    };

    // 1. Pre-process: %? flags, %[prompt], %[message], %<capture>.
    PreprocessState preprocess;
    QString processedCommand;
    QStringList processedArguments;
    QString processedWorkingDirectory;

    const auto abortWithCleanup = [&]() {
        removeFiles(preprocess.tempFiles);
        setError(preprocess.error.isEmpty() ? QStringLiteral("Launch cancelled") : preprocess.error);
        return false;
    };

    if (!preprocessTemplate(commandTemplate, ctx, options, preprocess, processedCommand))
    {
        return abortWithCleanup();
    }
    processedArguments.reserve(argumentTemplates.size());
    for (const QString& argument : argumentTemplates)
    {
        QString processed;
        if (!preprocessTemplate(argument, ctx, options, preprocess, processed))
        {
            return abortWithCleanup();
        }
        processedArguments.append(processed);
    }
    if (!options.workingDirectory.isEmpty())
    {
        if (!preprocessTemplate(options.workingDirectory, ctx, options, preprocess, processedWorkingDirectory))
        {
            return abortWithCleanup();
        }
    }

    QStringList tempFilesToClean = preprocess.tempFiles;

    // 2. Confirmation preview with the group context.
    if (preprocess.confirm)
    {
        QStringList previewTempFiles;
        const auto expandForPreview = [&previewTempFiles](const QString& part, const Context& context) {
            const ExpansionResult result = expand(part, context);
            previewTempFiles.append(result.tempFiles);
            return result.text;
        };
        const QString previewCommand = expandForPreview(processedCommand, ctx).trimmed();
        QStringList previewArguments;
        for (const QString& argument : processedArguments)
        {
            previewArguments.append(expandForPreview(argument, ctx));
        }
        const QString previewLine = buildCommandLine(previewCommand, previewArguments, false);
        removeFiles(previewTempFiles);
        if (QApplication::instance() != nullptr)
        {
            const QMessageBox::StandardButton answer =
                QMessageBox::question(options.parent, QStringLiteral("Confirm"),
                                      QStringLiteral("Run command?\n\n%1").arg(previewLine));
            if (answer != QMessageBox::Yes)
            {
                // DC semantics: declining is a silent success.
                removeFiles(tempFilesToClean);
                return true;
            }
        }
    }

    // 3. Per-file invocations against the active effective file list.
    QStringList allTemplates;
    allTemplates.append(processedCommand);
    allTemplates.append(processedArguments);
    if (!processedWorkingDirectory.isEmpty())
    {
        allTemplates.append(processedWorkingDirectory);
    }
    const QStringList effectiveActive = effectivePaths(activePanel(ctx));
    QList<Context> invocationContexts;
    if (containsPerItemVariables(allTemplates) && !effectiveActive.isEmpty())
    {
        for (const QString& file : effectiveActive)
        {
            Context invocationContext = ctx;
            invocationContext.selectedPaths = QStringList{file};
            invocationContext.cursorPath = file;
            invocationContexts.append(invocationContext);
        }
    }
    else
    {
        invocationContexts.append(ctx);
    }

    // 4. Expand command, arguments and working directory per invocation.
    QList<ExpandedInvocation> invocations;
    for (const Context& invocationContext : invocationContexts)
    {
        ExpandedInvocation invocation;
        const ExpansionResult commandResult = expand(processedCommand, invocationContext);
        tempFilesToClean.append(commandResult.tempFiles);
        invocation.command = commandResult.text.trimmed();
        for (const QString& argument : processedArguments)
        {
            const ExpansionResult argumentResult = expand(argument, invocationContext);
            tempFilesToClean.append(argumentResult.tempFiles);
            invocation.arguments.append(argumentResult.text);
        }
        if (processedWorkingDirectory.isEmpty())
        {
            invocation.workingDirectory = invocationContext.activeDirectory;
        }
        else
        {
            const ExpansionResult directoryResult = expand(processedWorkingDirectory, invocationContext);
            tempFilesToClean.append(directoryResult.tempFiles);
            invocation.workingDirectory = directoryResult.text.isEmpty() ? invocationContext.activeDirectory
                                                                          : directoryResult.text;
        }
        if (!invocation.workingDirectory.isEmpty() && !QFileInfo(invocation.workingDirectory).isDir())
        {
            invocation.workingDirectory.clear();
        }
        invocations.append(invocation);
    }

    QString firstError;
    const auto recordFailure = [&firstError](const QString& message) {
        if (firstError.isEmpty())
        {
            firstError = message;
        }
    };

    bool anyCommand = false;
    for (const ExpandedInvocation& invocation : invocations)
    {
        if (invocation.command.isEmpty())
        {
            recordFailure(QStringLiteral("Empty command after placeholder expansion"));
        }
        else
        {
            anyCommand = true;
        }
    }
    if (!anyCommand)
    {
        removeFiles(tempFilesToClean);
        setError(firstError);
        return false;
    }

    // 5. throughShell: one generated .bat for all invocations.
    if (options.throughShell)
    {
        QString batchError;
        const QString batchPath = createBatchFile(invocations, batchError);
        if (batchPath.isEmpty())
        {
            removeFiles(tempFilesToClean);
            setError(batchError);
            return false;
        }
        QString runError;
        const bool ok = runQProcess(comspecPath(),
                                    {options.closeShell ? QStringLiteral("/C") : QStringLiteral("/K"), batchPath}, {},
                                    options.waitForExit, runError);
        removeFiles(tempFilesToClean);
        if (options.waitForExit)
        {
            QFile::remove(batchPath);
        }
        else
        {
            scheduleFileRemoval(batchPath, 2000);
        }
        if (!ok)
        {
            setError(runError);
            return false;
        }
        return true;
    }

    // 6. Direct launch modes.
    bool allOk = true;
    for (const ExpandedInvocation& invocation : invocations)
    {
        if (invocation.command.isEmpty())
        {
            allOk = false;
            continue;
        }
        QString runError;
        bool ok = true;
        switch (options.runMode)
        {
        case 3: // hidden
            ok = launchViaShellExecute(invocation, false, true, options.waitForExit, runError);
            break;
        case 4: // elevated
            ok = launchViaShellExecute(invocation, true, false, options.waitForExit, runError);
            break;
        case 1: // terminal, stay open
            ok = launchInTerminal(invocation, true, options.waitForExit, runError);
            break;
        case 2: // terminal, close after
            ok = launchInTerminal(invocation, false, options.waitForExit, runError);
            break;
        case 0:
        default:
            ok = runQProcess(invocation.command, invocation.arguments, invocation.workingDirectory,
                             options.waitForExit, runError);
            break;
        }
        if (!ok)
        {
            allOk = false;
            recordFailure(runError);
        }
    }

    // Expansion temp files are removed after the launch attempt (for
    // detached launches this mirrors Double Commander and races the child
    // process opening list/capture files).
    removeFiles(tempFilesToClean);
    if (!allOk)
    {
        setError(firstError.isEmpty() ? QStringLiteral("Launch failed") : firstError);
        return false;
    }
    return true;
}

} // namespace fc::placeholders
