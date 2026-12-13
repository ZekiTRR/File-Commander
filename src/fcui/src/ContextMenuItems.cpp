#include "fcui/ContextMenuItems.h"

#include "fccore/Settings.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMainWindow>
#include <QMessageBox>
#include <QStatusBar>
#include <QWidget>
#include <QDebug>

namespace fc {
namespace {

constexpr QLatin1String customItemsKey{"contextMenu/customItemsV1"};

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
    // Legacy-compatible wrapper over the unified placeholder engine:
    // background clicks substitute the directory for %f/%n via the
    // cursor fallback, and %d is the clicked directory.
    placeholders::Context ctx;
    ctx.activeDirectory = activeDirectory;
    ctx.otherDirectory = otherDirectory;
    ctx.selectedPaths = paths;
    ctx.cursorPath = paths.isEmpty() ? directory : paths.first();
    return placeholders::expand(text, ctx).text;
}

bool runContextMenuCustomItem(const ContextMenuCustomItem& item, const placeholders::Context& ctx, QWidget* parent)
{
    placeholders::LaunchOptions options;
    options.workingDirectory = item.workingDirectory;
    options.runMode = item.runMode;
    options.throughShell = item.throughShell;
    options.closeShell = item.closeShell;
    options.parent = parent;
    QString error;
    const bool ok = placeholders::launch(item.command, item.arguments, options, ctx, &error);
    if (!ok)
    {
        qWarning() << "ContextMenuItems: failed to run" << item.command << error;
        // Surface the failure instead of silently doing nothing (the
        // user just clicked a visible menu item).
        const QString message =
            error.isEmpty()
                ? QCoreApplication::translate("ContextMenuItems", "Could not run \"%1\".").arg(item.command)
                : QCoreApplication::translate("ContextMenuItems", "Could not run \"%1\":\n%2")
                      .arg(item.command, error);
        if (auto* window = qobject_cast<QMainWindow*>(parent); window != nullptr && window->statusBar() != nullptr)
        {
            window->statusBar()->showMessage(message, 5000);
        }
        else if (parent != nullptr)
        {
            QMessageBox::warning(parent, QCoreApplication::translate("ContextMenuItems", "Context Menu"), message);
        }
    }
    return ok;
}

} // namespace fc
