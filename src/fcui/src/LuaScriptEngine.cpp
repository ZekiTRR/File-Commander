#include "fcui/LuaScriptEngine.h"

#include "fccore/Settings.h"

// This is the ONLY translation unit that may include Lua headers:
// Lua types must never leak into the public header above. Lua 5.4 headers
// carry no extern "C" guards, so wrap them explicitly.
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QMimeData>
#include <QProcess>
#include <QPointer>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QUuid>

#include <cstddef>
#include <array>
#include <cstdint>
#include <exception>
#include <limits>
#include <new>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fc::lua {
namespace {

// ---------------------------------------------------------------------------
// Engine state shared by all callbacks of one run
// ---------------------------------------------------------------------------

// Light-userdata registry key under which the owning lua_State keeps a
// pointer to its (heap-allocated, by-value copy of the) ScriptContext.
const char contextRegistryKey = 0;
const char runRegistryKey = 0;
thread_local int eventPumpDepth = 0;

struct RunState;

struct ProgressState
{
    std::shared_ptr<ProgressCallbacks> callbacks;
    RunState* run = nullptr;
    bool closed = false;

    void close();
    ~ProgressState();
};

struct RunState
{
    QString scriptDirectory;
    QStringList cleanupFailures;
    std::vector<std::weak_ptr<ProgressState>> progress;
    QElapsedTimer eventTimer;
};

void ProgressState::close()
{
    if (closed)
        return;
    closed = true;
    if (!callbacks || !callbacks->close)
        return;
    try
    {
        callbacks->close();
    }
    catch (const std::exception& error)
    {
        if (run)
            run->cleanupFailures.append(QString::fromUtf8(error.what()));
        throw;
    }
    catch (...)
    {
        if (run)
            run->cleanupFailures.append(QStringLiteral("Progress close callback failed"));
        throw;
    }
}

ProgressState::~ProgressState()
{
    try { close(); } catch (...) { /* Failure is recorded in the owning runner. */ }
}

RunState* luaRun(lua_State* L)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &runRegistryKey);
    auto* run = static_cast<RunState*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return run;
}

void pumpScriptEvents(lua_State* L, bool force = false)
{
    RunState* run = luaRun(L);
    if (!run || eventPumpDepth != 0 || (!force && run->eventTimer.elapsed() < 25))
        return;
    struct PumpGuard
    {
        PumpGuard() { ++eventPumpDepth; }
        ~PumpGuard() { --eventPumpDepth; }
    } guard;
    QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents, 5);
    // Progress Cancel is a user-input event. Let it through while progress
    // exists; the runner rejects script reentry throughout this event pump.
    for (const auto& weak : run->progress)
    {
        if (const auto progress = weak.lock(); progress && !progress->closed)
        {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            break;
        }
    }
    run->eventTimer.restart();
}

// Reentrancy guard: thread_local so nested runs triggered from host
// callbacks (DC.ExecuteCommand) are counted per thread. At most
// kMaxScriptDepth runs may be active at once.
thread_local int scriptRecursionDepth = 0;
constexpr int kMaxScriptDepth = 4;

struct ScriptDepthGuard
{
    ScriptDepthGuard() { ++scriptRecursionDepth; }
    ~ScriptDepthGuard() { --scriptRecursionDepth; }

    ScriptDepthGuard(const ScriptDepthGuard&) = delete;
    ScriptDepthGuard& operator=(const ScriptDepthGuard&) = delete;
};

ScriptContext* luaContext(lua_State* L)
{
    lua_pushlightuserdata(L, const_cast<char*>(&contextRegistryKey));
    lua_gettable(L, LUA_REGISTRYINDEX);
    auto* context = static_cast<ScriptContext*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return context;
}

QWidget* dialogParentOf(lua_State* L)
{
    ScriptContext* context = luaContext(L);
    return context != nullptr ? context->dialogParent : nullptr;
}

// ---------------------------------------------------------------------------
// Small Lua <-> Qt conversion helpers
// ---------------------------------------------------------------------------

QString checkQString(lua_State* L, int index)
{
    const char* text = luaL_checkstring(L, index);
    return QString::fromUtf8(text != nullptr ? text : "");
}

QString optQString(lua_State* L, int index, const QString& defaultValue)
{
    if (lua_isnoneornil(L, index))
        return defaultValue;
    const char* text = luaL_checkstring(L, index);
    return QString::fromUtf8(text != nullptr ? text : "");
}

int pushQString(lua_State* L, const QString& value)
{
    const QByteArray utf8 = value.toUtf8();
    lua_pushlstring(L, utf8.constData(), static_cast<std::size_t>(utf8.size()));
    return 1;
}

int pushBool(lua_State* L, bool value)
{
    lua_pushboolean(L, value ? 1 : 0);
    return 1;
}

bool optBool(lua_State* L, int index, bool defaultValue)
{
    if (lua_isnoneornil(L, index))
        return defaultValue;
    return lua_toboolean(L, index) != 0;
}

// ---------------------------------------------------------------------------
// Pascal-style path helpers (SysUtils.ExtractFile*)
// Paths are split on both '/' and '\' and rebuilt with '\' separators,
// matching the Windows paths DC scripts expect.
// ---------------------------------------------------------------------------

QString normalizedPath(const QString& path)
{
    QString result = path;
    result.replace(QLatin1Char('/'), QLatin1Char('\\'));
    return result;
}

// Directory part including a trailing '\' (empty when there is no
// directory part). ExtractFilePath and ExtractFileDir both use this:
// DC scripts treat both as "the directory, ready to concatenate with a
// file name", so both keep the trailing delimiter per the v1 API spec.
QString extractFilePathNative(const QString& path)
{
    const QString normalized = normalizedPath(path);
    const int slash = normalized.lastIndexOf(QLatin1Char('\\'));
    if (slash >= 0)
        return normalized.left(slash + 1);
    // Drive-relative path such as "C:file.txt": the directory part is
    // the drive itself.
    if (normalized.size() > 2 && normalized.at(1) == QLatin1Char(':'))
        return normalized.left(2);
    return QString{};
}

QString extractFileNameNative(const QString& path)
{
    const QString normalized = normalizedPath(path);
    const int slash = normalized.lastIndexOf(QLatin1Char('\\'));
    if (slash >= 0)
        return normalized.mid(slash + 1);
    if (normalized.size() > 2 && normalized.at(1) == QLatin1Char(':'))
        return normalized.mid(2);
    return normalized;
}

// Pascal ExtractFileExt: everything from the last dot of the file name
// part (including the dot), or "" when the file name has no dot. A dot
// in a directory component never counts. Pascal scans back from the end
// of the name, so a leading dot (".gitignore") yields the whole name.
QString extractFileExtNative(const QString& path)
{
    const QString name = extractFileNameNative(path);
    const int dot = name.lastIndexOf(QLatin1Char('.'));
    return dot >= 0 ? name.mid(dot) : QString{};
}

// Pascal ExtractFileDrive: "C:" for drive paths, "\\server\share" for
// UNC paths, "" for relative paths without a drive.
QString extractFileDriveNative(const QString& path)
{
    const QString normalized = normalizedPath(path);
    if (normalized.startsWith(QStringLiteral("\\\\")))
    {
        const QStringList parts = normalized.split(QLatin1Char('\\'), Qt::SkipEmptyParts);
        if (parts.size() >= 2)
            return QStringLiteral("\\\\") + parts.at(0) + QLatin1Char('\\') + parts.at(1);
        return QStringLiteral("\\\\");
    }
    if (normalized.size() >= 2 && normalized.at(1) == QLatin1Char(':')
        && normalized.at(0).isLetter())
        return normalized.left(2);
    return QString{};
}

QString nativeCleanPath(const QString& path)
{
    return QDir::toNativeSeparators(QDir::cleanPath(QDir::fromNativeSeparators(path)));
}

// ---------------------------------------------------------------------------
// Environment expansion helpers (SysUtils.ExpandEnv)
// ---------------------------------------------------------------------------

bool isEnvVarNameChar(QChar ch)
{
    return ch.isLetterOrNumber() || ch == QLatin1Char('_');
}

void replaceCaseInsensitiveAll(QString& text, const QString& token, const QString& replacement)
{
    int index = text.indexOf(token, 0, Qt::CaseInsensitive);
    while (index >= 0)
    {
        text.replace(index, token.size(), replacement);
        index = text.indexOf(token, index + replacement.size(), Qt::CaseInsensitive);
    }
}

// Expands %VAR% (Windows style: an unset variable is left untouched,
// exactly like ExpandEnvironmentStrings) and $[VAR] (Salamander style:
// an unset variable expands to empty).
QString expandEnvironmentVariables(const QString& text)
{
    QString result;
    result.reserve(text.size());

    int i = 0;
    while (i < text.size())
    {
        const QChar ch = text.at(i);

        // $[VAR]
        if (ch == QLatin1Char('$') && i + 1 < text.size() && text.at(i + 1) == QLatin1Char('['))
        {
            const int close = text.indexOf(QLatin1Char(']'), i + 2);
            if (close > i + 2)
            {
                const QByteArray name = text.mid(i + 2, close - (i + 2)).trimmed().toUtf8();
                if (!name.isEmpty() && qEnvironmentVariableIsSet(name.constData()))
                    result += qEnvironmentVariable(name.constData());
                i = close + 1;
                continue;
            }
            // No closing ']' (or empty name): fall through, copy literally.
        }

        // %VAR%
        if (ch == QLatin1Char('%'))
        {
            const int close = text.indexOf(QLatin1Char('%'), i + 1);
            if (close > i + 1)
            {
                const QString nameText = text.mid(i + 1, close - (i + 1));
                bool valid = true;
                for (const QChar nameChar : nameText)
                {
                    if (!isEnvVarNameChar(nameChar))
                    {
                        valid = false;
                        break;
                    }
                }
                if (valid)
                {
                    const QByteArray name = nameText.toUtf8();
                    if (qEnvironmentVariableIsSet(name.constData()))
                        result += qEnvironmentVariable(name.constData());
                    else
                        result += text.mid(i, close - i + 1); // leave %VAR% untouched
                    i = close + 1;
                    continue;
                }
            }
            // Lone '%' or "%%": copy one '%' and move on ("%%" -> "%"
            // happens naturally on the next iteration start).
            if (close == i + 1)
            {
                result += QLatin1Char('%');
                i += 2;
                continue;
            }
        }

        result += ch;
        ++i;
    }
    return result;
}

// DC's ReplaceEnvVars(special=true): the four Total Commander variables
// are substituted against this executable before the generic pass, so a
// real environment variable of the same name cannot shadow them.
QString expandSpecialEnvironmentVariables(const QString& text)
{
    const QString appDir = QDir::toNativeSeparators(QCoreApplication::applicationDirPath());
    const QString appExe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    const QString appIni = QDir::toNativeSeparators(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("FileCommander.ini")));
    const QString appDrive = extractFileDriveNative(appDir);

    QString result = text;
    replaceCaseInsensitiveAll(result, QStringLiteral("%COMMANDER_EXE%"), appExe);
    replaceCaseInsensitiveAll(result, QStringLiteral("%COMMANDER_INI%"), appIni);
    replaceCaseInsensitiveAll(result, QStringLiteral("%COMMANDER_PATH%"), appDir);
    replaceCaseInsensitiveAll(result, QStringLiteral("%COMMANDER_DRIVE%"), appDrive);
    return expandEnvironmentVariables(result);
}

// ---------------------------------------------------------------------------
// Wildcard mask helpers (SysUtils.MatchesMask / MatchesMaskList)
// The optional options integer carries DC's TMaskOptions bits; bit 0 is
// moCaseSensitive. DC's default (no options) matches case-insensitively.
// ---------------------------------------------------------------------------

int maskOptionsArg(lua_State* L, int index)
{
    return lua_isnumber(L, index) ? static_cast<int>(lua_tointeger(L, index)) : 0;
}

bool matchesWildcard(const QString& name, const QString& mask, int options)
{
    const QRegularExpression::PatternOptions regexOptions =
        (options & 1) != 0 ? QRegularExpression::PatternOptions{}
                           : QRegularExpression::PatternOption::CaseInsensitiveOption;
    const QString pattern = QRegularExpression::anchoredPattern(
        QRegularExpression::wildcardToRegularExpression(mask));
    const QRegularExpression expression(pattern, regexOptions);
    return expression.isValid() && expression.match(name).hasMatch();
}

// ---------------------------------------------------------------------------
// DC table
// ---------------------------------------------------------------------------

int dcLogWrite(lua_State* L)
{
    const QString text = checkQString(L, 1);
    // DC also accepts (text[, type[, force[, logFile]]]); the host log
    // sink takes plain text in v1, the extra arguments are ignored.
    ScriptContext* context = luaContext(L);
    if (context != nullptr && context->logWrite)
        context->logWrite(text);
    return 0;
}

int dcCurrentPanel(lua_State* L)
{
    ScriptContext* context = luaContext(L);
    // Always fetched BEFORE an optional switch: DC.CurrentPanel(n)
    // returns the previously active panel, like DC itself.
    const int previous = (context != nullptr && context->currentPanelIndex)
        ? context->currentPanelIndex()
        : -1;
    if (!lua_isnoneornil(L, 1))
    {
        const int requested = static_cast<int>(luaL_checkinteger(L, 1));
        if (context != nullptr && context->setCurrentPanel)
            static_cast<void>(context->setCurrentPanel(requested));
    }
    lua_pushinteger(L, static_cast<lua_Integer>(previous));
    return 1;
}

int dcExecuteCommand(lua_State* L)
{
    ScriptContext* context = luaContext(L);
    if (context == nullptr || !context->executeCommand || lua_gettop(L) < 1)
        return pushBool(L, false);

    const QString command = checkQString(L, 1);
    QStringList arguments;
    for (int i = 2; i <= lua_gettop(L); ++i)
        arguments.append(checkQString(L, i));

    return pushBool(L, context->executeCommand(command, arguments));
}

int dcExpandVar(lua_State* L)
{
    const QString text = checkQString(L, 1);
    ScriptContext* context = luaContext(L);
    if (context != nullptr && context->expandVar)
        return pushQString(L, context->expandVar(text));
    return pushQString(L, text);
}

// Persistent per-key string stash (Settings key "luaStash/<key>"), for
// DC scripts that carry state between invocations.
int dcStashSet(lua_State* L)
{
    const QString key = checkQString(L, 1);
    const QString value = checkQString(L, 2);
    Settings::instance().setValue(QStringLiteral("luaStash/%1").arg(key), value);
    return pushBool(L, true);
}

int dcStashGet(lua_State* L)
{
    const QString key = checkQString(L, 1);
    const QVariant value = Settings::instance().value(QStringLiteral("luaStash/%1").arg(key));
    if (!value.isValid())
    {
        lua_pushnil(L);
        return 1;
    }
    return pushQString(L, value.toString());
}

int dcGoToFile(lua_State* L)
{
    const QString path = checkQString(L, 1);
    const bool active = optBool(L, 2, true);
    ScriptContext* context = luaContext(L);
    if (context != nullptr && context->goToFile)
        static_cast<void>(context->goToFile(path, active));
    return 0; // DC.GoToFile returns nil
}

// Pushes a 1-based Lua string array with the given values.
int pushStringTable(lua_State* L, const QStringList& values)
{
    lua_createtable(L, static_cast<int>(values.size()), 0);
    for (int i = 0; i < values.size(); ++i)
    {
        const QByteArray utf8 = values.at(i).toUtf8();
        lua_pushlstring(L, utf8.constData(), static_cast<std::size_t>(utf8.size()));
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

int dcGetPanelPath(lua_State* L)
{
    const bool active = optBool(L, 1, true);
    ScriptContext* context = luaContext(L);
    if (context != nullptr && context->panelPath)
        return pushQString(L, context->panelPath(active));
    return pushQString(L, QString{});
}

int dcGetActivePanelPath(lua_State* L)
{
    Q_UNUSED(L);
    ScriptContext* context = luaContext(L);
    if (context != nullptr && context->panelPath)
        return pushQString(L, context->panelPath(true));
    return pushQString(L, QString{});
}

int dcGetInactivePanelPath(lua_State* L)
{
    Q_UNUSED(L);
    ScriptContext* context = luaContext(L);
    if (context != nullptr && context->panelPath)
        return pushQString(L, context->panelPath(false));
    return pushQString(L, QString{});
}

int dcGetSelectedFiles(lua_State* L)
{
    const bool active = optBool(L, 1, true);
    ScriptContext* context = luaContext(L);
    if (context != nullptr && context->selectedFiles)
        return pushStringTable(L, context->selectedFiles(active));
    return pushStringTable(L, QStringList{});
}

int dcGetCursorFile(lua_State* L)
{
    const bool active = optBool(L, 1, true);
    ScriptContext* context = luaContext(L);
    if (context != nullptr && context->cursorFile)
        return pushQString(L, context->cursorFile(active));
    return pushQString(L, QString{});
}

// ---------------------------------------------------------------------------
// SysUtils table: sleep / file system probes
// ---------------------------------------------------------------------------

int sysSleep(lua_State* L)
{
    const qint64 ms = static_cast<qint64>(luaL_optinteger(L, 1, 0));
    if (ms > 0)
        QThread::msleep(static_cast<unsigned long>(ms));
    return 0;
}

int sysFileExists(lua_State* L)
{
    const QFileInfo info(checkQString(L, 1));
    // Pascal FileExists is false for directories.
    return pushBool(L, info.exists() && !info.isDir());
}

int sysDirectoryExists(lua_State* L)
{
    const QFileInfo info(checkQString(L, 1));
    return pushBool(L, info.isDir());
}

int sysCreateDirectory(lua_State* L)
{
    const QString path = checkQString(L, 1);
    if (path.isEmpty())
        return pushBool(L, false);
    return pushBool(L, QDir().mkpath(path));
}

int sysRemoveDirectory(lua_State* L)
{
    const QString path = checkQString(L, 1);
    const QFileInfo info(path);
    if (!info.exists())
        return pushBool(L, true); // already absent: success, like DC
    if (!info.isDir())
        return pushBool(L, false);
    return pushBool(L, QDir(path).removeRecursively());
}

// Pascal fa* attribute bits from QFileInfo:
//   0x20 (faArchive)   regular file
//   0x10 (faDirectory) directory
//   0x01 (faReadOnly)  not writable
//   0x02 (faHidden)    hidden file
// A path that does not exist yields 0 (no attributes set).
int pascalAttrOf(const QFileInfo& info)
{
    int attributes = 0;
    if (info.exists())
    {
        if (info.isFile())
            attributes |= 0x20;
        if (info.isDir())
            attributes |= 0x10;
        if (!info.isWritable())
            attributes |= 0x01;
        if (info.isHidden())
            attributes |= 0x02;
    }
    return attributes;
}

int sysFileGetAttr(lua_State* L)
{
    lua_pushinteger(L, static_cast<lua_Integer>(pascalAttrOf(QFileInfo(checkQString(L, 1)))));
    return 1;
}

int sysGetTickCount(lua_State* L)
{
    lua_pushinteger(L, static_cast<lua_Integer>(QDateTime::currentMSecsSinceEpoch()));
    return 1;
}

int sysChar(lua_State* L)
{
    QString result;
    for (int i = 1; i <= lua_gettop(L); ++i)
    {
        const auto codePoint = static_cast<std::uint32_t>(luaL_checkinteger(L, i));
        if (codePoint <= 0x10FFFF && !(codePoint >= 0xD800 && codePoint <= 0xDFFF))
        {
            result.append(QString::fromUcs4(&codePoint, 1));
        }
        else
        {
            result.append(QChar::ReplacementCharacter);
        }
    }
    return pushQString(L, result);
}

// ---------------------------------------------------------------------------
// SysUtils.FindFirst / FindNext / FindClose (Pascal-style directory search)
// ---------------------------------------------------------------------------

struct FindHandle
{
    QList<QFileInfo> entries;
    qsizetype index = 0;
    bool closed = false;
};

struct FindHandleUserdata
{
    bool constructed = false;
    alignas(FindHandle) std::byte storage[sizeof(FindHandle)];

    FindHandle* handle() { return std::launder(reinterpret_cast<FindHandle*>(storage)); }
};

constexpr const char* findHandleMetatable = "FCFindHandle";

int findHandleGc(lua_State* L)
{
    auto* userdata = static_cast<FindHandleUserdata*>(lua_touserdata(L, 1));
    if (userdata != nullptr && userdata->constructed)
    {
        userdata->constructed = false;
        FindHandle* handle = userdata->handle();
        handle->closed = true;
        std::destroy_at(handle);
    }
    return 0;
}

FindHandle* checkFindHandle(lua_State* L, int index)
{
    auto* userdata = static_cast<FindHandleUserdata*>(luaL_checkudata(L, index, findHandleMetatable));
    if (userdata == nullptr || !userdata->constructed)
    {
        luaL_error(L, "closed FindHandle userdata");
        return nullptr;
    }
    return userdata->handle();
}

int pushFindEntry(lua_State* L, const QFileInfo& info)
{
    lua_newtable(L);
    lua_pushstring(L, info.fileName().toUtf8().constData());
    lua_setfield(L, -2, "Name");
    lua_pushstring(L, QDir::toNativeSeparators(info.absoluteFilePath()).toUtf8().constData());
    lua_setfield(L, -2, "Path");
    lua_pushinteger(L, static_cast<lua_Integer>(info.isDir() ? 0 : info.size()));
    lua_setfield(L, -2, "Size");
    lua_pushinteger(L, static_cast<lua_Integer>(pascalAttrOf(info)));
    lua_setfield(L, -2, "Attr");
    lua_pushinteger(L, static_cast<lua_Integer>(info.lastModified().toSecsSinceEpoch()));
    lua_setfield(L, -2, "Time");
    return 1;
}

int sysFindFirst(lua_State* L)
{
    const QString pattern = checkQString(L, 1);
    const int attr = lua_isnoneornil(L, 2) ? 63 : static_cast<int>(luaL_checkinteger(L, 2));
    const QFileInfo patternInfo(pattern);
    const QString dirPart = patternInfo.path();
    const QString mask = patternInfo.fileName();
    QDir dir(dirPart.isEmpty() ? QStringLiteral(".") : dirPart);
    if (!dir.exists())
    {
        lua_pushnil(L);
        return 1;
    }

    const bool wantFiles = attr == 63 || attr == 0 || (attr & 0x20) != 0;
    const bool wantDirs = attr == 63 || attr == 0 || (attr & 0x10) != 0;
    const bool includeHidden = attr == 63 || (attr & 0x02) != 0;
    QDir::Filters filters = QDir::AllEntries | QDir::NoDotAndDotDot;
    if (includeHidden)
    {
        filters |= QDir::Hidden | QDir::System;
    }
    if (!mask.isEmpty())
    {
        dir.setNameFilters({mask});
    }
    QList<QFileInfo> entries;
    for (const QFileInfo& info : dir.entryInfoList(filters, QDir::Name))
    {
        if (info.isDir() && !wantDirs)
        {
            continue;
        }
        if (info.isFile() && !wantFiles)
        {
            continue;
        }
        entries.append(info);
    }
    if (entries.isEmpty())
    {
        lua_pushnil(L);
        return 1;
    }

    if (luaL_newmetatable(L, findHandleMetatable))
    {
        lua_pushcfunction(L, findHandleGc);
        lua_setfield(L, -2, "__gc");
    }
    lua_pop(L, 1); // metatable (re-fetched below by name for the instance)

    auto* userdata = static_cast<FindHandleUserdata*>(lua_newuserdatauv(L, sizeof(FindHandleUserdata), 0));
    new (userdata) FindHandleUserdata{};
    new (userdata->storage) FindHandle{std::move(entries), 0, false};
    userdata->constructed = true;
    luaL_getmetatable(L, findHandleMetatable);
    lua_setmetatable(L, -2);
    return 1;
}

int sysFindNext(lua_State* L)
{
    FindHandle* handle = checkFindHandle(L, 1);
    if (handle->closed || handle->index >= handle->entries.size())
    {
        lua_pushnil(L);
        return 1;
    }
    return pushFindEntry(L, handle->entries.at(static_cast<std::size_t>(handle->index++)));
}

int sysFindClose(lua_State* L)
{
    FindHandle* handle = checkFindHandle(L, 1);
    handle->closed = true;
    handle->entries.clear();
    return pushBool(L, true);
}

// ---------------------------------------------------------------------------
// SysUtils table: path decomposition / joining
// ---------------------------------------------------------------------------

int sysExtractFilePath(lua_State* L)
{
    return pushQString(L, extractFilePathNative(checkQString(L, 1)));
}

int sysExtractFileDir(lua_State* L)
{
    // Same trailing-'\' directory form as ExtractFilePath (see helper).
    return pushQString(L, extractFilePathNative(checkQString(L, 1)));
}

int sysExtractFileName(lua_State* L)
{
    return pushQString(L, extractFileNameNative(checkQString(L, 1)));
}

int sysExtractFileExt(lua_State* L)
{
    return pushQString(L, extractFileExtNative(checkQString(L, 1)));
}

int sysExtractFileDrive(lua_State* L)
{
    return pushQString(L, extractFileDriveNative(checkQString(L, 1)));
}

int sysGetAbsolutePath(lua_State* L)
{
    const QString fileName = checkQString(L, 1);
    const QString baseDir = checkQString(L, 2);
    const QString joined = QFileInfo(fileName).isAbsolute()
        ? fileName
        : QDir(baseDir).filePath(fileName);
    return pushQString(L, nativeCleanPath(joined));
}

int sysGetRelativePath(lua_State* L)
{
    const QString fileName = checkQString(L, 1);
    const QString baseDir = checkQString(L, 2);
    const QString relative = QDir(baseDir).relativeFilePath(fileName);
    return pushQString(L, nativeCleanPath(relative));
}

// ---------------------------------------------------------------------------
// SysUtils table: masks
// ---------------------------------------------------------------------------

int sysMatchesMask(lua_State* L)
{
    const QString name = checkQString(L, 1);
    const QString mask = checkQString(L, 2);
    return pushBool(L, matchesWildcard(name, mask, maskOptionsArg(L, 3)));
}

int sysMatchesMaskList(lua_State* L)
{
    const QString name = checkQString(L, 1);
    const QString list = checkQString(L, 2);
    // DC signature: MatchesMaskList(name, list[, separator[, options]]).
    const QString separator = lua_isstring(L, 3) ? checkQString(L, 3) : QStringLiteral(";");
    const int options = maskOptionsArg(L, 4);

    QStringList masks;
    if (separator.isEmpty())
        masks.append(list);
    else
        masks = list.split(separator, Qt::KeepEmptyParts);

    for (const QString& mask : masks)
    {
        const QString trimmed = mask.trimmed();
        if (!trimmed.isEmpty() && matchesWildcard(name, trimmed, options))
            return pushBool(L, true);
    }
    return pushBool(L, false);
}

// ---------------------------------------------------------------------------
// SysUtils table: process execution / quoting / environment / temp names
// ---------------------------------------------------------------------------

int sysExecute(lua_State* L)
{
    const QString commandLine = optQString(L, 1, QString{});
    if (commandLine.trimmed().isEmpty())
        return pushBool(L, false);
    const QStringList parts = QProcess::splitCommand(commandLine);
    if (parts.isEmpty())
        return pushBool(L, false);
    return pushBool(L, QProcess::startDetached(parts.first(), parts.mid(1)));
}

int sysRunCommand(lua_State* L)
{
    if (lua_gettop(L) < 1)
        return pushBool(L, false);

    const QString program = checkQString(L, 1);
    if (program.isEmpty())
        return pushBool(L, false);
    QStringList arguments;
    for (int i = 2; i <= lua_gettop(L); ++i)
        arguments.append(checkQString(L, i));

    QProcess process;
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start(program, arguments);
    if (!process.waitForStarted(-1) || !process.waitForFinished(-1))
        return pushBool(L, false);

    const bool success = process.exitStatus() == QProcess::NormalExit
        && process.exitCode() == 0;
    if (!success)
        return pushBool(L, false);

    lua_pushboolean(L, 1);
    pushQString(L, QString::fromUtf8(process.readAllStandardOutput()));
    return 2;
}

// Reads a Lua array table of strings at `index` (nil/missing yields an
// empty list; non-string entries become empty strings).
QStringList readStringListTable(lua_State* L, int index)
{
    QStringList values;
    if (lua_isnoneornil(L, index) || !lua_istable(L, index))
        return values;
    const lua_Integer count = luaL_len(L, index);
    for (lua_Integer i = 1; i <= count; ++i)
    {
        lua_rawgeti(L, index, i);
        if (lua_isstring(L, -1))
        {
            const char* text = lua_tostring(L, -1);
            values.append(QString::fromUtf8(text != nullptr ? text : ""));
        }
        else
        {
            values.append(QString{});
        }
        lua_pop(L, 1);
    }
    return values;
}

// SysUtils.StartProcess(program[, argsTable[, workingDirectory]]):
// like SysUtils.Execute but with an argument table and a working
// directory; the process is detached (not waited for).
int sysStartProcess(lua_State* L)
{
    const QString program = checkQString(L, 1);
    if (program.isEmpty())
        return pushBool(L, false);
    const QStringList arguments = readStringListTable(L, 2);
    const QString workingDirectory = optQString(L, 3, QString{});
    return pushBool(L, QProcess::startDetached(program, arguments, workingDirectory));
}

// SysUtils.RunCommandEx(program[, argsTable[, workingDirectory]]):
// synchronous external process with full output capture; returns
// (success, exitCode, stdout, stderr). Unlike RunCommand it also
// reports the exit code and stderr and accepts a working directory.
int sysRunCommandEx(lua_State* L)
{
    const QString program = checkQString(L, 1);
    if (program.isEmpty())
    {
        lua_pushboolean(L, 0);
        lua_pushinteger(L, -1);
        pushQString(L, QString{});
        pushQString(L, QString{});
        return 4;
    }
    const QStringList arguments = readStringListTable(L, 2);
    const QString workingDirectory = optQString(L, 3, QString{});

    QProcess process;
    process.setProcessChannelMode(QProcess::SeparateChannels);
    if (!workingDirectory.isEmpty())
        process.setWorkingDirectory(workingDirectory);
    process.start(program, arguments);
    if (!process.waitForStarted(-1))
    {
        lua_pushboolean(L, 0);
        lua_pushinteger(L, -1);
        pushQString(L, QString{});
        pushQString(L, process.errorString());
        return 4;
    }
    if (!process.waitForFinished(-1))
    {
        lua_pushboolean(L, 0);
        lua_pushinteger(L, -1);
        pushQString(L, QString::fromUtf8(process.readAllStandardOutput()));
        pushQString(L, QString::fromUtf8(process.readAllStandardError()));
        return 4;
    }

    const bool success = process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    lua_pushboolean(L, success ? 1 : 0);
    lua_pushinteger(L, static_cast<lua_Integer>(
                           process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1));
    pushQString(L, QString::fromUtf8(process.readAllStandardOutput()));
    pushQString(L, QString::fromUtf8(process.readAllStandardError()));
    return 4;
}

int sysExpandEnv(lua_State* L)
{
    const QString text = checkQString(L, 1);
    // DC only honours a genuine boolean second argument.
    const bool special = lua_isboolean(L, 2) && lua_toboolean(L, 2) != 0;
    if (special)
        return pushQString(L, expandSpecialEnvironmentVariables(text));
    return pushQString(L, expandEnvironmentVariables(text));
}

int sysEscapeStr(lua_State* L)
{
    // DC's QuoteStr style adapted to double quotes: wrap in '"' and
    // double every embedded '"' (SQL-style), e.g. a"b -> "a""b".
    QString escaped = checkQString(L, 1);
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return pushQString(L, QLatin1Char('"') + escaped + QLatin1Char('"'));
}

int sysGetTempName(lua_State* L)
{
    Q_UNUSED(L);
    // A unique, not-yet-existing path below the temp directory (the
    // script creates whatever lives there). No directory is created.
    // Exe-local temp only (portable policy); the directory is created here
    // because scripts may use the returned path immediately.
    const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
    QDir().mkpath(tempBase);
    QString path;
    do {
        const QString name = QStringLiteral("fc-lua-%1")
            .arg(QUuid::createUuid().toString(QUuid::StringFormat::WithoutBraces));
        path = QDir(tempBase).filePath(name);
    } while (QFileInfo::exists(path));
    return pushQString(L, QDir::toNativeSeparators(path));
}

// ---------------------------------------------------------------------------
// Dialogs table
// ---------------------------------------------------------------------------

// Win32 message-box ID codes returned to Lua.
constexpr int idOk = 1;
constexpr int idCancel = 2;
constexpr int idAbort = 3;
constexpr int idRetry = 4;
constexpr int idIgnore = 5;
constexpr int idYes = 6;
constexpr int idNo = 7;

int win32IdForStandardButton(QMessageBox::StandardButton button)
{
    switch (button)
    {
        case QMessageBox::Ok: return idOk;
        case QMessageBox::Cancel: return idCancel;
        case QMessageBox::Abort: return idAbort;
        case QMessageBox::Retry: return idRetry;
        case QMessageBox::Ignore: return idIgnore;
        case QMessageBox::Yes: return idYes;
        case QMessageBox::No: return idNo;
        default: return 0;
    }
}

int dialogsMessageBox(lua_State* L)
{
    const QString text = checkQString(L, 1);
    const QString caption = optQString(L, 2, QString{});
    const int flags = static_cast<int>(luaL_optinteger(L, 3, 0));

    // Win32 MB_* button type lives in bits 0..3; unknown values fall
    // back to a plain OK box. MB_CANCELTRYCONTINUE (6) has no Qt
    // Try/Continue buttons, so Try Again maps to Retry (approximation).
    QList<QMessageBox::StandardButton> ordered;
    switch (flags & 0x0F)
    {
        case 1: ordered = {QMessageBox::Ok, QMessageBox::Cancel}; break;
        case 2: ordered = {QMessageBox::Abort, QMessageBox::Retry, QMessageBox::Ignore}; break;
        case 3: ordered = {QMessageBox::Yes, QMessageBox::No, QMessageBox::Cancel}; break;
        case 4: ordered = {QMessageBox::Yes, QMessageBox::No}; break;
        case 5: ordered = {QMessageBox::Retry, QMessageBox::Cancel}; break;
        case 6: ordered = {QMessageBox::Retry, QMessageBox::Cancel}; break;
        case 0:
        default: ordered = {QMessageBox::Ok}; break;
    }

    // Win32 icon bits 4..6 (mask 0xF0).
    QMessageBox::Icon icon = QMessageBox::NoIcon;
    switch (flags & 0xF0)
    {
        case 0x10: icon = QMessageBox::Critical; break;  // MB_ICONHAND/STOP/ERROR
        case 0x20: icon = QMessageBox::Question; break;  // MB_ICONQUESTION
        case 0x30: icon = QMessageBox::Warning; break;   // MB_ICONEXCLAMATION/WARNING
        case 0x40: icon = QMessageBox::Information; break; // MB_ICONASTERISK/INFORMATION
        default: break;
    }

    QMessageBox::StandardButtons buttons = QMessageBox::NoButton;
    for (const QMessageBox::StandardButton button : ordered)
        buttons |= button;

    QMessageBox box(icon, caption, text, buttons, dialogParentOf(L));
    // MB_DEFBUTTON1/2/3/4 occupy bits 8..10 and pick the default button.
    const int defaultIndex = (flags & 0x300) >> 8;
    if (!ordered.isEmpty())
        box.setDefaultButton(ordered.at(qMin(defaultIndex, ordered.size() - 1)));

    const int clicked = box.exec();
    lua_pushinteger(
        L, static_cast<lua_Integer>(win32IdForStandardButton(static_cast<QMessageBox::StandardButton>(clicked))));
    return 1;
}

int dialogsInputQuery(lua_State* L)
{
    const QString caption = checkQString(L, 1);
    const QString prompt = checkQString(L, 2);
    // DC passes lua_toboolean(arg3) straight through: missing/nil is false.
    const bool maskInput = lua_toboolean(L, 3) != 0;
    const QString defaultValue = optQString(L, 4, QString{});

    bool accepted = false;
    const QString value = QInputDialog::getText(
        dialogParentOf(L), caption, prompt,
        maskInput ? QLineEdit::Password : QLineEdit::Normal,
        defaultValue, &accepted);
    if (!accepted)
        return pushBool(L, false);

    lua_pushboolean(L, 1);
    pushQString(L, value);
    return 2;
}

int dialogsInputListBox(lua_State* L)
{
    if (lua_gettop(L) < 3 || !lua_istable(L, 3))
    {
        lua_pushnil(L);
        return 1;
    }

    const QString caption = optQString(L, 1, QString{});
    const QString prompt = optQString(L, 2, QString{});

    // luaL_len pushes the length, converts it and pops it again.
    const lua_Integer count = luaL_len(L, 3);

    QStringList items;
    for (lua_Integer i = 1; i <= count; ++i)
    {
        lua_rawgeti(L, 3, i);
        items.append(checkQString(L, -1));
        lua_pop(L, 1);
    }

    const QString defaultValue = optQString(L, 4, QString{});
    int current = items.indexOf(defaultValue);
    if (current < 0)
        current = 0;

    bool accepted = false;
    const QString value = QInputDialog::getItem(
        dialogParentOf(L), caption, prompt, items, current, false, &accepted);
    if (!accepted)
    {
        lua_pushnil(L);
        return 1;
    }

    pushQString(L, value);
    // getItem returns text only; with duplicate entries the first match
    // wins (acceptable for the v1 list box).
    lua_pushinteger(L, static_cast<lua_Integer>(items.indexOf(value) + 1));
    return 2;
}

// ---------------------------------------------------------------------------
// Clipbrd table
// ---------------------------------------------------------------------------

QClipboard* clipboardOrNull()
{
    return QGuiApplication::clipboard();
}

int clipbrdClear(lua_State* L)
{
    Q_UNUSED(L);
    if (QClipboard* clipboard = clipboardOrNull())
        clipboard->clear();
    return 0;
}

int clipbrdGetAsText(lua_State* L)
{
    QString text;
    if (QClipboard* clipboard = clipboardOrNull())
        text = clipboard->text();
    return pushQString(L, text);
}

int clipbrdSetAsText(lua_State* L)
{
    const QString text = checkQString(L, 1);
    if (QClipboard* clipboard = clipboardOrNull())
    {
        auto* mimeData = new QMimeData;
        mimeData->setText(text);
        clipboard->setMimeData(mimeData); // clipboard takes ownership
    }
    return 0;
}

int clipbrdSetAsHtml(lua_State* L)
{
    const QString html = checkQString(L, 1);
    if (QClipboard* clipboard = clipboardOrNull())
    {
        auto* mimeData = new QMimeData;
        mimeData->setHtml(html);
        clipboard->setMimeData(mimeData); // clipboard takes ownership
    }
    return 0;
}

// ---------------------------------------------------------------------------
// LazUtf8 table (character = QString code unit, 1-based positions)
// ---------------------------------------------------------------------------

int lazUtf8Pos(lua_State* L)
{
    const QString needle = checkQString(L, 1);
    const QString haystack = checkQString(L, 2);
    qint64 offset = static_cast<qint64>(luaL_optinteger(L, 3, 1));
    if (offset < 1)
        offset = 1;
    const int index = haystack.indexOf(needle, static_cast<int>(offset - 1));
    lua_pushinteger(L, static_cast<lua_Integer>(index >= 0 ? index + 1 : 0));
    return 1;
}

int lazUtf8Copy(lua_State* L)
{
    const QString text = checkQString(L, 1);
    qint64 start = static_cast<qint64>(luaL_optinteger(L, 2, 1));
    qint64 count = static_cast<qint64>(luaL_optinteger(L, 3, 0));
    if (count <= 0)
        return pushQString(L, QString{});

    qint64 begin = start - 1;
    if (begin < 0)
    {
        count += begin;
        begin = 0;
        if (count <= 0)
            return pushQString(L, QString{});
    }
    if (begin >= text.size())
        return pushQString(L, QString{});
    return pushQString(L, text.mid(static_cast<int>(begin), static_cast<int>(count)));
}

int lazUtf8Length(lua_State* L)
{
    lua_pushinteger(L, static_cast<lua_Integer>(checkQString(L, 1).size()));
    return 1;
}

int lazUtf8UpperCase(lua_State* L)
{
    return pushQString(L, checkQString(L, 1).toUpper());
}

int lazUtf8LowerCase(lua_State* L)
{
    return pushQString(L, checkQString(L, 1).toLower());
}

// ---------------------------------------------------------------------------
// fc API. Validation throws C++ exceptions; only the outer, RAII-free boundary
// raises a Lua error, after all QString/QFile/shared_ptr locals are destroyed.
// ---------------------------------------------------------------------------

struct ApiError { QString message; };

[[noreturn]] void apiFail(const QString& message)
{
    throw ApiError{message};
}

template<int (*Function)(lua_State*)>
int apiBoundary(lua_State* L)
{
    int resultCount = 0;
    bool failed = false;
    try
    {
        resultCount = Function(L);
    }
    catch (const ApiError& error)
    {
        pushQString(L, error.message);
        failed = true;
    }
    catch (const std::exception& error)
    {
        lua_pushstring(L, error.what());
        failed = true;
    }
    catch (...)
    {
        lua_pushliteral(L, "Host callback failed");
        failed = true;
    }
    // All exception objects and C++ locals have left scope before Lua's
    // longjmp-based error mechanism is entered.
    return failed ? lua_error(L) : resultCount;
}

QString apiString(lua_State* L, int index)
{
    if (lua_type(L, index) != LUA_TSTRING)
        apiFail(QStringLiteral("Argument %1 must be a string").arg(index));
    std::size_t length = 0;
    const char* text = lua_tolstring(L, index, &length);
    return QString::fromUtf8(text, static_cast<qsizetype>(length));
}

QString apiOptionalString(lua_State* L, int index, const QString& fallback = {})
{
    return lua_isnoneornil(L, index) ? fallback : apiString(L, index);
}

bool apiBoolean(lua_State* L, int index, bool fallback = false)
{
    if (lua_isnoneornil(L, index))
        return fallback;
    if (!lua_isboolean(L, index))
        apiFail(QStringLiteral("Argument %1 must be a boolean").arg(index));
    return lua_toboolean(L, index) != 0;
}

QStringList apiStringArray(lua_State* L, int index, bool optional = false)
{
    if (optional && lua_isnoneornil(L, index))
        return {};
    if (!lua_istable(L, index))
        apiFail(QStringLiteral("Argument %1 must be an array of strings").arg(index));
    index = lua_absindex(L, index);
    const lua_Unsigned count = lua_rawlen(L, index);
    QStringList result;
    for (lua_Unsigned i = 1; i <= count; ++i)
    {
        lua_rawgeti(L, index, static_cast<lua_Integer>(i));
        result.append(apiString(L, -1));
        lua_pop(L, 1);
    }
    // Reject sparse/non-array tables instead of silently losing arguments.
    lua_pushnil(L);
    while (lua_next(L, index) != 0)
    {
        if (!lua_isinteger(L, -2) || lua_tointeger(L, -2) < 1
            || static_cast<lua_Unsigned>(lua_tointeger(L, -2)) > count)
            apiFail(QStringLiteral("Argument %1 must be a dense array").arg(index));
        lua_pop(L, 1);
    }
    return result;
}

void validateOsString(const QString& value)
{
    if (value.contains(QChar::Null))
        apiFail(QStringLiteral("Paths and process arguments cannot contain NUL"));
}

QString apiPath(lua_State* L, const QString& value)
{
    validateOsString(value);
    if (value.isEmpty())
        apiFail(QStringLiteral("Path must not be empty"));
    const RunState* run = luaRun(L);
    return QDir::cleanPath(QFileInfo(value).isAbsolute() || !run
        ? value : QDir(run->scriptDirectory).absoluteFilePath(value));
}

QString apiPath(lua_State* L, int index)
{
    return apiPath(L, apiString(L, index));
}

QString trailingSeparator(const QString& path)
{
    if (path.isEmpty())
        return {};
    QString result = QDir::toNativeSeparators(QDir::cleanPath(path));
    if (!result.endsWith(QDir::separator()))
        result += QDir::separator();
    return result;
}

bool isParentEntry(const QString& path)
{
    QString text = QDir::fromNativeSeparators(path);
    while (text.endsWith(QLatin1Char('/')))
        text.chop(1);
    return text == QStringLiteral("..") || text.endsWith(QStringLiteral("/.."));
}

QString effectiveFocused(lua_State* L)
{
    ScriptContext* context = luaContext(L);
    const QString path = context && context->cursorFile ? context->cursorFile(true) : QString{};
    if (path.isEmpty() || isParentEntry(path))
        return {};
    // Some hosts expose the resolved path of the '..' row.
    if (context && context->panelPath)
    {
        const QString source = context->panelPath(true);
        if (!source.isEmpty() && QDir(source).absolutePath() != QDir(source).absoluteFilePath(QStringLiteral(".."))
            && QDir::cleanPath(path) == QDir::cleanPath(QDir(source).absoluteFilePath(QStringLiteral(".."))))
            return {};
    }
    return path;
}

bool isParentEntry(lua_State* L, const QString& path)
{
    if (isParentEntry(path))
        return true;
    ScriptContext* context = luaContext(L);
    if (!context || !context->panelPath)
        return false;
    const QString source = context->panelPath(true);
    return !source.isEmpty()
        && QDir(source).absolutePath() != QDir(source).absoluteFilePath(QStringLiteral(".."))
        && QDir::cleanPath(path) == QDir::cleanPath(QDir(source).absoluteFilePath(QStringLiteral("..")));
}

int fcSelection(lua_State* L)
{
    ScriptContext* context = luaContext(L);
    QStringList paths = context && context->selectedFiles ? context->selectedFiles(true) : QStringList{};
    for (qsizetype i = paths.size(); i > 0; --i)
    {
        if (paths.at(i - 1).isEmpty() || isParentEntry(L, paths.at(i - 1)))
            paths.removeAt(i - 1);
    }
    if (paths.isEmpty())
    {
        const QString focused = effectiveFocused(L);
        if (!focused.isEmpty())
            paths.append(focused);
    }
    return pushStringTable(L, paths);
}

int fcFocused(lua_State* L)
{
    const QString path = effectiveFocused(L);
    if (path.isEmpty())
    {
        lua_pushnil(L);
        return 1;
    }
    return pushQString(L, path);
}

template<bool Source>
int fcPanelPath(lua_State* L)
{
    ScriptContext* context = luaContext(L);
    return pushQString(L, trailingSeparator(context && context->panelPath ? context->panelPath(Source) : QString{}));
}

int fcPathDir(lua_State* L)
{
    const QString path = apiString(L, 1);
    validateOsString(path);
    return pushQString(L, trailingSeparator(QFileInfo(path).path()));
}

int fcPathName(lua_State* L)
{
    return pushQString(L, QFileInfo(apiString(L, 1)).fileName());
}

template<bool Extension>
int fcPathStemExt(lua_State* L)
{
    const QString name = QFileInfo(apiString(L, 1)).fileName();
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    return pushQString(L, Extension ? (dot > 0 ? name.mid(dot + 1) : QString{})
                                    : (dot > 0 ? name.left(dot) : name));
}

int fcPathJoin(lua_State* L)
{
    if (lua_gettop(L) == 0)
        apiFail(QStringLiteral("fc.path.join requires at least one path"));
    QString path;
    for (int i = 1; i <= lua_gettop(L); ++i)
    {
        const QString part = apiString(L, i);
        validateOsString(part);
        if (part.isEmpty())
            continue;
        path = path.isEmpty() || QFileInfo(part).isAbsolute() ? part : QDir(path).filePath(part);
    }
    return pushQString(L, path.isEmpty() ? QString{} : nativeCleanPath(path));
}

int fcFsExists(lua_State* L) { return pushBool(L, QFileInfo::exists(apiPath(L, 1))); }
int fcFsIsDir(lua_State* L) { return pushBool(L, QFileInfo(apiPath(L, 1)).isDir()); }

int fcFsSize(lua_State* L)
{
    const QFileInfo info(apiPath(L, 1));
    if (!info.exists() || !info.isFile())
        apiFail(QStringLiteral("Cannot get file size: '%1' is not a regular file").arg(info.filePath()));
    lua_pushinteger(L, static_cast<lua_Integer>(info.size()));
    return 1;
}

int fcFsMkdir(lua_State* L)
{
    const QString path = apiPath(L, 1);
    if (!QDir().mkpath(path))
        apiFail(QStringLiteral("Cannot create directory '%1'").arg(path));
    return pushBool(L, true);
}

int fcFsFileCount(lua_State* L)
{
    const QStringList paths = apiStringArray(L, 1);
    lua_Integer count = 0;
    for (const QString& inputPath : paths)
    {
        const QString path = apiPath(L, inputPath);
        if (QFileInfo(path).isFile())
            ++count;
    }
    lua_pushinteger(L, count);
    return 1;
}

void checkScriptCanceled(lua_State* L, const QString& operation)
{
    pumpScriptEvents(L);
    if (RunState* run = luaRun(L))
    {
        for (const auto& weak : run->progress)
        {
            if (const auto progress = weak.lock(); progress && !progress->closed
                && progress->callbacks && progress->callbacks->isCanceled
                && progress->callbacks->isCanceled())
                apiFail(QStringLiteral("Canceled during %1; partial operation output was discarded")
                            .arg(operation));
        }
    }
}

QByteArray readApiFile(lua_State* L, const QString& path)
{
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly))
        apiFail(QStringLiteral("Cannot read file '%1': %2").arg(path, file.errorString()));
    QByteArray bytes;
    while (!file.atEnd())
    {
        const QByteArray block = file.read(64 * 1024);
        if (file.error() != QFileDevice::NoError)
            apiFail(QStringLiteral("Cannot read '%1': %2").arg(path, file.errorString()));
        bytes.append(block);
        checkScriptCanceled(L, QStringLiteral("fc.fs.read_text"));
    }
    return bytes;
}

void copyApiFile(lua_State* L, const QString& source, const QString& target)
{
    QFile input(source);
    if (!QFileInfo(source).isFile() || !input.open(QIODevice::ReadOnly))
        apiFail(QStringLiteral("Cannot copy '%1': only readable regular files are supported").arg(source));
    QFile output(target);
    if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        apiFail(QStringLiteral("Cannot create '%1': %2").arg(target, output.errorString()));
    try
    {
        while (!input.atEnd())
        {
            const QByteArray block = input.read(64 * 1024);
            if (input.error() != QFileDevice::NoError)
                apiFail(QStringLiteral("Cannot read '%1': %2").arg(source, input.errorString()));
            if (output.write(block) != block.size())
                apiFail(QStringLiteral("Cannot write '%1': %2").arg(target, output.errorString()));
            checkScriptCanceled(L, QStringLiteral("fc.fs.copy"));
        }
        if (!output.flush())
            apiFail(QStringLiteral("Cannot flush '%1': %2").arg(target, output.errorString()));
        output.close();
    }
    catch (...)
    {
        output.close();
        output.remove();
        throw;
    }
}

int fcFsCopy(lua_State* L)
{
    const QString source = apiPath(L, 1);
    const QString target = apiPath(L, 2);
    copyApiFile(L, source, target);
    return pushBool(L, true);
}

int fcFsMove(lua_State* L)
{
    const QString source = apiPath(L, 1);
    const QString target = apiPath(L, 2);
    const QFileInfo info(source);
    if ((!info.exists() && !info.isSymLink()) || QFileInfo::exists(target) || QFileInfo(target).isSymLink())
        apiFail(QStringLiteral("Cannot move '%1' to '%2': source missing or target already exists").arg(source, target));
#ifdef Q_OS_WIN
    if (MoveFileW(reinterpret_cast<LPCWSTR>(source.utf16()), reinterpret_cast<LPCWSTR>(target.utf16())))
        return pushBool(L, true);
    const DWORD moveError = GetLastError();
    if (moveError != ERROR_NOT_SAME_DEVICE || !info.isFile() || info.isSymLink())
        apiFail(QStringLiteral("Cannot move '%1' to '%2' (Windows error %3)").arg(source, target).arg(moveError));
#else
    if (info.isDir() && !info.isSymLink())
    {
        if (!QDir().rename(source, target))
            apiFail(QStringLiteral("Cannot rename directory '%1' to '%2'").arg(source, target));
        return pushBool(L, true);
    }
    // QFile::rename can perform a blocking copy fallback; use the chunked
    // copy below instead, so cancellation remains responsive.
#endif
    copyApiFile(L, source, target);
    if (!QFile::remove(source))
        apiFail(QStringLiteral("Copied to '%1', but could not remove source '%2'; both files remain").arg(target, source));
    return pushBool(L, true);
}

int fcFsReadText(lua_State* L)
{
    QByteArray bytes = readApiFile(L, apiPath(L, 1));
    if (bytes.startsWith("\xEF\xBB\xBF"))
        bytes.remove(0, 3);
    return pushQString(L, QString::fromUtf8(bytes));
}

int fcFsWriteText(lua_State* L)
{
    const QString path = apiPath(L, 1);
    const QByteArray bytes = apiString(L, 2).toUtf8();
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        apiFail(QStringLiteral("Cannot write '%1': %2").arg(path, file.errorString()));
    for (qsizetype offset = 0; offset < bytes.size(); offset += 64 * 1024)
    {
        const qsizetype count = qMin<qsizetype>(64 * 1024, bytes.size() - offset);
        if (file.write(bytes.constData() + offset, count) != count)
            apiFail(QStringLiteral("Cannot write '%1': %2").arg(path, file.errorString()));
        checkScriptCanceled(L, QStringLiteral("fc.fs.write_text"));
    }
    if (!file.commit())
        apiFail(QStringLiteral("Cannot save '%1': %2").arg(path, file.errorString()));
    return pushBool(L, true);
}

int fcHash(lua_State* L)
{
    const QString path = apiPath(L, 1);
    const QString algorithm = apiString(L, 2).toLower();
    QCryptographicHash::Algorithm type = QCryptographicHash::Sha256;
    const bool crc = algorithm == QStringLiteral("crc32");
    if (algorithm == QStringLiteral("md5")) type = QCryptographicHash::Md5;
    else if (algorithm == QStringLiteral("sha1")) type = QCryptographicHash::Sha1;
    else if (algorithm == QStringLiteral("sha256")) type = QCryptographicHash::Sha256;
    else if (algorithm == QStringLiteral("sha512")) type = QCryptographicHash::Sha512;
    else if (!crc) apiFail(QStringLiteral("Unsupported hash algorithm '%1'").arg(algorithm));
    QFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly))
        apiFail(QStringLiteral("Cannot hash '%1': %2").arg(path, file.errorString()));
    QCryptographicHash hash(type);
    std::uint32_t checksum = 0xFFFFFFFFu;
    // IEEE CRC32, reflected polynomial; block streaming bounds memory use.
    static const auto crcTable = [] {
        std::array<std::uint32_t, 256> table{};
        for (std::uint32_t i = 0; i < 256; ++i)
        {
            std::uint32_t value = i;
            for (int bit = 0; bit < 8; ++bit)
                value = (value >> 1) ^ ((value & 1u) ? 0xEDB88320u : 0u);
            table[i] = value;
        }
        return table;
    }();
    while (!file.atEnd())
    {
        const QByteArray block = file.read(64 * 1024);
        if (file.error() != QFileDevice::NoError)
            apiFail(QStringLiteral("Cannot hash '%1': %2").arg(path, file.errorString()));
        if (crc)
        {
            for (const unsigned char byte : block)
                checksum = (checksum >> 8) ^ crcTable[(checksum ^ byte) & 0xFFu];
        }
        else
            hash.addData(block);
        checkScriptCanceled(L, QStringLiteral("fc.hash"));
    }
    return pushQString(L, crc ? QStringLiteral("%1").arg(checksum ^ 0xFFFFFFFFu, 8, 16, QLatin1Char('0'))
                             : QString::fromLatin1(hash.result().toHex()));
}

int fcClipboardSet(lua_State* L)
{
    const QString text = apiString(L, 1);
    QClipboard* clipboard = qobject_cast<QGuiApplication*>(QCoreApplication::instance()) ? QGuiApplication::clipboard() : nullptr;
    if (!clipboard)
        apiFail(QStringLiteral("System clipboard is unavailable"));
    clipboard->setText(text);
    return 0;
}

int fcClipboardGet(lua_State* L)
{
    QClipboard* clipboard = qobject_cast<QGuiApplication*>(QCoreApplication::instance()) ? QGuiApplication::clipboard() : nullptr;
    if (!clipboard)
        apiFail(QStringLiteral("System clipboard is unavailable"));
    return pushQString(L, clipboard->text());
}

int fcRefresh(lua_State* L)
{
    const QString panel = apiOptionalString(L, 1, QStringLiteral("both"));
    ScriptPanel requested = ScriptPanel::Both;
    if (panel == QStringLiteral("source")) requested = ScriptPanel::Source;
    else if (panel == QStringLiteral("dest")) requested = ScriptPanel::Dest;
    else if (panel != QStringLiteral("both"))
        apiFail(QStringLiteral("fc.refresh expects 'source', 'dest' or 'both'"));
    ScriptContext* context = luaContext(L);
    if (!context || !context->refreshPanels)
        apiFail(QStringLiteral("fc.refresh is unavailable: host did not provide a panel refresh callback"));
    context->refreshPanels(requested);
    return pushBool(L, true);
}

int fcSelect(lua_State* L)
{
    QStringList paths = apiStringArray(L, 1);
    const bool keep = apiBoolean(L, 2);
    for (QString& path : paths)
        path = QDir::toNativeSeparators(apiPath(L, path));
    ScriptContext* context = luaContext(L);
    if (!context || !context->selectFiles)
        apiFail(QStringLiteral("fc.select is unavailable: host did not provide a selection callback"));
    return pushBool(L, context->selectFiles(paths, keep));
}

int fcNotify(lua_State* L)
{
    const QString title = apiString(L, 1);
    const QString text = apiString(L, 2);
    ScriptContext* context = luaContext(L);
    if (context && context->notify)
        context->notify(title, text);
    else if (context && context->logWrite)
        context->logWrite(title + QStringLiteral(": ") + text);
    else
        qInfo().noquote() << title << text;
    return 0;
}

int fcPrompt(lua_State* L)
{
    const QString title = apiString(L, 1);
    const QString label = apiString(L, 2);
    const QString initial = apiOptionalString(L, 3);
    if (!qobject_cast<QApplication*>(QCoreApplication::instance()))
    {
        lua_pushnil(L);
        return 1;
    }
    bool accepted = false;
    const QString value = QInputDialog::getText(dialogParentOf(L), title, label, QLineEdit::Normal, initial, &accepted);
    if (!accepted)
    {
        lua_pushnil(L);
        return 1;
    }
    return pushQString(L, value);
}

constexpr const char* progressMetatable = "FCProgress";
using ProgressOwner = std::shared_ptr<ProgressState>;

ProgressOwner* progressOwner(lua_State* L)
{
    auto* owner = static_cast<ProgressOwner*>(luaL_testudata(L, lua_upvalueindex(1), progressMetatable));
    if (!owner || !*owner)
        apiFail(QStringLiteral("Invalid progress object"));
    return owner;
}

int fcProgressStep(lua_State* L)
{
    const auto progress = *progressOwner(L);
    const int index = lua_istable(L, 1) ? 2 : 1; // both prog:step and prog.step
    const QString text = apiOptionalString(L, index);
    if (!progress->closed && progress->callbacks && progress->callbacks->step)
        progress->callbacks->step(text);
    pumpScriptEvents(L, true);
    return 0;
}

int fcProgressCanceled(lua_State* L)
{
    const auto progress = *progressOwner(L);
    pumpScriptEvents(L, true);
    return pushBool(L, !progress->closed && progress->callbacks && progress->callbacks->isCanceled
        && progress->callbacks->isCanceled());
}

int fcProgressClose(lua_State* L)
{
    (*progressOwner(L))->close();
    return 0;
}

int fcProgressGc(lua_State* L)
{
    auto* owner = static_cast<ProgressOwner*>(luaL_testudata(L, 1, progressMetatable));
    if (owner)
        owner->~ProgressOwner();
    return 0;
}

int fcProgress(lua_State* L)
{
    const QString title = apiString(L, 1);
    int valid = 0;
    const lua_Integer maximum = lua_tointegerx(L, 2, &valid);
    if (!valid || maximum < 0 || maximum > std::numeric_limits<int>::max())
        apiFail(QStringLiteral("Progress maximum must be a non-negative integer"));
    auto progress = std::make_shared<ProgressState>();
    progress->run = luaRun(L);
    ScriptContext* context = luaContext(L);
    if (context && context->createProgress)
        progress->callbacks = context->createProgress(title, static_cast<int>(maximum));
    // Optional callbacks may deliberately supply no dialog. Without a host,
    // use a cancellable application-modal dialog when Widgets is available.
    if (!progress->callbacks && qobject_cast<QApplication*>(QCoreApplication::instance()))
    {
        auto dialog = std::make_shared<QPointer<QProgressDialog>>(new QProgressDialog(
            QString{}, QStringLiteral("Cancel"), 0, static_cast<int>(maximum), dialogParentOf(L)));
        (*dialog)->setWindowTitle(title);
        (*dialog)->setWindowModality(Qt::ApplicationModal);
        (*dialog)->setAutoClose(false);
        (*dialog)->setAutoReset(false);
        (*dialog)->setMinimumDuration(0);
        (*dialog)->setValue(0);
        progress->callbacks = std::make_shared<ProgressCallbacks>();
        progress->callbacks->step = [dialog](const QString& text) {
            if (*dialog)
            {
                (*dialog)->setLabelText(text);
                if ((*dialog)->maximum() > 0)
                    (*dialog)->setValue(qMin((*dialog)->value() + 1, (*dialog)->maximum()));
            }
        };
        progress->callbacks->isCanceled = [dialog] { return !*dialog || (*dialog)->wasCanceled(); };
        progress->callbacks->close = [dialog] {
            if (*dialog)
            {
                (*dialog)->hide();
                delete dialog->data();
            }
        };
    }
    if (RunState* run = luaRun(L))
        run->progress.emplace_back(progress);
    if (luaL_newmetatable(L, progressMetatable))
    {
        lua_pushcfunction(L, fcProgressGc);
        lua_setfield(L, -2, "__gc");
        lua_pushliteral(L, "protected progress owner");
        lua_setfield(L, -2, "__metatable");
    }
    lua_pop(L, 1);
    auto* owner = static_cast<ProgressOwner*>(lua_newuserdatauv(L, sizeof(ProgressOwner), 0));
    new (owner) ProgressOwner(progress);
    luaL_setmetatable(L, progressMetatable);
    const int ownerIndex = lua_absindex(L, -1);
    lua_newtable(L);
    for (const auto& method : {std::pair{"step", &apiBoundary<fcProgressStep>},
                              std::pair{"is_canceled", &apiBoundary<fcProgressCanceled>},
                              std::pair{"close", &apiBoundary<fcProgressClose>}})
    {
        lua_pushvalue(L, ownerIndex);
        lua_pushcclosure(L, method.second, 1);
        lua_setfield(L, -2, method.first);
    }
    lua_remove(L, ownerIndex);
    return 1;
}

int fcExec(lua_State* L)
{
    const QString program = apiString(L, 1);
    if (program.isEmpty())
        apiFail(QStringLiteral("fc.exec requires a program"));
    validateOsString(program);
    const QStringList arguments = apiStringArray(L, 2, true);
    for (const QString& argument : arguments)
        validateOsString(argument);
    bool hidden = false;
    bool wait = true;
    QString workdir;
    if (!lua_isnoneornil(L, 3))
    {
        if (!lua_istable(L, 3))
            apiFail(QStringLiteral("fc.exec options must be a table"));
        // Raw access avoids invoking user metamethods across live RAII objects.
        lua_pushliteral(L, "hidden"); lua_rawget(L, 3); hidden = apiBoolean(L, -1); lua_pop(L, 1);
        lua_pushliteral(L, "wait"); lua_rawget(L, 3); wait = apiBoolean(L, -1, true); lua_pop(L, 1);
        lua_pushliteral(L, "workdir"); lua_rawget(L, 3); workdir = apiOptionalString(L, -1); lua_pop(L, 1);
    }
    if (!workdir.isEmpty())
        workdir = apiPath(L, workdir);
    else if (const RunState* run = luaRun(L))
        workdir = run->scriptDirectory;
    if (!workdir.isEmpty() && !QFileInfo(workdir).isDir())
        apiFail(QStringLiteral("Process working directory does not exist: '%1'").arg(workdir));
    QProcess process;
    process.setProgram(program);
    process.setArguments(arguments);
    process.setWorkingDirectory(workdir);
    process.setProcessChannelMode(QProcess::SeparateChannels);
#ifdef Q_OS_WIN
    if (hidden)
    {
        process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* options) {
            options->flags |= CREATE_NO_WINDOW;
            options->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
            options->startupInfo->wShowWindow = SW_HIDE;
        });
    }
#else
    Q_UNUSED(hidden);
#endif
    qint64 pid = 0;
    QByteArray standardOutput;
    QByteArray standardError;
    int code = 0;
    if (!wait)
    {
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
        if (!process.startDetached(&pid))
            apiFail(QStringLiteral("Cannot start '%1': %2").arg(program, process.errorString()));
    }
    else
    {
        process.start();
        while (process.state() == QProcess::Starting)
        {
            process.waitForStarted(25);
            checkScriptCanceled(L, QStringLiteral("fc.exec"));
        }
        if (process.state() == QProcess::NotRunning && process.error() == QProcess::FailedToStart)
            apiFail(QStringLiteral("Cannot start '%1': %2").arg(program, process.errorString()));
        pid = process.processId();
        try
        {
            while (process.state() != QProcess::NotRunning)
            {
                process.waitForFinished(25);
                standardOutput.append(process.readAllStandardOutput());
                standardError.append(process.readAllStandardError());
                checkScriptCanceled(L, QStringLiteral("fc.exec"));
            }
        }
        catch (...)
        {
            process.kill();
            process.waitForFinished(1000);
            throw;
        }
        standardOutput.append(process.readAllStandardOutput());
        standardError.append(process.readAllStandardError());
        if (process.exitStatus() != QProcess::NormalExit)
            apiFail(QStringLiteral("Process '%1' crashed: %2").arg(program, QString::fromUtf8(standardError)));
        code = process.exitCode();
    }
    lua_newtable(L);
    if (wait) lua_pushinteger(L, code); else lua_pushnil(L);
    lua_setfield(L, -2, "code");
    lua_pushinteger(L, static_cast<lua_Integer>(pid)); lua_setfield(L, -2, "pid");
    lua_pushboolean(L, 1); lua_setfield(L, -2, "started");
    pushQString(L, QString::fromUtf8(standardOutput)); lua_setfield(L, -2, "stdout");
    pushQString(L, QString::fromUtf8(standardError)); lua_setfield(L, -2, "stderr");
    return 1;
}

// ---------------------------------------------------------------------------
// Table registration helpers
// ---------------------------------------------------------------------------

void registerFunction(lua_State* L, const char* name, lua_CFunction function)
{
    // The table being filled is on top of the stack.
    lua_pushcfunction(L, function);
    lua_setfield(L, -2, name);
}

void registerDcTable(lua_State* L)
{
    lua_newtable(L);
    registerFunction(L, "LogWrite", apiBoundary<dcLogWrite>);
    registerFunction(L, "CurrentPanel", apiBoundary<dcCurrentPanel>);
    registerFunction(L, "ExecuteCommand", apiBoundary<dcExecuteCommand>);
    registerFunction(L, "ExecuteInternalCommand", apiBoundary<dcExecuteCommand>); // explicit alias
    registerFunction(L, "ExpandVar", apiBoundary<dcExpandVar>);
    registerFunction(L, "GoToFile", apiBoundary<dcGoToFile>);
    registerFunction(L, "GetPanelPath", apiBoundary<dcGetPanelPath>);
    registerFunction(L, "GetActivePanelPath", apiBoundary<dcGetActivePanelPath>);
    registerFunction(L, "GetInactivePanelPath", apiBoundary<dcGetInactivePanelPath>);
    registerFunction(L, "GetSelectedFiles", apiBoundary<dcGetSelectedFiles>);
    registerFunction(L, "GetCursorFile", apiBoundary<dcGetCursorFile>);
    registerFunction(L, "StashGet", apiBoundary<dcStashGet>);
    registerFunction(L, "StashSet", apiBoundary<dcStashSet>);
    lua_setglobal(L, "DC");
}

void registerSysUtilsTable(lua_State* L)
{
    lua_newtable(L);
    registerFunction(L, "Sleep", sysSleep);
    registerFunction(L, "FileExists", sysFileExists);
    registerFunction(L, "DirectoryExists", sysDirectoryExists);
    registerFunction(L, "CreateDirectory", sysCreateDirectory);
    registerFunction(L, "RemoveDirectory", sysRemoveDirectory);
    registerFunction(L, "FileGetAttr", sysFileGetAttr);
    registerFunction(L, "GetTickCount", sysGetTickCount);
    registerFunction(L, "ExtractFilePath", sysExtractFilePath);
    registerFunction(L, "ExtractFileDir", sysExtractFileDir);
    registerFunction(L, "ExtractFileName", sysExtractFileName);
    registerFunction(L, "ExtractFileExt", sysExtractFileExt);
    registerFunction(L, "ExtractFileDrive", sysExtractFileDrive);
    registerFunction(L, "GetAbsolutePath", sysGetAbsolutePath);
    registerFunction(L, "GetRelativePath", sysGetRelativePath);
    registerFunction(L, "MatchesMask", sysMatchesMask);
    registerFunction(L, "MatchesMaskList", sysMatchesMaskList);
    registerFunction(L, "Execute", sysExecute);
    registerFunction(L, "RunCommand", sysRunCommand);
    registerFunction(L, "StartProcess", sysStartProcess);
    registerFunction(L, "RunCommandEx", sysRunCommandEx);
    registerFunction(L, "ExpandEnv", sysExpandEnv);
    registerFunction(L, "EscapeStr", sysEscapeStr);
    registerFunction(L, "GetTempName", sysGetTempName);
    registerFunction(L, "Char", sysChar);
    registerFunction(L, "Chr", sysChar);
    registerFunction(L, "FindFirst", sysFindFirst);
    registerFunction(L, "FindNext", sysFindNext);
    registerFunction(L, "FindClose", sysFindClose);
    lua_pushstring(L, "\\");
    lua_setfield(L, -2, "PathDelim");
    lua_setglobal(L, "SysUtils");
}

void registerDialogsTable(lua_State* L)
{
    lua_newtable(L);
    registerFunction(L, "MessageBox", dialogsMessageBox);
    registerFunction(L, "InputQuery", dialogsInputQuery);
    registerFunction(L, "InputListBox", dialogsInputListBox);
    lua_setglobal(L, "Dialogs");
}

void registerClipbrdTable(lua_State* L)
{
    lua_newtable(L);
    registerFunction(L, "Clear", clipbrdClear);
    registerFunction(L, "GetAsText", clipbrdGetAsText);
    registerFunction(L, "SetAsText", clipbrdSetAsText);
    registerFunction(L, "SetAsHtml", clipbrdSetAsHtml);
    lua_setglobal(L, "Clipbrd");
}

void registerLazUtf8Table(lua_State* L)
{
    lua_newtable(L);
    registerFunction(L, "Pos", lazUtf8Pos);
    registerFunction(L, "Copy", lazUtf8Copy);
    registerFunction(L, "Length", lazUtf8Length);
    registerFunction(L, "UpperCase", lazUtf8UpperCase);
    registerFunction(L, "LowerCase", lazUtf8LowerCase);
    lua_setglobal(L, "LazUtf8");
}

void registerAllTables(lua_State* L)
{
    registerDcTable(L);
    registerSysUtilsTable(L);
    registerDialogsTable(L);
    registerClipbrdTable(L);
    registerLazUtf8Table(L);
}

void registerFcTable(lua_State* L, const QStringList& arguments)
{
    lua_newtable(L);
    registerFunction(L, "selection", apiBoundary<fcSelection>);
    registerFunction(L, "focused", apiBoundary<fcFocused>);
    registerFunction(L, "source_path", apiBoundary<fcPanelPath<true>>);
    registerFunction(L, "dest_path", apiBoundary<fcPanelPath<false>>);
    registerFunction(L, "hash", apiBoundary<fcHash>);
    registerFunction(L, "exec", apiBoundary<fcExec>);
    registerFunction(L, "refresh", apiBoundary<fcRefresh>);
    registerFunction(L, "select", apiBoundary<fcSelect>);
    pushQString(L, arguments.join(QLatin1Char('\n')));
    lua_setfield(L, -2, "args");
    lua_newtable(L);
    registerFunction(L, "dir", apiBoundary<fcPathDir>);
    registerFunction(L, "name", apiBoundary<fcPathName>);
    registerFunction(L, "stem", apiBoundary<fcPathStemExt<false>>);
    registerFunction(L, "ext", apiBoundary<fcPathStemExt<true>>);
    registerFunction(L, "join", apiBoundary<fcPathJoin>);
    lua_setfield(L, -2, "path");
    lua_newtable(L);
    registerFunction(L, "exists", apiBoundary<fcFsExists>);
    registerFunction(L, "is_dir", apiBoundary<fcFsIsDir>);
    registerFunction(L, "size", apiBoundary<fcFsSize>);
    registerFunction(L, "file_count", apiBoundary<fcFsFileCount>);
    registerFunction(L, "mkdir", apiBoundary<fcFsMkdir>);
    registerFunction(L, "copy", apiBoundary<fcFsCopy>);
    registerFunction(L, "move", apiBoundary<fcFsMove>);
    registerFunction(L, "read_text", apiBoundary<fcFsReadText>);
    registerFunction(L, "write_text", apiBoundary<fcFsWriteText>);
    lua_setfield(L, -2, "fs");
    lua_newtable(L);
    registerFunction(L, "set", apiBoundary<fcClipboardSet>);
    registerFunction(L, "get", apiBoundary<fcClipboardGet>);
    lua_setfield(L, -2, "clipboard");
    lua_newtable(L);
    registerFunction(L, "notify", apiBoundary<fcNotify>);
    registerFunction(L, "prompt", apiBoundary<fcPrompt>);
    registerFunction(L, "progress", apiBoundary<fcProgress>);
    lua_setfield(L, -2, "ui");
    lua_setglobal(L, "fc");
}

// ---------------------------------------------------------------------------
// lua_State setup helpers
// ---------------------------------------------------------------------------

// DC scripts written for Lua 5.1 expect the global `unpack`; Lua 5.4
// moved it into the table library.
void installUnpackPrelude(lua_State* L)
{
    lua_getglobal(L, "unpack");
    if (!lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    lua_pop(L, 1);

    lua_getglobal(L, "table");
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    lua_getfield(L, -1, "unpack");
    lua_setglobal(L, "unpack"); // pops the value
    lua_pop(L, 1);              // the table
}

// Prepends script-local module patterns to package.path by
// manipulating the `package` table through the C API.
void adjustPackagePath(lua_State* L, const QString& scriptDir)
{
    lua_getglobal(L, "package");
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }

    lua_getfield(L, -1, "path");
    QString existing;
    if (lua_isstring(L, -1))
    {
        const char* text = lua_tostring(L, -1);
        if (text != nullptr)
            existing = QString::fromUtf8(text);
    }
    lua_pop(L, 1); // the old path value; `package` remains on top

    const QDir dir(scriptDir);
    const QString updated = dir.filePath(QStringLiteral("?.lua")) + QLatin1Char(';')
        + dir.filePath(QStringLiteral("?/init.lua")) + QLatin1Char(';') + existing;
    const QByteArray updatedUtf8 = updated.toUtf8();
    lua_pushlstring(L, updatedUtf8.constData(), static_cast<std::size_t>(updatedUtf8.size()));
    lua_setfield(L, -2, "path");
    lua_pop(L, 1); // the package table
}

QByteArray luaSourceBytes(QByteArray source)
{
    if (source.startsWith("\xEF\xBB\xBF"))
        source.remove(0, 3);
    if (source.startsWith('#'))
    {
        const qsizetype newline = source.indexOf('\n');
        source = newline >= 0 ? source.mid(newline) : QByteArray("\n");
    }
    return source;
}

// QFile-backed loadfile/dofile and Lua module searcher preserve Unicode paths
// and resolve relative names in this run, without touching the global cwd.
int scopedLoadFile(lua_State* L)
{
    const QString path = apiPath(L, 1);
    const QByteArray mode = apiOptionalString(L, 2, QStringLiteral("bt")).toUtf8();
    const QByteArray source = luaSourceBytes(readApiFile(L, path));
    const QByteArray name = (QStringLiteral("@") + path).toUtf8();
    const int status = luaL_loadbufferx(L, source.constData(), static_cast<std::size_t>(source.size()), name.constData(), mode.constData());
    if (status != LUA_OK)
    {
        lua_pushnil(L);
        lua_insert(L, -2);
        return 2;
    }
    if (!lua_isnone(L, 3))
    {
        lua_pushvalue(L, 3);
        lua_setupvalue(L, -2, 1);
    }
    return 1;
}

int scopedLoadFileBoundary(lua_State* L)
{
    try { return scopedLoadFile(L); }
    catch (const ApiError& error) { lua_pushnil(L); pushQString(L, error.message); }
    catch (const std::exception& error) { lua_pushnil(L); lua_pushstring(L, error.what()); }
    catch (...) { lua_pushnil(L); lua_pushliteral(L, "Cannot load Lua file"); }
    return 2;
}

int scopedDoFile(lua_State* L)
{
    // No C++ objects live across lua_call or lua_error here.
    lua_settop(L, 1);
    if (scopedLoadFileBoundary(L) != 1)
        return lua_error(L);
    lua_call(L, 0, LUA_MULTRET);
    return lua_gettop(L) - 1;
}

int scopedModuleSearcher(lua_State* L)
{
    QString module = apiString(L, 1);
    validateOsString(module);
    module.replace(QLatin1Char('.'), QLatin1Char('/'));
    lua_getglobal(L, "package");
    lua_pushliteral(L, "path");
    lua_rawget(L, -2);
    const QString patterns = apiString(L, -1);
    lua_pop(L, 2);
    QString missing;
    for (QString pattern : patterns.split(QLatin1Char(';'), Qt::SkipEmptyParts))
    {
        pattern.replace(QLatin1Char('?'), module);
        const QString path = apiPath(L, pattern);
        if (!QFileInfo(path).isFile())
        {
            missing += QStringLiteral("\n\tno file '%1'").arg(path);
            continue;
        }
        const QByteArray source = luaSourceBytes(readApiFile(L, path));
        const QByteArray name = (QStringLiteral("@") + path).toUtf8();
        if (luaL_loadbufferx(L, source.constData(), static_cast<std::size_t>(source.size()), name.constData(), "bt") != LUA_OK)
        {
            const QString error = apiString(L, -1);
            apiFail(QStringLiteral("Cannot load module '%1': %2").arg(path, error));
        }
        pushQString(L, path);
        return 2;
    }
    return pushQString(L, missing);
}

void installScopedLoaders(lua_State* L)
{
    lua_pushcfunction(L, scopedLoadFileBoundary);
    lua_setglobal(L, "loadfile");
    lua_pushcfunction(L, scopedDoFile);
    lua_setglobal(L, "dofile");
    lua_getglobal(L, "package");
    lua_getfield(L, -1, "searchers");
    lua_pushcfunction(L, apiBoundary<scopedModuleSearcher>);
    lua_rawseti(L, -2, 2); // Keep preload and native-module searchers intact.
    lua_pop(L, 2);
}

// Message handler for lua_pcall: turns a runtime error object into a
// string with a full traceback appended.
int tracebackMessageHandler(lua_State* L)
{
    const char* message = lua_tostring(L, 1);
    luaL_traceback(L, L, message, 1);
    return 1;
}

QString luaTopErrorString(lua_State* L, int status)
{
    const char* message = lua_tostring(L, -1);
    if (message != nullptr && message[0] != '\0')
        return QString::fromUtf8(message);
    return QStringLiteral("Lua script failed (error %1)").arg(status);
}

void reportScriptError(const QString& scriptPath, const QString& message,
                       const ScriptContext& context, QString* error)
{
    if (error != nullptr)
        *error = message;
    if (context.dialogParent != nullptr)
        QMessageBox::critical(context.dialogParent, scriptPath, message);
}

} // namespace

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

namespace {

bool runScript(const QByteArray& bytes, const QString& sourceName,
               const QString& scriptDirectory, const QStringList& arguments,
               const ScriptContext& context, QString* error)
{
    if (error)
        error->clear();
    if (eventPumpDepth != 0 || scriptRecursionDepth >= kMaxScriptDepth)
    {
        // Nested runaway protection. Reported through *error only: the
        // outer script is still running and must not be interrupted by
        // a modal dialog at this depth.
        if (error != nullptr)
        {
            *error = eventPumpDepth != 0
                ? QStringLiteral("Lua script reentry during event processing is not allowed")
                : QStringLiteral("Maximum nested Lua script depth (%1) exceeded while running '%2'")
                      .arg(kMaxScriptDepth).arg(sourceName);
        }
        return false;
    }
    [[maybe_unused]] const ScriptDepthGuard depthGuard;

    const QByteArray source = luaSourceBytes(bytes);

    lua_State* L = luaL_newstate();
    if (L == nullptr)
    {
        reportScriptError(sourceName,
                          QStringLiteral("Failed to create a Lua state (out of memory)"),
                          context, error);
        return false;
    }

    // Owned by this run; stored by value in the registry under a
    // light-userdata key and deleted right after lua_close below, so
    // callbacks never dereference the caller's context object.
    ScriptContext storedContext(context);
    RunState run;
    run.scriptDirectory = QDir(scriptDirectory.isEmpty() ? QDir::currentPath() : scriptDirectory).absolutePath();
    run.eventTimer.start();

    bool succeeded = false;
    QString failure;

    luaL_openlibs(L);
    installUnpackPrelude(L);

    lua_pushlightuserdata(L, const_cast<char*>(&contextRegistryKey));
    lua_pushlightuserdata(L, &storedContext);
    lua_settable(L, LUA_REGISTRYINDEX);
    lua_pushlightuserdata(L, &run);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &runRegistryKey);

    registerAllTables(L);
    registerFcTable(L, arguments);
    adjustPackagePath(L, run.scriptDirectory);
    installScopedLoaders(L);

    const QByteArray chunkName = QStringLiteral("@%1").arg(sourceName).toUtf8();
    const int loadStatus = luaL_loadbufferx(
        L, source.constData(), static_cast<std::size_t>(source.size()),
        chunkName.constData(), "t");
    if (loadStatus != LUA_OK)
    {
        failure = luaTopErrorString(L, loadStatus);
    }
    else
    {
        // Stack: [chunk]. Slide the traceback handler underneath the
        // chunk, then push the script arguments above it, ready for a
        // protected call whose message handler sits nargs+2 slots from
        // the top once everything is in place.
        lua_pushcfunction(L, tracebackMessageHandler);
        lua_insert(L, -2);

        for (const QString& argument : arguments)
        {
            const QByteArray utf8 = argument.toUtf8();
            lua_pushlstring(L, utf8.constData(), static_cast<std::size_t>(utf8.size()));
        }

        const int nargs = static_cast<int>(arguments.size());
        const int status = lua_pcall(L, nargs, 0, -(nargs + 2));
        if (status == LUA_OK)
            succeeded = true;
        else
            failure = luaTopErrorString(L, status);
    }

    // Close host UI even when the script keeps progress objects reachable or
    // raises an error. __gc observes the same idempotent ProgressState.
    for (const auto& weak : run.progress)
    {
        if (const auto progress = weak.lock())
        {
            try { progress->close(); }
            catch (...) { /* The failure is retained for the final result. */ }
        }
    }
    if (!run.cleanupFailures.isEmpty())
    {
        const QString cleanupError = QStringLiteral("Progress cleanup failed: %1")
            .arg(run.cleanupFailures.join(QStringLiteral("; ")));
        failure = failure.isEmpty() ? cleanupError : failure + QStringLiteral("\n") + cleanupError;
        succeeded = false;
    }
    lua_close(L);

    if (!succeeded)
        reportScriptError(sourceName, failure, context, error);
    return succeeded;
}

} // namespace

bool executeScript(const QString& scriptPath, const QStringList& arguments,
                   const ScriptContext& context, QString* error)
{
    QFile file(scriptPath);
    if (!file.open(QIODevice::ReadOnly))
    {
        reportScriptError(scriptPath, QStringLiteral("Cannot open Lua script '%1': %2")
            .arg(scriptPath, file.errorString()), context, error);
        return false;
    }
    const QByteArray source = file.readAll();
    if (file.error() != QFileDevice::NoError)
    {
        reportScriptError(scriptPath, QStringLiteral("Cannot read Lua script '%1': %2")
            .arg(scriptPath, file.errorString()), context, error);
        return false;
    }
    file.close();
    const QString scriptDirectory = context.workingDirectory.isEmpty()
                                        ? QFileInfo(scriptPath).absolutePath()
                                        : context.workingDirectory;
    return runScript(source, scriptPath, scriptDirectory, arguments, context, error);
}

bool executeInlineScript(const QString& source, const QString& sourceName,
                         const QString& scriptDirectory, const QStringList& arguments,
                         const ScriptContext& context, QString* error)
{
    return runScript(source.toUtf8(), sourceName, scriptDirectory, arguments, context, error);
}

} // namespace fc::lua
