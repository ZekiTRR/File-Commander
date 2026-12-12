#include "fcui/ContextMenuItems.h"

#include "fccore/Settings.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>

namespace fc {
namespace {

constexpr QLatin1String customItemsKey{"contextMenu/customItemsV1"};

QString quotedJoined(const QStringList& paths)
{
    QStringList quoted;
    quoted.reserve(paths.size());
    for (const QString& path : paths)
    {
        quoted.append(QStringLiteral("\"%1\"").arg(QString(path).replace(u'"', QStringLiteral("\\\""))));
    }
    return quoted.join(u' ');
}

QStringList effectivePaths(const QStringList& paths, const QString& directory)
{
    if (!paths.isEmpty())
    {
        return paths;
    }
    return directory.isEmpty() ? QStringList{} : QStringList{directory};
}

} // namespace

QList<ContextMenuCustomItem> loadContextMenuCustomItems()
{
    QList<ContextMenuCustomItem> items;
    const QString text = Settings::instance().value(customItemsKey, QString{}).toString();
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
    if (!document.isArray())
    {
        return items;
    }
    for (const QJsonValue& value : document.array())
    {
        const QJsonObject object = value.toObject();
        ContextMenuCustomItem item;
        item.name = object.value(QStringLiteral("name")).toString();
        item.command = object.value(QStringLiteral("command")).toString();
        for (const QJsonValue& argument : object.value(QStringLiteral("arguments")).toArray())
        {
            item.arguments.append(argument.toString());
        }
        item.appliesTo = object.value(QStringLiteral("appliesTo")).toString(QStringLiteral("any"));
        item.enabled = object.value(QStringLiteral("enabled")).toBool(true);
        item.separatorBefore = object.value(QStringLiteral("separatorBefore")).toBool(false);
        item.iconPath = object.value(QStringLiteral("icon")).toString();
        item.iconIndex = object.value(QStringLiteral("iconIndex")).toInt(0);
        item.workingDirectory = object.value(QStringLiteral("workDir")).toString();
        item.runMode = object.value(QStringLiteral("runMode")).toInt(0);
        item.throughShell = object.value(QStringLiteral("throughShell")).toBool(false);
        item.closeShell = object.value(QStringLiteral("closeShell")).toBool(true);
        if (!item.name.isEmpty())
        {
            items.append(item);
        }
    }
    return items;
}

void saveContextMenuCustomItems(const QList<ContextMenuCustomItem>& items)
{
    QJsonArray array;
    for (const ContextMenuCustomItem& item : items)
    {
        QJsonObject object;
        object.insert(QStringLiteral("name"), item.name);
        object.insert(QStringLiteral("command"), item.command);
        QJsonArray arguments;
        for (const QString& argument : item.arguments)
        {
            arguments.append(argument);
        }
        object.insert(QStringLiteral("arguments"), arguments);
        object.insert(QStringLiteral("appliesTo"), item.appliesTo);
        object.insert(QStringLiteral("enabled"), item.enabled);
        object.insert(QStringLiteral("separatorBefore"), item.separatorBefore);
        object.insert(QStringLiteral("icon"), item.iconPath);
        object.insert(QStringLiteral("iconIndex"), item.iconIndex);
        object.insert(QStringLiteral("workDir"), item.workingDirectory);
        object.insert(QStringLiteral("runMode"), item.runMode);
        object.insert(QStringLiteral("throughShell"), item.throughShell);
        object.insert(QStringLiteral("closeShell"), item.closeShell);
        array.append(object);
    }
    const QString text = QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
    Settings::instance().setValue(customItemsKey, text);
}

QList<ContextMenuCustomItem> matchingContextMenuItems(const QList<ContextMenuCustomItem>& items,
                                                      const QStringList& paths, const QString& directory)
{
    Q_UNUSED(directory);
    const bool background = paths.isEmpty();
    bool hasFile = false;
    bool hasFolder = false;
    for (const QString& path : paths)
    {
        if (QFileInfo(path).isDir())
        {
            hasFolder = true;
        }
        else
        {
            hasFile = true;
        }
    }

    QList<ContextMenuCustomItem> matching;
    for (const ContextMenuCustomItem& item : items)
    {
        if (!item.enabled || item.name.isEmpty())
        {
            continue;
        }
        bool applies = false;
        if (item.appliesTo == QStringLiteral("files"))
        {
            applies = !background && hasFile;
        }
        else if (item.appliesTo == QStringLiteral("folders"))
        {
            applies = !background && hasFolder;
        }
        else if (item.appliesTo == QStringLiteral("background"))
        {
            applies = background;
        }
        else // "any" and unknown values
        {
            applies = true;
        }
        if (applies)
        {
            matching.append(item);
        }
    }
    return matching;
}

QString expandContextMenuPlaceholders(const QString& text, const QString& activeDirectory,
                                      const QString& otherDirectory, const QStringList& paths,
                                      const QString& directory)
{
    const QStringList effective = effectivePaths(paths, directory);
    QString result;
    result.reserve(text.size());
    for (int i = 0; i < text.size();)
    {
        const QChar ch = text.at(i);
        if (ch == u'%' && i + 1 < text.size())
        {
            const QChar next = text.at(i + 1);
            if (next == u'p')
            {
                result += activeDirectory;
                i += 2;
                continue;
            }
            if (next == u't')
            {
                result += otherDirectory;
                i += 2;
                continue;
            }
            if (next == u'd')
            {
                result += directory;
                i += 2;
                continue;
            }
            if (next == u'f')
            {
                result += effective.isEmpty() ? QString() : effective.first();
                i += 2;
                continue;
            }
            if (next == u'n')
            {
                result += quotedJoined(effective);
                i += 2;
                continue;
            }
            if (next == u'%')
            {
                result += u'%';
                i += 2;
                continue;
            }
        }
        result += ch;
        ++i;
    }
    return result;
}

bool runContextMenuCustomItem(const ContextMenuCustomItem& item, const QString& activeDirectory,
                              const QString& otherDirectory, const QStringList& paths, const QString& directory)
{
    const QString program =
        expandContextMenuPlaceholders(item.command, activeDirectory, otherDirectory, paths, directory).trimmed();
    if (program.isEmpty())
    {
        return false;
    }
    QStringList arguments;
    arguments.reserve(item.arguments.size());
    for (const QString& argument : item.arguments)
    {
        arguments.append(
            expandContextMenuPlaceholders(argument, activeDirectory, otherDirectory, paths, directory));
    }
    const QString workingDirectory = QFileInfo(directory).isDir() ? directory : activeDirectory;
    return QProcess::startDetached(program, arguments, workingDirectory);
}

} // namespace fc
