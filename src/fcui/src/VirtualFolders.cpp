#include "fcui/VirtualFolders.h"

#include "fccore/Settings.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>

namespace fc {
namespace {

constexpr QLatin1String smartFoldersKey{"virtual/smartFolders"};
constexpr QLatin1String collectionsKey{"virtual/collections"};
constexpr QLatin1String smartFolderScheme{"smartfolder://"};
constexpr QLatin1String collectionScheme{"collection://"};
constexpr QLatin1String recycleBinScheme{"recyclebin://"};

QString encodedName(const QString& name)
{
    return QString::fromUtf8(QUrl::toPercentEncoding(name));
}

QJsonArray parseJsonArray(const QString& text)
{
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8());
    return document.isArray() ? document.array() : QJsonArray{};
}

QString toJsonText(const QJsonArray& array)
{
    return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

} // namespace

QString smartFolderPath(const QString& name)
{
    return smartFolderScheme + encodedName(name);
}

QString collectionPath(const QString& name)
{
    return collectionScheme + encodedName(name);
}

QString recycleBinPath()
{
    return QStringLiteral("recyclebin://");
}

bool parseVirtualFolderPath(const QString& path, VirtualFolderKind& kind, QString& name)
{
    kind = VirtualFolderKind::None;
    name.clear();
    if (path.compare(recycleBinScheme, Qt::CaseInsensitive) == 0)
    {
        kind = VirtualFolderKind::RecycleBin;
        return true;
    }
    QString encoded;
    if (path.startsWith(smartFolderScheme))
    {
        kind = VirtualFolderKind::SmartFolder;
        encoded = path.mid(smartFolderScheme.size());
    }
    else if (path.startsWith(collectionScheme))
    {
        kind = VirtualFolderKind::Collection;
        encoded = path.mid(collectionScheme.size());
    }
    else
    {
        return false;
    }
    name = QUrl::fromPercentEncoding(encoded.toUtf8());
    return !name.isEmpty();
}

bool isVirtualFolderPath(const QString& path)
{
    VirtualFolderKind kind;
    QString name;
    return parseVirtualFolderPath(path, kind, name);
}

QList<SmartFolderDef> loadSmartFolders()
{
    QList<SmartFolderDef> result;
    const QJsonArray array =
        parseJsonArray(Settings::instance().value(smartFoldersKey, QString{}).toString());
    for (const QJsonValue& value : array)
    {
        const QJsonObject object = value.toObject();
        SmartFolderDef definition;
        definition.name = object.value(QStringLiteral("name")).toString();
        definition.query = searchQueryFromJson(object.value(QStringLiteral("query")).toObject());
        if (!definition.name.isEmpty())
        {
            result.append(definition);
        }
    }
    return result;
}

void saveSmartFolders(const QList<SmartFolderDef>& definitions)
{
    QJsonArray array;
    for (const SmartFolderDef& definition : definitions)
    {
        QJsonObject object;
        object.insert(QStringLiteral("name"), definition.name);
        object.insert(QStringLiteral("query"), searchQueryToJson(definition.query));
        array.append(object);
    }
    Settings::instance().setValue(smartFoldersKey, toJsonText(array));
}

std::optional<SmartFolderDef> findSmartFolder(const QString& name)
{
    for (const SmartFolderDef& definition : loadSmartFolders())
    {
        if (definition.name.compare(name, Qt::CaseInsensitive) == 0)
        {
            return definition;
        }
    }
    return std::nullopt;
}

bool upsertSmartFolder(const SmartFolderDef& definition)
{
    if (definition.name.trimmed().isEmpty())
    {
        return false;
    }
    QList<SmartFolderDef> definitions = loadSmartFolders();
    for (SmartFolderDef& existing : definitions)
    {
        if (existing.name.compare(definition.name, Qt::CaseInsensitive) == 0)
        {
            existing = definition;
            saveSmartFolders(definitions);
            return true;
        }
    }
    definitions.append(definition);
    saveSmartFolders(definitions);
    return true;
}

bool removeSmartFolder(const QString& name)
{
    QList<SmartFolderDef> definitions = loadSmartFolders();
    const qsizetype before = definitions.size();
    definitions.removeIf(
        [&name](const SmartFolderDef& definition) { return definition.name.compare(name, Qt::CaseInsensitive) == 0; });
    if (definitions.size() == before)
    {
        return false;
    }
    saveSmartFolders(definitions);
    return true;
}

QList<FileCollectionDef> loadCollections()
{
    QList<FileCollectionDef> result;
    const QJsonArray array =
        parseJsonArray(Settings::instance().value(collectionsKey, QString{}).toString());
    for (const QJsonValue& value : array)
    {
        const QJsonObject object = value.toObject();
        FileCollectionDef definition;
        definition.name = object.value(QStringLiteral("name")).toString();
        for (const QJsonValue& entry : object.value(QStringLiteral("paths")).toArray())
        {
            definition.paths.append(entry.toString());
        }
        if (!definition.name.isEmpty())
        {
            result.append(definition);
        }
    }
    return result;
}

void saveCollections(const QList<FileCollectionDef>& definitions)
{
    QJsonArray array;
    for (const FileCollectionDef& definition : definitions)
    {
        QJsonObject object;
        object.insert(QStringLiteral("name"), definition.name);
        QJsonArray paths;
        for (const QString& path : definition.paths)
        {
            paths.append(path);
        }
        object.insert(QStringLiteral("paths"), paths);
        array.append(object);
    }
    Settings::instance().setValue(collectionsKey, toJsonText(array));
}

std::optional<FileCollectionDef> findCollection(const QString& name)
{
    for (const FileCollectionDef& definition : loadCollections())
    {
        if (definition.name.compare(name, Qt::CaseInsensitive) == 0)
        {
            return definition;
        }
    }
    return std::nullopt;
}

bool upsertCollection(const FileCollectionDef& definition)
{
    if (definition.name.trimmed().isEmpty())
    {
        return false;
    }
    QList<FileCollectionDef> definitions = loadCollections();
    for (FileCollectionDef& existing : definitions)
    {
        if (existing.name.compare(definition.name, Qt::CaseInsensitive) == 0)
        {
            existing = definition;
            saveCollections(definitions);
            return true;
        }
    }
    definitions.append(definition);
    saveCollections(definitions);
    return true;
}

bool removeCollection(const QString& name)
{
    QList<FileCollectionDef> definitions = loadCollections();
    const qsizetype before = definitions.size();
    definitions.removeIf(
        [&name](const FileCollectionDef& definition) { return definition.name.compare(name, Qt::CaseInsensitive) == 0; });
    if (definitions.size() == before)
    {
        return false;
    }
    saveCollections(definitions);
    return true;
}

bool addPathsToCollection(const QString& name, const QStringList& paths)
{
    if (name.trimmed().isEmpty())
    {
        return false;
    }
    QList<FileCollectionDef> definitions = loadCollections();
    for (FileCollectionDef& definition : definitions)
    {
        if (definition.name.compare(name, Qt::CaseInsensitive) == 0)
        {
            for (const QString& path : paths)
            {
                if (!definition.paths.contains(path, Qt::CaseInsensitive))
                {
                    definition.paths.append(path);
                }
            }
            saveCollections(definitions);
            return true;
        }
    }
    FileCollectionDef created;
    created.name = name;
    created.paths = paths;
    definitions.append(created);
    saveCollections(definitions);
    return true;
}

} // namespace fc
