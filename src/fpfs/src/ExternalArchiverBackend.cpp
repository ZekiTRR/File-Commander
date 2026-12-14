#include "ExternalArchiverBackend.h"

#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fccore/Settings.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>

#include <expected>
#include <utility>
#include <vector>

namespace fc::detail {
namespace {

// Substitutes the command-template placeholders. Every substituted path is
// wrapped in double quotes so paths containing spaces survive
// QProcess::splitCommand as a single argument; templates must therefore not
// add their own quotes around a placeholder. Values that cannot be
// represented inside one quoted argument (a literal quote, CR/LF, NUL) are
// rejected instead of being spliced into the command line: an archive entry
// named  x" -o"C:\Startup" "y  would otherwise become extra archiver
// arguments.
std::expected<QString, QString> substitutePlaceholders(const QString& commandTemplate, const QString& archivePath,
                                                       const QString& innerPath = {},
                                                       const QString& destinationDirectory = {},
                                                       const QString& sourcePath = {}, const QString& password = {})
{
    const auto isSafe = [](const QString& value) {
        return !value.contains(QChar(u'"')) && !value.contains(QChar(u'\r')) && !value.contains(QChar(u'\n'))
            && !value.contains(QChar(u'\0'));
    };
    for (const QString& value : {archivePath, innerPath, destinationDirectory, sourcePath, password})
    {
        if (!isSafe(value))
        {
            return std::unexpected(
                QStringLiteral("External archiver argument contains a quote or control character: %1").arg(value));
        }
    }
    QString result = commandTemplate;
    result.replace(QStringLiteral("%A"), u'"' + archivePath + u'"');
    result.replace(QStringLiteral("%F"), u'"' + innerPath + u'"');
    result.replace(QStringLiteral("%D"), u'"' + destinationDirectory + u'"');
    result.replace(QStringLiteral("%S"), u'"' + sourcePath + u'"');
    // Substituted last so a password containing a literal %A/%F/%S survives.
    result.replace(QStringLiteral("%P"), u'"' + password + u'"');
    return result;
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

ProcessOutcome runCommandTemplate(const QString& commandTemplate, const QString& archivePath,
                                  const QString& innerPath = {}, const QString& sourcePath = {},
                                  const QString& password = {})
{
    const std::expected<QString, QString> commandLine =
        substitutePlaceholders(commandTemplate, archivePath, innerPath, {}, sourcePath, password);
    if (!commandLine)
    {
        return {false, {}, commandLine.error()};
    }
    const QStringList parts = QProcess::splitCommand(*commandLine);
    if (parts.isEmpty())
    {
        return {false, {}, QStringLiteral("empty external archiver command")};
    }

    QProcess process;
    process.setProgram(parts.first());
    if (parts.size() > 1)
    {
        process.setArguments(parts.mid(1));
    }
    process.start();
    if (!process.waitForFinished(120000))
    {
        const QString failure = process.error() == QProcess::FailedToStart
                                    ? QStringLiteral("failed to start '%1': %2").arg(parts.first(), process.errorString())
                                    : QStringLiteral("timed out running '%1'").arg(parts.first());
        process.kill();
        process.waitForFinished(5000);
        return {false, {}, failure};
    }
    const QByteArray output = process.readAllStandardOutput();
    const QString errors = QString::fromUtf8(process.readAllStandardError()).trimmed();
    const bool ok = process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    // On failure prefer the first stderr line, then the first stdout line
    // (archivers commonly report add errors on stdout), else the exit code.
    const QString stdoutText = QString::fromUtf8(output).trimmed();
    return {ok,
            output,
            ok ? QString{}
               : (!errors.isEmpty() ? firstLineOf(errors)
                                     : !stdoutText.isEmpty()
                                           ? firstLineOf(stdoutText)
                                           : QStringLiteral("'%1' exited with code %2")
                                                 .arg(parts.first())
                                                 .arg(process.exitCode()))};
}

class ExternalArchiverBackend final : public ArchiveBackend
{
public:
    ExternalArchiverBackend(ExternalArchiverDefinition definition, QString archivePath)
        : m_definition(std::move(definition)), m_archivePath(std::move(archivePath))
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
            return std::unexpected(
                QStringLiteral("external archiver entry index %1 out of range in '%2'")
                    .arg(location.entryIndex)
                    .arg(m_archivePath));
        }
        const QString& innerPath = m_paths.at(location.entryIndex);
        const ProcessOutcome outcome = runCommandTemplate(m_definition.extractCommand, m_archivePath, innerPath);
        if (!outcome.ok)
        {
            return std::unexpected(QStringLiteral("External archiver extraction failed for '%1' in '%2': %3")
                                       .arg(innerPath, m_archivePath, outcome.errorText));
        }
        // stdout is captured fully (see ExternalArchiverBackend.h): readFile
        // caps by the listed size up front, extract() reads unbounded.
        return outcome.standardOutput;
    }

private:
    ExternalArchiverDefinition m_definition;
    QString m_archivePath;
    std::vector<QString> m_paths;
};

QString normalizeExtension(const QString& rawExtension)
{
    QString extension = rawExtension.trimmed().toLower();
    if (extension.startsWith(u'.'))
    {
        extension.remove(0, 1);
    }
    return extension;
}

}  // namespace

std::vector<ExternalArchiverDefinition> loadExternalArchiverDefinitions()
{
    std::vector<ExternalArchiverDefinition> definitions;
    const QString text = Settings::instance().value(QString::fromLatin1(externalArchiversSettingsKey)).toString();
    if (text.trimmed().isEmpty())
    {
        return definitions;
    }
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
    if (!document.isArray())
    {
        return definitions;
    }
    for (const QJsonValue& value : document.array())
    {
        if (!value.isObject())
        {
            continue;
        }
        const QJsonObject object = value.toObject();
        ExternalArchiverDefinition definition;
        for (const QJsonValue& extensionValue : object.value(QStringLiteral("extensions")).toArray())
        {
            if (extensionValue.isString())
            {
                const QString extension = normalizeExtension(extensionValue.toString());
                if (!extension.isEmpty() && !definition.extensions.contains(extension))
                {
                    definition.extensions.append(extension);
                }
            }
        }
        definition.listCommand = object.value(QStringLiteral("list")).toString();
        definition.extractCommand = object.value(QStringLiteral("extract")).toString();
        definition.testCommand = object.value(QStringLiteral("test")).toString();
        definition.addCommand = object.value(QStringLiteral("add")).toString();
        if (definition.isUsableForReading())
        {
            definitions.push_back(std::move(definition));
        }
    }
    return definitions;
}

std::optional<ExternalArchiverDefinition> findExternalArchiverDefinition(const QString& filePath)
{
    for (const ExternalArchiverDefinition& definition : loadExternalArchiverDefinitions())
    {
        if (definition.matches(filePath))
        {
            return definition;
        }
    }
    return std::nullopt;
}

std::expected<void, QString> createExternalArchiverArchive(const QString& archivePath,
                                                           const QStringList& sourcePaths,
                                                           const CreateArchiveOptions& options)
{
    if (archivePath.trimmed().isEmpty())
    {
        return std::unexpected(QStringLiteral("Archive path is empty"));
    }
    if (sourcePaths.isEmpty())
    {
        return std::unexpected(QStringLiteral("Nothing to archive"));
    }

    const std::optional<ExternalArchiverDefinition> definition = findExternalArchiverDefinition(archivePath);
    if (!definition)
    {
        return std::unexpected(
            QStringLiteral("No external archiver definition matches '%1' (suffix '.%2'); configure an entry in "
                           "Settings (%3) whose \"extensions\" list this suffix")
                .arg(archivePath,
                     QFileInfo(archivePath).suffix().toLower(),
                     QString::fromLatin1(externalArchiversSettingsKey)));
    }
    if (definition->addCommand.trimmed().isEmpty())
    {
        return std::unexpected(QStringLiteral("external archiver for .%1 is read-only (no add command configured)")
                                   .arg(QFileInfo(archivePath).suffix().toLower()));
    }

    const QString absoluteArchivePath = QFileInfo(archivePath).absoluteFilePath();
    for (const QString& sourcePath : sourcePaths)
    {
        const QFileInfo sourceInfo(sourcePath);
        if (!sourceInfo.exists())
        {
            return std::unexpected(QStringLiteral("Source path does not exist: %1").arg(sourcePath));
        }
        // One invocation per source (%A/%S absolute, %P = options.password).
        // Directories are passed as-is: entry walking/recursion (and any
        // trailing-'/' directory entry) is the archiver's business, since
        // there is no placeholder for options.recursive.
        const ProcessOutcome outcome = runCommandTemplate(definition->addCommand, absoluteArchivePath, {},
                                                          sourceInfo.absoluteFilePath(), options.password);
        if (!outcome.ok)
        {
            return std::unexpected(QStringLiteral("External archiver creation failed for '%1' -> '%2': %3")
                                       .arg(sourceInfo.absoluteFilePath(), absoluteArchivePath, outcome.errorText));
        }
    }
    if (!QFileInfo::exists(absoluteArchivePath))
    {
        return std::unexpected(
            QStringLiteral("External archiver did not create the archive file: %1").arg(absoluteArchivePath));
    }
    return {};
}

std::expected<OpenedArchive, QString> openExternalArchiverArchive(const QString& archivePath,
                                                                  const ExternalArchiverDefinition& definition)
{
    if (!definition.matches(archivePath))
    {
        return std::unexpected(
            QStringLiteral("No external archiver definition matches '%1' (suffix '.%2'); configure an entry in "
                           "Settings (%3) whose \"extensions\" list this suffix")
                .arg(archivePath,
                     QFileInfo(archivePath).suffix().toLower(),
                     QString::fromLatin1(externalArchiversSettingsKey)));
    }
    if (definition.listCommand.trimmed().isEmpty())
    {
        return std::unexpected(
            QStringLiteral("External archiver definition for '%1' has no \"list\" command").arg(archivePath));
    }
    if (definition.extractCommand.trimmed().isEmpty())
    {
        return std::unexpected(
            QStringLiteral("External archiver definition for '%1' has no \"extract\" command").arg(archivePath));
    }

    const ProcessOutcome outcome = runCommandTemplate(definition.listCommand, archivePath);
    if (!outcome.ok)
    {
        return std::unexpected(QStringLiteral("External archiver listing failed for '%1': %2")
                                   .arg(archivePath, outcome.errorText));
    }

    QString listing = QString::fromUtf8(outcome.standardOutput);
    if (listing.startsWith(QChar(0xFEFF)))
    {
        listing.remove(0, 1);
    }
    listing.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    listing.replace(u'\r', u'\n');

    auto backend = std::make_unique<ExternalArchiverBackend>(definition, archivePath);
    OpenedArchive opened;
    for (const QString& line : listing.split(u'\n'))
    {
        const QString trimmedLine = line.trimmed();
        if (trimmedLine.isEmpty() || trimmedLine.startsWith(u'#'))
        {
            continue;
        }
        const QStringList fields = line.split(u'\t', Qt::KeepEmptyParts);
        const QString rawInnerPath = fields.value(0).trimmed();
        if (rawInnerPath.isEmpty())
        {
            continue;
        }
        const bool isDirectory = rawInnerPath.endsWith(u'/') || rawInnerPath.endsWith(u'\\');
        const std::optional<QString> normalized = normalizeArchivePath(rawInnerPath);
        if (!normalized || normalized->isEmpty())
        {
            opened.warnings.push_back({rawInnerPath, QStringLiteral("Unsafe or empty entry name skipped")});
            continue;
        }

        BackendEntry item;
        item.entry.path = *normalized;
        item.entry.isDirectory = isDirectory;
        if (!isDirectory && fields.size() > 1)
        {
            bool sizeOk = false;
            const qulonglong size = fields.at(1).trimmed().toULongLong(&sizeOk);
            item.entry.size = sizeOk ? size : 0;
        }
        if (fields.size() > 2)
        {
            bool timeOk = false;
            const qint64 seconds = fields.at(2).trimmed().toLongLong(&timeOk);
            if (timeOk)
            {
                item.entry.modifiedTicks = filetimeTicksFromUnixSeconds(seconds);
            }
        }
        // fields.at(3) (attributes, when present) is currently ignored.
        item.location.entryIndex = static_cast<std::uint32_t>(opened.entries.size());
        // Keep the path exactly as listed for %F substitution; the provider
        // sees the normalized path.
        backend->addPath(rawInnerPath);
        opened.entries.push_back(std::move(item));
    }
    opened.backend = std::move(backend);
    return opened;
}

}  // namespace fc::detail
