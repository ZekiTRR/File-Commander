#pragma once

#include <QColor>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

namespace fc {

struct TagDefinition
{
    QString name;
    QColor color;
};

// Per-file colored tags, stored portably in Settings next to the
// executable:
//   tags/definitionsV1   JSON array of {"name": ..., "color": "#rrggbb"}
//   tags/assignmentsV1   JSON object mapping normalized absolute path
//                        (forward slashes, lowercased) to tag names
// An in-memory cache fronts the Settings values (invalidated when either
// key changes through Settings), so model painting can consult tags
// without parsing JSON per cell. GUI-thread only, like the models.
class FileTags final
{
public:
    // Built-in definitions used until the user saves their own list.
    [[nodiscard]] static QList<TagDefinition> definitions();
    static void saveDefinitions(const QList<TagDefinition>& definitions);
    // Adds a definition (case-insensitive name de-duplication) and returns
    // the stored definition.
    static TagDefinition addDefinition(const QString& name, const QColor& color);

    [[nodiscard]] static QStringList tagsForPath(const QString& path);
    [[nodiscard]] static QColor colorForTag(const QString& name);
    static void setTagsForPath(const QString& path, const QStringList& tags);

    // True when every path carries the tag.
    [[nodiscard]] static bool hasTag(const QStringList& paths, const QString& tag);
    // If every path has the tag, removes it from all; otherwise adds it
    // to all paths that lack it.
    static void toggleTag(const QStringList& paths, const QString& tag);

private:
    FileTags() = delete;
};

} // namespace fc
