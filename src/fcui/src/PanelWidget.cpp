#include "fcui/PanelWidget.h"
#include "AppearanceRuntime.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "fcsearch/SearchEngine.h"
#include "fpfs/ArchivePath.h"
#include "fpfs/ArchiveProvider.h"
#include "fcui/ActionIcons.h"
#include "fcui/ArchiveDialog.h"
#include "fcui/BookmarksDialog.h"
#include "fcui/DirectorySizeService.h"
#include "fcui/DirectoryTree.h"
#include "fcui/DirectoryTreeListModel.h"
#include "fcui/EntryInfoService.h"
#include "fcui/GitStatusService.h"
#include "fcui/ExternalPreviewer.h"
#include "fcui/FileColorsDialog.h"
#include "fcui/FileItemDelegate.h"
#include "fcui/FileTableModel.h"
#include "fcui/FilterDialog.h"
#include "fcui/Formatting.h"
#include "fcui/IconService.h"
#include "fcui/UiStyle.h"
#include "fcui/PreviewPane.h"
#include "fcui/VfsCredentialsDialog.h"
#include "fcui/VirtualFolders.h"
#include "fcui/ViewerWindow.h"
#include "fcwin/DirectoryReader.h"
#include "fcwin/FileOps.h"
#include "fcwin/VfsProvider.h"

#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QFontMetrics>
#include <QHeaderView>
#include <QHideEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QInputDialog>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QMimeData>
#include <QPainter>
#include <QPolygonF>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QShowEvent>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStorageInfo>
#include <QStyle>
#include <QTableView>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <cmath>
#include <expected>
#include <functional>
#include <memory>
#include <utility>

namespace fc {
namespace {

using DirectoryResult = std::expected<DirectorySnapshotPtr, win::WinError>;

constexpr qsizetype maxHistoryEntries = 100;

// Directory-change polling uses a blocking attribute query; restrict it to
// drive-letter paths so an unreachable network share cannot stall the UI
// thread on every timer tick.
bool supportsDirectoryChangePolling(const QString& path)
{
    return path.size() >= 2 && path.at(0).isLetter() && path.at(1) == u':';
}

bool isRecycleBinFolderPath(const QString& path)
{
    VirtualFolderKind kind;
    QString name;
    return parseVirtualFolderPath(path, kind, name) && kind == VirtualFolderKind::RecycleBin;
}

QString normalizePath(const QString& raw)
{
    QString path = raw.trimmed();
    if (path.size() >= 2 && path.startsWith(u'"') && path.endsWith(u'"'))
    {
        path = path.mid(1, path.size() - 2);
    }
    path = QDir::fromNativeSeparators(path);
    if (path.size() == 2 && path[1] == u':')
    {
        path += u'/';
    }
    return QDir::cleanPath(path);
}

// Compares two local paths after separator/cleanPath normalisation, ignoring
// case on Windows. Scheme paths (archive://, ftp://, virtual://) keep their
// exact spelling because their authority/case is significant.
bool sameLocationPath(const QString& lhs, const QString& rhs)
{
    if (lhs == rhs)
    {
        return true;
    }
    if (lhs.isEmpty() || rhs.isEmpty())
    {
        return false;
    }
    if (lhs.contains(QStringLiteral("://")) || rhs.contains(QStringLiteral("://")))
    {
        return false;
    }
    const QString left = QDir::cleanPath(QDir::fromNativeSeparators(lhs));
    const QString right = QDir::cleanPath(QDir::fromNativeSeparators(rhs));
#ifdef Q_OS_WIN
    return left.compare(right, Qt::CaseInsensitive) == 0;
#else
    return left == right;
#endif
}

qint64 recycledDeletedTicks(const win::RecycledItem& item)
{
    return item.dateDeleted.isValid()
               ? (item.dateDeleted.toUTC().toMSecsSinceEpoch() + 11644473600000LL) * 10000LL
               : 0;
}

// Blocking drive enumeration (QStorageInfo::mountedVolumes()/isReady() can
// stall for seconds on a disconnected share): call it on a worker thread,
// except when a menu is opened explicitly and there is no cached list yet.
QStringList enumerateDriveRoots()
{
    QStringList roots;
    for (const QStorageInfo& storage : QStorageInfo::mountedVolumes())
    {
        if (!storage.isValid() || !storage.isReady())
        {
            continue;
        }
        roots.append(QDir::fromNativeSeparators(storage.rootPath()));
    }
    return roots;
}

// Virtual paths inside archives: "archive://<local archive file>/<inner path>".
// Parsing lives in fpfs/ArchivePath.h.
const QString archiveScheme = QStringLiteral("archive://");

QString normalizeInput(const QString& raw)
{
    QString path = raw.trimmed();
    if (path.size() >= 2 && path.startsWith(u'"') && path.endsWith(u'"'))
    {
        path = path.mid(1, path.size() - 2);
    }
    if (path.startsWith(archiveScheme))
    {
        const ArchiveLocation location = parseArchivePath(path);
        if (!location.isArchive)
        {
            return {};
        }
        return makeArchivePath(QDir::cleanPath(location.archiveFile),
                               location.inner.isEmpty() ? QString() : QDir::cleanPath(location.inner));
    }
    if (isVirtualFolderPath(path))
    {
        VirtualFolderKind kind;
        QString name;
        return parseVirtualFolderPath(path, kind, name) ? path : QString{};
    }
    // Virtual-filesystem URLs keep their scheme/authority verbatim; only the
    // provider-relative remainder is cleaned (QDir::cleanPath on the whole
    // URL would collapse "ftp://host" to "ftp:/host").
    {
        QString candidate = path;
        if (!win::isVfsPath(candidate))
        {
            candidate.replace(u'\\', u'/');
        }
        if (win::isVfsPath(candidate))
        {
            const auto [authority, remainder] = win::splitVfsPath(candidate);
            QString cleanRemainder = QDir::cleanPath(QUrl::fromPercentEncoding(remainder.toUtf8()));
            if (cleanRemainder == QStringLiteral(".") || cleanRemainder.isEmpty())
            {
                cleanRemainder = QStringLiteral("/");
            }
            return authority + cleanRemainder;
        }
    }
    return normalizePath(path);
}

// Normalizes a select target the same way navigation normalizes input so
// scheme paths (archive://, VFS, virtual folders) keep their scheme intact
// instead of being mangled by QDir::cleanPath. Returns empty for blank input.
QString normalizeSelectTarget(const QString& raw)
{
    if (raw.trimmed().isEmpty())
    {
        return {};
    }
    return normalizeInput(raw);
}

struct ArchiveListing
{
    std::shared_ptr<ArchiveProvider> provider;
    std::vector<ArchiveEntry> entries;
};

using ArchiveResult = std::expected<ArchiveListing, QString>;

struct VfsListing
{
    std::shared_ptr<win::VfsProvider> provider;
    std::vector<win::VfsEntryInfo> entries;
};

using VfsResult = std::expected<VfsListing, QString>;

// One flat record of a Smart Folder / File Collection listing. The entry
// name in the model is the full local path (see loadVirtualDirectory).
struct VirtualRecord
{
    QString path;
    qint64 size = 0;
    qint64 modifiedTicks = 0;
    bool isDirectory = false;
};

struct VirtualListing
{
    QList<VirtualRecord> records;
    int missingCount = 0;
    QString error;
    // Populated for recyclebin://: the shell items matching records by
    // originalPath/dateDeleted/size (selectedRecycledItems maps rows back).
    QList<win::RecycledItem> recycledItems;
};

void applyDetailsMetrics(QTableView* view, int overridePx, int zoom)
{
    const int small = view->style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, view);
    const int px = overridePx > 0 ? overridePx : std::clamp(qRound(small * zoom / 100.0), 16, 64);
    view->setIconSize(QSize(px, px));
    // Scale the row's minimum content box and both insets even when the
    // platform font has unusually small metrics or the icon size is fixed.
    const int content = std::max({px, view->fontMetrics().height(), qRound(16 * zoom / 100.0)});
    const int inset = std::max(2, qRound(3 * zoom / 100.0));
    view->verticalHeader()->setDefaultSectionSize(content + 2 * inset);
}

// Table view that accepts files dragged from Explorer or another panel and
// reports them to the panel, which turns them into queued operations.
class FileTableView final : public QTableView
{
public:
    // The row is the drop target row (-1 for empty space); the owner resolves
    // a folder under the cursor into the target directory.
    using DropHandler = std::function<void(const QMimeData*, Qt::DropAction, int)>;

    explicit FileTableView(QWidget* parent = nullptr)
        : QTableView(parent)
    {
        m_typeAheadTimer.setSingleShot(true);
        m_typeAheadTimer.setInterval(800);
        connect(&m_typeAheadTimer, &QTimer::timeout, this, [this] { m_typeAhead.clear(); });
    }

    void setDropHandler(DropHandler handler)
    {
        m_dropHandler = std::move(handler);
    }

protected:
    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->mimeData()->hasUrls())
        {
            event->acceptProposedAction();
            return;
        }
        QTableView::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->mimeData()->hasUrls())
        {
            event->acceptProposedAction();
            return;
        }
        QTableView::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override
    {
        if (event->mimeData()->hasUrls() && m_dropHandler)
        {
            const int row = indexAt(event->position().toPoint()).row();
            m_dropHandler(event->mimeData(), event->proposedAction(), row);
            event->acceptProposedAction();
            return;
        }
        QTableView::dropEvent(event);
    }

    // Plain arrow navigation moves the cursor without touching the selection
    // (QItemSelectionModel::NoUpdate). Qt then repaints only the current index
    // cell (column 0), while the cursor bar is painted per cell across the
    // whole row: without this full-row repaint the bar stayed on the other
    // columns of the previous row while only the Name cell followed the cursor.
    void currentChanged(const QModelIndex& current, const QModelIndex& previous) override
    {
        QTableView::currentChanged(current, previous);
        const auto repaintRow = [this](int row) {
            if (model() == nullptr || row < 0 || row >= model()->rowCount())
            {
                return;
            }
            const int height = rowHeight(row);
            if (height <= 0)
            {
                return;
            }
            const QRect rowRect(0, rowViewportPosition(row), viewport()->width(), height);
            viewport()->update(rowRect.intersected(viewport()->rect()));
        };
        if (previous.isValid())
        {
            repaintRow(previous.row());
        }
        if (current.isValid())
        {
            repaintRow(current.row());
        }
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        // Space/Ins are normally consumed by the view shortcuts before a
        // QKeyEvent exists; handle them here as the single fallback so
        // the base class (plain Space = solo Select) never also runs.
        if (event->key() == Qt::Key_Space || event->key() == Qt::Key_Insert)
        {
            PanelWidget* panel = nullptr;
            for (QWidget* ancestor = parentWidget(); ancestor != nullptr && panel == nullptr;
                 ancestor = ancestor->parentWidget())
            {
                panel = qobject_cast<PanelWidget*>(ancestor);
            }
            if (panel != nullptr)
            {
                const bool advance = event->key() == Qt::Key_Insert
                    || (event->modifiers() & Qt::ControlModifier) == 0;
                panel->toggleCurrentSelection(advance);
            }
            event->accept();
            return;
        }
        // Plain cursor keys move the cursor only (TC): arrowing to a file
        // must not solo-select it, or the first Space would un-mark it.
        // Shift (range) and Ctrl (anchor) keep the base behavior below.
        if (event->modifiers() == Qt::NoModifier)
        {
            CursorAction action = QAbstractItemView::MoveDown;
            bool plainNav = true;
            switch (event->key())
            {
            case Qt::Key_Up: action = QAbstractItemView::MoveUp; break;
            case Qt::Key_Down: action = QAbstractItemView::MoveDown; break;
            case Qt::Key_PageUp: action = QAbstractItemView::MovePageUp; break;
            case Qt::Key_PageDown: action = QAbstractItemView::MovePageDown; break;
            case Qt::Key_Home: action = QAbstractItemView::MoveHome; break;
            case Qt::Key_End: action = QAbstractItemView::MoveEnd; break;
            default: plainNav = false; break;
            }
            if (plainNav)
            {
                if (const QModelIndex target = moveCursor(action, Qt::NoModifier); target.isValid())
                {
                    selectionModel()->setCurrentIndex(target, QItemSelectionModel::NoUpdate);
                    scrollTo(target);
                }
                event->accept();
                return;
            }
        }
        const QString text = event->text();
        if (event->key() != Qt::Key_Space && !text.isEmpty() && text.at(0).isPrint()
            && (event->modifiers() & ~Qt::ShiftModifier) == Qt::NoModifier)
        {
            m_typeAhead += text;
            m_typeAheadTimer.start();
            if (selectByPrefix(m_typeAhead))
            {
                return;
            }
        }
        QTableView::keyPressEvent(event);
    }

private:
    // Incremental cursor jump: searches from just below the cursor and
    // wraps once, moving only the cursor (marks are preserved). Typing
    // the same letter repeatedly cycles through its matches ("aa", "aaa"
    // collapse back to "a"), like TC/DC quick search.
    bool selectByPrefix(const QString& prefix)
    {
        const auto* tableModel = qobject_cast<const FileTableModel*>(model());
        if (tableModel == nullptr || prefix.isEmpty())
        {
            return false;
        }
        QString needle = prefix;
        bool repeated = needle.size() > 1;
        for (int i = 1; i < needle.size() && repeated; ++i)
        {
            repeated = needle.at(i) == needle.at(0);
        }
        if (repeated)
        {
            needle = needle.left(1);
        }
        const int total = tableModel->rowCount();
        const int current = currentIndex().row();
        for (int step = 1; step <= total; ++step)
        {
            const int row = current >= 0 ? (current + step) % total : step - 1;
            const QStringView name = tableModel->nameView(tableModel->index(row, 0));
            if (name.startsWith(needle, Qt::CaseInsensitive))
            {
                selectionModel()->setCurrentIndex(tableModel->index(row, 0), QItemSelectionModel::NoUpdate);
                scrollTo(tableModel->index(row, 0));
                return true;
            }
        }
        return false;
    }

    DropHandler m_dropHandler;
    QString m_typeAhead;
    QTimer m_typeAheadTimer;
};

// List/icon view with the same external-drop behaviour as FileTableView, so
// drag-and-drop also works outside Details mode.
class FileListView final : public QListView
{
public:
    using DropHandler = FileTableView::DropHandler;

    explicit FileListView(QWidget* parent = nullptr)
        : QListView(parent)
    {
        m_typeAheadTimer.setSingleShot(true);
        m_typeAheadTimer.setInterval(800);
        connect(&m_typeAheadTimer, &QTimer::timeout, this, [this] { m_typeAhead.clear(); });
    }

    void setDropHandler(DropHandler handler)
    {
        m_dropHandler = std::move(handler);
    }

protected:
    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->mimeData()->hasUrls())
        {
            event->acceptProposedAction();
            return;
        }
        QListView::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (event->mimeData()->hasUrls())
        {
            event->acceptProposedAction();
            return;
        }
        QListView::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override
    {
        if (event->mimeData()->hasUrls() && m_dropHandler)
        {
            const int row = indexAt(event->position().toPoint()).row();
            m_dropHandler(event->mimeData(), event->proposedAction(), row);
            event->acceptProposedAction();
            return;
        }
        QListView::dropEvent(event);
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        // See FileTableView::keyPressEvent: Space/Ins handled exactly once
        // (shortcut or here, never the base), plain arrows move cursor only.
        if (event->key() == Qt::Key_Space || event->key() == Qt::Key_Insert)
        {
            PanelWidget* panel = nullptr;
            for (QWidget* ancestor = parentWidget(); ancestor != nullptr && panel == nullptr;
                 ancestor = ancestor->parentWidget())
            {
                panel = qobject_cast<PanelWidget*>(ancestor);
            }
            if (panel != nullptr)
            {
                const bool advance = event->key() == Qt::Key_Insert
                    || (event->modifiers() & Qt::ControlModifier) == 0;
                panel->toggleCurrentSelection(advance);
            }
            event->accept();
            return;
        }
        if (event->modifiers() == Qt::NoModifier)
        {
            CursorAction action = QAbstractItemView::MoveDown;
            bool plainNav = true;
            switch (event->key())
            {
            case Qt::Key_Up: action = QAbstractItemView::MoveUp; break;
            case Qt::Key_Down: action = QAbstractItemView::MoveDown; break;
            case Qt::Key_PageUp: action = QAbstractItemView::MovePageUp; break;
            case Qt::Key_PageDown: action = QAbstractItemView::MovePageDown; break;
            case Qt::Key_Home: action = QAbstractItemView::MoveHome; break;
            case Qt::Key_End: action = QAbstractItemView::MoveEnd; break;
            default: plainNav = false; break;
            }
            if (plainNav)
            {
                if (const QModelIndex target = moveCursor(action, Qt::NoModifier); target.isValid())
                {
                    selectionModel()->setCurrentIndex(target, QItemSelectionModel::NoUpdate);
                    scrollTo(target);
                }
                event->accept();
                return;
            }
        }
        const QString text = event->text();
        if (event->key() != Qt::Key_Space && !text.isEmpty() && text.at(0).isPrint()
            && (event->modifiers() & ~Qt::ShiftModifier) == Qt::NoModifier)
        {
            m_typeAhead += text;
            m_typeAheadTimer.start();
            if (selectByPrefix(m_typeAhead))
            {
                return;
            }
        }
        QListView::keyPressEvent(event);
    }

private:
    // Same incremental cursor jump as the table view (FileTableView).
    bool selectByPrefix(const QString& prefix)
    {
        const auto* tableModel = qobject_cast<const FileTableModel*>(model());
        if (tableModel == nullptr || prefix.isEmpty())
        {
            return false;
        }
        QString needle = prefix;
        bool repeated = needle.size() > 1;
        for (int i = 1; i < needle.size() && repeated; ++i)
        {
            repeated = needle.at(i) == needle.at(0);
        }
        if (repeated)
        {
            needle = needle.left(1);
        }
        const int total = tableModel->rowCount();
        const int current = currentIndex().row();
        for (int step = 1; step <= total; ++step)
        {
            const int row = current >= 0 ? (current + step) % total : step - 1;
            const QStringView name = tableModel->nameView(tableModel->index(row, 0));
            if (name.startsWith(needle, Qt::CaseInsensitive))
            {
                selectionModel()->setCurrentIndex(tableModel->index(row, 0), QItemSelectionModel::NoUpdate);
                scrollTo(tableModel->index(row, 0));
                return true;
            }
        }
        return false;
    }

    DropHandler m_dropHandler;
    QString m_typeAhead;
    QTimer m_typeAheadTimer;
};

// Flat file-manager style header (Double Commander / Salamander-like):
// no raised button chrome, just text with padding, a subtle bottom rule
// and a small sort arrow. The default QHeaderView style draws bevelled
// sections that make the panel look like a data table.
class FlatHeaderView final : public QHeaderView
{
public:
    using QHeaderView::QHeaderView;

    bool dragging = false;

protected:
    void mouseMoveEvent(QMouseEvent* event) override
    {
        dragging = event->buttons().testFlag(Qt::LeftButton);
        QHeaderView::mouseMoveEvent(event);
        dragging = false;
    }

    void paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const override
    {
        const QPalette pal = palette();
        const QColor textColor = pal.color(QPalette::WindowText);

        const bool isSortSection = logicalIndex == sortIndicatorSection();

        painter->save();
        if (isSortSection)
        {
            // TC sorted-column tint (kHeaderSort): highlight blended into
            // the window color so it stays subtle in both themes.
            const QColor hi = pal.color(QPalette::Highlight);
            const QColor win = pal.color(QPalette::Window);
            const auto blendChannel = [](int h, int w) { return (h * 30 + w * 70) / 100; };
            painter->fillRect(rect,
                              QColor(blendChannel(hi.red(), win.red()), blendChannel(hi.green(), win.green()),
                                     blendChannel(hi.blue(), win.blue())));
        }
        else
        {
            painter->fillRect(rect, pal.color(QPalette::Window));
        }

        QColor ruleColor = textColor;
        ruleColor.setAlpha(70);
        painter->setPen(ruleColor);
        painter->drawLine(rect.bottomLeft(), rect.bottomRight());

        QString text;
        auto alignment = Qt::AlignLeft | Qt::AlignVCenter;
        if (model() != nullptr)
        {
            text = model()->headerData(logicalIndex, Qt::Horizontal, Qt::DisplayRole).toString();
            const QVariant alignValue = model()->headerData(logicalIndex, Qt::Horizontal, Qt::TextAlignmentRole);
            if (alignValue.isValid())
            {
                alignment = alignment | static_cast<Qt::Alignment>(alignValue.toInt());
            }
        }

        // TC sorted header: bold text, small triangle at the left of the
        // caption (TCClone PaintColumns), no right-side arrow.
        QFont sectionFont = font();
        if (isSortSection)
        {
            sectionFont.setBold(true);
        }
        const int leftInset = isSortSection ? 18 : 8;
        const QRect textRect = rect.adjusted(leftInset, 0, -8, 0);
        painter->setFont(sectionFont);
        painter->setPen(textColor);
        const QString elided =
            QFontMetrics(sectionFont).elidedText(text, Qt::ElideRight, std::max(0, textRect.width()));
        painter->drawText(textRect, static_cast<int>(alignment), elided);

        if (isSortSection)
        {
            const bool descending = sortIndicatorOrder() == Qt::DescendingOrder;
            const int ax = rect.left() + 4;
            const int cy = rect.center().y();
            const QPolygon triangle({
                QPoint(ax, descending ? cy - 4 : cy + 4),
                QPoint(ax + 9, descending ? cy - 4 : cy + 4),
                QPoint(ax + 4, descending ? cy + 5 : cy - 5),
            });
            painter->setBrush(textColor);
            painter->setPen(Qt::NoPen);
            painter->drawPolygon(triangle);
        }
        painter->restore();
    }
};

// Small width floor shared by every column, Name included. There is no
// special minimum for Name: it can be made almost arbitrarily narrow (and
// grown back by dragging the neighboring border), exactly like in Double
// Commander, where the AutoFill column is floored at 0. The header's global
// minimumSectionSize uses the same value, so Qt's own drag clamping and our
// automatic sizing agree.
constexpr int minimumColumnWidth = 10;

// Width used when a column is enabled without a meaningful saved width
// (profiles and the stored width list often carry 0 for hidden columns).
int defaultColumnWidthFor(int logical)
{
    switch (logical)
    {
    case FileTableModel::NameColumn:
        return 260;
    case FileTableModel::SizeColumn:
        return 110;
    case FileTableModel::TypeColumn:
        return 140;
    case FileTableModel::ModifiedColumn:
        return 150;
    case FileTableModel::AttributesColumn:
        return 110;
    case FileTableModel::OwnerColumn:
        return 120;
    case FileTableModel::VersionColumn:
        return 110;
    case FileTableModel::ManufacturerColumn:
        return 140;
    case FileTableModel::HashColumn:
        return 150;
    case FileTableModel::CountColumn:
        return 90;
    case FileTableModel::GitColumn:
        return 60;
    default:
        return 100;
    }
}

// Named column layout profiles (visibility + widths per logical column).
struct ColumnProfile
{
    QString name;
    QList<int> hidden;
    QList<int> widths; // logical order; empty = keep current widths
    bool builtin = false;
    bool manualName = false;
    bool operator==(const ColumnProfile&) const = default;
};

QList<ColumnProfile> builtinColumnProfiles()
{
    return {
        {QStringLiteral("Default"), {2, 5, 6, 7, 8, 9, 10}, {}, true}, // TC set: no Type column
        {QStringLiteral("Explorer"), {5, 8, 9, 10}, {}, true},
        {QStringLiteral("Developer"), {}, {}, true},
    };
}

QList<ColumnProfile> loadColumnProfiles()
{
    QList<ColumnProfile> profiles = builtinColumnProfiles();
    const auto& settings = Settings::instance();
    for (ColumnProfile& profile : profiles)
    {
        const QString key = QStringLiteral("view/builtinColumnWidths/") + profile.name;
        const auto saved = QJsonDocument::fromJson(settings.value(key).toString().toUtf8()).object();
        for (const auto& width : saved.value(QStringLiteral("widths")).toArray())
        {
            profile.widths.append(width.toInt());
        }
        profile.manualName = saved.value(QStringLiteral("manualName")).toBool();
    }
    const QString stored = settings.value(QStringLiteral("view/columnProfilesV1")).toString();
    const QJsonDocument document = QJsonDocument::fromJson(stored.toUtf8());
    for (const QJsonValue& value : document.array())
    {
        if (!value.isObject())
        {
            continue;
        }
        const QJsonObject object = value.toObject();
        ColumnProfile profile;
        profile.name = object.value(QStringLiteral("name")).toString();
        profile.manualName = object.value(QStringLiteral("manualName")).toBool();
        if (profile.name.isEmpty())
        {
            continue;
        }
        for (const QJsonValue& hidden : object.value(QStringLiteral("hidden")).toArray())
        {
            profile.hidden.append(hidden.toInt());
        }
        for (const QJsonValue& width : object.value(QStringLiteral("widths")).toArray())
        {
            profile.widths.append(width.toInt());
        }
        profiles.append(std::move(profile));
    }
    return profiles;
}

void saveColumnProfiles(const QList<ColumnProfile>& profiles)
{
    QJsonArray array;
    for (const ColumnProfile& profile : profiles)
    {
        QJsonArray widths;
        for (const int width : profile.widths)
        {
            widths.append(width);
        }
        QJsonObject object{{QStringLiteral("widths"), widths}, {QStringLiteral("manualName"), profile.manualName}};
        if (profile.builtin)
        {
            if (!widths.isEmpty())
            {
                Settings::instance().setValue(QStringLiteral("view/builtinColumnWidths/") + profile.name,
                    QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)));
            }
            continue;
        }
        QJsonArray hidden;
        for (const int column : profile.hidden)
        {
            hidden.append(column);
        }
        object.insert(QStringLiteral("name"), profile.name);
        object.insert(QStringLiteral("hidden"), hidden);
        array.append(object);
    }
    Settings::instance().setValue(QStringLiteral("view/columnProfilesV1"),
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

QString encodeSortKeys(const QList<FileTableModel::SortKey>& keys)
{
    QStringList parts;
    for (const auto& key : keys)
    {
        parts.append(QStringLiteral("%1:%2").arg(key.column).arg(static_cast<int>(key.order)));
    }
    return parts.join(u',');
}

QList<FileTableModel::SortKey> decodeSortKeys(const QString& text)
{
    QList<FileTableModel::SortKey> keys;
    for (const QString& part : text.split(u',', Qt::SkipEmptyParts))
    {
        const QStringList pieces = part.split(u':');
        if (pieces.size() != 2)
        {
            continue;
        }
        bool columnOk = false;
        bool orderOk = false;
        const int column = pieces.at(0).toInt(&columnOk);
        const int order = pieces.at(1).toInt(&orderOk);
        if (columnOk && orderOk && column >= 0 && column < FileTableModel::ColumnCount)
        {
            keys.append({column, static_cast<Qt::SortOrder>(order)});
        }
    }
    return keys;
}

// Accessible name for an icon-only button: its tooltip with a trailing
// parenthetical shortcut hint stripped ("Back (Alt+Left)" -> "Back").
QString accessibleNameFromToolTip(const QString& tooltip)
{
    QString name = tooltip.trimmed();
    const qsizetype hint = name.lastIndexOf(QStringLiteral(" ("));
    if (hint > 0 && name.endsWith(u')'))
    {
        name = name.left(hint).trimmed();
    }
    return name;
}

// Sets a flag for the scope and restores the previous value afterwards, so
// nested programmatic resizes (compensation inside a fit) stay guarded.
struct ScopedFitGuard
{
    explicit ScopedFitGuard(bool& flag)
        : m_flag(flag)
        , m_previous(flag)
    {
        m_flag = true;
    }
    ~ScopedFitGuard()
    {
        m_flag = m_previous;
    }
    ScopedFitGuard(const ScopedFitGuard&) = delete;
    ScopedFitGuard& operator=(const ScopedFitGuard&) = delete;

    bool& m_flag;
    bool m_previous;
};

} // namespace

PanelWidget::PanelWidget(IconService* icons, QWidget* parent)
    : QWidget(parent)
{
    // Pane sizes are owned by the splitters, never by content: ignoring
    // the horizontal size hint keeps navigation (folder/archive loads,
    // column auto-fitting) from resizing panels, only columns adapt.
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    const auto makeButton = [this](QStyle::StandardPixmap icon, const QString& tooltip) {
        auto* button = new QToolButton(this);
        button->setIcon(style()->standardIcon(icon));
        button->setToolTip(tooltip);
        button->setAccessibleName(accessibleNameFromToolTip(tooltip));
        button->setAutoRaise(true);
        return button;
    };

    m_backButton = makeButton(QStyle::SP_ArrowBack, tr("Back (Alt+Left)"));
    m_forwardButton = makeButton(QStyle::SP_ArrowForward, tr("Forward (Alt+Right)"));
    m_upButton = makeButton(QStyle::SP_ArrowUp, tr("Up (Backspace)"));
    {
        // TC's own parent-directory glyph (WCMICONS idx015, cm_GoToParent),
        // via the action-icon resolution (pack by default, user override wins).
        const QIcon upIcon = actionIcons::resolvedActionIcon(QStringLiteral("up"));
        if (!upIcon.isNull())
        {
            m_upButton->setIcon(upIcon);
        }
    }
    m_refreshButton = makeButton(QStyle::SP_BrowserReload, tr("Refresh (Ctrl+R)"));

    m_treeButton = new QToolButton(this);
    m_treeButton->setIcon(style()->standardIcon(QStyle::SP_DirOpenIcon));
    m_treeButton->setToolTip(tr("Directory Tree (Ctrl+Shift+T)"));
    m_treeButton->setAccessibleName(tr("Directory Tree"));
    m_treeButton->setCheckable(true);
    m_treeButton->setAutoRaise(true);

    m_driveCombo = new QComboBox(this);
    m_driveCombo->setProperty("fcAppearanceId", QStringLiteral("driveCombo"));
    m_driveCombo->setToolTip(tr("Drive"));
    m_driveCombo->setAccessibleName(tr("Drive"));
    m_driveCombo->setMinimumWidth(72);
    m_driveCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    populateDrives();

    m_volumeLabel = new QLabel(this);
    m_volumeLabel->setAccessibleName(tr("Volume"));
    m_volumeLabel->setVisible(false); // updateVolumeLabel() shows it for local paths

    m_pathEdit = new QLineEdit(this);
    m_pathEdit->setProperty("fcAppearanceId", QStringLiteral("pathEdit"));
    m_pathEdit->setPlaceholderText(tr("Path"));
    m_pathEdit->setToolTip(tr("Address bar (Ctrl+L / Alt+D)"));
    m_pathEdit->setAccessibleName(tr("Address bar"));
    m_pathEdit->hide();

    m_breadcrumbBar = new QWidget(this);
    m_breadcrumbLayout = new QHBoxLayout(m_breadcrumbBar);
    m_breadcrumbLayout->setContentsMargins(0, 0, 0, 0);
    m_breadcrumbLayout->setSpacing(2);
    m_breadcrumbBar->installEventFilter(this); // re-elide crumbs on resize

    m_bookmarksButton = new QToolButton(this);
    m_bookmarksButton->setIcon(style()->standardIcon(QStyle::SP_DialogSaveButton));
    m_bookmarksButton->setToolTip(tr("Bookmarks (Ctrl+D adds the current folder)"));
    m_bookmarksButton->setAccessibleName(tr("Bookmarks"));
    m_bookmarksButton->setAutoRaise(true);
    connect(m_bookmarksButton, &QToolButton::clicked, this, &PanelWidget::showBookmarksMenu);

    m_viewModeCombo = new QComboBox(this);
    m_viewModeCombo->setToolTip(tr("View mode"));
    m_viewModeCombo->setAccessibleName(tr("View mode"));
    m_viewModeCombo->addItem(tr("Details"), DetailsMode);
    m_viewModeCombo->addItem(tr("List"), ListMode);
    m_viewModeCombo->addItem(tr("Icons"), IconsMode);
    m_viewModeCombo->addItem(tr("Thumbnails"), ThumbnailsMode);
    m_viewModeCombo->addItem(tr("Tiles"), TilesMode);
    m_viewModeCombo->addItem(tr("Gallery"), GalleryMode);
    m_viewModeCombo->addItem(tr("Compact"), CompactMode);
    m_viewModeCombo->addItem(tr("Tree in list"), TreeListMode);
    m_viewModeCombo->addItem(tr("Flat view"), FlatMode);
    m_viewModeCombo->addItem(tr("Branch view"), BranchMode);
    const int headerControlHeight = m_viewModeCombo->sizeHint().height();
    m_viewModeCombo->setFixedHeight(headerControlHeight);

    m_filterButton = new QToolButton(this);
    m_filterButton->setText(tr("Filters..."));
    m_filterButton->setCheckable(true);
    m_filterButton->setAutoRaise(true);
    m_filterButton->setFixedHeight(headerControlHeight);
    m_filterButton->setToolTip(tr("Filter files by extension and attributes"));
    m_filterButton->setAccessibleName(accessibleNameFromToolTip(tr("Filter files by extension and attributes")));
    connect(m_filterButton, &QToolButton::clicked, this, &PanelWidget::showFilterDialog);

    m_headerBar = new QWidget(this);
    m_headerBar->setObjectName(QStringLiteral("fcHeaderBar"));
    m_headerLayout = new QHBoxLayout(m_headerBar);
    m_headerLayout->setContentsMargins(0, 0, 0, 0);
    m_headerLayout->addWidget(m_backButton);
    m_headerLayout->addWidget(m_forwardButton);
    m_headerLayout->addWidget(m_upButton);
    m_headerLayout->addWidget(m_refreshButton);
    m_headerLayout->addWidget(m_driveCombo); // drive selector, left of the tree button
    m_headerLayout->addWidget(m_treeButton);
    m_headerLayout->addWidget(m_breadcrumbBar, 1);
    m_headerLayout->addWidget(m_pathEdit, 1);
    m_headerLayout->addWidget(m_bookmarksButton);
    m_headerLayout->addWidget(m_filterButton);
    m_headerLayout->addWidget(m_viewModeCombo);
    applyHeaderButtonVisibility();

    m_model = new FileTableModel(this);
    m_directorySizes = new DirectorySizeService(this);
    m_model->setDirectorySizeService(m_directorySizes);
    m_directorySizes->setEnabled(
        Settings::instance()
            .value(QLatin1String(settingsKey::behaviorCountFolderSizes), false)
            .toBool());
    m_model->setExactFileSizes(Settings::instance()
                                    .value(QLatin1String(settingsKey::behaviorExactFileSizes), true)
                                    .toBool());
    m_model->setShowCentury(Settings::instance().value(QStringLiteral("panels/showCentury"), true).toBool());
    m_model->setDirBrackets(Settings::instance().value(QStringLiteral("panels/dirBrackets"), false).toBool());
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QLatin1String(settingsKey::behaviorCountFolderSizes))
        {
            m_directorySizes->setEnabled(Settings::instance()
                                              .value(QLatin1String(settingsKey::behaviorCountFolderSizes), false)
                                              .toBool());
        }
        else if (key == QLatin1String(settingsKey::behaviorExactFileSizes))
        {
            m_model->setExactFileSizes(Settings::instance()
                                           .value(QLatin1String(settingsKey::behaviorExactFileSizes), true)
                                           .toBool());
            updateStatusSelection();
        }
        else if (key == QLatin1String(settingsKey::behaviorShowNavButtons)
                 || key == QLatin1String(settingsKey::behaviorShowRefreshButton)
                 || key == QLatin1String(settingsKey::behaviorShowTreeButton))
        {
            applyHeaderButtonVisibility();
            scheduleBreadcrumbUpdate();
        }
        else if (key == QStringLiteral("panels/showCentury") || key == QStringLiteral("panels/dirBrackets"))
        {
            m_model->setShowCentury(Settings::instance().value(QStringLiteral("panels/showCentury"), true).toBool());
            m_model->setDirBrackets(
                Settings::instance().value(QStringLiteral("panels/dirBrackets"), false).toBool());
        }
        else if (key == QStringLiteral("behavior/thumbnails")
                 && !Settings::instance().value(key, true).toBool()
                 && (m_currentViewMode == ThumbnailsMode || m_currentViewMode == GalleryMode))
        {
            setViewMode(DetailsMode);
        }

    });
    m_entryInfos = new EntryInfoService(this);
    m_entryInfos->setHashAlgorithm(
        Settings::instance().value(QStringLiteral("view/hashAlgorithm"), QStringLiteral("SHA256")).toString());
    m_model->setEntryInfoService(m_entryInfos);
    m_gitStatuses = new GitStatusService(this);
    m_model->setGitStatusService(m_gitStatuses);
    connect(m_entryInfos, &EntryInfoService::hashReady, this, &PanelWidget::onHashReady);
    auto* tableView = new FileTableView(this);
    m_view = tableView;
    m_view->setProperty("fcAppearanceId", QStringLiteral("files"));
    tableView->setHorizontalHeader(new FlatHeaderView(Qt::Horizontal, tableView));
    tableView->horizontalHeader()->setProperty("fcAppearanceId", QStringLiteral("header"));
    // The built-in header is clickable; a replacement header is not unless
    // told so, and without it header clicks never reach sortByColumn().
    tableView->horizontalHeader()->setSectionsClickable(true);
    m_view->viewport()->installEventFilter(this); // keeps Name fitted when scrollbars toggle
    tableView->horizontalHeader()->viewport()->installEventFilter(this);
    m_view->setModel(m_model);
    m_view->setItemDelegate(new FileItemDelegate(icons, m_view));
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_view->setSortingEnabled(true);
    m_view->setShowGrid(false);
    m_view->setWordWrap(false);
    m_view->setTextElideMode(Qt::ElideMiddle);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);
    m_view->verticalHeader()->hide();
    m_view->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_view->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 4);
    m_view->horizontalHeader()->setFixedHeight(m_view->fontMetrics().height() + 6);
    m_view->horizontalHeader()->setSectionsMovable(true);
    // All columns are user-resizable (Interactive). The Name column used to
    // be Stretch, which squeezed it to icon width whenever the fixed-width
    // columns exceeded a narrow pane and made border-dragging feel broken;
    // fitNameColumn() now grows/shrinks it to fill the leftover space.
    m_view->horizontalHeader()->setMinimumSectionSize(minimumColumnWidth);
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        m_view->setColumnWidth(logical, defaultColumnWidthFor(logical));
    }

    const Settings& settings = Settings::instance();
    // V5 key: header states saved before the Git column was appended
    // cannot be mapped reliably (Qt state is opaque), so they are not
    // restored; explicit column widths below still migrate.
    const QByteArray columnState = settings.value(QStringLiteral("view/columnsV5")).toByteArray();
    m_activeColumnProfile =
        settings.value(QStringLiteral("view/activeColumnProfile"), QStringLiteral("Default")).toString();
    if (!columnState.isEmpty())
    {
        // Restores column order/visibility (and legacy widths/modes).
        m_view->horizontalHeader()->restoreState(columnState);
    }
    {
        // Force predictable resize behaviour and clamp widths: legacy saved
        // states may contain a Name width squeezed by a narrow multi-pane
        // layout, which must not be resurrected.
        auto* header = m_view->horizontalHeader();
        header->setSectionsClickable(true); // restoreState may have reset it
        header->setStretchLastSection(false);
        header->setCascadingSectionResizes(false);
        header->setMinimumSectionSize(minimumColumnWidth);
        for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
        {
            header->setSectionResizeMode(logical, QHeaderView::Interactive);
        }
        const auto clampWidth = [](int logical, int width) {
            // A saved 0 (the column used to be hidden) must not leave an
            // enabled column at the 10px floor: fall back to its default.
            const int effective = width < minimumColumnWidth ? defaultColumnWidthFor(logical) : width;
            return std::clamp(effective, minimumColumnWidth, 4000);
        };
        const QStringList savedWidths = migratedColumnWidths(
            settings.value(QStringLiteral("view/columnWidths")).toString().split(u',', Qt::SkipEmptyParts));
        if (static_cast<int>(savedWidths.size()) == FileTableModel::ColumnCount)
        {
            m_userResizedColumns = settings.value(QStringLiteral("view/manualColumnWidths"), false).toBool();
            if (m_userResizedColumns)
            {
                // Older versions recorded a nonzero offset only for a manual Name resize.
                const bool legacyManual = settings.value(QStringLiteral("view/columnWidthOffset"), 0).toInt() != 0;
                m_manualNameWidth = settings.value(QStringLiteral("view/manualNameWidth"), legacyManual).toBool();
            }
            for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
            {
                header->resizeSection(logical, clampWidth(logical, savedWidths.at(logical).toInt()));
            }
        }
        else
        {
            for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
            {
                header->resizeSection(logical, clampWidth(logical, header->sectionSize(logical)));
            }
        }
        // The last panel to save V5 may have had different visible sections.
        // Restore the active profile's pixels without changing V5 order or visibility.
        for (const auto& profile : loadColumnProfiles())
        {
            if (profile.name.compare(m_activeColumnProfile, Qt::CaseInsensitive) != 0
                || profile.widths.size() != FileTableModel::ColumnCount)
            {
                continue;
            }
            m_userResizedColumns = true;
            m_manualNameWidth = profile.manualName && profile.widths.at(FileTableModel::NameColumn) >= minimumColumnWidth;
            for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
            {
                const int width = profile.widths.at(logical);
                if (width >= minimumColumnWidth)
                {
                    header->resizeSection(logical, clampWidth(logical, width));
                }
            }
            break;
        }
        fitNameColumn();
        if (columnState.isEmpty())
        {
            // No saved header state for the extended column set: start from
            // the active profile's visibility (Default hides the appended
            // metadata columns, preserving the familiar five-column layout).
            applyColumnProfile(m_activeColumnProfile);
        }
    }
    // Let Qt track the handle without moving its origin under the pointer.
    auto* flatHeader = static_cast<FlatHeaderView*>(m_view->horizontalHeader());
    connect(flatHeader, &QHeaderView::sectionResized, this, [this, flatHeader](int logical, int oldSize, int size) {
        if (!flatHeader->dragging || m_applyingColumnFit)
        {
            return;
        }
        if (m_draggedColumn != logical)
        {
            m_draggedColumn = logical;
            m_dragNeighbor = -1;
            if (logical == FileTableModel::NameColumn)
            {
                // Qt reports absolute sizes from the grab point. Keep the
                // original pair width stable even if the cursor reverses.
                const int visual = flatHeader->visualIndex(logical);
                // Prefer the next visible section. When Name is last, trade
                // with the previous visible section instead.
                for (const int step : {1, -1})
                {
                    for (int v = visual + step; v >= 0 && v < flatHeader->count(); v += step)
                    {
                        const int candidate = flatHeader->logicalIndex(v);
                        if (!flatHeader->isSectionHidden(candidate))
                        {
                            m_dragNeighbor = candidate;
                            break;
                        }
                    }
                    if (m_dragNeighbor >= 0)
                    {
                        m_dragPairWidth = oldSize + flatHeader->sectionSize(m_dragNeighbor);
                        break;
                    }
                }
            }
        }
        if (m_dragNeighbor >= 0)
        {
            const ScopedFitGuard guard(m_applyingColumnFit);
            const int neighborWidth = std::clamp(m_dragPairWidth - size, minimumColumnWidth,
                                                 flatHeader->maximumSectionSize());
            flatHeader->resizeSection(m_dragNeighbor, neighborWidth);
            if (m_dragPairWidth - neighborWidth != size)
            {
                flatHeader->resizeSection(logical, m_dragPairWidth - neighborWidth);
            }
        }
    });
    // QTableView's default handler queries arbitrary rows, including lazy metadata.
    disconnect(flatHeader, &QHeaderView::sectionHandleDoubleClicked, m_view, nullptr);
    connect(flatHeader, &QHeaderView::sectionHandleDoubleClicked, this, &PanelWidget::fitVisibleColumn);
    // Right-click on the header toggles column visibility (Salamander-style).
    m_view->horizontalHeader()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_view->horizontalHeader(), &QWidget::customContextMenuRequested, this,
            [this](const QPoint& position) { showColumnVisibilityMenu(position); });
    const QVariant savedSortColumnV4 = settings.value(QStringLiteral("view/sortColumnV4"));
    const QVariant savedSortColumnV3 = settings.value(QStringLiteral("view/sortColumnV3"));
    const QVariant savedSortColumnV2 = settings.value(QStringLiteral("view/sortColumnV2"));
    const int sortColumn = savedSortColumnV4.isValid()
                               ? std::clamp(savedSortColumnV4.toInt(), 0, FileTableModel::ColumnCount - 1)
                               : savedSortColumnV3.isValid()
                                     ? std::clamp(savedSortColumnV3.toInt(),
                                                  0,
                                                  static_cast<int>(FileTableModel::AttributesColumn))
                                     : savedSortColumnV2.isValid()
                                           ? migratedSortColumnV2(savedSortColumnV2.toInt())
                                           : migratedSortColumn(
                                                 settings.value(QStringLiteral("view/sortColumn"),
                                                                FileTableModel::NameColumn)
                                                     .toInt());
    const auto sortOrder = static_cast<Qt::SortOrder>(
        settings.value(QStringLiteral("view/sortOrder"), static_cast<int>(Qt::AscendingOrder)).toInt());
    m_view->sortByColumn(sortColumn, sortOrder);
    // Multi-key sort (Ctrl+click on headers) restores on top of the primary
    // key set by sortByColumn above, which also sets the header indicator.
    if (const QList<FileTableModel::SortKey> savedKeys =
            decodeSortKeys(settings.value(QStringLiteral("view/sortKeysV1")).toString());
        savedKeys.size() > 1)
    {
        m_model->setSortKeys(savedKeys);
    }
    // Grouping, extension/attribute filters and file-type colors.
    m_model->setGroupingMode(static_cast<FileTableModel::GroupMode>(
        settings.value(QStringLiteral("view/groupByV1"), static_cast<int>(FileTableModel::GroupMode::None)).toInt()));
    {
        const QString extText = settings.value(QStringLiteral("view/extFilter")).toString();
        if (!extText.isEmpty())
        {
            m_model->setExtensionFilter(extText.split(u',', Qt::SkipEmptyParts));
            m_filterButton->setChecked(true);
        }
        const auto attrRequired =
            static_cast<std::uint32_t>(settings.value(QStringLiteral("view/attrFilterRequired"), 0).toInt());
        if (attrRequired != 0)
        {
            m_model->setAttributeFilter(attrRequired, 0);
            m_filterButton->setChecked(true);
        }
    }
    m_model->setFileColorRules(FileColorsDialog::loadFromSettings());
    const auto applyHighlightNewItems = [this]() {
        m_model->setHighlightNewItems(
            Settings::instance().value(QStringLiteral("view/highlightNewItems"), true).toBool(),
            Settings::instance().value(QStringLiteral("view/highlightNewMaxAgeHours"), 24).toInt());
    };
    applyHighlightNewItems();
    connect(&Settings::instance(), &Settings::changed, this, [this, applyHighlightNewItems](const QString& key) {
        if (key == QStringLiteral("view/fileColorsV1"))
        {
            m_model->setFileColorRules(FileColorsDialog::loadFromSettings());
        }
        else if (key == QStringLiteral("view/highlightNewItems")
                 || key == QStringLiteral("view/highlightNewMaxAgeHours"))
        {
            applyHighlightNewItems();
        }
    });

    tableView->setDragEnabled(true);
    tableView->setAcceptDrops(true);
    tableView->setDropIndicatorShown(true);
    tableView->setDragDropMode(QAbstractItemView::DragDrop);
    tableView->setDefaultDropAction(Qt::CopyAction);
    const auto handleExternalDrop = [this](const QMimeData* mimeData, Qt::DropAction action, int row) {
        QStringList sources;
        for (const QUrl& url : mimeData->urls())
        {
            if (url.isLocalFile())
            {
                sources.append(QDir::fromNativeSeparators(url.toLocalFile()));
            }
        }
        if (sources.isEmpty())
        {
            return;
        }
        // Dropping onto a folder targets that folder, not the panel directory.
        QString targetDirectory = m_currentPath;
        if (row >= 0)
        {
            const QModelIndex index = m_model->index(row, 0);
            if (const Entry* entry = m_model->entryAt(index); entry != nullptr && entry->isDirectory())
            {
                targetDirectory = joinPath(m_currentPath, m_model->nameView(index).toString());
            }
        }
        if (action == Qt::LinkAction)
        {
            emit dropLinkRequested(sources, targetDirectory);
        }
        else
        {
            emit dropRequested(sources, targetDirectory, action == Qt::MoveAction);
        }
    };
    tableView->setDropHandler(handleExternalDrop);

    m_tree = new DirectoryTree(this);
    m_tree->setProperty("fcAppearanceId", QStringLiteral("tree"));
    m_tree->viewport()->installEventFilter(this); // side-button navigation
    m_tree->hide();

    auto* listView = new FileListView(this);
    m_listView = listView;
    m_listView->setProperty("fcAppearanceId", QStringLiteral("files"));
    m_listView->setModel(m_model);
    m_listView->setSelectionModel(m_view->selectionModel());
    m_listView->setItemDelegate(m_view->itemDelegate());
    m_listView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_listView->setUniformItemSizes(true);
    m_listView->setWordWrap(false);
    m_listView->setContextMenuPolicy(Qt::CustomContextMenu);
    listView->setDragEnabled(true);
    listView->setAcceptDrops(true);
    listView->setDragDropMode(QAbstractItemView::DragDrop);
    listView->setDefaultDropAction(Qt::CopyAction);
    listView->setDropHandler(handleExternalDrop);
    m_listView->viewport()->installEventFilter(this); // fast wheel scrolling

    m_treeListModel = new DirectoryTreeListModel(this);
    m_treeListView = new QTreeView(this);
    m_treeListView->setProperty("fcAppearanceId", QStringLiteral("files"));
    m_treeListView->setModel(m_treeListModel);
    m_treeListView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_treeListView->setDragEnabled(true);
    m_treeListView->setAcceptDrops(true);
    m_treeListView->setDragDropMode(QAbstractItemView::DragDrop);
    m_treeListView->setDefaultDropAction(Qt::CopyAction);
    m_treeListView->setContextMenuPolicy(Qt::CustomContextMenu);
    m_treeListView->setHeaderHidden(true);
    m_treeListView->setUniformRowHeights(true);
    m_treeListView->viewport()->installEventFilter(this); // fast wheel scrolling

    m_viewStack = new QStackedWidget(this);
    m_viewStack->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_viewStack->addWidget(m_view);
    m_viewStack->addWidget(m_listView);
    m_viewStack->addWidget(m_treeListView);

    // Non-interactive hint painted over the current view when the listing
    // has no real entries (empty folder or filter with no matches).
    m_emptyStateLabel = new QLabel(m_viewStack);
    m_emptyStateLabel->setObjectName(QStringLiteral("fcEmptyStateLabel"));
    m_emptyStateLabel->setAlignment(Qt::AlignCenter);
    m_emptyStateLabel->setWordWrap(true);
    m_emptyStateLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_emptyStateLabel->setFocusPolicy(Qt::NoFocus);
    {
        QPalette hintPalette = m_emptyStateLabel->palette();
        hintPalette.setColor(QPalette::WindowText, hintPalette.color(QPalette::PlaceholderText));
        m_emptyStateLabel->setPalette(hintPalette);
    }
    m_emptyStateLabel->hide();
    m_viewStack->installEventFilter(this); // keep the hint aligned with the view

    // Badge showing the direct type-to-filter pattern while the file view
    // has focus. It never takes focus itself: keystrokes stay on the list.
    m_typeFilterBadge = new QLabel(m_viewStack);
    m_typeFilterBadge->setObjectName(QStringLiteral("fcTypeFilterBadge"));
    m_typeFilterBadge->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_typeFilterBadge->setContentsMargins(8, 3, 8, 3);
    m_typeFilterBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_typeFilterBadge->setFocusPolicy(Qt::NoFocus);
    m_typeFilterBadge->hide();

    // Direct type-to-filter runs before the item view's own keyboard search
    // (which selects/activates folders). Only plain printable keys are
    // consumed; navigation, hotkeys and selection keys keep working.
    for (QAbstractItemView* view : {qobject_cast<QAbstractItemView*>(m_view),
                                    qobject_cast<QAbstractItemView*>(m_listView),
                                    qobject_cast<QAbstractItemView*>(m_treeListView)})
    {
        if (view != nullptr)
        {
            view->installEventFilter(this);
            if (view->viewport() != nullptr)
            {
                view->viewport()->installEventFilter(this);
            }
        }
    }

    m_previewPane = new PreviewPane(this);
    m_previewPane->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_previewPane->hide();
    m_previewSplitter = new QSplitter(Qt::Horizontal, this);
    m_previewSplitter->setHandleWidth(5);
    m_previewSplitter->addWidget(m_viewStack);
    m_previewSplitter->addWidget(m_previewPane);
    m_previewSplitter->setChildrenCollapsible(false);
    m_previewSplitter->setStretchFactor(0, 1);

    m_contentSplitter = new QSplitter(Qt::Horizontal, this);
    m_contentSplitter->setHandleWidth(5);
    m_contentSplitter->addWidget(m_tree);
    m_contentSplitter->addWidget(m_previewSplitter);
    m_contentSplitter->setStretchFactor(0, 0);
    m_contentSplitter->setStretchFactor(1, 1);
    m_contentSplitter->setChildrenCollapsible(false);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setProperty("fcAppearanceId", QStringLiteral("statusLabel"));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_headerBar);
    layout->addWidget(m_contentSplitter, 1);
    // Bottom row: TC status line left, drive free space right.
    auto* bottomRow = new QHBoxLayout();
    bottomRow->setContentsMargins(0, 0, 10, 0);
    bottomRow->addWidget(m_statusLabel, 1);
    bottomRow->addWidget(m_volumeLabel);
    layout->addLayout(bottomRow);

    connect(m_backButton, &QToolButton::clicked, this, &PanelWidget::goBack);
    connect(m_forwardButton, &QToolButton::clicked, this, &PanelWidget::goForward);
    connect(m_upButton, &QToolButton::clicked, this, &PanelWidget::goUp);
    connect(m_refreshButton, &QToolButton::clicked, this, &PanelWidget::refresh);
    connect(m_treeButton, &QToolButton::toggled, this, &PanelWidget::setTreeVisible);
    connect(m_pathEdit, &QLineEdit::returnPressed, this, [this] { navigateTo(m_pathEdit->text()); });
    connect(m_viewModeCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        setViewMode(m_viewModeCombo->itemData(index).toInt());
    });
    connect(m_driveCombo, &QComboBox::activated, this, [this](int index) {
        const QString root = m_driveCombo->itemData(index).toString();
        if (!root.isEmpty())
        {
            navigateTo(root);
        }
    });
    connect(m_view, &QAbstractItemView::activated, this, &PanelWidget::activateIndex);
    connect(m_listView, &QAbstractItemView::activated, this, &PanelWidget::activateIndex);
    connect(m_view, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        showContextMenu(m_view, position);
    });
    connect(m_listView, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        showContextMenu(m_listView, position);
    });
    connect(m_tree, &DirectoryTree::pathActivated, this, &PanelWidget::navigateTo);

    if (icons != nullptr)
    {
        // Icon loads finish on the GUI thread. Coalesce them: a directory
        // of 1000 files completes hundreds of icons in a burst, and one
        // viewport repaint per icon would repaint every visible row each
        // time. A short single-shot timer repaints once per burst.
        auto* iconRepaintTimer = new QTimer(this);
        iconRepaintTimer->setSingleShot(true);
        iconRepaintTimer->setInterval(40);
        connect(iconRepaintTimer, &QTimer::timeout, this, [this] {
            m_view->viewport()->update();
            m_listView->viewport()->update();
        });
        connect(icons, &IconService::iconReady, iconRepaintTimer, qOverload<>(&QTimer::start));
    }

    const auto installViewShortcuts = [this](QAbstractItemView* view) {
        auto* upShortcut = new QShortcut(QKeySequence(Qt::Key_Backspace), view);
        upShortcut->setContext(Qt::WidgetShortcut);
        connect(upShortcut, &QShortcut::activated, this, &PanelWidget::goUp);

        // Space toggles the mark under the cursor and advances (TC
        // behavior); Ctrl+Space toggles in place; Ins toggles and
        // advances. Bound to the views only, so Space still types a
        // space in the address bar and quick filter.
        auto* toggleShortcut = new QShortcut(QKeySequence(Qt::Key_Space), view);
        toggleShortcut->setContext(Qt::WidgetShortcut);
        connect(toggleShortcut, &QShortcut::activated, this, [this] {
            toggleCurrentSelection(
                Settings::instance().value(QStringLiteral("panels/spaceMovesDown"), true).toBool());
        });

        auto* toggleCtrlShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Space), view);
        toggleCtrlShortcut->setContext(Qt::WidgetShortcut);
        connect(toggleCtrlShortcut, &QShortcut::activated, this, [this] { toggleCurrentSelection(false); });

        auto* toggleAdvanceShortcut = new QShortcut(QKeySequence(Qt::Key_Insert), view);
        toggleAdvanceShortcut->setContext(Qt::WidgetShortcut);
        connect(toggleAdvanceShortcut, &QShortcut::activated, this, [this] { toggleCurrentSelection(true); });
    };
    installViewShortcuts(m_view);
    installViewShortcuts(m_listView);
    installViewShortcuts(m_treeListView);

    // Tab / Shift+Tab switch panes from anywhere inside the panel (views,
    // address bar, filter, combos), like TC/DC. The command-line bar is a
    // MainWindow widget and keeps standard focus traversal.
    auto* switchPanelShortcut = new QShortcut(QKeySequence(Qt::Key_Tab), this);
    switchPanelShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(switchPanelShortcut, &QShortcut::activated, this, &PanelWidget::switchPanelRequested);
    auto* switchPanelBackShortcut = new QShortcut(QKeySequence(Qt::Key_Backtab), this);
    switchPanelBackShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(switchPanelBackShortcut, &QShortcut::activated, this, &PanelWidget::switchPanelBackRequested);
    connect(m_treeListView, &QAbstractItemView::activated, this, &PanelWidget::activateTreeIndex);
    connect(m_treeListView, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        showContextMenu(m_treeListView, position);
    });
    // Status bar: total size of the selection (folders fill in asynchronously).
    connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this](const QItemSelection&, const QItemSelection&) { updateStatusSelection(); });
    connect(m_treeListView->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this](const QItemSelection&, const QItemSelection&) { updateStatusSelection(); });
    connect(m_directorySizes, &DirectorySizeService::sizeReady, this,
            [this](const QString&, quint64) { updateStatusSelection(); });
    // A folder whose size walk hit a traversal limit never gets a cached
    // size: the model shows the placeholder in the Size cell (see
    // FileTableModel::isDirectorySizeUnavailable), and the status line
    // must stop reporting the selection as still computing.
    connect(m_directorySizes, &DirectorySizeService::sizeUnavailable, this,
            [this](const QString&) { updateStatusSelection(); });
    // Preview pane follows the current row in Preview mode.
    connect(m_view->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                if (const Entry* entry = current.isValid() ? m_model->entryAt(current) : nullptr;
                    entry != nullptr && !entry->isDirectory())
                {
                    emit currentFileChanged(joinPath(m_currentPath, m_model->nameView(current).toString()));
                }
                if (m_currentViewMode == PreviewMode)
                {
                    updatePreviewForIndex(current);
                }
                else if (!Settings::instance()
                              .value(QLatin1String(settingsKey::previewCommand), QString())
                              .toString()
                              .isEmpty())
                {
                    // External previewer (qlite/QuickLook) follows the
                    // current file when its preview window is open; the
                    // Switch message is a no-op when nothing is previewing.
                    if (const Entry* entry = current.isValid() ? m_model->entryAt(current) : nullptr;
                        entry != nullptr && !entry->isDirectory())
                    {
                        ExternalPreviewer::switchViaRunningInstance(
                            joinPath(m_currentPath, m_model->nameView(current).toString()));
                    }
                }
            });

    auto* addressEscape = new QShortcut(QKeySequence(Qt::Key_Escape), m_pathEdit);
    addressEscape->setContext(Qt::WidgetShortcut);
    connect(addressEscape, &QShortcut::activated, this, &PanelWidget::hideAddressEdit);

    // Ctrl+F is a MainWindow action now: it shows the Find panel, whose Name
    // field drives setNameFilter() live (no debounce, immediate rebuild).

    // Ctrl+B (Flat view) is a MainWindow hotkey action ("flatView",
    // rebindable in Settings > Hotkeys), not a panel-local shortcut.
    connect(m_view->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex&, const QModelIndex&) {
                if (m_flatActive && !m_flatCursorToTopPending)
                {
                    m_flatAtTop = false;
                }
            });

    auto* treeShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+T")), this);
    treeShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(treeShortcut, &QShortcut::activated, this, [this] { setTreeVisible(!m_tree->isVisible()); });

    auto* bookmarkShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+D")), this);
    bookmarkShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(bookmarkShortcut, &QShortcut::activated, this, &PanelWidget::addBookmark);

    // Alt+D focuses this panel's address bar (Ctrl+L on the active panel is
    // the pre-existing MainWindow-level binding for the same edit).
    auto* addressShortcut = new QShortcut(QKeySequence(QStringLiteral("Alt+D")), this);
    addressShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(addressShortcut, &QShortcut::activated, this, &PanelWidget::focusAddressBar);

    // QFileSystemWatcher is ReadDirectoryChangesW-backed on Windows; reloads
    // are debounced because one change often produces several notifications.
    m_directoryWatcher = new QFileSystemWatcher(this);
    m_reloadTimer = new QTimer(this);
    m_reloadTimer->setSingleShot(true);
    m_reloadTimer->setInterval(300);
    connect(m_reloadTimer, &QTimer::timeout, this, [this] {
        const bool stampPrevalidated = std::exchange(m_reloadStampPrevalidated, false);
        const QString requested = std::exchange(m_reloadRequestedPath, QString{});
        // Never reload while another read is in flight or debounced (the
        // in-flight listing will include the change), and never trust a
        // stale event for a folder we already left.
        if (m_navInFlight || m_watcher != nullptr
            || (m_loadDebounceTimer != nullptr && m_loadDebounceTimer->isActive()))
        {
            return;
        }
        if (m_currentPath.isEmpty() || isArchivePath() || win::isVfsPath(m_currentPath)
            || isVirtualFolderPath())
        {
            return;
        }
        if (!requested.isEmpty() && !sameLocationPath(requested, m_currentPath))
        {
            return;
        }
        if (m_watchedPath.isEmpty() || !sameLocationPath(m_watchedPath, m_currentPath))
        {
            return;
        }
        if (!stampPrevalidated && supportsDirectoryChangePolling(m_currentPath))
        {
            // Watcher events can repeat or be coalesced; reload only when the
            // directory's change stamp actually moved since the last listing.
            const quint64 stamp = win::directoryChangeStamp(m_currentPath);
            if (stamp == m_directoryStamp)
            {
                return;
            }
            m_directoryStamp = stamp;
        }
        loadDirectory(m_currentPath);
    });
    connect(m_directoryWatcher, &QFileSystemWatcher::directoryChanged, this,
            [this](const QString& changedPath) {
                if (m_watchedPath.isEmpty() || m_currentPath.isEmpty())
                {
                    return;
                }
                // Ignore events for a folder we are no longer showing (the
                // watch of the previous directory may still be alive while a
                // navigation is in flight).
                if (!changedPath.isEmpty() && !sameLocationPath(changedPath, m_watchedPath))
                {
                    return;
                }
                if (!sameLocationPath(m_watchedPath, m_currentPath))
                {
                    return;
                }
                if (m_navInFlight || m_watcher != nullptr
                    || (m_loadDebounceTimer != nullptr && m_loadDebounceTimer->isActive()))
                {
                    return;
                }
                m_reloadRequestedPath = m_watchedPath;
                m_reloadStampPrevalidated = false;
                m_reloadTimer->start();
            });
    // Watcher fallback: ReadDirectoryChangesW can miss events (buffer
    // overflow, network shares, a watch dropped while the folder was briefly
    // locked). Poll the directory's last-write stamp once a second instead;
    // a single GetFileAttributesExW call is far cheaper than an enumeration
    // and only runs for the visible panel. The timer is started in showEvent
    // and stopped in hideEvent so hidden tabs never wake the GUI thread.
    m_directoryPollTimer = new QTimer(this);
    m_directoryPollTimer->setObjectName(QStringLiteral("panelDirectoryPollTimer"));
    m_directoryPollTimer->setInterval(1000);
    connect(m_directoryPollTimer, &QTimer::timeout, this, &PanelWidget::refreshIfDirectoryChanged);

    // Rapid navigation debounce: when a read is already running (or a
    // debounce is pending), a new navigation only records its target; the
    // timer then reads the newest path once the burst settles. A lone
    // navigation starts immediately (no artificial delay).
    m_loadDebounceTimer = new QTimer(this);
    m_loadDebounceTimer->setSingleShot(true);
    m_loadDebounceTimer->setInterval(60);
    connect(m_loadDebounceTimer, &QTimer::timeout, this, [this] {
        const QString pending = std::exchange(m_pendingLoadPath, QString{});
        if (!pending.isEmpty())
        {
            loadDirectory(pending);
        }
    });

    // Type-to-filter coalescing: a lone keystroke is applied immediately;
    // while the user keeps typing rapidly only the timer applies the latest
    // pattern. Clearing, Enter, mode changes and Find-panel updates are
    // flushed synchronously instead (see setNameFilter / flushPendingNameFilter).
    m_filterDebounceTimer = new QTimer(this);
    m_filterDebounceTimer->setSingleShot(true);
    m_filterDebounceTimer->setInterval(130);
    connect(m_filterDebounceTimer, &QTimer::timeout, this, &PanelWidget::flushPendingNameFilter);

    m_pendingSelectRetryTimer = new QTimer(this);
    m_pendingSelectRetryTimer->setSingleShot(true);
    m_pendingSelectRetryTimer->setInterval(50);
    connect(m_pendingSelectRetryTimer, &QTimer::timeout, this, &PanelWidget::retryPendingSelection);

    m_iconSizeUserSet = Settings::instance().value(QStringLiteral("view/iconSizePx")).isValid();
    m_iconPixelSize =
        std::clamp(Settings::instance().value(QStringLiteral("view/iconSizePx"), 48).toInt(), 16, 256);
    m_fontZoom = std::clamp(Settings::instance().value(QStringLiteral("view/fontZoom"), 100).toInt(), 50, 250);
    {
        const QVariant savedMode = Settings::instance().value(QStringLiteral("view/modeV2"));
        setViewMode(savedMode.isValid() ? savedMode.toInt()
                                        : Settings::instance().value(QStringLiteral("view/mode"), 0).toInt());
    }
    applyFontZoom();
    updateNavigationButtons();
}

PanelWidget::~PanelWidget()
{
    // Drop any queued type-to-filter burst: a timer tick must never reach a
    // half-destroyed panel.
    if (m_filterDebounceTimer != nullptr)
    {
        m_filterDebounceTimer->stop();
    }
    if (m_pendingSelectRetryTimer != nullptr)
    {
        m_pendingSelectRetryTimer->stop();
    }
}

QString PanelWidget::currentPath() const
{
    return m_currentPath;
}FileTableModel* PanelWidget::model() const noexcept
{
    return m_model;
}

GitStatusService* PanelWidget::gitStatusService() const noexcept
{
    return m_gitStatuses;
}

QStringList PanelWidget::selectedPaths() const
{
    QStringList paths;
    // Recycle Bin rows are named by their deleted original paths; letting
    // them through here would let file operations hit live paths instead.
    if (isRecycleBinFolderPath(m_currentPath))
    {
        return paths;
    }
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        for (const QModelIndex& index : m_treeListView->selectionModel()->selectedIndexes())
        {
            const QString path = m_treeListModel->pathForIndex(index);
            if (!path.isEmpty())
            {
                paths.append(QDir::cleanPath(path));
            }
        }
        return paths;
    }
    if (m_view->selectionModel() == nullptr)
    {
        return paths;
    }
    const QModelIndexList rows = m_view->selectionModel()->selectedRows();
    paths.reserve(rows.size());
    // Invariant for the whole selection: hoisted out of the loop because
    // isArchivePath()/isVfsPath() parse the path each time they are called.
    const bool virtualFolder = isVirtualFolderPath();
    const bool schemePath = virtualFolder || win::isVfsPath(m_currentPath) || isArchivePath();
    for (const QModelIndex& index : rows)
    {
        const QStringView name = m_model->nameView(index); // empty for group header rows
        if (name.isEmpty())
        {
            continue;
        }
        const QString joined = joinPath(m_currentPath, name.toString());
        // Virtual-folder entries are named by their full local path.
        paths.append(virtualFolder ? name.toString() : (schemePath ? joined : QDir::cleanPath(joined)));
    }
    return paths;
}

QString PanelWidget::currentItemPath() const
{
    if (isRecycleBinFolderPath(m_currentPath))
    {
        return {};
    }
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        const QModelIndex index = m_treeListView->currentIndex();
        return index.isValid() ? QDir::cleanPath(m_treeListModel->pathForIndex(index)) : QString();
    }
    if (m_view == nullptr || m_model == nullptr)
    {
        return {};
    }
    const QModelIndex index = m_view->currentIndex();
    if (!index.isValid())
    {
        return {};
    }
    if (m_model->isUpRow(index.row()))
    {
        return m_flatActive ? m_flatRoot : parentOfCurrentPath();
    }
    const QStringView name = m_model->nameView(index);
    if (name.isEmpty())
    {
        return {};
    }
    const QString joined = joinPath(m_currentPath, name.toString());
    return isVirtualFolderPath() ? name.toString()
                                  : (win::isVfsPath(m_currentPath) || isArchivePath() ? joined
                                                                                       : QDir::cleanPath(joined));
}

QStringList PanelWidget::selectedOrCursorPaths() const
{
    QStringList paths = selectedPaths();
    if (!paths.isEmpty())
    {
        return paths;
    }
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        const QString path = currentItemPath();
        // The tree-list root represents the panel directory itself: falling
        // back to it would operate on the whole folder, so only real
        // entries below the root count as the cursor item.
        if (!path.isEmpty() && QDir::cleanPath(path) != QDir::cleanPath(m_currentPath))
        {
            return {path};
        }
        return {};
    }
    if (m_view == nullptr || m_model == nullptr)
    {
        return {};
    }
    const QModelIndex index = m_view->currentIndex();
    if (!index.isValid() || m_model->isUpRow(index.row())
        || m_model->nameView(index).isEmpty())
    {
        return {};
    }
    const QString path = currentItemPath();
    return path.isEmpty() ? QStringList{} : QStringList{path};
}

QList<win::RecycledItem> PanelWidget::selectedRecycledItems() const
{
    QList<win::RecycledItem> result;
    if (!isRecycleBinFolderPath(m_currentPath) || m_model == nullptr || m_view == nullptr
        || m_view->selectionModel() == nullptr || m_recycledItems.isEmpty())
    {
        return result;
    }
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        return result;
    }
    QModelIndexList rows = m_view->selectionModel()->selectedRows();
    if (rows.isEmpty())
    {
        const QModelIndex current = m_view->currentIndex();
        if (current.isValid() && m_model->entryAt(current) != nullptr)
        {
            rows.append(current);
        }
    }
    if (rows.isEmpty())
    {
        return result;
    }
    std::sort(rows.begin(), rows.end(), [](const QModelIndex& lhs, const QModelIndex& rhs) {
        return lhs.row() < rhs.row();
    });
    QList<bool> used(m_recycledItems.size(), false);
    for (const QModelIndex& index : rows)
    {
        const Entry* entry = m_model->entryAt(index);
        if (entry == nullptr)
        {
            continue;
        }
        const QString rowName = QDir::cleanPath(
            QDir::fromNativeSeparators(m_model->nameView(index).toString()));
        int best = -1;
        int bestScore = -1;
        for (int i = 0; i < static_cast<int>(m_recycledItems.size()); ++i)
        {
            if (used.at(i))
            {
                continue;
            }
            const win::RecycledItem& item = m_recycledItems.at(i);
            const QString itemPath = QDir::cleanPath(QDir::fromNativeSeparators(item.originalPath));
            if (itemPath.compare(rowName, Qt::CaseInsensitive) != 0)
            {
                continue;
            }
            // Several deleted items can share an original path: prefer the one
            // whose deletion date/size/directory flag match the displayed row
            // (times.modified carries dateDeleted, see loadVirtualDirectory).
            int score = 0;
            if (recycledDeletedTicks(item) == entry->times.modified)
            {
                score += 2;
            }
            if (item.isDirectory == entry->isDirectory())
            {
                score += 1;
            }
            if ((item.isDirectory ? 0ULL : item.size) == entry->size)
            {
                score += 2;
            }
            if (score > bestScore)
            {
                bestScore = score;
                best = i;
            }
        }
        if (best >= 0)
        {
            used[best] = true;
            result.append(m_recycledItems.at(best));
        }
    }
    return result;
}

void PanelWidget::toggleCurrentSelection(bool advance)
{
    // Pressed during an async load: the visible rows still belong to the
    // old snapshot and the finish would wipe the mark. Defer to the
    // finish (applyPendingToggleAfterLoad) so the first Space in the new
    // folder marks its cursor file instead of being swallowed.
    if (m_navInFlight)
    {
        m_pendingToggleAfterLoad = true;
        m_pendingToggleAdvance = advance;
        return;
    }
    QAbstractItemView* view = nullptr;
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        view = m_treeListView;
    }
    else if (m_view != nullptr)
    {
        view = m_view; // shares its selection model with the list view
    }
    if (view == nullptr || view->selectionModel() == nullptr)
    {
        return;
    }
    const QModelIndex index = view->currentIndex();
    if (!index.isValid())
    {
        return;
    }
    const bool treeMode = view == m_treeListView;
    if (!treeMode && (m_model->isUpRow(index.row()) || m_model->nameView(index).isEmpty()))
    {
        // ".." and group headers are never marked; Space/Ins still step
        // the cursor to the next row so marking from the top of a folder
        // starts immediately instead of being stuck on "..".
        if (advance)
        {
            if (const QModelIndex next = index.sibling(index.row() + 1, index.column());
                next.isValid() && next.row() < view->model()->rowCount(index.parent()))
            {
                view->selectionModel()->setCurrentIndex(next, QItemSelectionModel::NoUpdate);
                view->scrollTo(next);
            }
        }
        return;
    }
    // Solo-selected cursor row (the state a mouse click leaves behind):
    // Space/Ins must START marking from here, not un-mark the clicked
    // file (TC: click only moves the cursor, first Space marks it). So
    // with advance, a lone selection on the cursor row is kept and only
    // the cursor steps on. Ctrl+Space (advance=false) still toggles it
    // off, and in a multi-selection Space toggles the cursor row off as
    // usual.
    bool keepSoloMark = false;
    if (advance)
    {
        const QModelIndexList selectedRows = view->selectionModel()->selectedRows();
        keepSoloMark = selectedRows.size() == 1 && selectedRows.first().row() == index.row();
    }
    if (!keepSoloMark)
    {
        view->selectionModel()->select(index, QItemSelectionModel::Toggle | QItemSelectionModel::Rows);
    }
    if (advance)
    {
        if (const QModelIndex next = index.sibling(index.row() + 1, index.column()); next.isValid()
            && next.row() < view->model()->rowCount(index.parent()))
        {
            // Cursor only: advancing must not change the selection.
            view->selectionModel()->setCurrentIndex(next, QItemSelectionModel::NoUpdate);
            view->scrollTo(next);
        }
    }
}

void PanelWidget::applyPendingToggleAfterLoad()
{
    if (!m_pendingToggleAfterLoad)
    {
        return;
    }
    m_pendingToggleAfterLoad = false;
    toggleCurrentSelection(m_pendingToggleAdvance);
}

void PanelWidget::moveCurrentIndex(int delta)
{
    QAbstractItemView* view = nullptr;
    if (m_viewStack != nullptr)
    {
        if (m_viewStack->currentWidget() == m_treeListView)
        {
            view = m_treeListView;
        }
        else if (m_viewStack->currentWidget() == m_listView)
        {
            view = m_listView;
        }
    }
    view = view != nullptr ? view : m_view;
    if (view == nullptr || view->selectionModel() == nullptr)
    {
        return;
    }
    const QModelIndex current = view->currentIndex();
    const QModelIndex target = current.isValid()
        ? current.sibling(current.row() + (delta > 0 ? 1 : -1), current.column())
        : QModelIndex{};
    const bool inRange = target.isValid() && target.row() < view->model()->rowCount(target.parent());
    if (inRange)
    {
        view->selectionModel()->setCurrentIndex(target, QItemSelectionModel::NoUpdate);
        view->scrollTo(target);
    }
}

void PanelWidget::focusView()
{
    // Focus the currently stacked view, not always the Details table:
    // in List/Icons/TreeList modes the table is hidden and focusing it
    // would leave the panel without keyboard input.
    if (m_viewStack != nullptr)
    {
        if (QWidget* current = m_viewStack->currentWidget())
        {
            current->setFocus(Qt::OtherFocusReason);
            return;
        }
    }
    m_view->setFocus(Qt::OtherFocusReason);
}

void PanelWidget::setPanelActive(bool active)
{
    if (m_panelActiveKnown && m_panelActive == active)
    {
        return;
    }
    m_panelActiveKnown = true;
    m_panelActive = active;
    setProperty("fcPanelActive", active);
    for (QAbstractItemView* view : QList<QAbstractItemView*>({m_view, m_listView, m_treeListView}))
    {
        if (view != nullptr)
        {
            view->setProperty("fcPanelActive", active);
            view->viewport()->update();
        }
    }
    if (m_headerBar != nullptr)
    {
        if (!active)
        {
            m_headerBar->setStyleSheet(QString());
        }
        else
        {
            // Tint: mostly the base color with a share of the highlight, so
            // header text stays readable in both themes while the active
            // panel reads clearly against the inactive one.
            const QPalette colors = fcappearance::effectivePalette(QStringLiteral("path"));
            const QColor highlight = colors.color(QPalette::Highlight);
            const QColor base = colors.color(QPalette::Base);
            const auto blend = [](int hi, int ba) { return (hi * 45 + ba * 55) / 100; };
            m_headerBar->setStyleSheet(
                QStringLiteral("QWidget#fcHeaderBar { background-color: rgb(%1, %2, %3); }")
                    .arg(blend(highlight.red(), base.red()))
                    .arg(blend(highlight.green(), base.green()))
                    .arg(blend(highlight.blue(), base.blue())));
        }
    }
}

void PanelWidget::fitVisibleColumn(int logical)
{
    auto* header = m_view->horizontalHeader();
    if (logical < 0 || logical >= header->count() || header->isSectionHidden(logical))
    {
        return;
    }
    QFont caption = header->font();
    const bool sorted = logical == header->sortIndicatorSection();
    if (sorted)
    {
        caption.setBold(true);
    }
    int width = QFontMetrics(caption).horizontalAdvance(
                    m_model->headerData(logical, Qt::Horizontal, Qt::DisplayRole).toString())
                + (sorted ? 26 : 16);
    const int first = m_view->rowAt(0);
    const int bottom = m_view->rowAt(m_view->viewport()->height() - 1);
    const int last = bottom < 0 ? m_model->rowCount() - 1 : bottom;
    const QFontMetrics metrics = m_view->fontMetrics();
    const int padding = logical == FileTableModel::NameColumn ? 24 + std::max(16, m_view->iconSize().width()) : 20;
    for (int row = first; row >= 0 && row <= last; ++row)
    {
        width = std::max(width, metrics.horizontalAdvance(m_model->widthSampleText(row, logical)) + padding);
    }
    m_draggedColumn = logical;
    header->resizeSection(logical, std::clamp(width, minimumColumnWidth, 4000));
    m_draggedColumn = -1;
    commitColumnWidth(logical);
}

void PanelWidget::commitColumnWidth(int logical)
{
    auto* header = m_view->horizontalHeader();
    m_userResizedColumns = true;
    if (logical == FileTableModel::NameColumn)
    {
        m_manualNameWidth = true;
    }
    else
    {
        fitNameColumn();
    }
    const int width = header->sectionSize(logical);
    const int neighbor = m_dragNeighbor;
    m_dragNeighbor = -1;
    for (auto* panel : window()->findChildren<PanelWidget*>())
    {
        if (panel == this || !panel->m_view
            || panel->m_activeColumnProfile.compare(m_activeColumnProfile, Qt::CaseInsensitive) != 0)
        {
            continue;
        }
        auto* other = panel->m_view->horizontalHeader();
        panel->m_userResizedColumns = true;
        if (logical == FileTableModel::NameColumn)
        {
            panel->m_manualNameWidth = true;
        }
        other->resizeSection(logical, width);
        if (neighbor >= 0)
        {
            other->resizeSection(neighbor, header->sectionSize(neighbor));
        }
        panel->fitNameColumn();
    }
    auto profiles = loadColumnProfiles();
    for (auto& profile : profiles)
    {
        if (profile.name.compare(m_activeColumnProfile, Qt::CaseInsensitive) != 0)
        {
            continue;
        }
        // Seed a new layout once. Other panes may have different auto-fit
        // widths, so subsequent edits update just the chosen column.
        if (profile.widths.size() != FileTableModel::ColumnCount)
        {
            profile.widths.resize(FileTableModel::ColumnCount);
            for (int column = 0; column < FileTableModel::ColumnCount; ++column)
            {
                if (!header->isSectionHidden(column))
                {
                    profile.widths[column] = header->sectionSize(column);
                }
            }
            profile.manualName = m_manualNameWidth;
        }
        profile.widths[logical] = width;
        if (neighbor >= 0)
        {
            profile.widths[neighbor] = header->sectionSize(neighbor);
        }
        if (logical == FileTableModel::NameColumn)
        {
            profile.manualName = true;
        }
        saveColumnProfiles(profiles);
        break;
    }
    saveViewState();
}

void PanelWidget::fitNameColumn()
{
    if (m_view == nullptr || m_draggedColumn >= 0 || m_manualNameWidth)
    {
        return;
    }
    auto* header = m_view->horizontalHeader();
    if (header == nullptr || m_view->viewport()->width() <= 0)
    {
        return;
    }
    const ScopedFitGuard guard(m_applyingColumnFit);
    const int nameColumn = FileTableModel::NameColumn;

    // Name alone absorbs changes in available space. Hidden sections do
    // not contribute to QHeaderView::length().
    if (!header->isSectionHidden(nameColumn))
    {
        const int fixedWidth = header->length() - header->sectionSize(nameColumn);
        header->resizeSection(nameColumn, std::max(minimumColumnWidth, m_view->viewport()->width() - fixedWidth));
    }
}
void PanelWidget::autoFitColumnsOnFirstLoad(bool force)
{
    if ((!force && m_autoFitApplied) || m_userResizedColumns || m_draggedColumn >= 0 || !m_firstSnapshotLoaded
        || m_model == nullptr || m_view == nullptr)
    {
        return;
    }
    auto* header = m_view->horizontalHeader();
    const int viewportWidth = m_view->viewport()->width();
    if (header == nullptr || viewportWidth < 200)
    {
        return; // not laid out yet (hidden tab / pre-show); retried later
    }
    if (force && viewportWidth == m_autoFitViewportWidth)
    {
        return; // already fitted at exactly this width
    }

    // Smart startup sizing: instead of resurrecting pixel widths saved by a
    // previous session (possibly at a completely different window size),
    // derive every column's width from what will actually be displayed in
    // the first directory - header text and a strided sample of up to 100
    // rows - then let the AutoFill logic hand the leftover to Name. If the
    // content does not fit the pane, Name (middle-elided) absorbs the excess
    // first; only when the fixed columns alone overflow does everything
    // shrink proportionally above their floors. Applied on the first load (with one scheduled
    // re-pass shortly after, while startup layout settles); afterwards the
    // user's own drags are never second-guessed.
    const QFontMetrics dataMetrics(m_view->font());
    const QFontMetrics headerMetrics(header->font());
    constexpr int cellPadding = 20; // delegate/header inset the text by 8px per side, plus safety
    const int nameIconAllowance = std::max(16, m_view->iconSize().width()) + 4;
    constexpr int sortArrowAllowance = 24;
    constexpr int maxDesiredWidth = 500;
    constexpr int maxSampledRows = 100;

    std::array<int, FileTableModel::ColumnCount> desired{};
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        const auto slot = static_cast<std::size_t>(logical);
        if (header->isSectionHidden(logical))
        {
            desired[slot] = header->sectionSize(logical);
            continue;
        }
        int width = headerMetrics.horizontalAdvance(
                        m_model->headerData(logical, Qt::Horizontal, Qt::DisplayRole).toString())
                    + cellPadding;
        if (logical == header->sortIndicatorSection())
        {
            width += sortArrowAllowance; // the sort arrow occupies the right inset
        }
        const int rowCount = m_model->rowCount();
        const int stride = std::max(1, rowCount / maxSampledRows);
        for (int row = 0; row < rowCount; row += stride)
        {
            // widthSampleText() returns the same text as the display role
            // but never starts a lazy service request (folder size,
            // owner/version/count, hash, git) - the old code asked data()
            // for every sampled cell and kicked those services off for
            // nothing (the request result is async and was measured empty).
            int textWidth = dataMetrics.horizontalAdvance(m_model->widthSampleText(row, logical)) + cellPadding;
            if (logical == FileTableModel::NameColumn)
            {
                textWidth += nameIconAllowance;
            }
            width = std::max(width, textWidth);
        }
        desired[slot] = std::clamp(width, minimumColumnWidth, maxDesiredWidth);
    }

    int totalDesired = 0;
    int othersDesired = 0;
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        if (!header->isSectionHidden(logical))
        {
            totalDesired += desired[static_cast<std::size_t>(logical)];
            if (logical != FileTableModel::NameColumn)
            {
                othersDesired += desired[static_cast<std::size_t>(logical)];
            }
        }
    }
    // Name is the flexible AutoFill column: a single very long file name
    // must not force the fixed columns below their content width. Only when
    // the other columns alone (plus Name's floor) overflow do we shrink
    // everything proportionally.
    const bool nameAbsorbsOverflow = totalDesired > viewportWidth
                                     && othersDesired + minimumColumnWidth <= viewportWidth;
    if (totalDesired > viewportWidth && !nameAbsorbsOverflow)
    {
        const int excess = totalDesired - viewportWidth;
        double shrinkableTotal = 0.0;
        for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
        {
            if (!header->isSectionHidden(logical))
            {
                shrinkableTotal +=
                    std::max(0, desired[static_cast<std::size_t>(logical)] - minimumColumnWidth);
            }
        }
        if (shrinkableTotal > 0.0)
        {
            for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
            {
                const auto slot = static_cast<std::size_t>(logical);
                if (header->isSectionHidden(logical))
                {
                    continue;
                }
                const double share =
                    static_cast<double>(std::max(0, desired[slot] - minimumColumnWidth)) / shrinkableTotal;
                const int shrunk = static_cast<int>(std::round(desired[slot] - excess * share));
                desired[slot] = std::clamp(shrunk, minimumColumnWidth, desired[slot]);
            }
        }
    }

    const ScopedFitGuard guard(m_applyingColumnFit);
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        if (logical != FileTableModel::NameColumn && !header->isSectionHidden(logical))
        {
            header->resizeSection(logical, desired[static_cast<std::size_t>(logical)]);
        }
    }
    m_autoFitApplied = true;
    m_autoFitViewportWidth = viewportWidth;
    fitNameColumn(); // Name receives whatever the fitted columns leave
}

void PanelWidget::scheduleAutoFitColumns(bool allowForcePass)
{
    // First pass on the next tick, when startup layout has settled; a second
    // forced pass shortly after catches panels whose splitter/dock geometry
    // was still changing during the first pass - unless the user has
    // already dragged a column border by hand. The forced pass is only
    // scheduled for the first load, so later navigation never refits.
    QTimer::singleShot(0, this, [this] { autoFitColumnsOnFirstLoad(); });
    if (allowForcePass)
    {
        QTimer::singleShot(300, this, [this] { autoFitColumnsOnFirstLoad(true); });
    }
}

void PanelWidget::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (m_draggedColumn < 0)
    {
        // Until the user drags a column border by hand, keep the smart fit
        // in sync with the pane width (startup layout settles through a
        // burst of resizes; fitted widths are width-stable thereafter).
        if (m_firstSnapshotLoaded && !m_userResizedColumns)
        {
            autoFitColumnsOnFirstLoad(true);
        }
        fitNameColumn();
    }
    if (m_typeFilterBadge != nullptr && m_typeFilterBadge->isVisible())
    {
        m_typeFilterBadge->setGeometry(0, 0, m_viewStack->width(), m_typeFilterBadge->sizeHint().height());
    }
}

void PanelWidget::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    if (m_directoryPollTimer != nullptr && !m_directoryPollTimer->isActive())
    {
        m_directoryPollTimer->start();
    }
    refreshIfDirectoryChanged();
    if (m_firstSnapshotLoaded)
    {
        // Panels in hidden tabs load invisibly; fit once they become visible
        // at their real width, after layout settles.
        scheduleAutoFitColumns(!m_autoFitApplied);
    }
    // Only a local listing has a place in the directory tree: archive, VFS
    // and virtual-folder paths would make DirectoryTree create a bogus '/'
    // root (loadDirectory only syncs the tree on its local branch).
    if (m_tree != nullptr && !m_tree->isHidden() && !m_currentPath.isEmpty() && !isArchivePath()
        && !win::isVfsPath(m_currentPath) && !isVirtualFolderPath())
    {
        // A listing loaded while this tab was hidden skipped the tree sync
        // (see loadDirectory); catch up now. isHidden() (not isVisible())
        // because children may not be shown yet during this event.
        m_tree->setCurrentPath(m_currentPath);
    }
    scheduleBreadcrumbUpdate();
    updateEmptyState();
}

void PanelWidget::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    // A hidden panel (inactive tab, hidden window) does not need the polling
    // fallback; showEvent restarts it and refreshes the directory right away.
    if (m_directoryPollTimer != nullptr)
    {
        m_directoryPollTimer->stop();
    }
}

bool PanelWidget::eventFilter(QObject* watched, QEvent* event)
{
    const bool fileViewKey = watched == m_view || watched == m_listView || watched == m_treeListView
                             || (m_view != nullptr && watched == m_view->viewport())
                             || (m_listView != nullptr && watched == m_listView->viewport())
                             || (m_treeListView != nullptr && watched == m_treeListView->viewport());
    // The panel has WidgetShortcut bindings for Escape/Backspace (goUp).
    // Accept their ShortcutOverride while a typed filter is active so the
    // key reaches our KeyPress handler instead of navigating away.
    if (fileViewKey && event->type() == QEvent::ShortcutOverride && !m_typedFilter.isEmpty())
    {
        const auto* keyEvent = static_cast<const QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Backspace || keyEvent->key() == Qt::Key_Escape)
        {
            event->accept();
            return true;
        }
    }
    if (fileViewKey && event->type() == QEvent::KeyPress)
    {
        if (handleTypeFilterKey(static_cast<QKeyEvent*>(event)))
        {
            return true;
        }
    }
    if (watched == m_breadcrumbBar && event->type() == QEvent::Resize)
    {
        scheduleBreadcrumbUpdate();
    }
    if (watched == m_viewStack && event->type() == QEvent::Resize)
    {
        updateEmptyState();
    }
    // Mouse side buttons (XButton1/XButton2): back/forward navigation,
    // like the toolbar buttons and Alt+Left/Right.
    if (event->type() == QEvent::MouseButtonPress)
    {
        const auto* mouseEvent = static_cast<const QMouseEvent*>(event);
        if (mouseEvent->button() == Qt::XButton1)
        {
            goBack();
            event->accept();
            return true;
        }
        if (mouseEvent->button() == Qt::XButton2)
        {
            goForward();
            event->accept();
            return true;
        }
    }

    if (m_view != nullptr && watched == m_view->horizontalHeader()->viewport())
    {
        // Header mouse events are delivered to its viewport child.
        if (event->type() == QEvent::MouseButtonPress)
        {
            m_draggedColumn = -1;
            m_dragNeighbor = -1;
            // Ctrl+click on a header section toggles/adds a secondary sort
            // key (Total Commander style multi-sort). Border grabs still
            // resize columns, so only handle presses away from handles.
            auto* header = m_view->horizontalHeader();
            auto* mouse = static_cast<QMouseEvent*>(event);
            const int x = mouse->position().toPoint().x();
            const int grip = header->style()->pixelMetric(QStyle::PM_HeaderGripMargin, nullptr, header);
            const int clickedLogical = header->logicalIndexAt(x);
            const bool nearBorder =
                clickedLogical >= 0
                && (x < header->sectionViewportPosition(clickedLogical) + grip
                    || x > header->sectionViewportPosition(clickedLogical)
                               + header->sectionSize(clickedLogical) - grip);
            if ((mouse->modifiers() & Qt::ControlModifier) != 0 && mouse->button() == Qt::LeftButton
                && !nearBorder)
            {
                const int logical = clickedLogical;
                if (logical >= 0 && logical < FileTableModel::ColumnCount)
                {
                    QList<FileTableModel::SortKey> keys = m_model->sortKeys();
                    bool found = false;
                    for (auto& key : keys)
                    {
                        if (key.column == logical)
                        {
                            key.order = key.order == Qt::AscendingOrder ? Qt::DescendingOrder : Qt::AscendingOrder;
                            found = true;
                            break;
                        }
                    }
                    if (!found)
                    {
                        keys.append({logical, Qt::AscendingOrder});
                    }
                    m_model->setSortKeys(keys);
                    if (!keys.isEmpty())
                    {
                        header->setSortIndicator(keys.first().column, keys.first().order);
                        Settings::instance().setValue(QStringLiteral("view/sortColumnV4"), keys.first().column);
                        Settings::instance().setValue(QStringLiteral("view/sortOrder"),
                                                      static_cast<int>(keys.first().order));
                    }
                    Settings::instance().setValue(QStringLiteral("view/sortKeysV1"), encodeSortKeys(keys));
                    return true;
                }
            }
        }
        if (event->type() == QEvent::MouseButtonRelease)
        {
            if (m_draggedColumn >= 0)
            {
                const int logical = m_draggedColumn;
                m_draggedColumn = -1;
                commitColumnWidth(logical);
                return false; // Qt still needs to end the resize operation
            }
            // A plain left click on the Hash header switches the digest
            // algorithm instead of sorting by hash.
            auto* header = m_view->horizontalHeader();
            auto* mouse = static_cast<QMouseEvent*>(event);
            const int x = mouse->position().toPoint().x();
            const int grip = header->style()->pixelMetric(QStyle::PM_HeaderGripMargin, nullptr, header);
            const int clickedLogical = header->logicalIndexAt(x);
            const bool nearBorder =
                clickedLogical >= 0
                && (x < header->sectionViewportPosition(clickedLogical) + grip
                    || x > header->sectionViewportPosition(clickedLogical)
                               + header->sectionSize(clickedLogical) - grip);
            if (mouse->button() == Qt::LeftButton && clickedLogical == FileTableModel::HashColumn
                && !nearBorder
                && (mouse->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier)) == 0)
            {
                cycleHashAlgorithm();
                return true; // consumed: no sort by the hash column
            }
        }
    }
    else if (m_view != nullptr && watched == m_view->viewport() && event->type() == QEvent::Resize)
    {
        // The viewport resizes when scrollbars appear/disappear even though
        // the panel itself does not; refitting keeps columns flush right.
        fitNameColumn();
    }
    else if (event->type() == QEvent::Wheel && (m_listView != nullptr || m_treeListView != nullptr))
    {
        // Fast wheel scrolling for the icon/list/tree views (Ctrl+wheel is
        // zoom and is handled by MainWindow's application-level filter).
        auto* wheel = static_cast<QWheelEvent*>(event);
        if ((wheel->modifiers() & Qt::ControlModifier) == 0)
        {
            if (watched == m_listView->viewport() && handleWheelScroll(wheel, m_listView))
            {
                return true;
            }
            if (watched == m_treeListView->viewport() && handleWheelScroll(wheel, m_treeListView))
            {
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void PanelWidget::applyColumnProfile(const QString& profileName, bool applyWidths)
{
    const QList<ColumnProfile> profiles = loadColumnProfiles();
    const ColumnProfile* found = nullptr;
    for (const ColumnProfile& profile : profiles)
    {
        if (profile.name.compare(profileName, Qt::CaseInsensitive) == 0)
        {
            found = &profile;
            break;
        }
    }
    if (found == nullptr)
    {
        return;
    }
    auto* header = m_view->horizontalHeader();
    const ScopedFitGuard guard(m_applyingColumnFit);
    if (applyWidths)
    {
        m_userResizedColumns = found->widths.size() == FileTableModel::ColumnCount;
        m_manualNameWidth = m_userResizedColumns && found->manualName
                            && found->widths.at(FileTableModel::NameColumn) >= minimumColumnWidth;
    }
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        const bool hide = logical != FileTableModel::NameColumn && found->hidden.contains(logical);
        header->setSectionHidden(logical, hide);
        if (applyWidths && found->widths.size() == FileTableModel::ColumnCount)
        {
            const int saved = found->widths.at(logical);
            header->resizeSection(
                logical,
                std::clamp(saved < minimumColumnWidth ? defaultColumnWidthFor(logical) : saved,
                           minimumColumnWidth, 4000));
        }
    }
    m_activeColumnProfile = found->name;
    Settings::instance().setValue(QStringLiteral("view/activeColumnProfile"), found->name);
    fitNameColumn();
    if (applyWidths)
    {
        saveViewState();
    }
}

void PanelWidget::toggleColumnVisibility(int logical)
{
    auto* header = m_view != nullptr ? m_view->horizontalHeader() : nullptr;
    if (header == nullptr || logical == FileTableModel::NameColumn || logical < 0
        || logical >= FileTableModel::ColumnCount)
    {
        return;
    }
    const bool showing = header->isSectionHidden(logical);
    header->setSectionHidden(logical, !showing);
    if (showing && header->sectionSize(logical) < minimumColumnWidth)
    {
        // No valid width was stored for this section.
        header->resizeSection(logical, defaultColumnWidthFor(logical));
    }
    fitNameColumn();
    saveViewState(); // persist immediately (manual toggles survive restart)
    scheduleBreadcrumbUpdate();
}

void PanelWidget::cycleHashAlgorithm()
{
    if (m_entryInfos == nullptr || m_model == nullptr)
    {
        return;
    }
    const QStringList algorithms = EntryInfoService::supportedHashAlgorithms();
    const int current = algorithms.indexOf(m_entryInfos->hashAlgorithm());
    const QString next = algorithms.at((std::max(0, current) + 1) % algorithms.size());
    // The old algorithm's in-flight digest is dropped without a hashReady
    // signal, so a pending copy would otherwise wait forever.
    m_pendingHashPath.clear();
    m_entryInfos->setHashAlgorithm(next);
    Settings::instance().setValue(QStringLiteral("view/hashAlgorithm"), next);
    m_model->refreshHashes();
    // The header caption grows with the algorithm name; keep it readable.
    if (auto* header = m_view->horizontalHeader(); header != nullptr
        && header->sectionSize(FileTableModel::HashColumn) < defaultColumnWidthFor(FileTableModel::HashColumn))
    {
        header->resizeSection(FileTableModel::HashColumn, defaultColumnWidthFor(FileTableModel::HashColumn));
    }
}

void PanelWidget::showColumnVisibilityMenu(const QPoint& headerPosition)
{
    auto* header = m_view->horizontalHeader();
    QMenu menu(this);

    // Column profiles submenu (built-in + user), plus save/delete for user ones.
    auto* profilesMenu = menu.addMenu(tr("Column profiles"));
    const QList<ColumnProfile> profiles = loadColumnProfiles();
    for (const ColumnProfile& profile : profiles)
    {
        auto* action = profilesMenu->addAction(profile.name);
        action->setCheckable(true);
        action->setChecked(profile.name.compare(m_activeColumnProfile, Qt::CaseInsensitive) == 0);
        connect(action, &QAction::triggered, this, [this, name = profile.name] {
            applyColumnProfile(name, true);
        });
    }
    profilesMenu->addSeparator();
    connect(profilesMenu->addAction(tr("Save current as profile...")), &QAction::triggered, this, [this, header] {
        bool ok = false;
        const QString name =
            QInputDialog::getText(this, tr("Save column profile"), tr("Profile name:"), QLineEdit::Normal,
                                  m_activeColumnProfile, &ok).trimmed();
        if (!ok || name.isEmpty())
        {
            return;
        }
        ColumnProfile profile;
        profile.name = name;
        profile.manualName = m_manualNameWidth;
        for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
        {
            if (logical != FileTableModel::NameColumn && header->isSectionHidden(logical))
            {
                profile.hidden.append(logical);
            }
            profile.widths.append(header->sectionSize(logical));
        }
        QList<ColumnProfile> all = loadColumnProfiles();
        bool replaced = false;
        for (ColumnProfile& existing : all)
        {
            if (existing.name.compare(name, Qt::CaseInsensitive) == 0)
            {
                for (const int logical : profile.hidden)
                {
                    profile.widths[logical] = existing.widths.value(logical);
                }
                if (existing.builtin)
                {
                    profile.builtin = true;
                    profile.name = existing.name;
                    profile.hidden = existing.hidden;
                }
                existing = profile;
                replaced = true;
                break;
            }
        }
        if (!replaced)
        {
            all.append(profile);
        }
        saveColumnProfiles(all);
        m_activeColumnProfile = profile.name;
        m_userResizedColumns = true;
        saveViewState();
    });
    auto* deleteMenu = profilesMenu->addMenu(tr("Delete profile"));
    for (const ColumnProfile& profile : profiles)
    {
        if (profile.builtin)
        {
            continue;
        }
        connect(deleteMenu->addAction(profile.name), &QAction::triggered, this,
                [this, name = profile.name] {
                    QList<ColumnProfile> all = loadColumnProfiles();
                    all.removeIf([&name](const ColumnProfile& entry) {
                        return !entry.builtin && entry.name.compare(name, Qt::CaseInsensitive) == 0;
                    });
                    saveColumnProfiles(all);
                    if (m_activeColumnProfile.compare(name, Qt::CaseInsensitive) == 0)
                    {
                        applyColumnProfile(QStringLiteral("Default"), true);
                    }
                });
    }
    if (deleteMenu->actions().isEmpty())
    {
        deleteMenu->setEnabled(false);
    }

    // Grouping submenu.
    auto* groupMenu = menu.addMenu(tr("Group by"));
    const QList<std::pair<FileTableModel::GroupMode, QString>> groupModes = {
        {FileTableModel::GroupMode::None, tr("No grouping")},
        {FileTableModel::GroupMode::Extension, tr("Extension")},
        {FileTableModel::GroupMode::Type, tr("Type")},
        {FileTableModel::GroupMode::Size, tr("Size")},
        {FileTableModel::GroupMode::ModifiedDay, tr("Modified day")},
        {FileTableModel::GroupMode::ModifiedMonth, tr("Modified month")},
        {FileTableModel::GroupMode::Attributes, tr("Attributes")},
    };
    for (const auto& [mode, caption] : groupModes)
    {
        auto* action = groupMenu->addAction(caption);
        action->setCheckable(true);
        action->setChecked(m_model->groupingMode() == mode);
        connect(action, &QAction::triggered, this, [this, mode] {
            m_model->setGroupingMode(mode);
            Settings::instance().setValue(QStringLiteral("view/groupByV1"), static_cast<int>(mode));
        });
    }
    menu.addSeparator();

    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        if (logical == FileTableModel::NameColumn)
        {
            continue; // Name is always visible
        }
        auto* action = menu.addAction(
            model()->headerData(logical, Qt::Horizontal, Qt::DisplayRole).toString());
        action->setCheckable(true);
        action->setChecked(!header->isSectionHidden(logical));
        action->setData(logical);
        connect(action, &QAction::triggered, this, [this, logical](bool) {
            toggleColumnVisibility(logical);
        });
    }
    menu.exec(header->mapToGlobal(headerPosition));
}

void PanelWidget::saveViewState() const
{
    Settings& settings = Settings::instance();
    settings.setValue(QStringLiteral("view/activeColumnProfile"), m_activeColumnProfile);
    settings.setValue(QStringLiteral("view/columnsV5"), m_view->horizontalHeader()->saveState());
    settings.setValue(QStringLiteral("view/manualColumnWidths"), m_userResizedColumns);
    settings.setValue(QStringLiteral("view/manualNameWidth"), m_manualNameWidth);
    // Explicit per-column widths (logical order). The header state above also
    // carries sizes, but its legacy values may be squeezed by a narrow pane;
    // the loader clamps these and prefers this key when present.
    QStringList widths;
    for (int logical = 0; logical < FileTableModel::ColumnCount; ++logical)
    {
        widths.append(QString::number(m_view->horizontalHeader()->sectionSize(logical)));
    }
    settings.setValue(QStringLiteral("view/columnWidths"), widths.join(u','));
    const QList<FileTableModel::SortKey> keys = m_model->sortKeys();
    const FileTableModel::SortKey primary =
        keys.isEmpty() ? FileTableModel::SortKey{FileTableModel::NameColumn, Qt::AscendingOrder} : keys.first();
    settings.setValue(QStringLiteral("view/sortColumnV4"), primary.column);
    settings.setValue(QStringLiteral("view/sortOrder"), static_cast<int>(primary.order));
    settings.setValue(QStringLiteral("view/sortKeysV1"), encodeSortKeys(keys));
    settings.setValue(QStringLiteral("view/groupByV1"), static_cast<int>(m_model->groupingMode()));
}

void PanelWidget::exportListing()
{
    if (m_model->rowCount() == 0)
    {
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Export Listing"),
        QDir(m_currentPath).filePath(QStringLiteral("listing.csv")),
        tr("CSV (*.csv);;Text (*.txt);;JSON (*.json)"));
    if (path.isEmpty())
    {
        return;
    }

    QByteArray payload;
    if (path.endsWith(QStringLiteral(".json"), Qt::CaseInsensitive))
    {
        QJsonArray array;
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const QModelIndex index = m_model->index(row, 0);
            const Entry* entry = m_model->entryAt(index);
            if (entry == nullptr)
            {
                continue;
            }
            QJsonObject object;
            object.insert(QStringLiteral("name"), m_model->nameView(index).toString());
            object.insert(QStringLiteral("size"), static_cast<qint64>(entry->size));
            object.insert(QStringLiteral("directory"), entry->isDirectory());
            object.insert(QStringLiteral("modified"), fileTimeToDateTime(entry->times.modified).toString(Qt::ISODate));
            array.append(object);
        }
        payload = QJsonDocument(array).toJson(QJsonDocument::Indented);
    }
    else
    {
        const bool csv = path.endsWith(QStringLiteral(".csv"), Qt::CaseInsensitive);
        QString text;
        if (csv)
        {
            text += QStringLiteral("\"Name\",\"Size\",\"Type\",\"Modified\"\r\n");
        }
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const QModelIndex index = m_model->index(row, 0);
            const Entry* entry = m_model->entryAt(index);
            if (entry == nullptr)
            {
                continue;
            }
            const QString name = m_model->nameView(index).toString();
            const QString type = entry->isDirectory() ? QStringLiteral("Folder") : QStringLiteral("File");
            const QString modified = fileTimeToDateTime(entry->times.modified).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            if (csv)
            {
                const auto quote = [](QString value) {
                    value.replace(u'"', QStringLiteral("\"\""));
                    return u'"' + value + u'"';
                };
                text += quote(name) + u',' + quote(QString::number(entry->size)) + u',' + quote(type) + u',' +
                        quote(modified) + QStringLiteral("\r\n");
            }
            else
            {
                text += QStringLiteral("%1\t%2\t%3\t%4\r\n").arg(name, QString::number(entry->size), type, modified);
            }
        }
        payload = text.toUtf8();
    }

    (void)QtConcurrent::run([path, payload] {
        QFile file(path);
        if (file.open(QIODevice::WriteOnly))
        {
            file.write(payload);
        }
    });
}

void PanelWidget::navigateTo(const QString& path)
{
    navigate(path, true);
}

void PanelWidget::navigate(const QString& rawPath, bool recordHistory)
{
    navigateImpl(rawPath, recordHistory, -1);
}

void PanelWidget::navigateToHistoryPosition(qsizetype pos)
{
    if (pos < 0 || pos >= m_history.size() || pos == m_historyPos)
    {
        return;
    }
    // The history cursor is only moved inside navigateImpl(), after the
    // rollback snapshot is taken; moving it here first (as before) made a
    // failed Back/Forward "restore" the already-moved position.
    navigateImpl(m_history.at(pos), false, pos);
}

void PanelWidget::navigateImpl(const QString& rawPath, bool recordHistory, qsizetype historyPos)
{
    const QString path = normalizeInput(rawPath);
    if (path.isEmpty())
    {
        return;
    }
    if (property("fcTabLocked").toBool())
    {
        m_statusLabel->setText(tr("Tab is locked"));
        // Same-path requests are not a navigation away (PanelTabs treats
        // them the same way): stay silent instead of prompting to unlock.
        if (QDir::cleanPath(path).compare(QDir::cleanPath(m_currentPath), Qt::CaseInsensitive) != 0)
        {
            emit lockedNavigationRefused(path);
        }
        return; // locked tab: navigation is blocked until unlocked
    }
    // Snapshot history and the UI state navigate() is about to change, so a
    // failed load can roll the whole navigation back instead of leaving the
    // panel aimed at a folder that never opened.
    m_navPreviousHistory = m_history;
    m_navPreviousHistoryPos = m_historyPos;
    m_navPreviousFilter = m_nameFilter;
    m_navPreviousTypedFilter = m_typedFilter;
    m_navPreviousFlatActive = m_flatActive;
    m_navPreviousFlatRoot = m_flatRoot;
    m_navPreviousViewMode = m_currentViewMode;
    m_navPreviousWatchedPath.clear();
    m_reloadTimer->stop();
    m_reloadRequestedPath.clear();
    m_reloadStampPrevalidated = false;
    m_navInFlight = true;
    if (m_flatActive)
    {
        if (m_flatRoot.isEmpty())
        {
            m_flatRoot = path; // first navigation after Flat was chosen at startup
        }
        else if (path.compare(m_flatRoot, Qt::CaseInsensitive) != 0)
        {
            // Leaving the flat root returns to a normal listing.
            exitFlatListing();
            if (m_currentViewMode == FlatMode || m_currentViewMode == BranchMode)
            {
                m_currentViewMode = DetailsMode;
                const QSignalBlocker blocker(m_viewModeCombo);
                const int comboIndex = m_viewModeCombo->findData(DetailsMode);
                if (comboIndex >= 0)
                {
                    m_viewModeCombo->setCurrentIndex(comboIndex);
                }
                Settings::instance().setValue(QStringLiteral("view/modeV2"), DetailsMode);
            }
        }
    }
    m_currentPath = path;
    m_directoryStamp = 0;
    emit navigationStarted(path);
    const bool schemeNavigation =
        win::isVfsPath(path) || fc::isVirtualFolderPath(path) || path.startsWith(archiveScheme);
    if (m_directoryWatcher != nullptr && !m_watchedPath.isEmpty()
        && (schemeNavigation || !sameLocationPath(m_watchedPath, path)))
    {
        // Stop watching the local folder we are leaving right away: its
        // pending change events must not reload the folder we are opening.
        // The watch is restored by rollbackFailedNavigation() if the load fails.
        m_navPreviousWatchedPath = m_watchedPath;
        m_directoryWatcher->removePath(m_watchedPath);
        m_watchedPath.clear();
    }
    const QString displayPath = fc::redactUrlPassword(path);
    m_pathEdit->setText((schemeNavigation ? displayPath : QDir::toNativeSeparators(displayPath))
                        + (m_flatActive ? tr("  [Flat: %1]").arg(QDir::toNativeSeparators(m_flatRoot)) : QString{}));
    m_pathEdit->hide();
    m_breadcrumbBar->show();
    updateBreadcrumbs();
    updateDriveSelection();
    clearTypedFilter();
    setNameFilter(NameFilter()); // navigating clears the live filter
    // Keyboard focus returns to the file list after navigation (the
    // address edit was hidden above; without this, focus lands on an
    // unrelated widget and arrows/F-keys stop driving the panel).
    focusView();
    if (historyPos >= 0)
    {
        m_historyPos = historyPos;
    }
    else if (recordHistory)
    {
        recordHistoryEntry(path);
    }
    updateNavigationButtons();
    loadDirectory(path);
}

void PanelWidget::rollbackFailedNavigation()
{
    m_loadingPath.clear(); // a failed pre-watcher dispatch never reaches a finish handler
    if (!m_navInFlight)
    {
        return;
    }
    m_navInFlight = false;
    m_pendingToggleAfterLoad = false; // navigation failed: drop deferred Space
    m_pendingSelectPath.clear();
    if (m_pendingSelectRetryTimer != nullptr)
    {
        m_pendingSelectRetryTimer->stop();
    }
    m_pendingSelectRetryCount = 0;
    if (!m_navPreviousWatchedPath.isEmpty() && m_watchedPath.isEmpty()
        && m_directoryWatcher != nullptr)
    {
        m_watchedPath = m_navPreviousWatchedPath;
        if (!m_directoryWatcher->directories().contains(m_watchedPath))
        {
            m_directoryWatcher->addPath(m_watchedPath);
        }
    }
    m_navPreviousWatchedPath.clear();
    m_loadingPath.clear();
    m_history = m_navPreviousHistory;
    m_historyPos = m_navPreviousHistoryPos;
    // Undo a Flat exit that navigate() already applied optimistically.
    if (m_flatActive != m_navPreviousFlatActive || m_flatRoot != m_navPreviousFlatRoot
        || m_currentViewMode != m_navPreviousViewMode)
    {
        m_flatActive = m_navPreviousFlatActive;
        m_flatRoot = m_navPreviousFlatRoot;
        m_currentViewMode = m_navPreviousViewMode;
        const QSignalBlocker blocker(m_viewModeCombo);
        const int comboIndex = m_viewModeCombo->findData(m_navPreviousViewMode);
        if (comboIndex >= 0)
        {
            m_viewModeCombo->setCurrentIndex(comboIndex);
        }
        Settings::instance().setValue(QStringLiteral("view/modeV2"), m_navPreviousViewMode);
    }
    if (m_currentPath != m_loadedPath)
    {
        // m_loadedPath is also empty when no directory ever loaded: the
        // panel then correctly stays empty instead of claiming the failed
        // target as current. (The error text stays in the status label;
        // callers set it before rolling back.)
        m_currentPath = m_loadedPath;
        m_directoryStamp = supportsDirectoryChangePolling(m_currentPath)
                               ? win::directoryChangeStamp(m_currentPath)
                               : 0;
        m_pathEdit->setText((win::isVfsPath(m_currentPath) || fc::isVirtualFolderPath(m_currentPath)
                             || m_currentPath.startsWith(archiveScheme)
                                 ? m_currentPath
                                 : QDir::toNativeSeparators(m_currentPath))
                            + (m_flatActive ? tr("  [Flat: %1]").arg(QDir::toNativeSeparators(m_flatRoot)) : QString{}));
        updateBreadcrumbs();
        updateDriveSelection();
    }
    // Restore the live filter navigate() cleared (setNameFilter re-applies
    // it to the still-displayed snapshot).
    if (!(m_nameFilter == m_navPreviousFilter))
    {
        setNameFilter(m_navPreviousFilter);
    }
    m_typedFilter = m_navPreviousTypedFilter;
    updateTypeFilterBadge();
    updateNavigationButtons();
    updateEmptyState();
}

void PanelWidget::goBack()
{
    if (m_historyPos <= 0)
    {
        return;
    }
    navigateToHistoryPosition(m_historyPos - 1);
}

void PanelWidget::goForward()
{
    if (m_historyPos < 0 || m_historyPos + 1 >= m_history.size())
    {
        return;
    }
    navigateToHistoryPosition(m_historyPos + 1);
}

void PanelWidget::goUp()
{
    if (m_currentPath.isEmpty())
    {
        return;
    }
    const QString parent = parentOfCurrentPath();
    if (parent.isEmpty() || parent == m_currentPath)
    {
        return;
    }
    navigateTo(parent);
}

QString PanelWidget::parentOfCurrentPath() const
{
    if (isVirtualFolderPath())
    {
        return {}; // virtual folders have no parent page
    }
    const ArchiveLocation location = parseArchivePath(m_currentPath);
    if (location.isArchive)
    {
        if (location.inner.isEmpty())
        {
            return parentDirectory(location.archiveFile);
        }
        const qsizetype slash = location.inner.lastIndexOf(u'/');
        return makeArchivePath(location.archiveFile, slash < 0 ? QString() : location.inner.left(slash));
    }
    if (win::isVfsPath(m_currentPath))
    {
        const auto [authority, remainder] = win::splitVfsPath(m_currentPath);
        QStringList parts = remainder.split(u'/', Qt::SkipEmptyParts);
        if (parts.isEmpty())
        {
            return {}; // provider root has no parent page
        }
        parts.removeLast();
        return authority + (parts.isEmpty() ? QStringLiteral("/") : u'/' + parts.join(u'/'));
    }
    return parentDirectory(m_currentPath);
}

bool PanelWidget::isArchivePath() const
{
    return parseArchivePath(m_currentPath).isArchive;
}

bool PanelWidget::isVfsPath() const
{
    return win::isVfsPath(m_currentPath);
}

bool PanelWidget::isVirtualFolderPath() const
{
    return fc::isVirtualFolderPath(m_currentPath);
}

std::shared_ptr<win::VfsProvider> PanelWidget::currentVfsProvider() const
{
    return isVfsPath() ? m_vfsProvider : nullptr;
}

std::shared_ptr<ArchiveProvider> PanelWidget::currentArchiveProvider() const
{
    return isArchivePath() ? m_archiveProvider : nullptr;
}

void PanelWidget::invalidateArchiveCache()
{
    m_archiveProvider.reset();
    m_archiveFile.clear();
}

void PanelWidget::refreshIfDirectoryChanged()
{
    if (isHidden() || m_currentPath.isEmpty() || isArchivePath() || win::isVfsPath(m_currentPath)
        || isVirtualFolderPath() || !supportsDirectoryChangePolling(m_currentPath) || m_navInFlight
        || m_loadDebounceTimer->isActive() || m_reloadTimer->isActive() || m_watcher != nullptr)
    {
        return;
    }
    const quint64 stamp = win::directoryChangeStamp(m_currentPath);
    if (stamp == m_directoryStamp)
    {
        return;
    }
    // Remember the new stamp before reloading: if the reload fails (folder
    // removed/unreachable) the next poll will not spin on the same change.
    m_directoryStamp = stamp;
    m_reloadRequestedPath = m_currentPath;
    m_reloadStampPrevalidated = true;
    m_reloadTimer->start();
}

void PanelWidget::refresh()
{
    if (!m_currentPath.isEmpty())
    {
        if (m_gitStatuses != nullptr)
        {
            m_gitStatuses->invalidate(m_currentPath);
        }
        loadDirectory(m_currentPath);
    }
}

void PanelWidget::focusAddressBar()
{
    showAddressEdit();
}

void PanelWidget::showAddressEdit()
{
    m_breadcrumbBar->hide();
    m_pathEdit->show();
    m_pathEdit->setFocus(Qt::ShortcutFocusReason);
    m_pathEdit->selectAll();
}

void PanelWidget::hideAddressEdit()
{
    m_pathEdit->hide();
    m_breadcrumbBar->show();
    focusView();
}

void PanelWidget::updateBreadcrumbs()
{
    // Identical path/width/font as last render: skip the teardown/rebuild
    // (it visibly blinked the path on every resize/show settle).
    if (m_breadcrumbCacheValid && m_breadcrumbBar->width() > 0
        && m_currentPath == m_breadcrumbCachePath && m_breadcrumbBar->width() == m_breadcrumbCacheWidth
        && m_breadcrumbBar->font() == m_breadcrumbCacheFont)
    {
        return;
    }
    m_breadcrumbBar->setUpdatesEnabled(false);
    while (QLayoutItem* item = m_breadcrumbLayout->takeAt(0))
    {
        // deleteLater: a breadcrumb button may be the sender of the click that
        // triggered this rebuild.
        if (QWidget* widget = item->widget())
        {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    if (m_currentPath.isEmpty())
    {
        m_breadcrumbCacheValid = false;
        m_breadcrumbBar->setUpdatesEnabled(true);
        return;
    }

    // Collect first, render after elision (see the render block below):
    // branches only describe components, widths decide what is shown.
    struct Crumb
    {
        QString path;
        QString label;
        bool last = false;
    };
    QVector<Crumb> crumbs;
    // Leading crumbs that are never elided away (archive: drive root +
    // the archive file itself; everything else: just the root/authority).
    qsizetype protectedHead = 1;
    const auto addComponent = [&crumbs](const QString& path, const QString& label, bool last) {
        crumbs.append(Crumb{path, label, last});
    };

    const ArchiveLocation archive = parseArchivePath(m_currentPath);
    if (archive.isArchive)
    {
        protectedHead = 2;
        const QString driveRoot = rootPathOf(archive.archiveFile);
        addComponent(driveRoot, QDir::toNativeSeparators(driveRoot), false);
        addComponent(makeArchivePath(archive.archiveFile, {}),
                     QFileInfo(archive.archiveFile).fileName(),
                     archive.inner.isEmpty());

        QString accumulatedInner;
        const QStringList innerParts = archive.inner.split(u'/', Qt::SkipEmptyParts);
        for (qsizetype index = 0; index < innerParts.size(); ++index)
        {
            accumulatedInner = index == 0 ? innerParts.at(index) : accumulatedInner + u'/' + innerParts.at(index);
            addComponent(makeArchivePath(archive.archiveFile, accumulatedInner),
                         innerParts.at(index),
                         index == innerParts.size() - 1);
        }
    }
    else if (isVirtualFolderPath())
    {
        VirtualFolderKind kind;
        QString name;
        [[maybe_unused]] const bool parsed = parseVirtualFolderPath(m_currentPath, kind, name);
        const QString label = kind == VirtualFolderKind::SmartFolder
                                  ? tr("Smart Folder: %1").arg(name)
                                  : kind == VirtualFolderKind::Collection
                                        ? tr("Collection: %1").arg(name)
                                        : tr("Recycle Bin");
        addComponent(m_currentPath, label, true);
    }
    else if (win::isVfsPath(m_currentPath))
    {
        const auto [authority, remainder] = win::splitVfsPath(m_currentPath);
        const QStringList parts = remainder.split(u'/', Qt::SkipEmptyParts);
        addComponent(authority + u'/', fc::redactUrlPassword(authority), parts.isEmpty());
        QString accumulated = authority;
        for (qsizetype index = 0; index < parts.size(); ++index)
        {
            accumulated += u'/' + parts.at(index);
            addComponent(accumulated, parts.at(index), index == parts.size() - 1);
        }
    }    else
    {
        const QString root = rootPathOf(m_currentPath);
    QString accumulated = root;

    QString rootLabel = QDir::toNativeSeparators(root);
    while (rootLabel.size() > 2 && rootLabel.endsWith(u'\\'))
    {
        rootLabel.chop(1);
    }
    addComponent(root, rootLabel, m_currentPath == root);

    if (m_currentPath != root)
    {
        const QStringList parts = m_currentPath.mid(root.size()).split(u'/', Qt::SkipEmptyParts);
        for (qsizetype index = 0; index < parts.size(); ++index)
        {
            accumulated = joinPath(accumulated, parts.at(index));
            addComponent(accumulated, parts.at(index), index == parts.size() - 1);
        }
    }
    } // else (local path)

    // Render with elision: when the full path is wider than the bar, drop
    // middle crumbs (after the protected head, before the current dir)
    // into one "…" crumb that opens the path editor; if even that does
    // not fit, elide the current-dir label itself (full path in tooltip).
    const QFontMetrics normalMetrics(m_breadcrumbBar->font());
    QFont boldFont = m_breadcrumbBar->font();
    boldFont.setBold(true);
    const QFontMetrics boldMetrics(boldFont);
    const int separatorWidth = normalMetrics.horizontalAdvance(QStringLiteral("›")) + 4;
    constexpr int buttonPadding = 16;
    const auto crumbWidth = [&normalMetrics, &boldMetrics](const Crumb& crumb) {
        return (crumb.last ? boldMetrics : normalMetrics).horizontalAdvance(crumb.label) + 16;
    };
    const int available = m_breadcrumbBar->width();
    QList<int> kept;
    for (int i = 0; i < crumbs.size(); ++i)
    {
        kept.append(i);
    }
    QStringList droppedPaths;
    const auto totalWidth = [&]() {
        int width = 0;
        for (int keptIndex : kept)
        {
            width += crumbWidth(crumbs[keptIndex]);
        }
        if (!droppedPaths.isEmpty())
        {
            width += normalMetrics.horizontalAdvance(QStringLiteral("…")) + buttonPadding;
        }
        const int renderedCount = kept.size() + (droppedPaths.isEmpty() ? 0 : 1);
        if (renderedCount > 1)
        {
            width += separatorWidth * (renderedCount - 1);
        }
        return width;
    };
    // The "…" crumb only collapses in Details mode (other modes show the
    // full path; buttons elide their own text when truly out of room).
    const bool mayElideCrumbs = m_currentViewMode == DetailsMode;
    if (available > 0 && mayElideCrumbs)
    {
        while (totalWidth() > available && kept.size() > protectedHead + 1)
        {
            droppedPaths.append(crumbs[kept[static_cast<int>(protectedHead)]].path);
            kept.removeAt(static_cast<int>(protectedHead));
        }
    }
    bool lastElided = false;
    int lastBudget = 0;
    if (available > 0 && mayElideCrumbs && !crumbs.isEmpty() && totalWidth() > available)
    {
        lastBudget = available - (totalWidth() - crumbWidth(crumbs.last())) - buttonPadding;
        lastElided = lastBudget > 24
            && boldMetrics.horizontalAdvance(crumbs.last().label) > lastBudget;
    }

    struct RenderCrumb
    {
        Crumb crumb;
        bool ellipsis = false;
    };
    QList<RenderCrumb> rendered;
    for (int pos = 0; pos < kept.size(); ++pos)
    {
        if (pos == protectedHead && !droppedPaths.isEmpty())
        {
            rendered.append(RenderCrumb{{}, true});
        }
        rendered.append(RenderCrumb{crumbs[kept[pos]], false});
    }

    for (qsizetype i = 0; i < rendered.size(); ++i)
    {
        const RenderCrumb& rc = rendered[i];
        auto* button = new QToolButton(m_breadcrumbBar);
        button->setAutoRaise(true);
        if (rc.ellipsis)
        {
            button->setText(QStringLiteral("…"));
            QStringList droppedNative;
            for (const QString& dropped : droppedPaths)
            {
                droppedNative.append(QDir::toNativeSeparators(fc::redactUrlPassword(dropped)));
            }
            const QString joined = droppedNative.join(QStringLiteral(" › "));
            button->setAccessibleName(tr("Hidden parent folders: %1").arg(joined));
            button->setToolTip(joined);
            connect(button, &QToolButton::clicked, this, [this] { showAddressEdit(); });
        }
        else
        {
            QString label = rc.crumb.label;
            if (rc.crumb.last && lastElided)
            {
                label = boldMetrics.elidedText(label, Qt::ElideRight, lastBudget);
            }
            button->setText(label);
            button->setAccessibleName(
                tr("Go to %1").arg(QDir::toNativeSeparators(fc::redactUrlPassword(rc.crumb.path))));
            if (rc.crumb.last)
            {
                QFont crumbBold = button->font();
                crumbBold.setBold(true);
                button->setFont(crumbBold);
                QString tip = tr("Click to type the full path");
                if (lastElided)
                {
                    tip += QStringLiteral("\n")
                        + QDir::toNativeSeparators(fc::redactUrlPassword(rc.crumb.path));
                }
                button->setToolTip(tip);
            }
            const QString path = rc.crumb.path;
            const bool isLast = rc.crumb.last;
            connect(button, &QToolButton::clicked, this, [this, path, isLast] {
                // The last component is the current directory: clicking it
                // opens the editable path field instead of navigating nowhere.
                if (isLast)
                {
                    showAddressEdit();
                }
                else
                {
                    navigateTo(path);
                }
            });
        }
        m_breadcrumbLayout->addWidget(button);
        if (i + 1 < rendered.size())
        {
            auto* separator = new QLabel(QStringLiteral("›"), m_breadcrumbBar);
            m_breadcrumbLayout->addWidget(separator);
        }
    }
    m_breadcrumbCachePath = m_currentPath;
    m_breadcrumbCacheWidth = m_breadcrumbBar->width();
    m_breadcrumbCacheFont = m_breadcrumbBar->font();
    m_breadcrumbCacheValid = m_breadcrumbCacheWidth > 0;
    m_breadcrumbLayout->addStretch(1);
    m_breadcrumbBar->setUpdatesEnabled(true);
}

void PanelWidget::scheduleBreadcrumbUpdate()
{
    if (m_breadcrumbUpdatePending)
    {
        return;
    }
    m_breadcrumbUpdatePending = true;
    QTimer::singleShot(0, this, [this] {
        m_breadcrumbUpdatePending = false;
        if (m_breadcrumbBar != nullptr && m_breadcrumbBar->isVisible())
        {
            updateBreadcrumbs();
        }
    });
}

void PanelWidget::selectByMask(const QString& mask)
{
    if (m_view->selectionModel() == nullptr)
    {
        return;
    }
    const QRegularExpression expression(
        QStringLiteral("\\A(?:%1)\\z").arg(QRegularExpression::wildcardToRegularExpression(mask)),
        QRegularExpression::CaseInsensitiveOption);
    QItemSelection selection;
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const QString name = m_model->nameView(m_model->index(row, FileTableModel::NameColumn)).toString();
        if (expression.match(name).hasMatch())
        {
            selection.select(m_model->index(row, 0),
                             m_model->index(row, FileTableModel::ColumnCount - 1));
        }
    }
    m_view->selectionModel()->select(selection, QItemSelectionModel::Select | QItemSelectionModel::Rows);
}

void PanelWidget::selectByRegex(const QString& pattern)
{
    if (m_view->selectionModel() == nullptr || pattern.isEmpty())
    {
        return;
    }
    const QRegularExpression expression(pattern, QRegularExpression::CaseInsensitiveOption);
    if (!expression.isValid())
    {
        return;
    }
    QItemSelection selection;
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        if (m_model->isGroupRow(row))
        {
            continue;
        }
        const QString name = m_model->nameView(m_model->index(row, FileTableModel::NameColumn)).toString();
        if (expression.match(name).hasMatch())
        {
            selection.select(m_model->index(row, 0),
                             m_model->index(row, FileTableModel::ColumnCount - 1));
        }
    }
    m_view->selectionModel()->select(selection, QItemSelectionModel::Select | QItemSelectionModel::Rows);
}

void PanelWidget::invertSelection()
{
    if (m_view->selectionModel() == nullptr)
    {
        return;
    }
    QSet<int> selectedRows;
    for (const QModelIndex& index : m_view->selectionModel()->selectedRows())
    {
        selectedRows.insert(index.row());
    }
    QItemSelection selection;
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        if (!selectedRows.contains(row))
        {
            selection.select(m_model->index(row, 0),
                             m_model->index(row, FileTableModel::ColumnCount - 1));
        }
    }
    m_view->selectionModel()->clearSelection();
    m_view->selectionModel()->select(selection, QItemSelectionModel::Select | QItemSelectionModel::Rows);
}

void PanelWidget::selectAll()
{
    m_view->selectAll();
}

void PanelWidget::setNameFilter(const NameFilter& filter)
{
    // Programmatic calls (Find panel, navigation, rollback) are never
    // debounced: drop any queued typed pattern and apply right away.
    if (m_filterDebounceTimer != nullptr)
    {
        m_filterDebounceTimer->stop();
    }
    m_hasPendingNameFilter = false;
    m_pendingNameFilter = NameFilter();
    // The Find panel (or any other external editor) took over the filter:
    // a stale type-to-filter badge would describe a pattern that is no longer
    // applied, so drop it unless it names the same pattern.
    if (!m_typedFilter.isEmpty() && m_typedFilter != filter.pattern())
    {
        m_typedFilter.clear();
        if (m_typeFilterBadge != nullptr)
        {
            m_typeFilterBadge->hide();
        }
    }
    applyNameFilter(filter);
}

void PanelWidget::flushPendingNameFilter()
{
    if (m_filterDebounceTimer != nullptr)
    {
        m_filterDebounceTimer->stop();
    }
    if (!m_hasPendingNameFilter)
    {
        return;
    }
    m_hasPendingNameFilter = false;
    const NameFilter filter = std::exchange(m_pendingNameFilter, NameFilter());
    applyNameFilter(filter);
    updateTypeFilterBadge();
}

QAbstractItemView* PanelWidget::activeFilterView() const
{
    if (m_viewStack != nullptr)
    {
        if (m_viewStack->currentWidget() == m_treeListView && m_treeListView != nullptr)
        {
            return m_treeListView;
        }
        if (m_viewStack->currentWidget() == m_listView && m_listView != nullptr)
        {
            return m_listView;
        }
    }
    return m_view;
}

void PanelWidget::restoreFilterViewState(const QStringList& selectedPaths, const QString& cursorPath,
                                         int previousRow, int scrollValue, QAbstractItemView* activeView)
{
    if (m_view == nullptr || m_model == nullptr || m_view->selectionModel() == nullptr)
    {
        return;
    }
    if (!selectedPaths.isEmpty())
    {
        selectPathsExact(selectedPaths);
    }
    bool cursorRestored = false;
    if (!cursorPath.isEmpty())
    {
        // The model's path index also covers flat listings, whose row names
        // are relative paths ("sub/file.txt") that a leaf-name search misses.
        const int cursorRow = m_model->rowForPath(cursorPath);
        if (cursorRow >= 0 && cursorRow < m_model->rowCount())
        {
            const QModelIndex cursorIndex = m_model->index(cursorRow, FileTableModel::NameColumn);
            if (m_model->entryAt(cursorIndex) != nullptr)
            {
                m_view->selectionModel()->setCurrentIndex(cursorIndex, QItemSelectionModel::NoUpdate);
                cursorRestored = true;
            }
        }
        if (!cursorRestored)
        {
            cursorRestored = selectPathRow(cursorPath);
        }
    }
    if (!cursorRestored)
    {
        // The previous cursor row was filtered out: move the cursor to the
        // nearest visible entry instead of leaving it dangling or jumping to
        // the top.
        const int count = m_model->rowCount();
        if (count > 0)
        {
            const int start = previousRow >= 0 ? std::clamp(previousRow, 0, count - 1) : 0;
            int chosen = -1;
            for (int row = start; row < count; ++row)
            {
                if (m_model->entryAt(m_model->index(row, FileTableModel::NameColumn)) != nullptr)
                {
                    chosen = row;
                    break;
                }
            }
            if (chosen < 0)
            {
                for (int row = start - 1; row >= 0; --row)
                {
                    if (m_model->entryAt(m_model->index(row, FileTableModel::NameColumn)) != nullptr)
                    {
                        chosen = row;
                        break;
                    }
                }
            }
            if (chosen >= 0)
            {
                m_view->selectionModel()->setCurrentIndex(
                    m_model->index(chosen, FileTableModel::NameColumn), QItemSelectionModel::NoUpdate);
            }
        }
    }
    if (activeView != nullptr && scrollValue >= 0 && activeView->verticalScrollBar() != nullptr)
    {
        // Keep the scroll position (clamped if the filtered list is shorter).
        activeView->verticalScrollBar()->setValue(
            qMin(scrollValue, activeView->verticalScrollBar()->maximum()));
    }
}

void PanelWidget::applyNameFilter(const NameFilter& filter)
{
    if (m_nameFilter == filter)
    {
        updateTypeFilterBadge();
        return;
    }
    if (m_navInFlight)
    {
        // Navigation clears the live filter while the old listing is still
        // displayed: only remember the new pattern (badge/Find sync) and let
        // the load finish apply it to the freshly installed snapshot in one
        // pass. Rebroadening the old rows here made the old list flash.
        m_nameFilter = filter;
        updateTypeFilterBadge();
        emit nameFilterChanged(m_nameFilter.pattern());
        return;
    }
    const bool valid = filter.isValid();
    const bool treeActive = m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView;
    const bool pendingSelect = !m_pendingSelectPath.isEmpty();
    const bool canCapture = valid && m_model != nullptr && !pendingSelect && m_view != nullptr
                            && m_view->selectionModel() != nullptr
                            && !isRecycleBinFolderPath(m_currentPath);

    QStringList preservedSelection;
    QString preservedCursor;
    int previousRow = -1;
    int scrollValue = -1;
    QAbstractItemView* activeView = nullptr;
    if (canCapture && treeActive)
    {
        preservedSelection = selectedPaths();
        preservedCursor = currentItemPath();
        activeView = activeFilterView();
        if (activeView != nullptr && activeView->verticalScrollBar() != nullptr)
        {
            scrollValue = activeView->verticalScrollBar()->value();
        }
    }
    else if (canCapture)
    {
        preservedSelection = selectedPaths();
        const QModelIndex current = m_view->currentIndex();
        if (current.isValid() && !m_model->isUpRow(current.row()) && !m_model->isGroupRow(current.row())
            && !m_model->nameView(current).isEmpty())
        {
            preservedCursor = currentItemPath();
            previousRow = current.row();
        }
        activeView = activeFilterView();
        if (activeView != nullptr && activeView->verticalScrollBar() != nullptr)
        {
            scrollValue = activeView->verticalScrollBar()->value();
        }
    }

    m_nameFilter = filter;
    if (m_model != nullptr && valid)
    {
        // A manual/Find filter change ends any transient reveal of a
        // pending-select target (the user is filtering on purpose now).
        if (!m_model->transientRevealPath().isEmpty())
        {
            m_model->setTransientRevealPath(QString{});
        }
        // An invalid regex/wildcard is never applied to the model: the
        // previous visible listing stays in place while the badge reports the
        // error. Direct model callers still see NameFilter's match-nothing
        // semantics.
        m_model->setNameFilter(m_nameFilter);
        if (treeActive)
        {
            // The tree-in-list model is built from the filtered display rows:
            // resync its top level so the tree does not show filtered-out
            // entries. Nested children are loaded on demand from disk and are
            // not filtered (outside the model's filtered scope).
            refreshTreeListIfVisible();
            if (!pendingSelect)
            {
                if (!preservedCursor.isEmpty())
                {
                    selectTargetRow(preservedCursor, false);
                }
                if (!preservedSelection.isEmpty())
                {
                    (void)selectPaths(preservedSelection, false);
                }
                if (activeView != nullptr && scrollValue >= 0 && activeView->verticalScrollBar() != nullptr)
                {
                    activeView->verticalScrollBar()->setValue(
                        qMin(scrollValue, activeView->verticalScrollBar()->maximum()));
                }
            }
        }
        else if (canCapture)
        {
            restoreFilterViewState(preservedSelection, preservedCursor, previousRow, scrollValue, activeView);
        }
    }
    updateStatusSelection();
    updateEmptyState();
    updateTypeFilterBadge();
    emit nameFilterChanged(m_nameFilter.pattern());
}

const NameFilter& PanelWidget::nameFilter() const noexcept
{
    return m_nameFilter;
}

bool PanelWidget::handleTypeFilterKey(QKeyEvent* event)
{
    if (event == nullptr || (event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) != 0)
    {
        return false; // hotkeys belong to the window/shortcuts
    }
    switch (event->key())
    {
    case Qt::Key_Enter:
    case Qt::Key_Return:
        if (!m_hasPendingNameFilter)
        {
            return false; // nothing queued: let Enter open the selected entry
        }
        flushPendingNameFilter(); // apply the burst at once, consume the key
        return true;
    case Qt::Key_Escape:
        if (m_typedFilter.isEmpty())
        {
            return false;
        }
        setTypedFilter(QString());
        return true;
    case Qt::Key_Backspace:
        if (m_typedFilter.isEmpty())
        {
            return false;
        }
        setTypedFilter(m_typedFilter.chopped(1));
        return true;
    default:
        break;
    }
    const QString text = event->text();
    if (text.isEmpty())
    {
        return false; // arrows, Enter, Tab, F-keys keep their normal meaning
    }
    const QChar first = text.at(0);
    if (!first.isPrint() || first.isSpace())
    {
        return false; // Space toggles selection, as before
    }
    setTypedFilter(m_typedFilter + text);
    return true;
}

void PanelWidget::setTypedFilter(const QString& pattern)
{
    if (m_typedFilter == pattern)
    {
        return;
    }
    m_typedFilter = pattern;
    const NameFilter filter(pattern);
    if (pattern.isEmpty())
    {
        // Clearing is always immediate and drops queued work.
        if (m_filterDebounceTimer != nullptr)
        {
            m_filterDebounceTimer->stop();
        }
        m_hasPendingNameFilter = false;
        m_pendingNameFilter = NameFilter();
        applyNameFilter(filter);
        updateTypeFilterBadge();
        return;
    }
    if (m_filterDebounceTimer != nullptr && m_filterDebounceTimer->isActive())
    {
        // Fast typing burst: coalesce; the timer applies the latest pattern.
        m_pendingNameFilter = filter;
        m_hasPendingNameFilter = true;
        m_filterDebounceTimer->start();
        updateTypeFilterBadge();
        return;
    }
    // Leading edge: a single keystroke is applied at once, then the timer
    // coalesces any following burst.
    applyNameFilter(filter);
    if (m_filterDebounceTimer != nullptr)
    {
        m_filterDebounceTimer->start();
    }
    updateTypeFilterBadge();
}

void PanelWidget::clearTypedFilter()
{
    if (m_filterDebounceTimer != nullptr)
    {
        m_filterDebounceTimer->stop();
    }
    m_hasPendingNameFilter = false;
    m_pendingNameFilter = NameFilter();
    if (m_typedFilter.isEmpty())
    {
        return;
    }
    m_typedFilter.clear();
    if (m_typeFilterBadge != nullptr)
    {
        m_typeFilterBadge->hide();
    }
}

void PanelWidget::updateTypeFilterBadge()
{
    if (m_typeFilterBadge == nullptr)
    {
        return;
    }
    if (m_typedFilter.isEmpty())
    {
        m_typeFilterBadge->hide();
        return;
    }
    const NameFilter& shownFilter =
        (m_hasPendingNameFilter && m_pendingNameFilter.pattern() == m_typedFilter) ? m_pendingNameFilter
                                                                                 : m_nameFilter;
    const bool invalid = !shownFilter.isValid() && shownFilter.pattern() == m_typedFilter;
    const int errorState = invalid ? 1 : 0;
    if (m_typeFilterErrorState != errorState)
    {
        // Restyle only when the validity flips, never on every keystroke.
        m_typeFilterErrorState = errorState;
        const uistyle::Tokens t = uistyle::tokens();
        if (invalid)
        {
            m_typeFilterBadge->setStyleSheet(
                QStringLiteral("QLabel#fcTypeFilterBadge { background: %1; color: %2; border: 1px solid %3; border-radius: 3px; }")
                    .arg(t.dangerSoft.name(), t.danger.name(), t.danger.name()));
        }
        else
        {
            m_typeFilterBadge->setStyleSheet(
                QStringLiteral("QLabel#fcTypeFilterBadge { background: %1; color: %2; border: 1px solid %3; border-radius: 3px; }")
                    .arg(t.surface.name(), t.text.name(), t.line.name()));
        }
    }
    if (invalid)
    {
        m_typeFilterBadge->setText(
            tr("Filter: %1  — invalid: %2  (Esc to reset)").arg(m_typedFilter, shownFilter.errorString()));
        m_typeFilterBadge->setToolTip(shownFilter.errorString());
    }
    else
    {
        m_typeFilterBadge->setText(tr("Filter: %1  (Esc to reset)").arg(m_typedFilter));
        m_typeFilterBadge->setToolTip(QString());
    }
    m_typeFilterBadge->setGeometry(0, 0, m_viewStack->width(), m_typeFilterBadge->sizeHint().height());
    m_typeFilterBadge->show();
    if (m_emptyStateLabel != nullptr)
    {
        m_emptyStateLabel->raise();
    }
    m_typeFilterBadge->raise();
}

void PanelWidget::setTreeVisible(bool visible)
{
    m_treeButton->setChecked(visible);
    m_tree->setVisible(visible);
    if (visible)
    {
        m_contentSplitter->setSizes({250, std::max(1, m_contentSplitter->width() - 250)});
        m_tree->setCurrentPath(m_currentPath);
    }
}

void PanelWidget::showContextMenu(QAbstractItemView* view, const QPoint& viewportPosition)
{
    const QModelIndex index = view->indexAt(viewportPosition);
    // The tree-in-list model uses parented indexes; the row-selection fixup
    // below is only meaningful for the flat table/list models.
    const bool isTreeModel = qobject_cast<DirectoryTreeListModel*>(view->model()) != nullptr;
    QStringList clickedPaths;
    if (isTreeModel)
    {
        if (index.isValid())
        {
            // Mirror the flat-view fixup below, but only when the
            // clicked node is not already part of the selection --
            // right-clicking one of several selected nodes must not
            // collapse the multi-selection the menu acts on.
            const bool alreadySelected = view->selectionModel() != nullptr
                                         && view->selectionModel()->selectedRows().contains(index);
            if (!alreadySelected)
            {
                view->setCurrentIndex(index);
                if (view->selectionModel() != nullptr)
                {
                    view->selectionModel()->select(index,
                                                    QItemSelectionModel::ClearAndSelect
                                                        | QItemSelectionModel::Rows);
                }
            }
            const QString path = QDir::cleanPath(m_treeListModel->pathForIndex(index));
            if (!path.isEmpty())
            {
                const QStringList selected = selectedPaths();
                clickedPaths = selected.contains(path) ? selected : QStringList{path};
            }
        }
    }
    else if (index.isValid())
    {
        // Group header and ".." rows have no entry: treat them as
        // background WITHOUT touching the current selection.
        const bool specialRow = m_model->isGroupRow(index.row()) || m_model->isUpRow(index.row());
        if (!specialRow && !view->selectionModel()->isRowSelected(index.row(), {}))
        {
            view->setCurrentIndex(index);
            view->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        }
        if (!specialRow && !m_model->nameView(index).isEmpty())
        {
            clickedPaths = selectedPaths();
        }
    }
    emit contextMenuRequested(view->viewport()->mapToGlobal(viewportPosition), clickedPaths, m_currentPath);
}

void PanelWidget::applyListMetrics(int mode)
{
    // Until the user explicitly picks an icon size, thumbnail-style modes
    // use their natural larger defaults instead of the generic 48px.
    int px = m_iconPixelSize;
    if (!m_iconSizeUserSet)
    {
        if (mode == GalleryMode)
        {
            px = 128;
        }
        else if (mode == ThumbnailsMode)
        {
            px = 96;
        }
    }
    m_listView->setProperty("fcViewKind", mode);
    m_listView->setProperty("thumbnailMode", mode == ThumbnailsMode || mode == GalleryMode);
    m_listView->setFlow(mode == CompactMode ? QListView::TopToBottom : QListView::LeftToRight);
    // Uniform item sizes make QListView derive cell rects from the delegate
    // sizeHint instead of the grid size, which truncates Tiles text; the
    // custom-painted modes need true grid cells.
    m_listView->setUniformItemSizes(mode == IconsMode || mode == ThumbnailsMode);
    const int lineHeight = m_listView->fontMetrics().height();
    switch (mode)
    {
    case ListMode:
    {
        const int listIconPx = std::clamp(qRound(16 * m_fontZoom / 100.0), 16, 64);
        m_listView->setViewMode(QListView::ListMode);
        m_listView->setIconSize(QSize(listIconPx, listIconPx));
        m_listView->setGridSize(QSize());
        break;
    }
    case IconsMode:
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(px, px));
        m_listView->setGridSize(QSize(px + 72, px + std::max(38, lineHeight + 12)));
        break;
    case ThumbnailsMode:
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(px, px));
        m_listView->setGridSize(QSize(px + 36, px + std::max(48, lineHeight + 12)));
        break;
    case TilesMode:
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(px, px));
        m_listView->setGridSize(QSize(std::max(240, px + 130), std::max(px + 60, lineHeight * 3 + 12)));
        break;
    case GalleryMode:
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(px, px));
        m_listView->setGridSize(QSize(px + 28, px + std::max(48, lineHeight + 12)));
        break;
    case CompactMode:
    {
        const int compactPx = std::min(px, 32);
        m_listView->setViewMode(QListView::IconMode);
        m_listView->setIconSize(QSize(compactPx, compactPx));
        m_listView->setGridSize(QSize(200, std::max(compactPx, lineHeight) + 10));
        break;
    }
    default:
        break;
    }
}

void PanelWidget::setIconPixelSize(int pixels)
{
    m_iconPixelSize = std::clamp(pixels, 16, 256);
    m_iconSizeUserSet = true;
    applyDetailsMetrics(m_view, m_iconPixelSize, m_fontZoom);
    Settings::instance().setValue(QStringLiteral("view/iconSizePx"), m_iconPixelSize);
    if (m_viewStack->currentWidget() == m_listView)
    {
        applyListMetrics(m_currentViewMode);
    }
}

void PanelWidget::resetIconPixelSize()
{
    m_iconPixelSize = 48;
    m_iconSizeUserSet = false;
    applyDetailsMetrics(m_view, 0, m_fontZoom);
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_listView)
    {
        applyListMetrics(m_currentViewMode);
    }
}

int PanelWidget::iconPixelSize() const
{
    return m_iconPixelSize;
}

int PanelWidget::currentViewMode() const
{
    return m_currentViewMode;
}

void PanelWidget::refreshAppearance()
{
    applyFontZoom();
    if (m_panelActiveKnown)
    {
        m_panelActiveKnown = false;
        setPanelActive(m_panelActive);
    }
    scheduleBreadcrumbUpdate();
}

void PanelWidget::applyFontZoom()
{
    // Start from the unscaled region font for every preview.
    const auto applyRegion = [this](QAbstractItemView* widget, const QString& region) {
        widget->setProperty("fcManualFont", true);
        widget->setProperty("fcAppearanceRegion", region);
        widget->viewport()->setProperty("fcManualFont", true);
        QFont scaled = fcappearance::effectiveFont(fcappearance::elementRegion(widget, region));
        if (scaled.pixelSize() > 0)
        {
            scaled.setPixelSize(std::max(1, qRound(scaled.pixelSize() * m_fontZoom / 100.0)));
        }
        else if (scaled.pointSizeF() > 0)
        {
            scaled.setPointSizeF(std::max(6.0, scaled.pointSizeF() * m_fontZoom / 100.0));
        }
        widget->setFont(scaled);
        widget->viewport()->setFont(scaled);
        widget->viewport()->update();
    };

    const int sidebarIconPx = std::clamp(qRound(16 * m_fontZoom / 100.0), 16, 64);
    if (m_view != nullptr)
    {
        applyRegion(m_view, QStringLiteral("panels"));
        applyDetailsMetrics(m_view, m_iconSizeUserSet ? m_iconPixelSize : 0, m_fontZoom);
        if (auto* header = m_view->horizontalHeader())
        {
            applyRegion(header, QStringLiteral("header"));
            header->setFixedHeight(header->fontMetrics().height() + 6);
        }
    }
    if (m_listView != nullptr)
    {
        applyRegion(m_listView, QStringLiteral("panels"));
    }
    if (m_treeListView != nullptr)
    {
        applyRegion(m_treeListView, QStringLiteral("tree"));
        m_treeListView->setIconSize(QSize(sidebarIconPx, sidebarIconPx));
    }
    if (m_tree != nullptr)
    {
        applyRegion(m_tree, QStringLiteral("tree"));
        m_tree->setIconSize(QSize(sidebarIconPx, sidebarIconPx));
    }
    if (m_viewModeCombo != nullptr && m_filterButton != nullptr)
    {
        const int headerControlHeight = m_viewModeCombo->sizeHint().height();
        m_viewModeCombo->setFixedHeight(headerControlHeight);
        m_filterButton->setFixedHeight(headerControlHeight);
    }
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_listView)
    {
        applyListMetrics(m_currentViewMode); // List-mode icon size follows zoom
    }
    m_autoFitViewportWidth = -1;
    autoFitColumnsOnFirstLoad(true);
    fitNameColumn();
}

void PanelWidget::setFontZoomPercent(int percent)
{
    const int clamped = std::clamp(percent, 50, 250);
    if (clamped == m_fontZoom)
    {
        return;
    }
    m_fontZoom = clamped;
    // NOTE: deliberately does not write the global view/fontZoom key —
    // per-panel zoom must not contaminate it. MainWindow::setFontZoomAll
    // owns the global key; per-pane callers persist fontZoomPane<N>.
    applyFontZoom();
}

int PanelWidget::fontZoomPercent() const
{
    return m_fontZoom;
}

bool PanelWidget::handleWheelScroll(QWheelEvent* event, QAbstractItemView* view)
{
    // Precise (trackpad) pixel deltas keep Qt's smooth default scrolling.
    if (!event->pixelDelta().isNull() || event->angleDelta().y() == 0)
    {
        return false;
    }
    const double notches = event->angleDelta().y() / 120.0;

    if (view == m_listView && m_currentViewMode == CompactMode)
    {
        // Compact fills columns top-to-bottom, so the wheel moves sideways.
        QScrollBar* bar = m_listView->horizontalScrollBar();
        if (bar == nullptr || bar->maximum() == 0)
        {
            return false;
        }
        const int cellWidth = std::max(1, m_listView->gridSize().width());
        const int stepPx = std::max(2 * cellWidth, m_listView->viewport()->width() / 3);
        bar->setValue(bar->value() - qRound(notches * stepPx));
        return true;
    }

    QScrollBar* bar = view->verticalScrollBar();
    if (bar == nullptr || bar->maximum() == 0)
    {
        return false;
    }
    int cellHeight = 0;
    if (view == m_listView)
    {
        const QSize grid = m_listView->gridSize();
        cellHeight = grid.isValid() && grid.height() > 0 ? grid.height()
                                                          : m_listView->fontMetrics().height() + 8;
    }
    else
    {
        cellHeight = view->fontMetrics().height() + 6;
    }
    // Qt's default wheel step in icon modes moves only a few pixels per
    // notch (scrollbar units are pixels there), which feels extremely slow
    // with large icons. Scroll by whole rows instead: at least three rows
    // or a third of the viewport per notch, like Explorer.
    const int stepPx = std::max(3 * cellHeight, view->viewport()->height() / 3);
    bar->setValue(bar->value() - qRound(notches * stepPx));
    return true;
}

void PanelWidget::setViewMode(int mode)
{
    // A queued type-to-filter burst is applied before the view mode changes
    // so the tree/list switch sees the final filter.
    flushPendingNameFilter();
    mode = std::clamp(mode, static_cast<int>(DetailsMode), static_cast<int>(BranchMode));
    if ((mode == ThumbnailsMode || mode == GalleryMode)
        && !Settings::instance().value(QStringLiteral("behavior/thumbnails"), true).toBool())
    {
        mode = DetailsMode;
    }
    if (mode == PreviewMode)
    {
        // Preview mode was removed from the mode list; persisted sessions
        // carrying 7 coerce to Details (enum slot kept for compatibility).
        mode = DetailsMode;
    }
    const int requested = mode;
    m_currentViewMode = requested;

    const bool enteringFlat = requested == FlatMode || requested == BranchMode;
    if (!enteringFlat && m_flatActive)
    {
        // Leaving Flat via a mode switch lands in the cursor file's
        // directory (selecting the file there). Cursor on ".." (or
        // still at the top on entry) keeps the flat root directory.
        QString flatCursorPath;
        if (m_loadedFlat && !m_flatCursorToTopPending && !m_flatAtTop && m_view != nullptr
            && m_view->currentIndex().isValid()
            && !m_model->isUpRow(m_view->currentIndex().row()))
        {
            flatCursorPath = currentItemPath();
        }
        m_flatActive = false;
        m_flatCursorToTopPending = false;
        m_flatAtTop = false;
        m_flatRoot.clear();
        if (!flatCursorPath.isEmpty())
        {
            const QFileInfo info(flatCursorPath);
            if (info.isDir())
            {
                navigateTo(flatCursorPath);
            }
            else
            {
                // Keep an externally queued pending select (openPathSelecting/
                // /select, target): it takes priority over the flat cursor item.
                if (m_pendingSelectPath.isEmpty())
                {
                    m_pendingSelectPath = flatCursorPath;
                }
                navigateTo(info.absolutePath());
            }
        }
        else if (!m_currentPath.isEmpty() && !isArchivePath())
        {
            loadDirectory(m_currentPath);
        }
    }
    if (enteringFlat && !isArchivePath())
    {
        QString root = m_currentPath;
        if (requested == BranchMode)
        {
            const QStringList selected = selectedPaths();
            if (selected.size() == 1 && QFileInfo(selected.first()).isDir())
            {
                root = QDir::fromNativeSeparators(selected.first());
            }
        }
        const bool rootChanged = m_flatRoot.compare(root, Qt::CaseInsensitive) != 0;
        m_flatActive = true;
        m_flatRoot = root;
        if (!root.isEmpty() && rootChanged)
        {
            if (root == m_currentPath || m_currentPath.isEmpty())
            {
                loadDirectory(root);
            }
            else
            {
                navigateTo(root);
            }
        }
        else if (!root.isEmpty())
        {
            loadDirectory(root);
        }
    }

    const int renderMode = enteringFlat ? DetailsMode : requested;
    if (renderMode == DetailsMode)
    {
        m_viewStack->setCurrentWidget(m_view);
        autoFitColumnsOnFirstLoad(); // no-op after the first successful fit
        fitNameColumn(); // viewport may have a stale width while hidden in the stack
    }
    else if (renderMode == TreeListMode)
    {
        if (m_treeListDirty || m_treeListModel->rootPath() != m_currentPath)
        {
            syncTreeListRoot();
        }
        m_viewStack->setCurrentWidget(m_treeListView);
    }
    else
    {
        m_viewStack->setCurrentWidget(m_listView);
        applyListMetrics(renderMode);
    }

    m_previewPane->setVisible(false); // Preview mode removed; pane stays dormant

    const int comboIndex = m_viewModeCombo->findData(requested);
    if (comboIndex >= 0 && m_viewModeCombo->currentIndex() != comboIndex)
    {
        const QSignalBlocker blocker(m_viewModeCombo);
        m_viewModeCombo->setCurrentIndex(comboIndex);
    }
    if (m_pathEdit != nullptr && !m_currentPath.isEmpty())
    {
        m_pathEdit->setText((win::isVfsPath(m_currentPath) || fc::isVirtualFolderPath(m_currentPath)
                                 || m_currentPath.startsWith(archiveScheme)
                                 ? m_currentPath
                                 : QDir::toNativeSeparators(m_currentPath))
                            + (m_flatActive ? tr("  [Flat: %1]").arg(QDir::toNativeSeparators(m_flatRoot))
                                            : QString{}));
    }
    updateStatusSelection();
    updateEmptyState(); // re-raise/re-align the hint over the new view page

    // A pending select queued before the mode switch (or while the tree list
    // was being populated) gets another chance in the newly active view: a
    // TreeList sync above may have only now made the target row visible.
    const bool loading = m_navInFlight || m_watcher != nullptr
                         || (m_loadDebounceTimer != nullptr && m_loadDebounceTimer->isActive());
    if (!m_pendingSelectPath.isEmpty() && !loading)
    {
        if (!applyPendingSelection())
        {
            schedulePendingSelectionRetry();
        }
    }

    Settings::instance().setValue(QStringLiteral("view/modeV2"), requested);
    Settings::instance().setValue(QStringLiteral("view/mode"), requested); // legacy key mirror
}

void PanelWidget::toggleDirectoryTree()
{
    if (m_tree != nullptr)
    {
        setTreeVisible(!m_tree->isVisible());
    }
}

void PanelWidget::toggleFlatView()
{
    if (isArchivePath() || win::isVfsPath(m_currentPath) || isVirtualFolderPath() || m_currentPath.isEmpty())
    {
        return;
    }
    if (m_flatActive)
    {
        exitFlatToCursorItem();
        return;
    }
    m_modeBeforeFlat = m_currentViewMode;
    m_flatCursorToTopPending = true;
    setViewMode(FlatMode);
}

void PanelWidget::exitFlatToCursorItem()
{
    // setViewMode()'s exiting-Flat branch performs the cursor-item
    // navigation (cursor on ".."/top stays at the flat root).
    const int returnMode =
        (m_modeBeforeFlat == FlatMode || m_modeBeforeFlat == BranchMode) ? DetailsMode : m_modeBeforeFlat;
    setViewMode(returnMode);
}

void PanelWidget::selectFirstEntryRow()
{
    placeCursorOnFirstEntry(true);
}

void PanelWidget::placeCursorOnFirstEntry(bool clearSelection)
{
    // TC initial state after a folder opens: cursor on the first real
    // entry, nothing marked. Cursor movement must never select the row
    // (QAbstractItemView::setCurrentIndex would ClearAndSelect it, which
    // made the first Space press un-mark it instead of marking).
    if (m_view == nullptr || m_model == nullptr || m_view->selectionModel() == nullptr)
    {
        return;
    }
    QItemSelectionModel* selection = m_view->selectionModel();
    if (clearSelection)
    {
        selection->clearSelection();
    }
    if (m_flatActive && m_model->isUpRow(0))
    {
        selection->setCurrentIndex(m_model->index(0, FileTableModel::NameColumn),
                                    QItemSelectionModel::NoUpdate);
        m_view->scrollToTop();
        return;
    }
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
        if (m_model->entryAt(index) != nullptr)
        {
            selection->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
            m_view->scrollToTop();
            return;
        }
    }
}

bool PanelWidget::selectTargetRow(const QString& targetPath, bool clearHiddenFilter)
{
    if (m_viewStack == nullptr || m_view == nullptr || m_model == nullptr)
    {
        return false;
    }
    const QString target = normalizeSelectTarget(targetPath);
    if (target.isEmpty())
    {
        return false;
    }
    // Drop a reveal left over from a previous, different target before
    // searching (this resets the model, so it happens before indexes exist).
    const QString previousReveal = m_model->transientRevealPath();
    if (!previousReveal.isEmpty() && !sameLocationPath(previousReveal, target))
    {
        m_model->setTransientRevealPath(QString{});
    }
    const bool treeListActive = m_treeListView != nullptr && m_treeListModel != nullptr
                                && m_viewStack->currentWidget() == m_treeListView;
    const auto findTreeMatch = [&]() -> QModelIndex {
        if (m_treeListView == nullptr || m_treeListModel == nullptr)
        {
            return {};
        }
        // Tree-list nodes carry their full path; top-level entries of the
        // loaded folder are always present, nested ones after expansion.
        QModelIndex exactMatch;
        QModelIndex looseMatch;
        std::function<void(const QModelIndex&)> searchTree;
        searchTree = [&](const QModelIndex& parent) {
            const int rows = m_treeListModel->rowCount(parent);
            for (int row = 0; row < rows && !exactMatch.isValid(); ++row)
            {
                const QModelIndex index = m_treeListModel->index(row, 0, parent);
                if (!index.isValid())
                {
                    continue;
                }
                const QString candidate =
                    normalizeSelectTarget(m_treeListModel->pathForIndex(index));
                if (!candidate.isEmpty())
                {
                    if (candidate.compare(target, Qt::CaseSensitive) == 0)
                    {
                        exactMatch = index;
                        return;
                    }
                    if (!looseMatch.isValid()
                        && candidate.compare(target, Qt::CaseInsensitive) == 0)
                    {
                        looseMatch = index;
                    }
                }
                searchTree(index);
            }
        };
        searchTree({});
        return exactMatch.isValid() ? exactMatch : looseMatch;
    };
    const auto findFlatMatch = [&]() -> QModelIndex {
        // Match by full path built from the current directory so a pending
        // target from another folder never selects a same-named entry here.
        // Exact case wins; a single case-insensitive match covers Windows
        // path spellings (and /select, targets normalized by the shell). Flat
        // listings store relative names ("sub/file.txt") which joinPath()
        // turns into the absolute target path.
        const bool virtualFolder = isVirtualFolderPath();
        QModelIndex exactMatch;
        QModelIndex looseMatch;
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
            if (m_model->entryAt(index) == nullptr)
            {
                continue;
            }
            const QStringView name = m_model->nameView(index);
            if (name.isEmpty())
            {
                continue;
            }
            const QString candidate = normalizeSelectTarget(
                virtualFolder ? name.toString() : joinPath(m_currentPath, name.toString()));
            if (candidate.isEmpty())
            {
                continue;
            }
            if (candidate.compare(target, Qt::CaseSensitive) == 0)
            {
                exactMatch = index;
                break;
            }
            if (!looseMatch.isValid() && candidate.compare(target, Qt::CaseInsensitive) == 0)
            {
                looseMatch = index;
            }
        }
        return exactMatch.isValid() ? exactMatch : looseMatch;
    };

    if (treeListActive)
    {
        if (m_treeListView->selectionModel() == nullptr)
        {
            return false;
        }
        QModelIndex match = findTreeMatch();
        if (!match.isValid() && clearHiddenFilter && !m_nameFilter.isEmpty() && m_model->hasEntry(target))
        {
            // Hidden by the live name filter: clear it (what Escape does in
            // type-to-filter; Find panel stays in sync) and repopulate the
            // tree from the resulting rows.
            setNameFilter(NameFilter());
            refreshTreeListIfVisible();
            match = findTreeMatch();
        }
        if (!match.isValid() && clearHiddenFilter && m_model->setTransientRevealPath(target))
        {
            // Hidden by a base filter (extension/attribute/hidden): reveal
            // this single entry temporarily, without touching persisted
            // filter settings.
            refreshTreeListIfVisible();
            match = findTreeMatch();
        }
        if (!match.isValid())
        {
            return false;
        }
        QItemSelectionModel* selection = m_treeListView->selectionModel();
        selection->select(match, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        selection->setCurrentIndex(match, QItemSelectionModel::NoUpdate);
        m_treeListView->scrollTo(match, QAbstractItemView::EnsureVisible);
        return true;
    }

    QItemSelectionModel* selection = m_view->selectionModel();
    if (selection == nullptr)
    {
        return false;
    }
    QModelIndex match = findFlatMatch();
    if (!match.isValid() && clearHiddenFilter && !m_nameFilter.isEmpty() && m_model->hasEntry(target))
    {
        setNameFilter(NameFilter());
        match = findFlatMatch();
    }
    if (!match.isValid() && clearHiddenFilter && m_model->setTransientRevealPath(target))
    {
        match = findFlatMatch();
    }
    if (!match.isValid())
    {
        return false;
    }
    selection->select(match, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    selection->setCurrentIndex(match, QItemSelectionModel::NoUpdate);
    QAbstractItemView* activeView = m_view;
    if (m_listView != nullptr && m_viewStack->currentWidget() == m_listView)
    {
        activeView = m_listView;
    }
    activeView->scrollTo(match, QAbstractItemView::EnsureVisible);
    return true;
}

bool PanelWidget::applyPendingSelection()
{
    if (m_pendingSelectPath.isEmpty())
    {
        return false;
    }
    // Keep the pending path until the target row was actually selected: a
    // failed attempt (listing not ready yet, deferred tree populate) retries
    // instead of silently losing the /select, target.
    const QString target = m_pendingSelectPath;
    if (!selectTargetRow(target))
    {
        return false;
    }
    m_pendingSelectPath.clear();
    m_pendingSelectRetryCount = 0;
    if (m_pendingSelectRetryTimer != nullptr)
    {
        m_pendingSelectRetryTimer->stop();
    }
    return true;
}

void PanelWidget::schedulePendingSelectionRetry()
{
    if (m_pendingSelectPath.isEmpty() || m_pendingSelectRetryTimer == nullptr)
    {
        return;
    }
    if (m_pendingSelectRetryTimer->isActive() || m_pendingSelectRetryCount >= 5)
    {
        return;
    }
    m_pendingSelectRetryTimer->start();
}

void PanelWidget::retryPendingSelection()
{
    if (m_pendingSelectPath.isEmpty())
    {
        m_pendingSelectRetryCount = 0;
        return;
    }
    if (m_navInFlight || m_watcher != nullptr
        || (m_loadDebounceTimer != nullptr && m_loadDebounceTimer->isActive()))
    {
        // A read is still in flight: its finish will apply the pending target.
        return;
    }
    if (applyPendingSelection())
    {
        m_pendingSelectRetryCount = 0;
        if (property("fcPanelActive").toBool())
        {
            focusView();
        }
        return;
    }
    ++m_pendingSelectRetryCount;
    if (m_pendingSelectRetryCount < 5)
    {
        m_pendingSelectRetryTimer->start();
    }
}

bool PanelWidget::selectAndFocusPath(const QString& path)
{
    const bool loading = m_navInFlight || m_watcher != nullptr
                         || (m_loadDebounceTimer != nullptr && m_loadDebounceTimer->isActive());
    if (loading)
    {
        return false;
    }
    const QString target = normalizeSelectTarget(path);
    if (target.isEmpty())
    {
        return false;
    }
    if (!selectTargetRow(target))
    {
        return false;
    }
    m_pendingSelectPath.clear();
    m_pendingSelectRetryCount = 0;
    if (m_pendingSelectRetryTimer != nullptr)
    {
        m_pendingSelectRetryTimer->stop();
    }
    focusView();
    return true;
}

void PanelWidget::queueSelectPath(const QString& path)
{
    const QString target = normalizeSelectTarget(path);
    if (target.isEmpty())
    {
        m_pendingSelectPath.clear();
        m_pendingSelectRetryCount = 0;
        if (m_pendingSelectRetryTimer != nullptr)
        {
            m_pendingSelectRetryTimer->stop();
        }
        return;
    }
    m_pendingSelectPath = target;
    m_pendingSelectRetryCount = 0;
    if (m_pendingSelectRetryTimer != nullptr)
    {
        m_pendingSelectRetryTimer->stop();
    }
    // Already loaded on the target folder: apply immediately (opening a file
    // in the folder currently displayed). While a load is in flight or
    // debounced, keep it pending for the load finish.
    const bool loading = m_navInFlight || m_watcher != nullptr
                         || (m_loadDebounceTimer != nullptr && m_loadDebounceTimer->isActive());
    if (!loading)
    {
        if (selectTargetRow(target))
        {
            m_pendingSelectPath.clear();
            return;
        }
        // Not present yet (newly created file, filter, deferred populate):
        // keep the target pending and retry instead of dropping it.
        schedulePendingSelectionRetry();
    }
}

void PanelWidget::selectPathsExact(const QStringList& paths)
{
    if (m_view == nullptr || m_model == nullptr || paths.isEmpty())
    {
        return;
    }
    QItemSelectionModel* selection = m_view->selectionModel();
    if (selection == nullptr)
    {
        return;
    }
    const bool virtualFolder = isVirtualFolderPath();
    QString basePrefix;
    if (!virtualFolder)
    {
        basePrefix = QDir::cleanPath(m_currentPath);
        if (!basePrefix.isEmpty() && !basePrefix.endsWith(u'/'))
        {
            basePrefix += u'/';
        }
    }
    bool first = true;
    bool any = false;
    const auto selectMatch = [&](const QModelIndex& index) {
        const QItemSelectionModel::SelectionFlags flags =
            first ? (QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows)
                  : (QItemSelectionModel::Select | QItemSelectionModel::Rows);
        selection->select(index, flags);
        // No cursor placement here: the caller restores the previous
        // cursor row explicitly (forcing it onto the first match made
        // Space un-mark preserved selections one by one).
        first = false;
        any = true;
    };

    // One-pass fallback lookup, built lazily on the first path that the
    // model's exact index does not resolve. The former per-path linear scan
    // joined and cleaned every row name (O(k*n) allocations on big folders);
    // here a single pass fills the maps once per call. The index is local to
    // this call, so nothing survives a listing change and can never point at
    // a previous directory's rows.
    // exactRows keeps exact-case priority (a case-sensitive share can hold
    // both "readme" and "README"); foldedRows maps the case-insensitive
    // spelling to the first matching row in display order, like the former
    // scan did. Virtual-folder rows are full paths and were always compared
    // case-insensitively, so only the folded map is used there.
    QHash<QString, int> exactRows;
    QHash<QString, int> foldedRows;
    QHash<QString, int> foldedVirtualNames;
    bool indexBuilt = false;
    const auto ensureIndex = [&]() {
        if (indexBuilt)
        {
            return;
        }
        indexBuilt = true;
        const int rows = m_model->rowCount();
        if (virtualFolder)
        {
            foldedVirtualNames.reserve(rows);
            for (int row = 0; row < rows; ++row)
            {
                const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
                if (m_model->entryAt(index) == nullptr)
                {
                    continue;
                }
                const QStringView name = m_model->nameView(index);
                if (name.isEmpty())
                {
                    continue;
                }
                const QString key = name.toString().toCaseFolded();
                if (!foldedVirtualNames.contains(key))
                {
                    foldedVirtualNames.insert(key, row);
                }
            }
            return;
        }
        exactRows.reserve(rows);
        foldedRows.reserve(rows);
        for (int row = 0; row < rows; ++row)
        {
            const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
            if (m_model->entryAt(index) == nullptr)
            {
                continue;
            }
            const QStringView name = m_model->nameView(index);
            if (name.isEmpty())
            {
                continue;
            }
            const QString candidate = QDir::cleanPath(joinPath(m_currentPath, name.toString()));
            if (!exactRows.contains(candidate))
            {
                exactRows.insert(candidate, row);
            }
            const QString folded = candidate.toCaseFolded();
            if (!foldedRows.contains(folded))
            {
                foldedRows.insert(folded, row);
            }
        }
    };
    const auto rowInIndex = [&](const QString& target) -> int {
        ensureIndex();
        if (virtualFolder)
        {
            const auto found = foldedVirtualNames.constFind(target.toCaseFolded());
            return found == foldedVirtualNames.cend() ? -1 : found.value();
        }
        const auto exact = exactRows.constFind(target);
        if (exact != exactRows.cend())
        {
            return exact.value();
        }
        const auto folded = foldedRows.constFind(target.toCaseFolded());
        return folded == foldedRows.cend() ? -1 : folded.value();
    };

    bool useLocalIndex = false;
    for (const QString& path : paths)
    {
        const QString target = QDir::cleanPath(path);
        if (!virtualFolder && !useLocalIndex)
        {
            // O(1) exact path -> row lookup maintained by the model. The model
            // also resolves unambiguous case-insensitive spellings, but that
            // path scans its whole row index; once that (or a miss) happens,
            // the remaining paths use the local index so the model scans at
            // most once per call.
            const int matchRow = m_model->rowForPath(target);
            if (matchRow >= 0)
            {
                const QModelIndex match = m_model->index(matchRow, FileTableModel::NameColumn);
                if (m_model->entryAt(match) != nullptr)
                {
                    const QStringView name = m_model->nameView(match);
                    // Exactness check without building the joined candidate:
                    // the row's exact key is basePrefix + name for local
                    // listings (names with path segments never hit rowForPath
                    // exactly; a false negative only builds the index early).
                    const bool exact = !name.isEmpty()
                                       && target.size() == basePrefix.size() + name.size()
                                       && target.startsWith(basePrefix)
                                       && QStringView(target).mid(basePrefix.size()) == name;
                    selectMatch(match);
                    if (!exact)
                    {
                        useLocalIndex = true;
                    }
                    continue;
                }
            }
            useLocalIndex = true;
        }
        const int row = rowInIndex(target);
        if (row >= 0)
        {
            selectMatch(m_model->index(row, FileTableModel::NameColumn));
        }
    }
    if (any)
    {
        m_view->scrollTo(m_view->currentIndex(), QAbstractItemView::EnsureVisible);
    }
}

bool PanelWidget::selectPaths(const QStringList& paths, bool keepExisting)
{
    if (m_model == nullptr)
    {
        return false;
    }

    QItemSelectionModel* selection = nullptr;
    QList<QModelIndex> matches;
    QHash<QString, QModelIndex> indexedPaths;
    QSet<QString> ambiguousPaths;
    const auto lookupKey = [](const QString& path) {
        const QString normalized = normalizeInput(path);
        // Virtual folder rows carry full paths, so classify each entry rather
        // than the current panel. Archive and VFS names retain their case.
        if (normalized.startsWith(archiveScheme) || win::isVfsPath(normalized)
            || fc::isVirtualFolderPath(normalized))
        {
            return normalized;
        }
#ifdef Q_OS_WIN
        return normalized.toCaseFolded();
#else
        return normalized;
#endif
    };
    const auto addMatch = [&indexedPaths, &ambiguousPaths, &lookupKey](const QString& path,
                                                                       const QModelIndex& index) {
        if (!index.isValid() || path.isEmpty())
        {
            return;
        }
        const QString key = lookupKey(path);
        if (key.isEmpty())
        {
            return;
        }
        const auto existing = indexedPaths.constFind(key);
        if (existing == indexedPaths.cend())
        {
            indexedPaths.insert(key, index);
        }
        else if (existing.value() != index)
        {
            ambiguousPaths.insert(key);
        }
    };

    const bool treeListActive = m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView;
    if (treeListActive)
    {
        if (m_treeListView == nullptr || m_treeListModel == nullptr)
        {
            return false;
        }
        selection = m_treeListView->selectionModel();
        std::function<void(const QModelIndex&)> collectIndexes;
        collectIndexes = [this, &collectIndexes, &addMatch](const QModelIndex& parent) {
            for (int row = 0; row < m_treeListModel->rowCount(parent); ++row)
            {
                const QModelIndex index = m_treeListModel->index(row, 0, parent);
                addMatch(m_treeListModel->pathForIndex(index), index);
                collectIndexes(index);
            }
        };
        collectIndexes({});
    }
    else
    {
        if (m_view == nullptr)
        {
            return false;
        }
        selection = m_view->selectionModel();
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
            if (m_model->entryAt(index) == nullptr)
            {
                continue;
            }
            const QStringView name = m_model->nameView(index);
            if (name.isEmpty())
            {
                continue;
            }
            const QString path = isVirtualFolderPath()
                                     ? name.toString()
                                     : joinPath(m_currentPath, name.toString());
            addMatch(path, index);
        }
    }
    if (selection == nullptr)
    {
        return false;
    }

    for (const QString& path : paths)
    {
        const QString key = lookupKey(path);
        const auto match = indexedPaths.constFind(key);
        if (key.isEmpty() || ambiguousPaths.contains(key) || match == indexedPaths.cend())
        {
            return false;
        }
        matches.append(match.value());
    }

    if (!keepExisting)
    {
        selection->clearSelection();
    }
    for (const QModelIndex& index : std::as_const(matches))
    {
        selection->select(index, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }
    return true;
}

bool PanelWidget::selectPathRow(const QString& path)
{
    // Cursor only (NoUpdate): placing the cursor must not disturb the
    // selection (pending-select after create, reload cursor restore).
    if (m_view == nullptr || m_model == nullptr || m_view->selectionModel() == nullptr)
    {
        return false;
    }
    // Exact full-path lookup first: covers flat listings whose row names are
    // relative ("sub/file.txt") and scheme paths.
    const int indexedRow = m_model->rowForPath(path);
    if (indexedRow >= 0)
    {
        const QModelIndex index = m_model->index(indexedRow, FileTableModel::NameColumn);
        if (m_model->entryAt(index) != nullptr)
        {
            m_view->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
            m_view->scrollTo(index, QAbstractItemView::EnsureVisible);
            return true;
        }
    }
    const QString targetName = QFileInfo(path).fileName();
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
        const Entry* entry = m_model->entryAt(index);
        if (entry == nullptr)
        {
            continue;
        }
        if (m_model->nameView(index).compare(targetName, Qt::CaseInsensitive) == 0)
        {
            m_view->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
            m_view->scrollTo(index, QAbstractItemView::EnsureVisible);
            return true;
        }
    }
    return false;
}

bool PanelWidget::placeCursorOnPath(const QString& path)
{
    const QString target = normalizeSelectTarget(path);
    if (target.isEmpty())
    {
        return false;
    }
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        if (m_treeListView == nullptr || m_treeListModel == nullptr
            || m_treeListView->selectionModel() == nullptr)
        {
            return false;
        }
        QModelIndex exactMatch;
        QModelIndex looseMatch;
        std::function<void(const QModelIndex&)> searchTree;
        searchTree = [&](const QModelIndex& parent) {
            const int rows = m_treeListModel->rowCount(parent);
            for (int row = 0; row < rows && !exactMatch.isValid(); ++row)
            {
                const QModelIndex index = m_treeListModel->index(row, 0, parent);
                if (!index.isValid())
                {
                    continue;
                }
                const QString candidate =
                    normalizeSelectTarget(m_treeListModel->pathForIndex(index));
                if (!candidate.isEmpty())
                {
                    if (candidate.compare(target, Qt::CaseSensitive) == 0)
                    {
                        exactMatch = index;
                        return;
                    }
                    if (!looseMatch.isValid()
                        && candidate.compare(target, Qt::CaseInsensitive) == 0)
                    {
                        looseMatch = index;
                    }
                }
                searchTree(index);
            }
        };
        searchTree({});
        const QModelIndex match = exactMatch.isValid() ? exactMatch : looseMatch;
        if (!match.isValid())
        {
            return false;
        }
        m_treeListView->selectionModel()->setCurrentIndex(match, QItemSelectionModel::NoUpdate);
        m_treeListView->scrollTo(match, QAbstractItemView::EnsureVisible);
        return true;
    }
    return selectPathRow(path);
}

QString PanelWidget::cursorPathForRestore() const
{
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        if (m_treeListView == nullptr)
        {
            return {};
        }
        const QModelIndex current = m_treeListView->currentIndex();
        if (!current.isValid())
        {
            return {};
        }
        const QString path = currentItemPath();
        if (path.isEmpty() || sameLocationPath(QDir::cleanPath(path), QDir::cleanPath(m_currentPath)))
        {
            return {}; // tree-list root represents the directory itself
        }
        return path;
    }
    if (m_view == nullptr || m_model == nullptr || m_view->selectionModel() == nullptr)
    {
        return {};
    }
    // The list view modes share this selection model (and its current index).
    const QModelIndex current = m_view->currentIndex();
    if (!current.isValid() || m_model->isUpRow(current.row()) || m_model->isGroupRow(current.row())
        || m_model->nameView(current).isEmpty())
    {
        return {};
    }
    return currentItemPath();
}

void PanelWidget::restoreSelectionAfterLoad(const QStringList& selectedPaths,
                                            const QString& cursorPath)
{
    const bool treeActive = m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView;
    if (!selectedPaths.isEmpty())
    {
        if (treeActive)
        {
            (void)selectPaths(selectedPaths, false);
        }
        else
        {
            selectPathsExact(selectedPaths);
        }
        if (!cursorPath.isEmpty() && !placeCursorOnPath(cursorPath))
        {
            placeCursorOnFirstEntry(false);
        }
        return;
    }
    if (!cursorPath.isEmpty())
    {
        if (!placeCursorOnPath(cursorPath))
        {
            selectFirstEntryRow();
        }
        return;
    }
    // Fresh folder: TC initial state (cursor on first entry, nothing marked)
    // so the first Space marks immediately.
    selectFirstEntryRow();
}

void PanelWidget::syncModelNameFilterAfterLoad()
{
    if (m_model == nullptr)
    {
        return;
    }
    if (!m_model->transientRevealPath().isEmpty())
    {
        m_model->setTransientRevealPath(QString{});
    }
    // Navigation cleared m_nameFilter without touching the old snapshot; now
    // apply it (usually empty) to the freshly installed listing.
    const NameFilter effective = m_nameFilter.isValid() ? m_nameFilter : NameFilter{};
    if (!(m_model->nameFilter() == effective))
    {
        m_model->setNameFilter(effective);
    }
}

void PanelWidget::enterFlatListing(const QString& rootPath)
{
    m_flatActive = true;
    m_flatRoot = rootPath;
}

void PanelWidget::exitFlatListing()
{
    m_flatActive = false;
    m_flatRoot.clear();
}

void PanelWidget::syncTreeListRoot()
{
    if (m_treeListModel == nullptr)
    {
        return;
    }
    if (m_navInFlight)
    {
        m_treeListDirty = true; // populate when the load finishes
        return;
    }
    m_treeListDirty = false;
    if (isArchivePath() || isVfsPath() || isVirtualFolderPath() || m_flatActive || m_currentPath.isEmpty())
    {
        m_treeListModel->setRoot(m_currentPath, {});
        return;
    }
    QList<TreeListRootEntry> entries;
    for (int row = 0; row < m_model->rowCount(); ++row)
    {
        const QModelIndex index = m_model->index(row, FileTableModel::NameColumn);
        const Entry* entry = m_model->entryAt(index);
        if (entry == nullptr)
        {
            continue; // group header row
        }
        entries.append({m_model->nameView(index).toString(), entry->isDirectory(), entry->times.modified});
    }
    m_treeListModel->setRoot(m_currentPath, entries);
}

void PanelWidget::refreshTreeListIfVisible()
{
    if (m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView)
    {
        syncTreeListRoot();
    }
    else
    {
        m_treeListDirty = true;
    }
}

void PanelWidget::activateTreeIndex(const QModelIndex& index)
{
    const QString path = m_treeListModel->pathForIndex(index);
    if (path.isEmpty())
    {
        return;
    }
    const QFileInfo info(path);
    if (info.isDir())
    {
        navigateTo(path);
        return;
    }
    if (ArchiveProvider::isSupportedArchive(path))
    {
        navigateTo(archiveScheme + path);
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::toNativeSeparators(QDir::cleanPath(path))));
}

void PanelWidget::updatePreviewForIndex(const QModelIndex& index)
{
    if (!m_previewPane->isVisible() || !index.isValid())
    {
        m_previewPane->clearPreview();
        return;
    }
    const Entry* entry = m_model->entryAt(index);
    if (entry == nullptr)
    {
        m_previewPane->clearPreview();
        return;
    }
    m_previewPane->setFilePath(isVirtualFolderPath()
                                   ? m_model->nameView(index).toString()
                                   : joinPath(m_currentPath, m_model->nameView(index).toString()));
}

void PanelWidget::updateStatusSelection()
{
    if (m_statusLabel == nullptr || m_model == nullptr)
    {
        return;
    }
    const bool treeMode = m_viewStack != nullptr && m_viewStack->currentWidget() == m_treeListView;
    quint64 total = 0;
    int selFiles = 0;
    int selDirs = 0;
    int pendingFolders = 0;
    int unavailableFolders = 0; // size walk gave up (sizeUnavailable): not pending, not counted
    if (treeMode)
    {
        const QStringList paths = selectedPaths();
        for (const QString& path : paths)
        {
            const QFileInfo info(path);
            if (info.isDir())
            {
                ++selDirs;
                if (const auto size = m_directorySizes->cachedSize(path))
                {
                    total += *size;
                }
                else if (m_model->isDirectorySizeUnavailable(path))
                {
                    ++unavailableFolders;
                }
                else
                {
                    ++pendingFolders;
                    m_directorySizes->request(path);
                }
            }
            else
            {
                ++selFiles;
                total += static_cast<quint64>(std::max<qint64>(info.size(), 0));
            }
        }
    }
    else
    {
        const QModelIndexList selected = m_view->selectionModel()->selectedRows();
        for (const QModelIndex& index : selected)
        {
            const Entry* entry = m_model->entryAt(index);
            if (entry == nullptr)
            {
                continue; // ".."/group rows are neither files nor dirs
            }
            if (entry->isDirectory())
            {
                ++selDirs;
                const QString path = joinPath(m_currentPath, m_model->nameView(index).toString());
                if (const auto size = m_directorySizes->cachedSize(path))
                {
                    total += *size;
                }
                else if (m_model->isDirectorySizeUnavailable(path))
                {
                    ++unavailableFolders;
                }
                else
                {
                    ++pendingFolders;
                    m_directorySizes->request(path);
                }
            }
            else
            {
                ++selFiles;
                total += entry->size;
            }
        }
    }

    // Totals over the whole listing (files only contribute bytes, like
    // TC; selected folder bytes above may include recursive cached sizes,
    // so the selected KB can exceed the total when a big subdir is marked).
    // The model maintains them while building display rows, so this is O(1)
    // instead of a full row scan on every load/selection change.
    const FileTableModel::ListingTotals totals = m_model->listingTotals();
    const quint64 totalAllBytes = totals.fileBytes;
    const int totalFiles = totals.fileCount;
    const int totalDirs = totals.dirCount;

    const QString flatPrefix =
        m_flatActive ? tr("Flat ▸ %1 — ").arg(QDir::toNativeSeparators(m_flatRoot)) : QString{};
    QString text = flatPrefix
        + tr("%1 / %2 selected · %3 · %4")
              .arg(fc::formatFileSize(total, false, 1),
                   fc::formatFileSize(totalAllBytes, false, 1),
                   fc::formatRatioCount(selFiles, totalFiles, tr("file"), tr("files")),
                   fc::formatRatioCount(selDirs, totalDirs, tr("folder"), tr("folders")));
    if (pendingFolders > 0)
    {
        text += tr(" (computing folder sizes...)");
    }
    else if (unavailableFolders > 0)
    {
        text += tr(" (some folder sizes unavailable)");
    }
    m_statusLabel->setText(text);
}

void PanelWidget::updateEmptyState()
{
    if (m_emptyStateLabel == nullptr || m_viewStack == nullptr || m_model == nullptr)
    {
        return;
    }
    m_emptyStateLabel->setGeometry(m_viewStack->rect());
    const FileTableModel::ListingTotals totals = m_model->listingTotals();
    if (totals.fileCount + totals.dirCount > 0)
    {
        m_emptyStateLabel->hide();
        return;
    }
    const bool filterActive = !m_model->nameFilter().isEmpty()
                              || (m_filterButton != nullptr && m_filterButton->isChecked())
                              || !m_model->filter().isEmpty()
                              || !m_model->extensionFilter().isEmpty()
                              || m_model->attributeRequired() != 0
                              || m_model->attributeForbidden() != 0;
    m_emptyStateLabel->setText(filterActive ? tr("No items match the current filter")
                                            : tr("This folder is empty"));
    m_emptyStateLabel->show();
    m_emptyStateLabel->raise(); // keep above the active view-stack page
}

void PanelWidget::showFilterDialog()
{
    FilterDialog dialog(this);
    const QStringList extensions = m_model->extensionFilter();
    dialog.setExtensionText(extensions.join(QStringLiteral(", ")));
    dialog.setAttributeRequired(m_model->attributeRequired());
    if (dialog.exec() != QDialog::Accepted)
    {
        // The button is checkable and toggles on click; keep its state in
        // sync with the filters actually applied when the dialog is cancelled.
        m_filterButton->setChecked(!m_model->extensionFilter().isEmpty()
                                   || m_model->attributeRequired() != 0);
        return;
    }
    QStringList parsed;
    for (const QString& raw : dialog.extensionText().split(u',', Qt::SkipEmptyParts))
    {
        parsed.append(raw);
    }
    m_model->setExtensionFilter(parsed);
    m_model->setAttributeFilter(dialog.attributeRequired(), 0);
    Settings::instance().setValue(QStringLiteral("view/extFilter"), parsed.join(u','));
    Settings::instance().setValue(QStringLiteral("view/attrFilterRequired"),
                                  static_cast<int>(dialog.attributeRequired()));
    m_filterButton->setChecked(!parsed.isEmpty() || dialog.attributeRequired() != 0);
    updateEmptyState();
}

void PanelWidget::previewCurrent()
{
    const QModelIndex current = m_view->currentIndex();
    if (!current.isValid())
    {
        return;
    }
    const QString path = joinPath(m_currentPath, m_model->nameView(current).toString());
    if (parseArchivePath(m_currentPath).isArchive)
    {
        const Entry* entry = m_model->entryAt(current);
        if (entry != nullptr && !entry->isDirectory())
        {
            openArchiveEntry(path);
        }
        return;
    }
    ExternalPreviewer::preview(QDir::cleanPath(path));
}

void PanelWidget::populateDrives()
{
    // QStorageInfo::mountedVolumes()/isReady() can block for many seconds on
    // a disconnected network share, so the enumeration runs in a worker and
    // only the resulting roots cross back to the GUI thread. A cached list
    // fills the combo immediately while the refresh is in flight.
    const auto applyRoots = [this](const QStringList& roots, bool selectCurrent) {
        const QIcon driveIcon = style()->standardIcon(QStyle::SP_DriveHDIcon);
        m_driveCombo->clear();
        for (const QString& root : roots)
        {
            // TC drive combo caption: the drive letter only ("c:"); the
            // volume name lives in the volume label next to the combo.
            QString itemText = QDir::toNativeSeparators(root);
            if (root.size() >= 2 && root.at(1) == u':')
            {
                itemText = root.left(2).toLower();
            }
            m_driveCombo->addItem(driveIcon, itemText, root);
        }
        if (selectCurrent)
        {
            updateDriveSelection();
        }
    };
    if (!m_driveRoots.isEmpty())
    {
        applyRoots(m_driveRoots, true);
    }
    const quint64 requestId = ++m_driveRequestId;
    auto* watcher = new QFutureWatcher<QStringList>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, requestId, applyRoots] {
        watcher->deleteLater();
        if (requestId != m_driveRequestId)
        {
            return; // superseded by a newer refresh
        }
        m_driveRoots = watcher->result();
        applyRoots(m_driveRoots, true);
    });
    watcher->setFuture(QtConcurrent::run([] { return enumerateDriveRoots(); }));
}

void PanelWidget::restoreViewMode(int mode)
{
    setViewMode(mode);
}

void PanelWidget::refreshDrives()
{
    populateDrives();
    updateDriveSelection();
}

void PanelWidget::showDriveMenu()
{
    if (m_driveRoots.isEmpty())
    {
        // The async enumeration has not finished yet (menu opened right
        // after startup): seed the cache synchronously so the menu is never
        // empty; populateDrives() then applies it and refreshes in the
        // background.
        m_driveRoots = enumerateDriveRoots();
    }
    populateDrives();

    QMenu menu(this);
    const QString currentRoot = m_currentPath.isEmpty() ? QString{} : rootPathOf(m_currentPath);
    for (int index = 0; index < m_driveCombo->count(); ++index)
    {
        const QString root = m_driveCombo->itemData(index).toString();
        QAction* action =
            menu.addAction(m_driveCombo->itemIcon(index), m_driveCombo->itemText(index));
        action->setCheckable(true);
        action->setChecked(root.compare(currentRoot, Qt::CaseInsensitive) == 0);
        connect(action, &QAction::triggered, this, [this, root] { navigateTo(root); });
    }
    if (!menu.actions().isEmpty())
    {
        menu.exec(m_driveCombo->mapToGlobal(QPoint(0, m_driveCombo->height())));
    }
}

void PanelWidget::applyHeaderButtonVisibility()
{
    const bool showNav =
        Settings::instance().value(QLatin1String(settingsKey::behaviorShowNavButtons), true).toBool();
    const bool showRefresh =
        Settings::instance().value(QLatin1String(settingsKey::behaviorShowRefreshButton), true).toBool();
    const bool showTree =
        Settings::instance().value(QLatin1String(settingsKey::behaviorShowTreeButton), true).toBool();
    if (m_backButton != nullptr)
    {
        m_backButton->setVisible(showNav);
    }
    if (m_forwardButton != nullptr)
    {
        m_forwardButton->setVisible(showNav);
    }
    if (m_upButton != nullptr)
    {
        m_upButton->setVisible(showNav);
    }
    if (m_refreshButton != nullptr)
    {
        m_refreshButton->setVisible(showRefresh);
    }
    if (m_treeButton != nullptr)
    {
        m_treeButton->setVisible(showTree);
    }
}

void PanelWidget::updateDriveSelection()
{
    const int index = m_driveCombo->findData(rootPathOf(m_currentPath));
    if (index >= 0)
    {
        const QSignalBlocker blocker(m_driveCombo);
        m_driveCombo->setCurrentIndex(index);
    }
    updateVolumeLabel();
}

void PanelWidget::updateVolumeLabel()
{
    if (m_volumeLabel == nullptr)
    {
        return;
    }
    QString root;
    if (!m_currentPath.isEmpty() && !isArchivePath() && !win::isVfsPath(m_currentPath)
        && !isVirtualFolderPath())
    {
        root = rootPathOf(m_currentPath);
    }
    if (root.isEmpty())
    {
        m_volumeLabel->clear();
        m_volumeLabel->setVisible(false);
        return;
    }
    // QStorageInfo can block for seconds on a disconnected share: serve from
    // the per-volume cache and refresh in the background otherwise. The TTL
    // runs on QElapsedTimer's monotonic clock, so a wall-clock change (user
    // or NTP moving the date backwards) cannot keep the entry "fresh".
    constexpr qint64 cacheTtlMs = 3000;
    if (m_volumeCacheValid && root == m_volumeCacheRoot && m_volumeCacheTimer.isValid()
        && m_volumeCacheTimer.elapsed() < cacheTtlMs)
    {
        m_volumeLabel->setText(m_volumeCacheText);
        m_volumeLabel->setVisible(!m_volumeCacheText.isEmpty());
        return;
    }
    if (!m_volumeCacheValid || root != m_volumeCacheRoot)
    {
        // Never show another volume's free space while the query runs.
        m_volumeLabel->clear();
        m_volumeLabel->setVisible(false);
    }
    if (root == m_volumeRequestRoot)
    {
        return; // a refresh for this volume is already in flight
    }
    m_volumeRequestRoot = root;
    const quint64 requestId = ++m_volumeRequestId;
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, root, requestId] {
        watcher->deleteLater();
        if (requestId == m_volumeRequestId)
        {
            m_volumeRequestRoot.clear();
        }
        if (requestId != m_volumeRequestId || root != rootPathOf(m_currentPath))
        {
            return; // superseded by a newer volume request
        }
        const QString text = watcher->result();
        m_volumeCacheRoot = root;
        m_volumeCacheText = text;
        m_volumeCacheTimer.restart();
        m_volumeCacheValid = true;
        m_volumeLabel->setText(text);
        m_volumeLabel->setVisible(!text.isEmpty());
    });
    watcher->setFuture(QtConcurrent::run([root] {
        const QStorageInfo storage(root);
        if (!storage.isValid() || !storage.isReady() || storage.bytesAvailable() < 0
            || storage.bytesTotal() < 0)
        {
            return QString{};
        }
        const QString driveText =
            root.size() >= 2 && root.at(1) == u':' ? root.left(2).toUpper() : QDir::toNativeSeparators(root);
        return QCoreApplication::translate("PanelWidget", "%1 %2 free")
            .arg(driveText,
                 fc::formatFileSize(static_cast<quint64>(storage.bytesAvailable()), false, 2));
    }));
}

void PanelWidget::showBookmarksMenu()
{
    QMenu menu(this);
    const QStringList bookmarks =
        Settings::instance().value(QLatin1String(settingsKey::navigationBookmarks)).toStringList();
    for (const QString& bookmark : bookmarks)
    {
        QAction* action = menu.addAction(QDir::toNativeSeparators(fc::redactUrlPassword(bookmark)));
        connect(action, &QAction::triggered, this, [this, bookmark] { navigateTo(bookmark); });
    }
    if (!bookmarks.isEmpty())
    {
        menu.addSeparator();
    }
    const QStringList recent =
        Settings::instance().value(QLatin1String(settingsKey::navigationRecent)).toStringList();
    if (!recent.isEmpty())
    {
        QMenu* recentMenu = menu.addMenu(tr("Recent"));
        for (const QString& path : recent)
        {
            QAction* action = recentMenu->addAction(QDir::toNativeSeparators(fc::redactUrlPassword(path)));
            connect(action, &QAction::triggered, this, [this, path] { navigateTo(path); });
        }
        menu.addSeparator();
    }
    QAction* addAction = menu.addAction(tr("Add Current Folder"));
    connect(addAction, &QAction::triggered, this, &PanelWidget::addBookmark);
    auto* manageAction = menu.addAction(tr("Manage Bookmarks..."));
    connect(manageAction, &QAction::triggered, this, [this] {
        BookmarksDialog dialog(
            Settings::instance().value(QLatin1String(settingsKey::navigationBookmarks)).toStringList(), m_currentPath,
            this);
        if (dialog.exec() == QDialog::Accepted)
        {
            Settings::instance().setValue(QLatin1String(settingsKey::navigationBookmarks), dialog.bookmarks());
        }
    });
    menu.exec(m_bookmarksButton->mapToGlobal(QPoint(0, m_bookmarksButton->height())));
}

void PanelWidget::addBookmark()
{
    if (m_currentPath.isEmpty())
    {
        return;
    }
    Settings& settings = Settings::instance();
    const QString storedPath = fc::redactUrlPassword(m_currentPath);
    QStringList bookmarks = settings.value(QLatin1String(settingsKey::navigationBookmarks)).toStringList();
    if (bookmarks.contains(storedPath))
    {
        return;
    }
    bookmarks.append(storedPath);
    settings.setValue(QLatin1String(settingsKey::navigationBookmarks), bookmarks);
}

void PanelWidget::recordRecentDirectory(const QString& path)
{
    Settings& settings = Settings::instance();
    const QString storedPath = fc::redactUrlPassword(path);
    QStringList recent = settings.value(QLatin1String(settingsKey::navigationRecent)).toStringList();
    recent.removeAll(storedPath);
    recent.prepend(storedPath);
    // Total Commander's HistoryLen: how many recent folders are kept.
    const int historyLen =
        std::clamp(Settings::instance().value(QStringLiteral("panels/historyLen"), 20).toInt(), 5, 500);
    while (recent.size() > historyLen)
    {
        recent.removeLast();
    }
    settings.setValue(QLatin1String(settingsKey::navigationRecent), recent);
}

void PanelWidget::recordHistoryEntry(const QString& path)
{
    if (m_historyPos >= 0 && m_history.at(m_historyPos) == path)
    {
        return;
    }
    while (m_history.size() > m_historyPos + 1)
    {
        m_history.removeLast();
    }
    m_history.append(path);
    while (m_history.size() > maxHistoryEntries)
    {
        m_history.removeFirst();
    }
    m_historyPos = m_history.size() - 1;
}

void PanelWidget::updateNavigationButtons()
{
    m_backButton->setEnabled(m_historyPos > 0);
    m_forwardButton->setEnabled(m_historyPos >= 0 && m_historyPos + 1 < m_history.size());
    const bool inArchive = parseArchivePath(m_currentPath).isArchive;
    bool vfsHasParent = false;
    if (win::isVfsPath(m_currentPath))
    {
        const auto [authority, remainder] = win::splitVfsPath(m_currentPath);
        Q_UNUSED(authority);
        vfsHasParent = !remainder.split(u'/', Qt::SkipEmptyParts).isEmpty();
    }
    m_upButton->setEnabled(!m_currentPath.isEmpty() && !isVirtualFolderPath()
                           && (inArchive || vfsHasParent
                               || (!win::isVfsPath(m_currentPath) && !isRootPath(m_currentPath))));
}

void PanelWidget::loadDirectory(const QString& path)
{
    const bool busy = m_watcher != nullptr || m_loadDebounceTimer->isActive();
    if (busy)
    {
        // A read for exactly this path is already in flight (or debounced):
        // cancelling and re-reading the same folder would only reset the
        // listing to an interim state (flash) for no benefit.
        const bool sameAsLoading = !m_loadingPath.isEmpty() && sameLocationPath(path, m_loadingPath);
        const bool sameAsPending = m_loadDebounceTimer->isActive() && !m_pendingLoadPath.isEmpty()
                                   && sameLocationPath(path, m_pendingLoadPath);
        if (sameAsLoading || sameAsPending)
        {
            return;
        }
    }
    const quint64 generation = ++m_loadGeneration;
    m_loadCancelSource.cancel();
    m_loadCancelSource = CancelSource{};
    const CancelToken loadToken = m_loadCancelSource.token();
    if (m_virtualSearchCancel != nullptr)
    {
        // Superseded Smart-Folder search: its worker polls this flag.
        m_virtualSearchCancel->store(true, std::memory_order_relaxed);
        m_virtualSearchCancel.reset();
    }
    if (m_watcher != nullptr)
    {
        // Superseded read: cancelling the future frees a still-queued task and
        // the token above stops a running one (where the read API supports
        // it); the generation check discards whatever it returns.
        if (auto* futureWatcher = qobject_cast<QFutureWatcherBase*>(m_watcher); futureWatcher != nullptr)
        {
            futureWatcher->cancel();
        }
        m_watcher->deleteLater();
        m_watcher = nullptr;
    }
    if (busy)
    {
        // Burst of navigation (held arrows, fast clicks): only the newest
        // path is read once the burst settles. The 60 ms settle means a
        // single navigation is never delayed - it takes this branch only
        // when a read is already running.
        m_loadingPath.clear();
        m_pendingLoadPath = path;
        m_loadDebounceTimer->start();
        return;
    }
    m_loadingPath = path;

    if (path.startsWith(archiveScheme))
    {
        loadArchiveDirectory(path, generation);
        return;
    }

    if (win::isVfsPath(path))
    {
        loadVfsDirectory(path, generation);
        return;
    }

    if (fc::isVirtualFolderPath(path))
    {
        loadVirtualDirectory(path, generation);
        return;
    }

    // Type-erased in the header; the concrete watcher type lives only here.
    auto* watcher = new QFutureWatcher<DirectoryResult>(this);
    m_watcher = watcher;

    const bool flat = m_flatActive && path.compare(m_flatRoot, Qt::CaseInsensitive) == 0;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation, path, flat] {
        if (m_watcher == watcher)
        {
            m_watcher = nullptr;
            m_loadingPath.clear();
        }
        watcher->deleteLater();
        if (generation != m_loadGeneration)
        {
            return;
        }
        const DirectoryResult result = watcher->result();
        if (result)
        {
            m_loadedPath = path;
            m_loadedFlat = flat;
            m_navInFlight = false;
            m_recycledItems.clear();
            // Capture the outgoing selection by path so a reload of
            // the same folder (watcher refresh after creating a file,
            // operation finished, ...) keeps it instead of dropping
            // to whatever row the reset model picks. An explicit
            // pending select (create-file flow) takes precedence.
            // Both the shared details/list selection and the tree-list
            // selection are captured (all view modes, not only the
            // details view).
            const bool hasPendingSelect = !m_pendingSelectPath.isEmpty();
            const bool flatCursorToTop = m_flatCursorToTopPending && !hasPendingSelect;
            const bool restorePrevious = !hasPendingSelect && !flatCursorToTop;
            const QStringList previouslySelected = restorePrevious ? selectedPaths() : QStringList{};
            // Previous cursor row (by path, never the ".." row) so a reload
            // restores the cursor where it was instead of forcing it onto
            // the first preserved-selected row.
            const QString previouslyCursorPath = restorePrevious ? cursorPathForRestore() : QString{};
            // ".." row: always in Flat view (it marks the flat root),
            // otherwise everywhere except at a drive root. The listing is
            // applied atomically: one model reset for all three states.
            m_model->setListing(path, *result, flat || !isRootPath(path));
            m_firstSnapshotLoaded = true;
            m_autoFitViewportWidth = -1; // new content: refit allowed on resize
            // Defer so startup layout (restored window geometry,
            // splitter/dock settlement) reaches its final width first.
            scheduleAutoFitColumns(!m_autoFitApplied);
            syncModelNameFilterAfterLoad();
            refreshTreeListIfVisible();
            updateStatusSelection();
            updateEmptyState();
            updateVolumeLabel(); // free space may have changed on this drive
            const FileTableModel::ListingTotals itemTotals = m_model->listingTotals();
            emit pathChanged(m_currentPath, itemTotals.fileCount + itemTotals.dirCount);

            if (m_tree != nullptr && m_tree->isVisible())
            {
                // Hidden tree: skip the disk read of the ancestor levels; the
                // tree syncs when it becomes visible (setTreeVisible()).
                m_tree->setCurrentPath(m_currentPath);
            }

            if (m_flatCursorToTopPending)
            {
                m_flatCursorToTopPending = false;
                if (m_pendingSelectPath.isEmpty())
                {
                    selectFirstEntryRow();
                    m_flatAtTop = true;
                }
            }
            if (!m_pendingSelectPath.isEmpty())
            {
                if (!applyPendingSelection())
                {
                    // Target not visible/present yet (hidden by a filter or
                    // still syncing): keep it pending and retry instead of
                    // dropping the selection to the first row.
                    schedulePendingSelectionRetry();
                }
            }
            else if (restorePrevious)
            {
                restoreSelectionAfterLoad(previouslySelected, previouslyCursorPath);
            }

            // Re-assert keyboard focus at load finish (transient focus
            // widgets during navigation must not swallow the first key
            // press) and apply any Space pressed while loading.
            if (property("fcPanelActive").toBool())
            {
                focusView();
            }
            applyPendingToggleAfterLoad();

            if (m_watchedPath != m_currentPath)
            {
                if (!m_watchedPath.isEmpty())
                {
                    m_directoryWatcher->removePath(m_watchedPath);
                }
                m_watchedPath = m_currentPath;
            }
            // Re-add a watch dropped externally (e.g. the folder was deleted
            // and recreated while watched); polling covers the gap until the
            // next successful listing.
            if (!m_watchedPath.isEmpty() && !m_directoryWatcher->directories().contains(m_watchedPath))
            {
                m_directoryWatcher->addPath(m_watchedPath);
            }
            m_directoryStamp = supportsDirectoryChangePolling(m_currentPath)
                                   ? win::directoryChangeStamp(m_currentPath)
                                   : 0;
            recordRecentDirectory(m_currentPath);
        }
        else
        {
            m_statusLabel->setText(result.error().message);
            rollbackFailedNavigation();
        }
    });

    if (flat)
    {
        watcher->setFuture(QtConcurrent::run([path, loadToken] { return win::readDirectoryRecursive(path, loadToken); }));
    }
    else
    {
        // The token lets a superseded navigation abandon the FindNextFile
        // loop instead of finishing the whole listing first.
        watcher->setFuture(
            QtConcurrent::run([path, loadToken] { return win::readDirectoryWithCancel(path, loadToken); }));
    }
}

void PanelWidget::loadArchiveDirectory(const QString& path, quint64 generation)
{
    const ArchiveLocation location = parseArchivePath(path);
    if (!location.isArchive)
    {
        m_statusLabel->setText(tr("Invalid archive path: %1").arg(path));
        rollbackFailedNavigation();
        return;
    }

    const std::shared_ptr<ArchiveProvider> cached =
        m_archiveFile == location.archiveFile ? m_archiveProvider : nullptr;
    const QString password = m_archivePasswordForNextOpen;
    m_archivePasswordForNextOpen.clear();

    auto* watcher = new QFutureWatcher<ArchiveResult>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation, path, location, password] {
        if (m_watcher == watcher)
        {
            m_watcher = nullptr;
            m_loadingPath.clear();
        }
        watcher->deleteLater();
        if (generation != m_loadGeneration)
        {
            return;
        }
        const ArchiveResult result = watcher->result();
        if (!result)
        {
            const QString errorText = result.error();
            const bool passwordProblem =
                errorText.contains(QStringLiteral("password"), Qt::CaseInsensitive)
                || errorText.contains(QStringLiteral("passphrase"), Qt::CaseInsensitive)
                || errorText.contains(QStringLiteral("encrypted"), Qt::CaseInsensitive);
            if (password.isEmpty() && passwordProblem)
            {
                if (const std::optional<QString> entered = promptArchivePassword(location.archiveFile, this))
                {
                    m_archivePasswordForNextOpen = *entered;
                    loadDirectory(m_currentPath);
                    return;
                }
            }
            m_statusLabel->setText(errorText);
            rollbackFailedNavigation();
            return;
        }
        if (password.isEmpty() && result->provider != nullptr && result->provider->info().anyEncrypted)
        {
            if (const std::optional<QString> entered = promptArchivePassword(location.archiveFile, this))
            {
                m_archivePasswordForNextOpen = *entered;
                m_archiveProvider.reset();
                m_archiveFile.clear();
                loadDirectory(m_currentPath);
                return;
            }
        }
        m_archiveProvider = result->provider;
        m_archiveFile = location.archiveFile;
        m_loadedPath = path;
        m_navInFlight = false;
        m_recycledItems.clear();

        std::vector<Entry> entries;
        std::vector<char16_t> names;
        entries.reserve(result->entries.size());
        for (const ArchiveEntry& child : result->entries)
        {
            const QString childName = child.path.section(u'/', -1);
            Entry entry;
            entry.nameOffset = static_cast<std::uint32_t>(names.size());
            entry.nameLength = static_cast<std::uint16_t>(childName.size());
            entry.size = child.isDirectory ? 0 : child.size;
            entry.times.modified = child.modifiedTicks;
            entry.kind = child.isDirectory ? EntryKind::Directory : EntryKind::File;
            names.insert(names.end(), childName.utf16(), childName.utf16() + childName.size());
            entries.push_back(entry);
        }

        const bool hasPendingSelect = !m_pendingSelectPath.isEmpty();
        const QStringList previouslySelected = hasPendingSelect ? QStringList{} : selectedPaths();
        const QString previouslyCursorPath = hasPendingSelect ? QString{} : cursorPathForRestore();
        m_model->setListing(path,
                            std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names)),
                            false);
        m_firstSnapshotLoaded = true;
        m_autoFitViewportWidth = -1;
        scheduleAutoFitColumns(!m_autoFitApplied);
        syncModelNameFilterAfterLoad();
        refreshTreeListIfVisible();
        updateStatusSelection();
        updateEmptyState();
        const FileTableModel::ListingTotals itemTotals = m_model->listingTotals();
        emit pathChanged(path, itemTotals.fileCount + itemTotals.dirCount);
        // Pending select (Explorer/CLI launch) wins over the initial cursor.
        if (!m_pendingSelectPath.isEmpty())
        {
            if (!applyPendingSelection())
            {
                schedulePendingSelectionRetry();
            }
        }
        else
        {
            restoreSelectionAfterLoad(previouslySelected, previouslyCursorPath);
        }
        if (property("fcPanelActive").toBool())
        {
            focusView();
        }
        applyPendingToggleAfterLoad();
    });

    watcher->setFuture(QtConcurrent::run([location, cached, password]() -> ArchiveResult {
        std::shared_ptr<ArchiveProvider> provider = cached;
        if (provider == nullptr)
        {
            auto opened = ArchiveProvider::open(location.archiveFile, password);
            if (!opened)
            {
                return std::unexpected(opened.error());
            }
            provider = *opened;
        }
        return ArchiveListing{provider, provider->list(location.inner)};
    }));
}

void PanelWidget::loadVfsDirectory(const QString& path, quint64 generation)
{
    const auto [authority, remainder] = win::splitVfsPath(path);
    const QString scheme = win::vfsSchemeOf(path);
    const bool needsCredentials = scheme == QStringLiteral("ftp") || scheme == QStringLiteral("ftps")
                                  || scheme == QStringLiteral("sftp") || scheme == QStringLiteral("webdav")
                                  || scheme == QStringLiteral("webdavs");

    const std::shared_ptr<win::VfsProvider> cached =
        m_vfsAuthority == authority ? m_vfsProvider : nullptr;

    // Credentials are resolved on the UI thread (dialog), never inside the
    // worker that opens the provider.
    std::optional<win::VfsCredentials> credentials;
    if (needsCredentials && cached == nullptr)
    {
        credentials = promptVfsCredentials(authority, this);
        if (!credentials)
        {
            m_statusLabel->setText(tr("Login cancelled"));
            rollbackFailedNavigation();
            return;
        }
    }

    auto* watcher = new QFutureWatcher<VfsResult>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, generation, path, authority] {
                if (m_watcher == watcher)
                {
                    m_watcher = nullptr;
                    m_loadingPath.clear();
                }
                watcher->deleteLater();
                if (generation != m_loadGeneration)
                {
                    return;
                }
                const VfsResult result = watcher->result();
                if (!result)
                {
                    m_statusLabel->setText(result.error());
                    rollbackFailedNavigation();
                    return;
                }
                m_vfsProvider = result->provider;
                m_vfsAuthority = authority;
                m_loadedPath = path;
                m_navInFlight = false;
                m_recycledItems.clear();

                std::vector<Entry> entries;
                std::vector<char16_t> names;
                entries.reserve(result->entries.size());
                for (const win::VfsEntryInfo& child : result->entries)
                {
                    Entry entry;
                    entry.nameOffset = static_cast<std::uint32_t>(names.size());
                    entry.nameLength = static_cast<std::uint16_t>(child.name.size());
                    entry.size = child.isDirectory ? 0 : child.size;
                    entry.times.modified = child.modifiedTicks;
                    entry.attributes = child.attributes;
                    entry.kind = child.isDirectory ? EntryKind::Directory : EntryKind::File;
                    names.insert(names.end(), child.name.utf16(),
                                 child.name.utf16() + child.name.size());
                    entries.push_back(entry);
                }

                const bool hasPendingSelect = !m_pendingSelectPath.isEmpty();
                const QStringList previouslySelected =
                    hasPendingSelect ? QStringList{} : selectedPaths();
                const QString previouslyCursorPath =
                    hasPendingSelect ? QString{} : cursorPathForRestore();
                m_model->setListing(
                    path, std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names)), false);
                m_firstSnapshotLoaded = true;
                m_autoFitViewportWidth = -1;
                scheduleAutoFitColumns(!m_autoFitApplied);
                syncModelNameFilterAfterLoad();
                refreshTreeListIfVisible();
                updateStatusSelection();
                updateEmptyState();
                const FileTableModel::ListingTotals itemTotals = m_model->listingTotals();
                emit pathChanged(path, itemTotals.fileCount + itemTotals.dirCount);
                // Pending select (Explorer/CLI launch) wins over the initial cursor.
                if (!m_pendingSelectPath.isEmpty())
                {
                    if (!applyPendingSelection())
                    {
                        schedulePendingSelectionRetry();
                    }
                }
                else
                {
                    restoreSelectionAfterLoad(previouslySelected, previouslyCursorPath);
                }
                if (property("fcPanelActive").toBool())
                {
                    focusView();
                }
                applyPendingToggleAfterLoad();
            });

    watcher->setFuture(QtConcurrent::run(
        [path, remainder, credentials, cached, authority]() -> VfsResult {
            std::shared_ptr<win::VfsProvider> provider = cached;
            if (provider == nullptr)
            {
                auto opened = win::openVfsProvider(
                    path, [credentials](const QString&) { return credentials; });
                if (!opened)
                {
                    return std::unexpected(opened.error());
                }
                provider = std::shared_ptr<win::VfsProvider>(std::move(*opened));
            }
            Q_UNUSED(authority);
            auto listed = provider->listDirectory(remainder);
            if (!listed)
            {
                return std::unexpected(listed.error());
            }
            return VfsListing{provider, std::move(*listed)};
        }));
}

void PanelWidget::loadVirtualDirectory(const QString& path, quint64 generation)
{
    VirtualFolderKind kind;
    QString name;
    if (!parseVirtualFolderPath(path, kind, name))
    {
        m_statusLabel->setText(tr("Invalid virtual folder path: %1").arg(path));
        rollbackFailedNavigation();
        return;
    }

    // Resolve the definition on the UI thread; the worker only carries
    // plain data (query or path list) across.
    std::optional<SearchQuery> query;
    QStringList collectionPaths;
    if (kind == VirtualFolderKind::SmartFolder)
    {
        const std::optional<SmartFolderDef> definition = findSmartFolder(name);
        if (!definition)
        {
            m_statusLabel->setText(tr("Smart Folder not found: %1").arg(name));
            rollbackFailedNavigation();
            return;
        }
        query = definition->query;
    }
    else if (kind == VirtualFolderKind::Collection)
    {
        const std::optional<FileCollectionDef> definition = findCollection(name);
        if (!definition)
        {
            m_statusLabel->setText(tr("Collection not found: %1").arg(name));
            rollbackFailedNavigation();
            return;
        }
        collectionPaths = definition->paths;
    }

    auto* watcher = new QFutureWatcher<VirtualListing>(this);
    m_watcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation, path] {
        if (m_watcher == watcher)
        {
            m_watcher = nullptr;
            m_loadingPath.clear();
        }
        watcher->deleteLater();
        if (generation != m_loadGeneration)
        {
            return;
        }
        const VirtualListing listing = watcher->result();
        if (!listing.error.isEmpty())
        {
            m_statusLabel->setText(listing.error);
            rollbackFailedNavigation();
            return;
        }

        std::vector<Entry> entries;
        std::vector<char16_t> names;
        entries.reserve(listing.records.size());
        for (const VirtualRecord& record : listing.records)
        {
            Entry entry;
            entry.nameOffset = static_cast<std::uint32_t>(names.size());
            entry.nameLength = static_cast<std::uint16_t>(record.path.size());
            entry.size = record.isDirectory ? 0 : static_cast<std::uint64_t>(std::max<qint64>(record.size, 0));
            entry.times.modified = record.modifiedTicks;
            entry.kind = record.isDirectory ? EntryKind::Directory : EntryKind::File;
            names.insert(names.end(), record.path.utf16(), record.path.utf16() + record.path.size());
            entries.push_back(entry);
        }

        m_loadedPath = path;
        m_navInFlight = false;
        // Remember the recyclebin:// shell items before the model takes the
        // listing: selectedRecycledItems() maps selected rows back to them.
        m_recycledItems = isRecycleBinFolderPath(path) ? listing.recycledItems : QList<win::RecycledItem>{};
        const bool hasPendingSelect = !m_pendingSelectPath.isEmpty();
        const QStringList previouslySelected = hasPendingSelect ? QStringList{} : selectedPaths();
        const QString previouslyCursorPath = hasPendingSelect ? QString{} : cursorPathForRestore();
        m_model->setListing(path,
                            std::make_shared<const DirectorySnapshot>(std::move(entries), std::move(names)),
                            false);
        m_firstSnapshotLoaded = true;
        m_autoFitViewportWidth = -1;
        scheduleAutoFitColumns(!m_autoFitApplied);
        syncModelNameFilterAfterLoad();
        refreshTreeListIfVisible();
        updateStatusSelection();
        updateEmptyState();
        const FileTableModel::ListingTotals itemTotals = m_model->listingTotals();
        emit pathChanged(path, itemTotals.fileCount + itemTotals.dirCount);
        // Pending select (Explorer/CLI launch) wins over the initial cursor.
        if (!m_pendingSelectPath.isEmpty())
        {
            if (!applyPendingSelection())
            {
                schedulePendingSelectionRetry();
            }
        }
        else
        {
            restoreSelectionAfterLoad(previouslySelected, previouslyCursorPath);
        }
        if (property("fcPanelActive").toBool())
        {
            focusView();
        }
        applyPendingToggleAfterLoad();
        if (listing.missingCount > 0)
        {
            m_statusLabel->setText(tr("%1 item(s) no longer exist").arg(listing.missingCount));
        }
    });

    // runSearchSync polls this flag, so a superseded Smart-Folder load stops
    // scanning instead of holding a pool thread until the tree is walked.
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    m_virtualSearchCancel = cancelled;
    watcher->setFuture(QtConcurrent::run([query, collectionPaths, cancelled, kind]() -> VirtualListing {
        VirtualListing listing;
        const auto ticksOf = [](const QFileInfo& info) -> qint64 {
            return (info.lastModified().toUTC().toMSecsSinceEpoch() + 11644473600000LL) * 10000LL;
        };
        if (kind == VirtualFolderKind::RecycleBin)
        {
            const auto items = win::listRecycleBinItems();
            if (!items)
            {
                listing.error = items.error().message;
                return listing;
            }
            for (const win::RecycledItem& item : *items)
            {
                const qint64 deletedTicks =
                    item.dateDeleted.isValid()
                        ? (item.dateDeleted.toUTC().toMSecsSinceEpoch() + 11644473600000LL) * 10000LL
                        : 0;
                listing.records.append(VirtualRecord{
                    QDir::cleanPath(QDir::fromNativeSeparators(item.originalPath)),
                    static_cast<qint64>(item.size), deletedTicks, item.isDirectory});
                listing.recycledItems.append(item);
            }
            return listing;
        }
        if (query)
        {
            for (const SearchMatchRecord& match : SearchEngine::runSearchSync(*query, cancelled.get()))
            {
                const QFileInfo info(match.path);
                listing.records.append(VirtualRecord{QDir::fromNativeSeparators(match.path), match.size,
                                                     match.modifiedTicks, info.isDir()});
            }
        }
        else
        {
            for (const QString& storedPath : collectionPaths)
            {
                if (cancelled->load(std::memory_order_relaxed))
                {
                    break; // superseded; the generation check discards this
                }
                const QFileInfo info(storedPath);
                if (!info.exists())
                {
                    ++listing.missingCount;
                    continue;
                }
                const bool isDir = info.isDir();
                listing.records.append(VirtualRecord{
                    QDir::fromNativeSeparators(QDir::cleanPath(storedPath)),
                    isDir ? 0 : info.size(), ticksOf(info), isDir});
            }
        }
        return listing;
    }));
}

void PanelWidget::openVfsEntry(const QString& virtualPath)
{
    const auto [authority, remainder] = win::splitVfsPath(virtualPath);
    std::shared_ptr<win::VfsProvider> provider =
        m_vfsAuthority == authority ? m_vfsProvider : nullptr;
    if (provider == nullptr)
    {
        m_statusLabel->setText(tr("Not connected to %1").arg(authority));
        return;
    }

    auto* watcher = new QFutureWatcher<std::expected<QByteArray, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, remainder] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (!result)
        {
            m_statusLabel->setText(result.error());
            return;
        }
        if (!m_vfsTempDir || !m_vfsTempDir->isValid())
        {
            // Exe-local temp (portable policy): never the system temp dir.
            const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
            QDir().mkpath(tempBase);
            m_vfsTempDir = std::make_unique<QTemporaryDir>(QDir(tempBase).filePath(
                QStringLiteral("fc-vfs-preview-XXXXXX")));
        }
        if (!m_vfsTempDir->isValid())
        {
            return;
        }
        QString fileName = remainder.section(u'/', -1);
        fileName.replace(u'/', u'_').replace(u'\\', u'_').replace(u':', u'_');
        if (fileName.isEmpty())
        {
            fileName = QStringLiteral("file");
        }
        const QString tempPath = joinPath(m_vfsTempDir->path(),
                                          QStringLiteral("%1_%2").arg(++m_vfsTempCounter).arg(fileName));
        QFile file(tempPath);
        if (!file.open(QIODevice::WriteOnly))
        {
            return;
        }
        file.write(*result);
        file.close();

        auto* viewer = new ViewerWindow(tempPath, window());
        viewer->show();
    });
    watcher->setFuture(QtConcurrent::run([provider, remainder]() -> std::expected<QByteArray, QString> {
        return provider->readFile(remainder);
    }));
}

void PanelWidget::openArchiveEntry(const QString& virtualPath)
{
    const ArchiveLocation location = parseArchivePath(virtualPath);
    if (!location.isArchive || m_archiveProvider == nullptr)
    {
        return;
    }
    const std::shared_ptr<ArchiveProvider> provider = m_archiveProvider;
    const QString innerPath = location.inner;

    auto* watcher = new QFutureWatcher<std::expected<QByteArray, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, innerPath] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (!result)
        {
            m_statusLabel->setText(result.error());
            return;
        }
        if (!m_archiveTempDir || !m_archiveTempDir->isValid())
        {
            const QString tempBase = QDir(Settings::dataDirectory()).filePath(QStringLiteral("temp"));
            QDir().mkpath(tempBase);
            m_archiveTempDir = std::make_unique<QTemporaryDir>(QDir(tempBase).filePath(
                QStringLiteral("fc-archive-preview-XXXXXX")));
        }
        if (!m_archiveTempDir->isValid())
        {
            return;
        }
        const QString fileName = QFileInfo(innerPath).fileName();
        const QString tempPath = joinPath(m_archiveTempDir->path(),
                                          QStringLiteral("%1_%2").arg(++m_archiveTempCounter).arg(fileName));
        QFile file(tempPath);
        if (!file.open(QIODevice::WriteOnly))
        {
            return;
        }
        file.write(*result);
        file.close();

        auto* viewer = new ViewerWindow(tempPath, window());
        viewer->show();
    });
    watcher->setFuture(QtConcurrent::run([provider, innerPath]() -> std::expected<QByteArray, QString> {
        return provider->readFile(innerPath);
    }));
}

void PanelWidget::activateIndex(const QModelIndex& index)
{
    if (m_model->isUpRow(index.row()))
    {
        if (m_flatActive)
        {
            toggleFlatView(); // exit Flat at its root (directory unchanged)
        }
        else
        {
            navigateTo(parentOfCurrentPath());
        }
        return;
    }
    const Entry* entry = m_model->entryAt(index);
    if (entry == nullptr)
    {
        return;
    }
    // Hash cell double-click/Enter on a local file copies the digest instead
    // of opening the file. Folders, archives, VFS and virtual folders keep
    // their usual activation below.
    if (index.column() == FileTableModel::HashColumn && !entry->isDirectory() && !isArchivePath()
        && !win::isVfsPath(m_currentPath) && !isVirtualFolderPath())
    {
        copyHashForIndex(index);
        return;
    }
    const QString name = m_model->nameView(index).toString();
    if (isRecycleBinFolderPath(m_currentPath))
    {
        // Recycle Bin entries are named by their original (deleted) path;
        // there is no live file to open or folder to enter.
        return;
    }
    // Virtual-folder entries carry their full local path as the entry name.
    const QString path = isVirtualFolderPath() ? name : joinPath(m_currentPath, name);
    if (entry->isDirectory())
    {
        navigateTo(path);
        return;
    }
    if (isVfsPath())
    {
        // WFX plugins get the first chance to hand an entry to the OS
        // (FsExecuteFile): the remote path is passed without the
        // scheme/authority prefix and the window handle gives the plugin a
        // parent. False with an empty error (FS_EXEC_YOURSELF) falls through
        // to the ordinary download/open path; other VFS schemes never call
        // execute (their default implementation reports "not supported").
        if (win::vfsSchemeOf(path) == QStringLiteral("wfx"))
        {
            if (std::shared_ptr<win::VfsProvider> provider = currentVfsProvider())
            {
                auto [authority, remainder] = win::splitVfsPath(path);
                Q_UNUSED(authority);
                void* hwnd = nullptr;
                if (QWidget* topWindow = window())
                {
                    hwnd = reinterpret_cast<void*>(topWindow->winId());
                }
                QString error;
                if (provider->execute(remainder, QStringLiteral("open"), hwnd, &error))
                {
                    // The plugin may have changed the remote contents:
                    // re-list shortly so the panel reflects the result.
                    QTimer::singleShot(100, this, [this] { refresh(); });
                    return;
                }
                if (!error.isEmpty())
                {
                    m_statusLabel->setText(error);
                    return;
                }
            }
        }
        openVfsEntry(path);
        return;
    }
    if (ArchiveProvider::isSupportedArchive(path))
    {
        navigateTo(archiveScheme + path);
        return;
    }
    if (parseArchivePath(m_currentPath).isArchive)
    {
        openArchiveEntry(path);
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::toNativeSeparators(QDir::cleanPath(path))));
}

bool PanelWidget::copyHashForIndex(const QModelIndex& index)
{
    if (m_model == nullptr || m_entryInfos == nullptr || !index.isValid())
    {
        return false;
    }
    // Same key the model uses for its Hash column lookups.
    const QString path = joinPath(m_model->directory(), m_model->nameView(index).toString());
    const auto cached = m_entryInfos->cachedHash(path);
    if (cached && !cached->isEmpty())
    {
        QGuiApplication::clipboard()->setText(*cached);
        m_statusLabel->setText(tr("Hash copied"));
        return true;
    }
    if (cached || !QFileInfo(path).isFile())
    {
        // A cached failure (empty digest) or a non-regular file: there is
        // nothing to compute, so a pending wait would never finish.
        m_statusLabel->setText(tr("Hash unavailable"));
        return true;
    }
    m_pendingHashPath = path;
    m_entryInfos->requestHash(path);
    m_statusLabel->setText(tr("Computing hash…"));
    return true;
}

void PanelWidget::onHashReady(const QString& path)
{
    if (m_pendingHashPath.isEmpty() || path != m_pendingHashPath)
    {
        return;
    }
    m_pendingHashPath.clear();
    const auto hash = m_entryInfos->cachedHash(path);
    if (!hash || hash->isEmpty())
    {
        // Hashing failed: leave the clipboard untouched.
        m_statusLabel->setText(tr("Hash unavailable"));
        return;
    }
    QGuiApplication::clipboard()->setText(*hash);
    m_statusLabel->setText(tr("Hash copied"));
}

} // namespace fc
