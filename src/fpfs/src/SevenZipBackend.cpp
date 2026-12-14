#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QStandardPaths>

#include <algorithm>
#include <chrono>
#include <vector>

namespace fc::detail {
namespace {

QStringList passwordArgs(const QString& password)
{
    return password.isEmpty() ? QStringList{} : QStringList{QStringLiteral("-p") + password};
}

// Packer settings honored by 7z.exe creation (Total Commander [Packer]
// 7zSolid/7zThreads equivalents). Read on every call so a changed setting
// applies without a restart.
constexpr char sevenZipSolidSettingsKey[] = "archives/sevenZipSolid";
constexpr char sevenZipThreadsSettingsKey[] = "archives/sevenZipThreads";

bool sevenZipSolidEnabled()
{
    return Settings::instance().value(QString::fromLatin1(sevenZipSolidSettingsKey), false).toBool();
}

// 0 = leave the archiver default (no -mmt switch), clamped to 0..64.
int sevenZipThreadCount()
{
    bool ok = false;
    const int configured = Settings::instance().value(QString::fromLatin1(sevenZipThreadsSettingsKey), 0).toInt(&ok);
    return std::clamp(ok ? configured : 0, 0, 64);
}

QString firstLineOf(const QString& text)
{
    const qsizetype newline = text.indexOf(u'\n');
    return (newline >= 0 ? text.left(newline) : text).trimmed();
}

struct ProcessOutcome
{
    bool ok = false;
    QByteArray standardOutput;
    QString errorText;
};

ProcessOutcome runSevenZip(const QString& exe, const QStringList& arguments, const QString& workingDirectory = {})
{
    QProcess process;
    process.setProgram(exe);
    process.setArguments(arguments);
    if (!workingDirectory.isEmpty())
    {
        process.setWorkingDirectory(workingDirectory);
    }
    process.start();
    if (!process.waitForFinished(120000))
    {
        return {false, {}, QStringLiteral("7z timed out: %1").arg(firstLineOf(QString::fromUtf8(process.readAllStandardError())))}; 
    }
    const QByteArray output = process.readAllStandardOutput();
    const QString errors = QString::fromUtf8(process.readAllStandardError()).trimmed();
    const bool ok = process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    return {ok, output, ok ? QString{} : (errors.isEmpty() ? QStringLiteral("7z exited with code %1").arg(process.exitCode())
                                                            : firstLineOf(errors))};
}

std::int64_t parseSevenZipTime(const QString& value)
{
    QDateTime parsed = QDateTime::fromString(value, Qt::ISODateWithMs);
    if (!parsed.isValid())
    {
        parsed = QDateTime::fromString(value, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
    if (!parsed.isValid())
    {
        return 0;
    }
    const qint64 seconds = parsed.toSecsSinceEpoch();
    return seconds < 0 ? 0 : filetimeTicksFromUnixSeconds(seconds);
}

class SevenZipBackend final : public ArchiveBackend
{
public:
    SevenZipBackend(QString exe, QString archivePath, QString password)
        : m_exe(std::move(exe))
        , m_archivePath(std::move(archivePath))
        , m_password(std::move(password))
    {
    }

    void addPath(const QString& innerPath)
    {
        m_paths.push_back(innerPath);
    }

    std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        if (location.entryIndex >= m_paths.size())
        {
            return std::unexpected(QStringLiteral("7z entry index %1 out of range").arg(location.entryIndex));
        }
        QStringList arguments{QStringLiteral("x"), QStringLiteral("-so"), QStringLiteral("-y")};
        arguments += passwordArgs(m_password);
        arguments.append(m_archivePath);
        arguments.append(m_paths.at(location.entryIndex));
        const ProcessOutcome outcome = runSevenZip(m_exe, arguments);
        if (!outcome.ok)
        {
            return std::unexpected(
                QStringLiteral("7z extraction failed for '%1': %2").arg(m_paths.at(location.entryIndex), outcome.errorText));
        }
        return outcome.standardOutput;
    }

    // Streaming variant: 7z.exe still runs once per entry (it has no
    // random-access member reader for "-so"), but stdout is consumed
    // incrementally through the range filter instead of being buffered
    // whole, and cancellation kills the process between chunks.
    std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                             std::int64_t length, std::size_t /*chunkSize*/, const ChunkSink& sink,
                                             const CancelToken& cancel) const override
    {
        if (location.entryIndex >= m_paths.size())
        {
            return std::unexpected(QStringLiteral("7z entry index %1 out of range").arg(location.entryIndex));
        }
        if (!sink)
        {
            return std::unexpected(QStringLiteral("Chunk sink is required"));
        }
        QStringList arguments{QStringLiteral("x"), QStringLiteral("-so"), QStringLiteral("-y")};
        arguments += passwordArgs(m_password);
        arguments.append(m_archivePath);
        arguments.append(m_paths.at(location.entryIndex));

        QProcess process;
        process.setProgram(m_exe);
        process.setArguments(arguments);
        process.start();
        if (!process.waitForStarted(5000))
        {
            return std::unexpected(QStringLiteral("7z failed to start: %1").arg(process.errorString()));
        }
        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        auto fail = [&process](const QString& message) {
            process.kill();
            process.waitForFinished(5000);
            return std::unexpected(message);
        };
        while (process.state() != QProcess::NotRunning)
        {
            if (cancel.isCancelled())
            {
                return fail(QStringLiteral("Reading cancelled"));
            }
            if (std::chrono::steady_clock::now() > deadline)
            {
                return fail(QStringLiteral("7z timed out extracting '%1'").arg(m_paths.at(location.entryIndex)));
            }
            if (filter.satisfied())
            {
                break; // range complete; process is killed below by fail path only on error
            }
            if (process.waitForReadyRead(50))
            {
                const QByteArray chunk = process.readAllStandardOutput();
                if (!chunk.isEmpty())
                {
                    if (auto result = filter.push(chunk, sink, cancel); !result)
                    {
                        return fail(result.error());
                    }
                }
            }
        }
        if (!filter.satisfied())
        {
            const QByteArray rest = process.readAllStandardOutput();
            if (!rest.isEmpty())
            {
                if (auto result = filter.push(rest, sink, cancel); !result)
                {
                    return result;
                }
            }
        }
        else
        {
            // Range satisfied before EOF: stop the extractor, success.
            process.kill();
            process.waitForFinished(5000);
            return {};
        }
        if (process.state() == QProcess::NotRunning && process.exitStatus() == QProcess::NormalExit &&
            process.exitCode() == 0)
        {
            return {};
        }
        const QString errors = QString::fromUtf8(process.readAllStandardError()).trimmed();
        return std::unexpected(QStringLiteral("7z extraction failed for '%1': %2")
                                   .arg(m_paths.at(location.entryIndex),
                                        errors.isEmpty() ? QStringLiteral("7z exited with code %1").arg(process.exitCode())
                                                         : firstLineOf(errors)));
    }

private:
    QString m_exe;
    QString m_archivePath;
    QString m_password;
    std::vector<QString> m_paths;
};

QString commonParentOf(const QStringList& paths)
{
    QString common;
    for (const QString& path : paths)
    {
        const QString absolute = QFileInfo(path).absoluteFilePath();
        const QString parent = QFileInfo(absolute).absolutePath();
        if (common.isEmpty())
        {
            common = parent;
            continue;
        }
        while (!common.isEmpty()
               && QDir::cleanPath(parent).compare(QDir::cleanPath(common), Qt::CaseInsensitive) != 0
               && !QDir::cleanPath(parent).startsWith(QDir::cleanPath(common) + u'/', Qt::CaseInsensitive))
        {
            common = QFileInfo(common).absolutePath();
        }
    }
    return common.isEmpty() ? QStringLiteral(".") : common;
}

} // namespace

QString findSevenZipExecutable()
{
    // Portable first: 7z.exe (+ 7z.dll) placed next to FileCommander.exe
    // wins over any installed copy.
    const QString besideExe = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("7z.exe"));
    if (QFileInfo::exists(besideExe))
    {
        return besideExe;
    }
    const QString fromPath = QStandardPaths::findExecutable(QStringLiteral("7z"));
    if (!fromPath.isEmpty())
    {
        return fromPath;
    }
    const QStringList candidates = {
        qEnvironmentVariable("ProgramFiles") + QStringLiteral("/7-Zip/7z.exe"),
        QStringLiteral("C:/Program Files/7-Zip/7z.exe"),
        QStringLiteral("C:/Program Files (x86)/7-Zip/7z.exe"),
        QDir::homePath() + QStringLiteral("/scoop/shims/7z.exe"),
    };
    for (const QString& candidate : candidates)
    {
        if (!candidate.isEmpty() && QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    return {};
}

std::expected<OpenedArchive, QString> openSevenZipArchive(const QString& archivePath, const QString& password)
{
    const QString exe = findSevenZipExecutable();
    if (exe.isEmpty())
    {
        return std::unexpected(
            QStringLiteral("7z.exe not found (needed for encrypted or multi-volume 7z archives; place 7z.exe "
                           "next to FileCommander.exe or install 7-Zip)"));
    }

    QStringList arguments{QStringLiteral("l"), QStringLiteral("-slt"), QStringLiteral("-y")};
    arguments += passwordArgs(password);
    arguments.append(archivePath);
    const ProcessOutcome outcome = runSevenZip(exe, arguments);
    if (!outcome.ok)
    {
        return std::unexpected(QStringLiteral("7z listing failed for '%1': %2").arg(archivePath, outcome.errorText));
    }

    const QString listing = QString::fromUtf8(outcome.standardOutput).replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    auto backend = std::make_unique<SevenZipBackend>(exe, archivePath, password);
    OpenedArchive opened;
    const QStringList blocks = listing.split(QStringLiteral("\n\n"), Qt::SkipEmptyParts);
    for (const QString& block : blocks)
    {
        QHash<QString, QString> fields;
        for (const QString& line : block.split(u'\n'))
        {
            const qsizetype separator = line.indexOf(QStringLiteral(" = "));
            if (separator > 0)
            {
                fields.insert(line.left(separator).trimmed(), line.mid(separator + 3).trimmed());
            }
        }
        if (!fields.contains(QStringLiteral("Path")) || !fields.contains(QStringLiteral("Size")))
        {
            continue; // archive header block or noise
        }
        const QString rawPath = QDir::fromNativeSeparators(fields.value(QStringLiteral("Path")));
        const std::optional<QString> normalized = normalizeArchivePath(rawPath);
        if (!normalized || normalized->isEmpty())
        {
            opened.warnings.push_back({rawPath, QStringLiteral("Unsafe or empty 7z entry name skipped")});
            continue;
        }
        BackendEntry item;
        item.entry.path = *normalized;
        item.entry.isDirectory = fields.value(QStringLiteral("Folder")) == QStringLiteral("+");
        item.entry.size = item.entry.isDirectory ? 0 : fields.value(QStringLiteral("Size")).toULongLong();
        item.entry.compressedSize = fields.value(QStringLiteral("Compressed")).toULongLong();
        item.entry.modifiedTicks = parseSevenZipTime(fields.value(QStringLiteral("Modified")));
        item.entry.isEncrypted = fields.value(QStringLiteral("Encrypted")) == QStringLiteral("+");
        item.location.entryIndex = static_cast<std::uint32_t>(opened.entries.size());
        backend->addPath(*normalized);
        opened.entries.push_back(std::move(item));
    }
    opened.backend = std::move(backend);
    return opened;
}

std::expected<void, QString> createSevenZipArchive(const QString& archivePath, const QStringList& sourcePaths,
                                                    const CreateArchiveOptions& options)
{
    const QString exe = findSevenZipExecutable();
    if (exe.isEmpty())
    {
        return std::unexpected(
            QStringLiteral("7z.exe not found (needed to create encrypted or multi-volume 7z archives; place "
                           "7z.exe next to FileCommander.exe or install 7-Zip)"));
    }
    if (sourcePaths.isEmpty())
    {
        return std::unexpected(QStringLiteral("Nothing to archive"));
    }
    const QString commonParent = commonParentOf(sourcePaths);
    QStringList arguments{QStringLiteral("a"), QStringLiteral("-y")};
    // Solid mode is always passed explicitly: 7z.exe defaults to solid for the
    // 7z format, the setting's documented default is false (non-solid).
    arguments.append(QStringLiteral("-ms=")
                     + (sevenZipSolidEnabled() ? QStringLiteral("on") : QStringLiteral("off")));
    if (const int threads = sevenZipThreadCount(); threads > 0)
    {
        arguments.append(QStringLiteral("-mmt=") + QString::number(threads));
    }
    if (!options.password.isEmpty())
    {
        arguments.append(QStringLiteral("-mhe=on"));
        arguments += passwordArgs(options.password);
    }
    if (options.volumeSizeBytes > 0)
    {
        arguments.append(QStringLiteral("-v") + QString::number(options.volumeSizeBytes));
    }
    if (!options.recursive)
    {
        arguments.append(QStringLiteral("-r0"));
    }
    arguments.append(archivePath);
    for (const QString& source : sourcePaths)
    {
        arguments.append(QDir(commonParent).relativeFilePath(QFileInfo(source).absoluteFilePath()));
    }
    const ProcessOutcome outcome = runSevenZip(exe, arguments, commonParent);
    if (!outcome.ok)
    {
        return std::unexpected(QStringLiteral("7z creation failed: %1").arg(outcome.errorText));
    }
    return {};
}

} // namespace fc::detail
