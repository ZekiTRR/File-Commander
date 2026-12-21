#include "fcui/FileTags.h"

#include "fccore/Settings.h"

#include <QDir>
#include <QJsonArray>

#include <algorithm>
#include <QJsonDocument>
#include <QJsonObject>

namespace fc {
namespace {

constexpr const char* definitionsKey = "tags/definitionsV1";
constexpr const char* assignmentsKey = "tags/assignmentsV1";

struct Cache
{
    bool loaded = false;
    bool hookInstalled = false;
    QList<TagDefinition> definitions;
    QHash<QString, QStringList> assignments; // normalized path -> tag names
};

// True while persistDefinitions()/persistAssignments() writes Settings: the
// in-memory cache already reflects the change and the mutation notifies
// listeners itself, so the Settings::changed hook must not invalidate/reload
// or emit a duplicate notification.
bool internalWrite = false;

Cache& cache()
{
    static Cache instance;
    return instance;
}

void notifyTagsChanged()
{
    emit FileTagsNotifier::instance().changed();
}

QString normalizedKey(const QString& path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toLower();
}

QList<TagDefinition> defaultDefinitions()
{
    return {
        {QStringLiteral("Important"), QColor(QStringLiteral("#c0392b"))},
        {QStringLiteral("Work"), QColor(QStringLiteral("#3b82c4"))},
        {QStringLiteral("Personal"), QColor(QStringLiteral("#3aa655"))},
        {QStringLiteral("ToDo"), QColor(QStringLiteral("#e08a1e"))},
        {QStringLiteral("Later"), QColor(QStringLiteral("#8a8f98"))},
    };
}

void ensureLoaded()
{
    Cache& c = cache();
    if (!c.hookInstalled)
    {
        c.hookInstalled = true;
        QObject::connect(&Settings::instance(), &Settings::changed, [](const QString& key) {
            if (key.startsWith(QStringLiteral("tags/")) && !internalWrite)
            {
                cache().loaded = false;
                notifyTagsChanged();
            }
        });
    }
    if (c.loaded)
    {
        return;
    }
    c.loaded = true;
    c.definitions = defaultDefinitions();
    const QJsonDocument definitionsDoc =
        QJsonDocument::fromJson(Settings::instance().value(QLatin1String(definitionsKey)).toString().toUtf8());
    if (definitionsDoc.isArray())
    {
        QList<TagDefinition> loaded;
        for (const QJsonValue& value : definitionsDoc.array())
        {
            const QJsonObject object = value.toObject();
            const QString name = object.value(QStringLiteral("name")).toString();
            if (!name.isEmpty())
            {
                loaded.append({name, QColor(object.value(QStringLiteral("color")).toString())});
            }
        }
        if (!loaded.isEmpty())
        {
            c.definitions = loaded;
        }
    }

    c.assignments.clear();
    const QJsonDocument assignmentsDoc =
        QJsonDocument::fromJson(Settings::instance().value(QLatin1String(assignmentsKey)).toString().toUtf8());
    if (assignmentsDoc.isObject())
    {
        const QJsonObject object = assignmentsDoc.object();
        for (auto it = object.begin(); it != object.end(); ++it)
        {
            QStringList tags;
            for (const QJsonValue& tag : it.value().toArray())
            {
                tags.append(tag.toString());
            }
            if (!tags.isEmpty())
            {
                c.assignments.insert(it.key(), tags);
            }
        }
    }
}

void persistDefinitions()
{
    QJsonArray array;
    for (const TagDefinition& definition : cache().definitions)
    {
        QJsonObject object;
        object.insert(QStringLiteral("name"), definition.name);
        object.insert(QStringLiteral("color"), definition.color.name());
        array.append(object);
    }
    internalWrite = true;
    Settings::instance().setValue(QLatin1String(definitionsKey),
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    internalWrite = false;
}

void persistAssignments()
{
    QJsonObject object;
    for (auto it = cache().assignments.begin(); it != cache().assignments.end(); ++it)
    {
        QJsonArray tags;
        for (const QString& tag : it.value())
        {
            tags.append(tag);
        }
        object.insert(it.key(), tags);
    }
    internalWrite = true;
    Settings::instance().setValue(QLatin1String(assignmentsKey),
                                  QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
    internalWrite = false;
}

} // namespace

FileTagsNotifier& FileTagsNotifier::instance()
{
    static FileTagsNotifier notifier;
    return notifier;
}

QList<TagDefinition> FileTags::definitions()
{
    ensureLoaded();
    return cache().definitions;
}

void FileTags::saveDefinitions(const QList<TagDefinition>& definitions)
{
    ensureLoaded();
    cache().definitions = definitions;
    persistDefinitions();
    notifyTagsChanged();
}

TagDefinition FileTags::addDefinition(const QString& name, const QColor& color)
{
    ensureLoaded();
    const QString trimmed = name.trimmed();
    for (const TagDefinition& definition : cache().definitions)
    {
        if (definition.name.compare(trimmed, Qt::CaseInsensitive) == 0)
        {
            return definition;
        }
    }
    TagDefinition created{trimmed, color.isValid() ? color : QColor(QStringLiteral("#8a8f98"))};
    cache().definitions.append(created);
    persistDefinitions();
    notifyTagsChanged();
    return created;
}

QString FileTags::normalizedPathKey(const QString& path)
{
    return normalizedKey(path);
}

QStringList FileTags::tagsForPath(const QString& path)
{
    ensureLoaded();
    return cache().assignments.value(normalizedKey(path));
}

QStringList FileTags::tagsForNormalizedPath(const QString& key)
{
    ensureLoaded();
    return cache().assignments.value(key);
}

bool FileTags::hasAnyAssignments()
{
    ensureLoaded();
    return !cache().assignments.isEmpty();
}

QColor FileTags::colorForTag(const QString& name)
{
    ensureLoaded();
    for (const TagDefinition& definition : cache().definitions)
    {
        if (definition.name.compare(name, Qt::CaseInsensitive) == 0)
        {
            return definition.color;
        }
    }
    return {};
}

void FileTags::setTagsForPath(const QString& path, const QStringList& tags)
{
    ensureLoaded();
    const QString key = normalizedKey(path);
    if (tags.isEmpty())
    {
        cache().assignments.remove(key);
    }
    else
    {
        cache().assignments.insert(key, tags);
    }
    persistAssignments();
    notifyTagsChanged();
}

bool FileTags::hasTag(const QStringList& paths, const QString& tag)
{
    if (paths.isEmpty())
    {
        return false;
    }
    ensureLoaded();
    for (const QString& path : paths)
    {
        const QStringList tags = cache().assignments.value(normalizedKey(path));
        const bool found = std::any_of(tags.cbegin(), tags.cend(), [&tag](const QString& existing) {
            return existing.compare(tag, Qt::CaseInsensitive) == 0;
        });
        if (!found)
        {
            return false;
        }
    }
    return true;
}

void FileTags::toggleTag(const QStringList& paths, const QString& tag)
{
    ensureLoaded();
    const bool removeEverywhere = hasTag(paths, tag);
    for (const QString& path : paths)
    {
        QStringList tags = cache().assignments.value(normalizedKey(path));
        QStringList kept;
        for (const QString& existing : tags)
        {
            if (existing.compare(tag, Qt::CaseInsensitive) != 0)
            {
                kept.append(existing);
            }
        }
        if (!removeEverywhere && kept.size() == tags.size())
        {
            kept.append(tag);
        }
        if (kept.isEmpty())
        {
            cache().assignments.remove(normalizedKey(path));
        }
        else
        {
            cache().assignments.insert(normalizedKey(path), kept);
        }
    }
    persistAssignments();
    notifyTagsChanged();
}

} // namespace fc
