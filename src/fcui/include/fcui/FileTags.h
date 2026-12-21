#pragma once

#include <QColor>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

namespace fc {

struct TagDefinition
{
    QString name;
    QColor color;
};

// Emits changed() whenever tag definitions or path assignments change,
// whether through FileTags itself or through Settings ("tags/" keys).
// Models subscribe to it to rebuild cached tag text/colors without
// re-normalizing paths on every data() call. GUI-thread only.
class FileTagsNotifier final : public QObject
{
    Q_OBJECT

public:
    [[nodiscard]] static FileTagsNotifier& instance();

signals:
    void changed();

private:
    FileTagsNotifier() = default;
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
    // Normalizes a path exactly like tagsForPath() does (forward slashes,
    // cleanPath, lowercase). Exposed for callers that cache per-entry keys
    // once per snapshot instead of re-normalizing on every lookup.
    [[nodiscard]] static QString normalizedPathKey(const QString& path);
    // Fast lookup for callers that already hold a normalizedPathKey() result.
    [[nodiscard]] static QStringList tagsForNormalizedPath(const QString& key);
    // True when at least one path carries tags: lets bulk rebuilds skip the
    // per-entry key normalization entirely when no tags exist.
    [[nodiscard]] static bool hasAnyAssignments();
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
