#include "fcui/FindDialog.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "fcsearch/SearchEngine.h"
#include "fcsearch/SearchQuery.h"
#include "fcwin/DirectoryChangeWatcher.h"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringView>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <limits>
#include <utility>
#include <vector>

namespace fc {
namespace {

QString formatSize(qint64 bytes)
{
    constexpr std::array<const char*, 5> unitNames{"B", "KB", "MB", "GB", "TB"};
    if (bytes < 1024)
    {
        return QString::number(bytes) + QStringLiteral(" B");
    }
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit + 1 < static_cast<int>(unitNames.size()))
    {
        value /= 1024.0;
        ++unit;
    }
    return QString::number(value, 'f', 1) + u' ' + QLatin1String(unitNames[static_cast<std::size_t>(unit)]);
}

qint64 ticksFromDateTime(const QDateTime& time)
{
    return (time.toUTC().toMSecsSinceEpoch() + 11644473600000LL) * 10000LL;
}

bool hasWildcard(const QString& text)
{
    return text.contains(u'*') || text.contains(u'?') || text.contains(u'[');
}

bool regexMatchesView(const QRegularExpression& expression, QStringView view)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    return expression.matchView(view).hasMatch();
#else
    return expression.match(view).hasMatch();
#endif
}

QStringView leafNameView(QStringView path)
{
    const qsizetype slash = std::max(path.lastIndexOf(u'/'), path.lastIndexOf(u'\\'));
    return slash >= 0 ? path.mid(slash + 1) : path;
}

// Maps the parts of a SearchQuery the light index can serve; anything else
// (regex, content, hashes, special modes, archive search, complex masks)
// reports whyNot and the caller falls back to a live search.
bool tryMapToIndexQuery(const SearchQuery& query, FileIndexQuery& out, QString& whyNot)
{
    if (!query.nameRegex.isEmpty())
    {
        whyNot = QStringLiteral("regular expressions");
        return false;
    }
    if (!query.contentText.isEmpty() || !query.expectedHash.isEmpty() || !query.signatureHex.isEmpty())
    {
        whyNot = QStringLiteral("content/hash/signature matching");
        return false;
    }
    if (query.findDuplicates || query.emptyFilesOnly || query.emptyDirectoriesOnly)
    {
        whyNot = QStringLiteral("special search modes");
        return false;
    }
    if (query.searchInsideArchives)
    {
        whyNot = QStringLiteral("searching inside archives");
        return false;
    }

    for (const QString& rawPart : query.nameMask.split(u';', Qt::SkipEmptyParts))
    {
        const QString part = rawPart.trimmed();
        if (part.isEmpty() || part == QStringLiteral("*"))
        {
            continue;
        }
        if (part.startsWith(u"*.") && !hasWildcard(part.mid(2)) && !part.mid(2).contains(u'.'))
        {
            out.extensions.append(part.mid(2).toLower());
            continue;
        }
        QString substring;
        if (part.startsWith(u'*') && part.endsWith(u'*') && part.size() > 2
            && !hasWildcard(part.mid(1, part.size() - 2)))
        {
            substring = part.mid(1, part.size() - 2);
        }
        else if (!hasWildcard(part))
        {
            substring = part;
        }
        else
        {
            whyNot = QStringLiteral("the file mask \"%1\"").arg(part);
            return false;
        }
        if (!out.nameContains.isEmpty() && out.nameContains.compare(substring, Qt::CaseInsensitive) != 0)
        {
            whyNot = QStringLiteral("a mask with several name parts");
            return false;
        }
        out.nameContains = substring;
    }

    for (const MetadataPredicate& predicate : query.metadataPredicates)
    {
        const QString key = predicate.key.trimmed().toLower();
        const bool containsLike = predicate.op == QStringLiteral("contains")
                                  || predicate.op == QStringLiteral("=");
        if (!containsLike || predicate.value.isEmpty())
        {
            whyNot = QStringLiteral("the metadata predicate \"%1\"").arg(predicate.key);
            return false;
        }
        if (key == QStringLiteral("exif.make"))
        {
            out.exifMakeContains = predicate.value;
        }
        else if (key == QStringLiteral("audio.artist"))
        {
            out.audioArtistContains = predicate.value;
        }
        else if (key == QStringLiteral("version.company"))
        {
            out.versionCompanyContains = predicate.value;
        }
        else
        {
            whyNot = QStringLiteral("the metadata predicate \"%1\"").arg(predicate.key);
            return false;
        }
    }

    out.minSize = static_cast<qint64>(std::min<std::uint64_t>(query.minSize, 0x7fffffffffffffffULL));
    out.maxSize = query.maxSize == 0
                      ? 0
                      : static_cast<qint64>(std::min<std::uint64_t>(query.maxSize, 0x7fffffffffffffffULL));
    if (query.modifiedAfter.isValid())
    {
        out.modifiedAfterTicks = ticksFromDateTime(query.modifiedAfter);
    }
    if (query.modifiedBefore.isValid())
    {
        out.modifiedBeforeTicks = ticksFromDateTime(query.modifiedBefore);
    }
    out.attributeRequired = query.attributeRequired;
    out.attributeForbidden = query.attributeForbidden;
    return true;
}

// Post-filter for indexed results: exclusions and the non-recursive option
// are not part of the FileIndexQuery. The masks are compiled once per search
// instead of once per match; path inspection works on views without
// splitting every path into a QStringList.
class IndexedExclusionFilter
{
public:
    explicit IndexedExclusionFilter(const SearchQuery& query)
        : m_root(QDir::fromNativeSeparators(query.rootPath))
        , m_rootWithSlash(m_root + u'/')
        , m_includeSubdirectories(query.includeSubdirectories)
    {
        for (const QString& rawExtension : query.excludeExtensions)
        {
            QString extension = rawExtension.trimmed().toLower();
            if (extension.startsWith(u'.'))
            {
                extension = extension.mid(1);
            }
            if (!extension.isEmpty())
            {
                m_extensions.insert(extension);
            }
        }
        const auto wildcardOptions = query.caseSensitive ? QRegularExpression::NoPatternOption
                                                         : QRegularExpression::CaseInsensitiveOption;
        for (const QString& rawMask : query.excludeNameMask.split(u';', Qt::SkipEmptyParts))
        {
            const QString mask = rawMask.trimmed();
            if (!mask.isEmpty())
            {
                m_nameMasks.append(QRegularExpression(
                    QStringLiteral("\\A(?:%1)\\z").arg(QRegularExpression::wildcardToRegularExpression(mask)),
                    wildcardOptions));
            }
        }
        for (const QString& rawMask : query.excludeDirectories)
        {
            const QString mask = rawMask.trimmed();
            if (!mask.isEmpty())
            {
                m_directoryMasks.append(QRegularExpression(
                    QStringLiteral("\\A(?:%1)\\z").arg(QRegularExpression::wildcardToRegularExpression(mask)),
                    QRegularExpression::CaseInsensitiveOption));
            }
        }
    }

    [[nodiscard]] bool excludes(const QString& path) const
    {
        QString normalizedStorage;
        QStringView normalizedPath = path;
        if (path.contains(u'\\'))
        {
            normalizedStorage = QDir::fromNativeSeparators(path);
            normalizedPath = normalizedStorage;
        }
        QStringView relative = normalizedPath;
        if (normalizedPath.size() > m_root.size() && normalizedPath.startsWith(m_rootWithSlash))
        {
            relative = normalizedPath.mid(m_root.size() + 1);
        }
        else if (normalizedPath.compare(m_root, Qt::CaseInsensitive) == 0)
        {
            return true;
        }

        // Count non-empty '/' segments and remember the last one.
        qsizetype segmentCount = 0;
        qsizetype lastStart = 0;
        qsizetype lastEnd = 0;
        for (qsizetype start = 0, i = 0; i <= relative.size(); ++i)
        {
            if (i == relative.size() || relative.at(i) == u'/')
            {
                if (i > start)
                {
                    ++segmentCount;
                    lastStart = start;
                    lastEnd = i;
                }
                start = i + 1;
            }
        }
        if (!m_includeSubdirectories && segmentCount > 1)
        {
            return true;
        }
        const QStringView leaf = segmentCount > 0 ? relative.mid(lastStart, lastEnd - lastStart) : QStringView();
        if (!m_extensions.isEmpty())
        {
            const qsizetype dot = leaf.lastIndexOf(u'.');
            if (dot >= 0)
            {
                const QStringView suffix = leaf.mid(dot + 1);
                for (const QString& extension : m_extensions)
                {
                    if (suffix.compare(extension, Qt::CaseInsensitive) == 0)
                    {
                        return true;
                    }
                }
            }
        }
        for (const QRegularExpression& expression : m_nameMasks)
        {
            if (regexMatchesView(expression, leaf))
            {
                return true;
            }
        }
        if (!m_directoryMasks.isEmpty())
        {
            QString relativeDirectory;
            if (segmentCount > 1)
            {
                relativeDirectory.reserve(lastStart);
                qsizetype seen = 0;
                for (qsizetype start = 0, i = 0; i <= relative.size() && seen + 1 < segmentCount; ++i)
                {
                    if (i == relative.size() || relative.at(i) == u'/')
                    {
                        if (i > start)
                        {
                            if (!relativeDirectory.isEmpty())
                            {
                                relativeDirectory.append(u'/');
                            }
                            relativeDirectory.append(relative.mid(start, i - start));
                            ++seen;
                        }
                        start = i + 1;
                    }
                }
            }
            for (const QRegularExpression& expression : m_directoryMasks)
            {
                if (regexMatchesView(expression, segmentCount > 1 ? QStringView(relativeDirectory) : QStringView()))
                {
                    return true;
                }
                qsizetype seen = 0;
                for (qsizetype start = 0, i = 0; i <= relative.size() && seen + 1 < segmentCount; ++i)
                {
                    if (i == relative.size() || relative.at(i) == u'/')
                    {
                        if (i > start)
                        {
                            if (regexMatchesView(expression, relative.mid(start, i - start)))
                            {
                                return true;
                            }
                            ++seen;
                        }
                        start = i + 1;
                    }
                }
            }
        }
        return false;
    }

private:
    QString m_root;
    QString m_rootWithSlash;
    bool m_includeSubdirectories = true;
    QSet<QString> m_extensions;
    QList<QRegularExpression> m_nameMasks;
    QList<QRegularExpression> m_directoryMasks;
};

} // namespace

// Plain table model over the matches; no widgets are ever placed in cells.
class FindDialog::ResultsModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        NameColumn,
        FolderColumn,
        SizeColumn,
        ModifiedColumn,
        ColumnCount,
    };

    explicit ResultsModel(QObject* parent = nullptr)
        : QAbstractTableModel(parent)
    {
    }

    void clear()
    {
        beginResetModel();
        m_rows.clear();
        endResetModel();
    }

    void addMatches(const QList<SearchMatchRecord>& matches)
    {
        if (matches.isEmpty())
        {
            return;
        }
        const int first = static_cast<int>(m_rows.size());
        beginInsertRows(QModelIndex(), first, first + static_cast<int>(matches.size()) - 1);
        const std::size_t newSize = m_rows.size() + static_cast<std::size_t>(matches.size());
        if (newSize > m_rows.capacity())
        {
            const std::size_t newCapacity = std::max(newSize, std::max<std::size_t>(m_rows.capacity() * 2, 64));
            m_rows.reserve(newCapacity);
        }
        for (const SearchMatchRecord& match : matches)
        {
            Row row;
            row.path = match.path;
            const qsizetype slash = match.path.lastIndexOf(u'/');
            row.name = slash >= 0 ? match.path.mid(slash + 1) : match.path;
            row.folder = parentDirectory(match.path);
            row.size = match.size;
            row.modifiedTicks = match.modifiedTicks;
            m_rows.push_back(std::move(row));
        }
        endInsertRows();
    }

    [[nodiscard]] QString pathAt(int row) const
    {
        if (row < 0 || row >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        return m_rows[static_cast<std::size_t>(row)].path;
    }

    int rowCount(const QModelIndex& parent) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
    }

    int columnCount(const QModelIndex& parent) const override
    {
        return parent.isValid() ? 0 : ColumnCount;
    }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_rows.size()))
        {
            return {};
        }
        const Row& row = m_rows[static_cast<std::size_t>(index.row())];
        switch (role)
        {
        case Qt::DisplayRole:
            switch (index.column())
            {
            case NameColumn:
                return row.name;
            case FolderColumn:
                return row.folder;
            case SizeColumn:
                return formatSize(row.size);
            case ModifiedColumn:
                return fileTimeToDateTime(row.modifiedTicks).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            default:
                return {};
            }
        case Qt::TextAlignmentRole:
            if (index.column() == SizeColumn)
            {
                return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
            }
            return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
        default:
            return {};
        }
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        {
            return QAbstractTableModel::headerData(section, orientation, role);
        }
        switch (section)
        {
        case NameColumn:
            return FindDialog::tr("Name");
        case FolderColumn:
            return FindDialog::tr("Folder");
        case SizeColumn:
            return FindDialog::tr("Size");
        case ModifiedColumn:
            return FindDialog::tr("Modified");
        default:
            return {};
        }
    }

private:
    struct Row
    {
        QString path;
        QString name;
        QString folder;
        qint64 size = 0;
        qint64 modifiedTicks = 0;
    };

    std::vector<Row> m_rows;
};

FindDialog::~FindDialog()
{
    m_closing = true;
    ++m_indexSearchToken;
    if (m_flushTimer != nullptr)
    {
        m_flushTimer->stop();
    }
    m_pendingMatches.clear();
    discardIndexChunks();
    if (m_indexCancelFlag)
    {
        *m_indexCancelFlag = true;
    }
    if (m_indexWatcher != nullptr)
    {
        // Never block the GUI and never destroy the watcher or the index
        // while the worker may still dereference them. The cancel flag makes
        // the SQLite query stop early; both objects stay alive (detached from
        // this dialog) until the finished signal arrives.
        auto* watcher = std::exchange(m_indexWatcher, nullptr);
        FileIndex* index = std::exchange(m_index, nullptr);
        watcher->disconnect(this);
        watcher->cancel();
        watcher->setParent(nullptr);
        if (index != nullptr)
        {
            index->setParent(nullptr);
        }
        const auto cleanup = [watcher, index] {
            watcher->deleteLater();
            if (index != nullptr)
            {
                index->deleteLater();
            }
        };
        if (watcher->isFinished())
        {
            cleanup();
        }
        else
        {
            QObject::connect(watcher, &QFutureWatcherBase::finished, watcher, cleanup);
        }
    }
    if (m_engine != nullptr)
    {
        m_engine->cancel();
    }
}

FindDialog::FindDialog(const QString& initialDirectory, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Find Files"));

    m_directoryEdit = new QLineEdit(initialDirectory, this);
    auto* browseButton = new QPushButton(tr("Browse..."), this);
    auto* directoryRow = new QHBoxLayout();
    directoryRow->setContentsMargins(0, 0, 0, 0);
    directoryRow->addWidget(m_directoryEdit, 1);
    directoryRow->addWidget(browseButton);

    m_maskEdit = new QLineEdit(this);
    m_maskEdit->setPlaceholderText(tr("*.txt;*.md (empty matches everything)"));
    m_regexEdit = new QLineEdit(this);
    m_regexEdit->setPlaceholderText(tr("Optional regular expression (overrides the mask)"));

    m_minSizeSpin = new QSpinBox(this);
    m_minSizeSpin->setRange(0, std::numeric_limits<int>::max());
    m_minSizeSpin->setSuffix(tr(" KB"));
    m_minSizeSpin->setSpecialValueText(tr("No limit"));
    m_maxSizeSpin = new QSpinBox(this);
    m_maxSizeSpin->setRange(0, std::numeric_limits<int>::max());
    m_maxSizeSpin->setSuffix(tr(" KB"));
    m_maxSizeSpin->setSpecialValueText(tr("No limit"));
    auto* sizeRow = new QHBoxLayout();
    sizeRow->setContentsMargins(0, 0, 0, 0);
    sizeRow->addWidget(m_minSizeSpin);
    sizeRow->addWidget(new QLabel(tr("to"), this));
    sizeRow->addWidget(m_maxSizeSpin);
    sizeRow->addStretch(1);

    m_contentEdit = new QLineEdit(this);
    m_hexCheck = new QCheckBox(tr("Hex"), this);
    m_hexCheck->setEnabled(false);
    connect(m_contentEdit, &QLineEdit::textChanged, this, [this] {
        updateFieldStates();
    });
    auto* contentRow = new QHBoxLayout();
    contentRow->setContentsMargins(0, 0, 0, 0);
    contentRow->addWidget(m_contentEdit, 1);
    contentRow->addWidget(m_hexCheck);

    m_hashEdit = new QLineEdit(this);
    m_hashEdit->setPlaceholderText(tr("abcd0123... or md5:..., sha1:..., sha256:..., sha512:..."));
    m_signatureEdit = new QLineEdit(this);
    m_signatureEdit->setPlaceholderText(tr("Magic bytes, e.g. 50 4B 03 04"));

    // Saved searches row.
    m_savedCombo = new QComboBox(this);
    auto* savePresetButton = new QPushButton(tr("Save..."), this);
    auto* deletePresetButton = new QPushButton(tr("Delete"), this);
    auto* savedRow = new QHBoxLayout();
    savedRow->setContentsMargins(0, 0, 0, 0);
    savedRow->addWidget(m_savedCombo, 1);
    savedRow->addWidget(savePresetButton);
    savedRow->addWidget(deletePresetButton);
    connect(savePresetButton, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Save search"), tr("Name:"), QLineEdit::Normal,
                                                   m_savedCombo->currentText(), &ok).trimmed();
        if (!ok || name.isEmpty())
        {
            return;
        }
        const SearchQuery query = buildQuery();
        bool replaced = false;
        for (auto& existing : m_savedQueries)
        {
            if (existing.first.compare(name, Qt::CaseInsensitive) == 0)
            {
                existing.second = query;
                replaced = true;
                break;
            }
        }
        if (!replaced)
        {
            m_savedQueries.append({name, query});
        }
        saveSavedQueries();
        refreshSavedCombo(name);
    });
    connect(deletePresetButton, &QPushButton::clicked, this, [this] {
        const QString name = m_savedCombo->currentText();
        if (name.isEmpty()
            || QMessageBox::question(this, tr("Delete saved search"),
                                     tr("Delete saved search '%1'?").arg(name)) != QMessageBox::Yes)
        {
            return;
        }
        m_savedQueries.removeIf([&name](const QPair<QString, SearchQuery>& entry) {
            return entry.first.compare(name, Qt::CaseInsensitive) == 0;
        });
        saveSavedQueries();
        refreshSavedCombo(m_savedQueries.isEmpty() ? QString{} : m_savedQueries.first().first);
    });
    connect(m_savedCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (m_loadingPreset || index < 0 || index >= m_savedQueries.size())
        {
            return;
        }
        applyQueryToControls(m_savedQueries.at(index).second);
    });

    // Date range row.
    const auto makeDateEdit = [this] {
        auto* edit = new QDateTimeEdit(QDate::currentDate(), this);
        edit->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
        edit->setCalendarPopup(true);
        edit->setEnabled(false);
        return edit;
    };
    m_modifiedAfterCheck = new QCheckBox(tr("After"), this);
    m_modifiedAfterEdit = makeDateEdit();
    m_modifiedBeforeCheck = new QCheckBox(tr("Before"), this);
    m_modifiedBeforeEdit = makeDateEdit();
    connect(m_modifiedAfterCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_modifiedAfterEdit->setEnabled(checked);
    });
    connect(m_modifiedBeforeCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_modifiedBeforeEdit->setEnabled(checked);
    });
    auto* dateRow = new QHBoxLayout();
    dateRow->setContentsMargins(0, 0, 0, 0);
    dateRow->addWidget(m_modifiedAfterCheck);
    dateRow->addWidget(m_modifiedAfterEdit);
    dateRow->addWidget(new QLabel(tr("to"), this));
    dateRow->addWidget(m_modifiedBeforeCheck);
    dateRow->addWidget(m_modifiedBeforeEdit);
    dateRow->addStretch(1);

    // Required attributes row (FILE_ATTRIBUTE_* bits).
    m_attrArchiveCheck = new QCheckBox(tr("Archive"), this);
    m_attrReadonlyCheck = new QCheckBox(tr("Read-only"), this);
    m_attrHiddenCheck = new QCheckBox(tr("Hidden"), this);
    m_attrSystemCheck = new QCheckBox(tr("System"), this);
    auto* attributesRow = new QHBoxLayout();
    attributesRow->setContentsMargins(0, 0, 0, 0);
    attributesRow->addWidget(new QLabel(tr("Must have:"), this));
    attributesRow->addWidget(m_attrArchiveCheck);
    attributesRow->addWidget(m_attrReadonlyCheck);
    attributesRow->addWidget(m_attrHiddenCheck);
    attributesRow->addWidget(m_attrSystemCheck);
    attributesRow->addStretch(1);

    m_excludeDirsEdit = new QLineEdit(this);
    m_excludeDirsEdit->setPlaceholderText(tr("node_modules; .git; build"));
    m_excludeExtEdit = new QLineEdit(this);
    m_excludeExtEdit->setPlaceholderText(tr("tmp, bak, log"));
    m_excludeNamesEdit = new QLineEdit(this);
    m_excludeNamesEdit->setPlaceholderText(tr("*.tmp; *~ (empty = none)"));
    m_metadataEdit = new QLineEdit(this);
    m_metadataEdit->setPlaceholderText(tr("exif.make=Canon; exif.width>=1000; audio.artist contains Bach"));

    m_duplicatesCheck = new QCheckBox(tr("Duplicates"), this);
    m_emptyFilesCheck = new QCheckBox(tr("Empty files"), this);
    m_emptyDirsCheck = new QCheckBox(tr("Empty dirs"), this);
    m_archivesCheck = new QCheckBox(tr("Search inside archives"), this);
    m_archiveDepthSpin = new QSpinBox(this);
    m_archiveDepthSpin->setRange(1, 3);
    m_archiveDepthSpin->setValue(1);
    m_archiveDepthSpin->setSuffix(tr(" level(s)"));
    m_archiveDepthSpin->setEnabled(false);
    connect(m_archivesCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_archiveDepthSpin->setEnabled(checked);
    });
    auto* modeRow = new QHBoxLayout();
    modeRow->setContentsMargins(0, 0, 0, 0);
    modeRow->addWidget(m_duplicatesCheck);
    modeRow->addWidget(m_emptyFilesCheck);
    modeRow->addWidget(m_emptyDirsCheck);
    modeRow->addWidget(m_archivesCheck);
    modeRow->addWidget(m_archiveDepthSpin);
    modeRow->addStretch(1);

    m_caseCheck = new QCheckBox(tr("Case sensitive"), this);
    m_subdirectoriesCheck = new QCheckBox(tr("Include subdirectories"), this);
    m_subdirectoriesCheck->setChecked(true);
    auto* optionsRow = new QHBoxLayout();
    optionsRow->setContentsMargins(0, 0, 0, 0);
    optionsRow->addWidget(m_caseCheck);
    optionsRow->addWidget(m_subdirectoriesCheck);
    optionsRow->addStretch(1);

    // Light file index (per search root): build/update plus indexed search.
    m_useIndexCheck = new QCheckBox(tr("Use file index"), this);
    m_useIndexCheck->setChecked(Settings::instance().value(QStringLiteral("search/useIndex"), false).toBool());
    connect(m_useIndexCheck, &QCheckBox::toggled, this, [this](bool checked) {
        Settings::instance().setValue(QStringLiteral("search/useIndex"), checked);
    });
    m_buildIndexButton = new QPushButton(tr("Build index"), this);
    m_updateIndexButton = new QPushButton(tr("Update index"), this);
    m_indexStatusLabel = new QLabel(this);
    m_indexStatusLabel->setTextFormat(Qt::PlainText);
    connect(m_buildIndexButton, &QPushButton::clicked, this, [this] { rebuildIndex(); });
    connect(m_updateIndexButton, &QPushButton::clicked, this, [this] { updateIndex(); });
    auto* indexRow = new QHBoxLayout();
    indexRow->setContentsMargins(0, 0, 0, 0);
    indexRow->addWidget(m_useIndexCheck);
    indexRow->addWidget(m_buildIndexButton);
    indexRow->addWidget(m_updateIndexButton);
    indexRow->addWidget(m_indexStatusLabel, 1);

    auto* form = new QFormLayout();
    form->addRow(tr("Saved search:"), savedRow);
    form->addRow(tr("Directory:"), directoryRow);
    form->addRow(tr("File mask:"), m_maskEdit);
    form->addRow(tr("Regular expression:"), m_regexEdit);
    form->addRow(tr("Size:"), sizeRow);
    form->addRow(tr("Modified:"), dateRow);
    form->addRow(tr("Attributes:"), attributesRow);
    form->addRow(tr("Exclude dirs:"), m_excludeDirsEdit);
    form->addRow(tr("Exclude ext:"), m_excludeExtEdit);
    form->addRow(tr("Exclude names:"), m_excludeNamesEdit);
    form->addRow(tr("Metadata:"), m_metadataEdit);
    form->addRow(tr("Content:"), contentRow);
    form->addRow(tr("Hash:"), m_hashEdit);
    form->addRow(tr("Signature:"), m_signatureEdit);
    form->addRow(tr("Mode:"), modeRow);
    form->addRow(optionsRow);
    form->addRow(tr("Index:"), indexRow);

    m_searchButton = new QPushButton(tr("Search"), this);
    m_searchButton->setDefault(true);
    m_stopButton = new QPushButton(tr("Stop"), this);
    m_stopButton->setEnabled(false);
    auto* closeButton = new QPushButton(tr("Close"), this);
    auto* buttonRow = new QHBoxLayout();
    buttonRow->addWidget(m_searchButton);
    buttonRow->addWidget(m_stopButton);
    buttonRow->addStretch(1);
    buttonRow->addWidget(closeButton);

    m_progressLabel = new QLabel(tr("Ready"), this);
    m_progressLabel->setTextFormat(Qt::PlainText);

    m_model = new ResultsModel(this);
    m_resultsView = new QTableView(this);
    m_resultsView->setModel(m_model);
    m_resultsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_resultsView->setSelectionMode(QAbstractItemView::SingleSelection);
    m_resultsView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_resultsView->setAlternatingRowColors(true);
    m_resultsView->setWordWrap(false);
    m_resultsView->setTextElideMode(Qt::ElideMiddle);
    m_resultsView->verticalHeader()->hide();
    auto* header = m_resultsView->horizontalHeader();
    header->setStretchLastSection(false);
    header->setSectionResizeMode(ResultsModel::NameColumn, QHeaderView::Stretch);
    header->setSectionResizeMode(ResultsModel::FolderColumn, QHeaderView::Stretch);
    // Interactive + fixed widths instead of ResizeToContents: the latter
    // rescans every row whenever a batch is inserted.
    header->setSectionResizeMode(ResultsModel::SizeColumn, QHeaderView::Interactive);
    header->setSectionResizeMode(ResultsModel::ModifiedColumn, QHeaderView::Interactive);
    const QFontMetrics metrics = fontMetrics();
    header->resizeSection(ResultsModel::SizeColumn,
                          std::max(72, metrics.horizontalAdvance(QStringLiteral("9999.9 MB")) + 24));
    header->resizeSection(ResultsModel::ModifiedColumn,
                          std::max(124, metrics.horizontalAdvance(QStringLiteral("2026-12-18 23:59")) + 24));

    m_directoryEdit->setAccessibleName(tr("Search directory"));
    m_maskEdit->setAccessibleName(tr("File mask"));
    m_maskEdit->setAccessibleDescription(tr("Semicolon-separated file name mask; empty matches everything"));
    m_regexEdit->setAccessibleName(tr("Regular expression"));
    m_regexEdit->setAccessibleDescription(tr("Optional regular expression overriding the mask"));
    m_minSizeSpin->setAccessibleName(tr("Minimum file size"));
    m_maxSizeSpin->setAccessibleName(tr("Maximum file size"));
    m_contentEdit->setAccessibleName(tr("Content text"));
    m_hashEdit->setAccessibleName(tr("Expected hash"));
    m_hashEdit->setAccessibleDescription(tr("File hash to match, optionally prefixed with the algorithm"));
    m_signatureEdit->setAccessibleName(tr("File signature"));
    m_signatureEdit->setAccessibleDescription(tr("Magic bytes in hexadecimal"));
    m_savedCombo->setAccessibleName(tr("Saved search"));
    m_modifiedAfterEdit->setAccessibleName(tr("Modified after date"));
    m_modifiedBeforeEdit->setAccessibleName(tr("Modified before date"));
    m_excludeDirsEdit->setAccessibleName(tr("Excluded directories"));
    m_excludeExtEdit->setAccessibleName(tr("Excluded extensions"));
    m_excludeNamesEdit->setAccessibleName(tr("Excluded names"));
    m_metadataEdit->setAccessibleName(tr("Metadata predicates"));
    m_archiveDepthSpin->setAccessibleName(tr("Archive nesting depth"));
    m_resultsView->setAccessibleName(tr("Search results"));
    m_resultsView->setAccessibleDescription(tr("Double-click a result to open its folder in the active panel"));

    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addLayout(buttonRow);
    layout->addWidget(m_progressLabel);
    layout->addWidget(m_resultsView, 1);

    m_engine = new SearchEngine(this);
    m_index = new FileIndex(this);
    m_dirWatcher = new win::DirectoryChangeWatcher(this);
    connect(m_dirWatcher, &win::DirectoryChangeWatcher::changesDetected, this, [this](const QString&) {
        if (m_closing)
        {
            return;
        }
        if (m_index->isBusy())
        {
            m_indexDirtyWhileBusy = true; // retry once the current update ends
            return;
        }
        m_indexStatusLabel->setText(tr("Folder changed - updating index..."));
        m_index->updateAsync();
    });
    connect(m_index, &FileIndex::rebuildFinished, this, [this](int entryCount, bool success) {
        m_buildIndexButton->setEnabled(true);
        m_updateIndexButton->setEnabled(true);
        m_indexStatusLabel->setText(success ? tr("Index built: %1 files").arg(entryCount)
                                            : tr("Index build failed"));
        if (success)
        {
            // Keep the fresh index live while the dialog stays open.
            m_dirWatcher->startWatching(m_index->rootPath());
            if (m_indexDirtyWhileBusy)
            {
                m_indexDirtyWhileBusy = false;
                m_index->updateAsync();
            }
        }
    });
    connect(m_index, &FileIndex::updateFinished, this, [this](int changedCount, bool success) {
        m_buildIndexButton->setEnabled(true);
        m_updateIndexButton->setEnabled(true);
        m_indexStatusLabel->setText(success ? tr("Index updated: %1 changes").arg(changedCount)
                                            : tr("Index update failed"));
        if (success && (!m_dirWatcher->isWatching() || m_dirWatcher->watchedPath() != m_index->rootPath()))
        {
            m_dirWatcher->startWatching(m_index->rootPath());
        }
        if (success && m_indexDirtyWhileBusy && !m_closing)
        {
            m_indexDirtyWhileBusy = false;
            m_indexStatusLabel->setText(tr("Folder changed - updating index..."));
            m_index->updateAsync();
        }
    });
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QLatin1String(settingsKey::behaviorIndexFiles))
        {
            applyIndexAvailability();
        }
    });
    applyIndexAvailability();
    m_flushTimer = new QTimer(this);
    m_flushTimer->setSingleShot(true);
    m_flushTimer->setInterval(50);
    connect(m_flushTimer, &QTimer::timeout, this, &FindDialog::flushPendingMatches);
    m_indexChunkTimer = new QTimer(this);
    m_indexChunkTimer->setSingleShot(true);
    m_indexChunkTimer->setInterval(0);
    connect(m_indexChunkTimer, &QTimer::timeout, this, &FindDialog::processIndexChunk);
    connect(m_engine, &SearchEngine::matchesFound, this,
            [this](const QList<SearchMatchRecord>& batch) {
                if (m_closing)
                {
                    return;
                }
                queueMatches(batch);
            });
    connect(m_engine, &SearchEngine::progressChanged, this,
            [this](const QString& currentDirectory, int scannedFiles, int matches) {
                if (m_closing)
                {
                    return;
                }
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (now - m_lastProgressMsec < 100)
                {
                    return;
                }
                m_lastProgressMsec = now;
                setProgressText(tr("Scanning %1 - %2 files, %3 matches")
                                    .arg(currentDirectory)
                                    .arg(scannedFiles)
                                    .arg(matches));
            });
    connect(m_engine, &SearchEngine::finished, this,
            [this](int scannedFiles, int matches, bool cancelled) {
                if (m_closing)
                {
                    return;
                }
                flushPendingMatches(); // final partial window goes out now
                updateRunningState(false);
                if (cancelled)
                {
                    setProgressText(
                        tr("Search stopped: %1 files scanned, %2 matches").arg(scannedFiles).arg(matches));
                }
                else
                {
                    setProgressText(
                        tr("Finished: %1 files scanned, %2 matches").arg(scannedFiles).arg(matches));
                }
            });

    connect(this, &QDialog::finished, this, [this] {
        m_closing = true;
        discardPendingMatches();
        ++m_indexSearchToken;
        if (m_indexCancelFlag)
        {
            *m_indexCancelFlag = true;
        }
        if (m_indexWatcher != nullptr)
        {
            m_indexWatcher->cancel();
        }
        discardIndexChunks();
        updateRunningState(false);
        m_engine->cancel();
    });
    connect(browseButton, &QPushButton::clicked, this, &FindDialog::browseDirectory);
    connect(m_searchButton, &QPushButton::clicked, this, &FindDialog::startSearch);
    connect(m_stopButton, &QPushButton::clicked, this, &FindDialog::stopSearch);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
    for (QCheckBox* check : {m_duplicatesCheck, m_emptyFilesCheck, m_emptyDirsCheck, m_archivesCheck})
    {
        connect(check, &QCheckBox::toggled, this, [this] {
            updateFieldStates();
        });
    }
    connect(m_resultsView, &QTableView::doubleClicked, this, [this](const QModelIndex& index) {
        if (!index.isValid())
        {
            return;
        }
        const QString folder = parentDirectory(m_model->pathAt(index.row()));
        if (!folder.isEmpty())
        {
            emit navigateRequested(folder);
        }
    });

    loadSavedQueries();
    refreshSavedCombo(Settings::instance().value(QStringLiteral("search/lastSaved")).toString());
    updateFieldStates();
    resize(820, 640);
}

SearchQuery FindDialog::currentQuery() const
{
    return buildQuery();
}

void FindDialog::seedQuery(const SearchQuery& query)
{
    applyQueryToControls(query);
}

void FindDialog::browseDirectory()
{
    const QString directory = QFileDialog::getExistingDirectory(this, tr("Select search directory"),
                                                                m_directoryEdit->text());
    if (!directory.isEmpty())
    {
        m_directoryEdit->setText(QDir::toNativeSeparators(directory));
    }
}

void FindDialog::queueMatches(const QList<SearchMatchRecord>& batch)
{
    if (batch.isEmpty() || m_closing)
    {
        return;
    }
    m_pendingMatches.append(batch);
    if (m_pendingMatches.size() >= 512)
    {
        flushPendingMatches();
        return;
    }
    if (!m_flushTimer->isActive())
    {
        m_flushTimer->start(); // ~50 ms coalescing window (see ctor)
    }
}

void FindDialog::flushPendingMatches()
{
    if (m_pendingMatches.isEmpty())
    {
        return;
    }
    m_flushTimer->stop();
    // Move out first: an insertRows observer could re-enter queueMatches().
    QList<SearchMatchRecord> batch = std::move(m_pendingMatches);
    m_pendingMatches.clear();
    m_model->addMatches(batch);
}

void FindDialog::discardPendingMatches()
{
    m_pendingMatches.clear();
    if (m_flushTimer != nullptr)
    {
        m_flushTimer->stop();
    }
}

void FindDialog::startSearch()
{
    if (m_searchRunning || m_indexWorkerActive || indexQueryActive())
    {
        return;
    }
    const SearchQuery query = buildQuery();
    if (query.rootPath.isEmpty())
    {
        QMessageBox::warning(this, tr("Find Files"), tr("Select a directory to search."));
        return;
    }
    if (!query.nameRegex.isEmpty())
    {
        const QRegularExpression expression(query.nameRegex);
        if (!expression.isValid())
        {
            QMessageBox::warning(this, tr("Find Files"),
                                 tr("The regular expression is not valid: %1").arg(expression.errorString()));
            return;
        }
    }

    if (Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool()
        && m_useIndexCheck->isChecked() && startIndexedSearch(query))
    {
        return;
    }

    discardPendingMatches(); // leftovers of a previous search must not land in the cleared model
    m_model->clear();
    m_lastProgressMsec = 0;
    setProgressText(tr("Searching..."));
    updateRunningState(true);
    m_engine->start(query);
}

void FindDialog::stopSearch()
{
    if (!m_searchRunning)
    {
        return;
    }
    if (m_indexChunkTimer != nullptr && m_indexChunkTimer->isActive())
    {
        ++m_indexSearchToken;
        discardIndexChunks();
        updateRunningState(false);
        setProgressText(tr("Search stopped (index)"));
        return;
    }
    if (m_indexWorkerActive)
    {
        // QtConcurrent cannot cancel the SQLite query in place. Invalidate
        // its generation, ask the post-filter to stop early and keep the
        // search UI locked until the watcher actually finishes, so a new
        // search can never call FileIndex::open() concurrently with it.
        ++m_indexSearchToken;
        ++m_indexChunkToken;
        if (m_indexCancelFlag)
        {
            *m_indexCancelFlag = true;
        }
        if (m_indexWatcher != nullptr)
        {
            m_indexWatcher->cancel();
        }
        m_stopButton->setEnabled(false);
        setProgressText(tr("Stopping..."));
        return;
    }
    m_stopButton->setEnabled(false);
    setProgressText(tr("Stopping..."));
    m_engine->cancel();
}

QString FindDialog::indexRootPath() const
{
    const QString text = m_directoryEdit->text().trimmed();
    return text.isEmpty() ? QString{} : QDir::cleanPath(QDir::fromNativeSeparators(text));
}

bool FindDialog::ensureIndexOpen(const QString& rootPath)
{
    const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(rootPath));
    if (m_index->rootPath().compare(cleaned, Qt::CaseInsensitive) == 0)
    {
        return true;
    }
    return m_index->open(cleaned);
}

void FindDialog::applyIndexAvailability()
{
    const bool enabled =
        Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool();
    m_useIndexCheck->setEnabled(enabled);
    m_buildIndexButton->setEnabled(enabled);
    m_updateIndexButton->setEnabled(enabled);
    if (!enabled)
    {
        if (m_dirWatcher != nullptr)
        {
            m_dirWatcher->stopWatching();
        }
        m_indexStatusLabel->setText(tr("Indexing disabled in Tools settings"));
    }
    else if (m_indexStatusLabel->text() == tr("Indexing disabled in Tools settings"))
    {
        m_indexStatusLabel->clear();
    }
}

void FindDialog::rebuildIndex()
{
    if (!Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool())
    {
        return;
    }
    if (m_index->isBusy() || indexQueryActive())
    {
        m_indexStatusLabel->setText(tr("Index is busy..."));
        return;
    }
    const QString root = indexRootPath();
    if (root.isEmpty() || !ensureIndexOpen(root))
    {
        m_indexStatusLabel->setText(tr("Select a directory to index first"));
        return;
    }
    if (m_index->isBusy())
    {
        m_indexStatusLabel->setText(tr("Index is busy..."));
        return;
    }
    m_buildIndexButton->setEnabled(false);
    m_updateIndexButton->setEnabled(false);
    m_indexStatusLabel->setText(tr("Building index..."));
    m_index->rebuildAsync();
}

void FindDialog::updateIndex()
{
    if (!Settings::instance().value(QLatin1String(settingsKey::behaviorIndexFiles), true).toBool())
    {
        return;
    }
    if (m_index->isBusy() || indexQueryActive())
    {
        m_indexStatusLabel->setText(tr("Index is busy..."));
        return;
    }
    const QString root = indexRootPath();
    if (root.isEmpty() || !ensureIndexOpen(root))
    {
        m_indexStatusLabel->setText(tr("Select a directory to index first"));
        return;
    }
    if (m_index->isBusy())
    {
        m_indexStatusLabel->setText(tr("Index is busy..."));
        return;
    }
    m_buildIndexButton->setEnabled(false);
    m_updateIndexButton->setEnabled(false);
    m_indexStatusLabel->setText(tr("Updating index..."));
    m_index->updateAsync();
}

bool FindDialog::startIndexedSearch(const SearchQuery& query)
{
    FileIndexQuery indexQuery;
    QString whyNot;
    if (!tryMapToIndexQuery(query, indexQuery, whyNot))
    {
        m_indexStatusLabel->setText(tr("Index cannot serve %1 - live search").arg(whyNot));
        return false;
    }
    if (m_indexWorkerActive || indexQueryActive())
    {
        m_indexStatusLabel->setText(tr("Index unavailable or busy - live search"));
        return false;
    }
    const QString cleanedRoot = QDir::cleanPath(QDir::fromNativeSeparators(query.rootPath));
    if (!QFileInfo::exists(FileIndex::databasePathForRoot(cleanedRoot)))
    {
        m_indexStatusLabel->setText(tr("No index for this folder yet - live search"));
        return false;
    }
    if (!ensureIndexOpen(cleanedRoot) || m_index->isBusy())
    {
        m_indexStatusLabel->setText(tr("Index unavailable or busy - live search"));
        return false;
    }

    const quint64 token = ++m_indexSearchToken;
    if (m_indexWatcher != nullptr)
    {
        m_indexWatcher->deleteLater();
        m_indexWatcher = nullptr;
    }
    discardPendingMatches();
    discardIndexChunks();
    m_model->clear();
    m_lastProgressMsec = 0;
    updateRunningState(true);
    setProgressText(tr("Searching index..."));

    m_indexCancelFlag = std::make_shared<std::atomic_bool>(false);
    m_indexWorkerActive = true;
    auto* watcher = new QFutureWatcher<QList<IndexedMatch>>(this);
    m_indexWatcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token] {
        if (watcher != m_indexWatcher)
        {
            return;
        }
        m_indexWatcher = nullptr;
        m_indexWorkerActive = false;
        if (m_closing)
        {
            watcher->deleteLater();
            return;
        }
        const bool stale = token != m_indexSearchToken || watcher->isCanceled();
        if (stale)
        {
            watcher->deleteLater();
            discardIndexChunks();
            updateRunningState(false);
            setProgressText(tr("Search stopped (index)"));
            return;
        }
        m_indexPendingMatches = watcher->result();
        watcher->deleteLater();
        m_indexPendingPos = 0;
        m_indexChunkToken = token;
        if (m_indexPendingMatches.isEmpty())
        {
            updateRunningState(false);
            setProgressText(tr("Finished (index, files only): 0 matches"));
            return;
        }
        m_lastProgressMsec = QDateTime::currentMSecsSinceEpoch();
        setProgressText(tr("Adding results..."));
        m_indexChunkTimer->start(0);
    });
    const std::shared_ptr<std::atomic_bool> cancelFlag = m_indexCancelFlag;
    watcher->setFuture(QtConcurrent::run([index = m_index, indexQuery, query, cancelFlag] {
        QList<IndexedMatch> kept;
        if (cancelFlag->load(std::memory_order_relaxed))
        {
            return kept;
        }
        const IndexedExclusionFilter exclusion(query);
        const QList<IndexedMatch> matches = index->query(indexQuery, cancelFlag.get());
        if (cancelFlag->load(std::memory_order_relaxed))
        {
            return kept;
        }
        kept.reserve(matches.size());
        qsizetype counter = 0;
        for (const IndexedMatch& match : matches)
        {
            if ((++counter & 0xff) == 0 && cancelFlag->load(std::memory_order_relaxed))
            {
                kept.clear();
                return kept;
            }
            if (!exclusion.excludes(match.path))
            {
                kept.append(match);
            }
        }
        return kept;
    }));
    return true;
}

void FindDialog::processIndexChunk()
{
    if (m_closing)
    {
        return;
    }
    if (m_indexChunkToken != m_indexSearchToken)
    {
        discardIndexChunks();
        updateRunningState(false);
        setProgressText(tr("Search stopped (index)"));
        return;
    }
    const int total = static_cast<int>(m_indexPendingMatches.size());
    if (m_indexPendingPos >= total)
    {
        discardIndexChunks();
        updateRunningState(false);
        setProgressText(tr("Finished (index, files only): %1 matches").arg(total));
        return;
    }
    constexpr int kChunkSize = 512;
    const int first = static_cast<int>(m_indexPendingPos);
    const int end = std::min(total, first + kChunkSize);
    QList<SearchMatchRecord> records;
    records.reserve(end - first);
    for (int i = first; i < end; ++i)
    {
        const IndexedMatch& match = m_indexPendingMatches.at(i);
        records.append(SearchMatchRecord{QDir::fromNativeSeparators(match.path), match.size, match.modifiedTicks});
    }
    m_model->addMatches(records);
    m_indexPendingPos = end;
    if (m_indexPendingPos >= total)
    {
        discardIndexChunks();
        updateRunningState(false);
        setProgressText(tr("Finished (index, files only): %1 matches").arg(total));
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastProgressMsec >= 100)
    {
        m_lastProgressMsec = now;
        setProgressText(tr("Adding results... %1 / %2").arg(m_indexPendingPos).arg(total));
    }
    m_indexChunkTimer->start(0);
}

void FindDialog::discardIndexChunks()
{
    if (m_indexChunkTimer != nullptr)
    {
        m_indexChunkTimer->stop();
    }
    m_indexPendingMatches.clear();
    m_indexPendingPos = 0;
    m_indexChunkToken = 0;
}

bool FindDialog::indexQueryActive() const
{
    if (m_indexWorkerActive)
    {
        return true;
    }
    if (m_indexChunkTimer != nullptr && m_indexChunkTimer->isActive())
    {
        return true;
    }
    return m_indexWatcher != nullptr && m_indexWatcher->isRunning();
}

void FindDialog::setProgressText(const QString& text)
{
    if (m_progressLabel != nullptr && m_progressLabel->text() != text)
    {
        m_progressLabel->setText(text);
    }
}

void FindDialog::updateRunningState(bool running)
{
    m_searchRunning = running;
    m_searchButton->setEnabled(!running);
    m_stopButton->setEnabled(running);
}

void FindDialog::updateFieldStates()
{
    const bool duplicates = m_duplicatesCheck->isChecked();
    const bool emptyFiles = m_emptyFilesCheck->isChecked();
    const bool emptyDirs = m_emptyDirsCheck->isChecked();
    const bool modeActive = duplicates || emptyFiles || emptyDirs;

    // Content, hash and signature checks do not combine with the special
    // modes; duplicates mode computes its own hashes.
    m_contentEdit->setEnabled(!modeActive);
    m_hexCheck->setEnabled(!modeActive && !m_contentEdit->text().isEmpty());
    m_hashEdit->setEnabled(!modeActive);
    m_signatureEdit->setEnabled(!modeActive);
    m_archivesCheck->setEnabled(!duplicates && !emptyDirs);

    // Empty-directory searches ignore names and sizes unless files are wanted
    // as well.
    const bool namesRelevant = !emptyDirs || emptyFiles || duplicates;
    m_maskEdit->setEnabled(namesRelevant);
    m_regexEdit->setEnabled(namesRelevant);
    m_minSizeSpin->setEnabled(namesRelevant);
    m_maxSizeSpin->setEnabled(namesRelevant);
}

SearchQuery FindDialog::buildQuery() const
{
    SearchQuery query;
    const QString directoryText = m_directoryEdit->text().trimmed();
    if (!directoryText.isEmpty())
    {
        query.rootPath = QDir::cleanPath(QDir::fromNativeSeparators(directoryText));
    }
    query.nameMask = m_maskEdit->text().trimmed();
    query.nameRegex = m_regexEdit->text().trimmed();
    query.minSize = static_cast<std::uint64_t>(m_minSizeSpin->value()) * 1024;
    query.maxSize = m_maxSizeSpin->value() == 0 ? 0 : static_cast<std::uint64_t>(m_maxSizeSpin->value()) * 1024;
    query.caseSensitive = m_caseCheck->isChecked();
    query.includeSubdirectories = m_subdirectoriesCheck->isChecked();
    query.findDuplicates = m_duplicatesCheck->isChecked();
    query.emptyFilesOnly = m_emptyFilesCheck->isChecked();
    query.emptyDirectoriesOnly = m_emptyDirsCheck->isChecked();
    query.searchInsideArchives = m_archivesCheck->isChecked();
    query.archiveDepth = m_archiveDepthSpin->value();

    if (m_modifiedAfterCheck->isChecked())
    {
        query.modifiedAfter = m_modifiedAfterEdit->dateTime();
    }
    if (m_modifiedBeforeCheck->isChecked())
    {
        // Inclusive "before" date: search up to the end of that day.
        query.modifiedBefore = m_modifiedBeforeEdit->dateTime().addDays(1).addMSecs(-1);
    }
    std::uint32_t requiredAttributes = 0;
    if (m_attrArchiveCheck->isChecked())
    {
        requiredAttributes |= 0x00000020;
    }
    if (m_attrReadonlyCheck->isChecked())
    {
        requiredAttributes |= 0x00000001;
    }
    if (m_attrHiddenCheck->isChecked())
    {
        requiredAttributes |= 0x00000002;
    }
    if (m_attrSystemCheck->isChecked())
    {
        requiredAttributes |= 0x00000004;
    }
    query.attributeRequired = requiredAttributes;

    query.excludeDirectories = m_excludeDirsEdit->text().split(u';', Qt::SkipEmptyParts);
    query.excludeExtensions = m_excludeExtEdit->text().split(u',', Qt::SkipEmptyParts);
    query.excludeNameMask = m_excludeNamesEdit->text().trimmed();

    // Metadata predicates: "key op value" separated by ';' (value may itself
    // contain spaces; ops are recognized longest-first).
    for (const QString& rawPart : m_metadataEdit->text().split(u';', Qt::SkipEmptyParts))
    {
        const QString part = rawPart.trimmed();
        if (part.isEmpty())
        {
            continue;
        }
        static const QStringList ops = {QStringLiteral(">="), QStringLiteral("<="), QStringLiteral("!="),
                                        QStringLiteral("<>"), QStringLiteral(">"), QStringLiteral("<"),
                                        QStringLiteral("=")};
        MetadataPredicate predicate;
        bool parsed = false;
        for (const QString& op : ops)
        {
            const qsizetype at = part.indexOf(op);
            if (at > 0)
            {
                predicate.key = part.left(at).trimmed();
                predicate.op = op;
                predicate.value = part.mid(at + op.size()).trimmed();
                parsed = true;
                break;
            }
        }
        if (!parsed)
        {
            // "key contains value" / bare "key" (exists).
            const QStringList words = part.split(u' ', Qt::SkipEmptyParts);
            if (words.size() >= 3 && words.at(1).compare(QStringLiteral("contains"), Qt::CaseInsensitive) == 0)
            {
                predicate.key = words.at(0);
                predicate.op = QStringLiteral("contains");
                predicate.value = part.mid(part.indexOf(words.at(2))).trimmed();
                parsed = true;
            }
            else if (words.size() == 1)
            {
                predicate.key = words.at(0);
                predicate.op = QStringLiteral("exists");
                parsed = true;
            }
        }
        if (parsed && !predicate.key.isEmpty())
        {
            query.metadataPredicates.append(predicate);
        }
    }

    // Disabled fields keep their text; ignore it while a mode owns the search.
    const bool modeActive = query.findDuplicates || query.emptyFilesOnly || query.emptyDirectoriesOnly;
    if (!modeActive)
    {
        query.contentText = m_contentEdit->text();
        query.contentIsHex = m_hexCheck->isChecked();
        query.expectedHash = m_hashEdit->text().trimmed();
        query.signatureHex = m_signatureEdit->text().trimmed();
    }
    return query;
}

void FindDialog::applyQueryToControls(const SearchQuery& query)
{
    const QSignalBlocker blockers[] = {QSignalBlocker(m_directoryEdit), QSignalBlocker(m_maskEdit),
                                       QSignalBlocker(m_regexEdit), QSignalBlocker(m_contentEdit),
                                       QSignalBlocker(m_hashEdit), QSignalBlocker(m_signatureEdit)};
    (void)blockers;
    m_loadingPreset = true;
    if (!query.rootPath.isEmpty())
    {
        m_directoryEdit->setText(QDir::toNativeSeparators(query.rootPath));
    }
    m_maskEdit->setText(query.nameMask);
    m_regexEdit->setText(query.nameRegex);
    m_minSizeSpin->setValue(static_cast<int>(std::min<std::uint64_t>(query.minSize / 1024, INT_MAX)));
    m_maxSizeSpin->setValue(query.maxSize == 0
                                 ? 0
                                 : static_cast<int>(std::min<std::uint64_t>(query.maxSize / 1024, INT_MAX)));
    m_modifiedAfterCheck->setChecked(query.modifiedAfter.isValid());
    if (query.modifiedAfter.isValid())
    {
        m_modifiedAfterEdit->setDateTime(query.modifiedAfter);
    }
    m_modifiedBeforeCheck->setChecked(query.modifiedBefore.isValid());
    if (query.modifiedBefore.isValid())
    {
        m_modifiedBeforeEdit->setDateTime(query.modifiedBefore);
    }
    m_attrArchiveCheck->setChecked((query.attributeRequired & 0x00000020u) != 0);
    m_attrReadonlyCheck->setChecked((query.attributeRequired & 0x00000001u) != 0);
    m_attrHiddenCheck->setChecked((query.attributeRequired & 0x00000002u) != 0);
    m_attrSystemCheck->setChecked((query.attributeRequired & 0x00000004u) != 0);
    m_excludeDirsEdit->setText(query.excludeDirectories.join(QStringLiteral("; ")));
    m_excludeExtEdit->setText(query.excludeExtensions.join(QStringLiteral(", ")));
    m_excludeNamesEdit->setText(query.excludeNameMask);
    QStringList predicateTexts;
    for (const MetadataPredicate& predicate : query.metadataPredicates)
    {
        predicateTexts.append(predicate.op == QStringLiteral("exists")
                                  ? predicate.key
                                  : QStringLiteral("%1%2%3").arg(predicate.key, predicate.op, predicate.value));
    }
    m_metadataEdit->setText(predicateTexts.join(QStringLiteral("; ")));
    m_contentEdit->setText(query.contentText);
    m_hexCheck->setChecked(query.contentIsHex);
    m_hashEdit->setText(query.expectedHash);
    m_signatureEdit->setText(query.signatureHex);
    m_duplicatesCheck->setChecked(query.findDuplicates);
    m_emptyFilesCheck->setChecked(query.emptyFilesOnly);
    m_emptyDirsCheck->setChecked(query.emptyDirectoriesOnly);
    m_archivesCheck->setChecked(query.searchInsideArchives);
    m_archiveDepthSpin->setValue(std::clamp(query.archiveDepth, 1, 3));
    m_archiveDepthSpin->setEnabled(query.searchInsideArchives);
    m_caseCheck->setChecked(query.caseSensitive);
    m_subdirectoriesCheck->setChecked(query.includeSubdirectories);
    m_loadingPreset = false;
    updateFieldStates();
}

void FindDialog::loadSavedQueries()
{
    m_savedQueries.clear();
    const QString stored = Settings::instance().value(QStringLiteral("search/savedQueriesV1")).toString();
    if (stored.isEmpty())
    {
        return;
    }
    const QJsonDocument document = QJsonDocument::fromJson(stored.toUtf8());
    if (!document.isArray())
    {
        return;
    }
    for (const QJsonValue& value : document.array())
    {
        if (!value.isObject())
        {
            continue;
        }
        const QJsonObject object = value.toObject();
        const QString name = object.value(QStringLiteral("name")).toString();
        const QJsonValue queryValue = object.value(QStringLiteral("query"));
        if (!name.isEmpty() && queryValue.isObject())
        {
            m_savedQueries.append({name, searchQueryFromJson(queryValue.toObject())});
        }
    }
}

void FindDialog::saveSavedQueries() const
{
    QJsonArray array;
    for (const auto& [name, query] : m_savedQueries)
    {
        array.append(QJsonObject{{QStringLiteral("name"), name}, {QStringLiteral("query"), searchQueryToJson(query)}});
    }
    Settings::instance().setValue(QStringLiteral("search/savedQueriesV1"),
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

void FindDialog::refreshSavedCombo(const QString& selectName)
{
    const QSignalBlocker blocker(m_savedCombo);
    m_savedCombo->clear();
    int selected = -1;
    for (int i = 0; i < m_savedQueries.size(); ++i)
    {
        m_savedCombo->addItem(m_savedQueries.at(i).first);
        if (m_savedQueries.at(i).first.compare(selectName, Qt::CaseInsensitive) == 0)
        {
            selected = i;
        }
    }
    if (selected >= 0)
    {
        m_savedCombo->setCurrentIndex(selected);
        Settings::instance().setValue(QStringLiteral("search/lastSaved"), selectName);
    }
}

} // namespace fc
