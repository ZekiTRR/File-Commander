#pragma once

#include "fcsearch/SearchQuery.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace fc {

// A Smart Folder is a saved SearchQuery shown as a flat virtual listing;
// a File Collection is an explicit, user-curated list of paths. Both live
// under pseudo-URLs ("smartfolder://<name>", "collection://<name>", names
// percent-encoded) and are persisted as JSON in Settings.

struct SmartFolderDef
{
    QString name;
    SearchQuery query;
};

struct FileCollectionDef
{
    QString name;
    QStringList paths;
};

enum class VirtualFolderKind
{
    None,
    SmartFolder,
    Collection,
    RecycleBin,
};

[[nodiscard]] QString smartFolderPath(const QString& name);
[[nodiscard]] QString collectionPath(const QString& name);
// The built-in Recycle Bin listing ("recyclebin://").
[[nodiscard]] QString recycleBinPath();

// Parses "smartfolder://<encoded name>" / "collection://<encoded name>" and
// the built-in "recyclebin://" path. Returns false for unrelated paths.
[[nodiscard]] bool parseVirtualFolderPath(const QString& path, VirtualFolderKind& kind, QString& name);
[[nodiscard]] bool isVirtualFolderPath(const QString& path);

[[nodiscard]] QList<SmartFolderDef> loadSmartFolders();
void saveSmartFolders(const QList<SmartFolderDef>& definitions);
[[nodiscard]] std::optional<SmartFolderDef> findSmartFolder(const QString& name);
bool upsertSmartFolder(const SmartFolderDef& definition);
bool removeSmartFolder(const QString& name);

[[nodiscard]] QList<FileCollectionDef> loadCollections();
void saveCollections(const QList<FileCollectionDef>& definitions);
[[nodiscard]] std::optional<FileCollectionDef> findCollection(const QString& name);
bool upsertCollection(const FileCollectionDef& definition);
bool removeCollection(const QString& name);
// Appends paths that are not already present; creates the collection when
// it does not exist yet. Returns false for an empty name.
bool addPathsToCollection(const QString& name, const QStringList& paths);

} // namespace fc
