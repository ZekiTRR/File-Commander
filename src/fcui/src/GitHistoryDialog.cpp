#include "fcui/GitHistoryDialog.h"

#include "fccore/Settings.h"

#include <QDir>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSlider>
#include <QSplitter>
#include <QStandardPaths>
#include <QStyle>
#include <QTableView>
#include <QVBoxLayout>
#include <QVariant>

#include <algorithm>
#include <memory>
#include <utility>

namespace fc {
namespace {

// Field/record separators for the git log format below: %x1f (unit separator)
// between fields, %x1e (record separator) after each commit. Neither can
// occur in a hash, author name or date, and %s/%D never contain them either.
constexpr QChar fieldSeparator = QChar(0x1f);
constexpr QChar recordSeparator = QChar(0x1e);
constexpr int maxCommits = 5000;
constexpr int baseLaneWidth = 18; // lane width at 100% graph zoom
constexpr int minGraphZoomPercent = 50;
constexpr int maxGraphZoomPercent = 200;
constexpr int defaultGraphZoomPercent = 100;
constexpr int graphPadding = 6;
constexpr int maxGraphColumnWidth = 640;
// Default interactive column widths by GitHistoryModel::Column (graph: 0,
// recomputed from the lane count and zoom instead).
constexpr int defaultColumnWidths[] = {0, 90, 170, 160, 420, 220};
constexpr int defaultColumnWidthCount =
    static_cast<int>(sizeof(defaultColumnWidths) / sizeof(defaultColumnWidths[0]));
static_assert(defaultColumnWidthCount == GitHistoryModel::ColumnCount,
              "defaultColumnWidths must have one entry per column");

QString formatDate(const QDateTime& date)
{
    if (!date.isValid())
    {
        return {};
    }
    return QLocale().toString(date.toLocalTime(), QLocale::ShortFormat);
}

QString shortHash(const QString& hash)
{
    return hash.left(8);
}

// Fixed 10-entry palette indexed by GitGraphRow lane color indices (see
// GitGraphLayout.h). Indices outside the palette range wrap modulo its size.
QColor laneColor(int colorIndex)
{
    static const QColor palette[] = {
        QColor(QStringLiteral("#e53935")), // red
        QColor(QStringLiteral("#1e88e5")), // blue
        QColor(QStringLiteral("#43a047")), // green
        QColor(QStringLiteral("#fb8c00")), // orange
        QColor(QStringLiteral("#8e24aa")), // purple
        QColor(QStringLiteral("#00897b")), // teal
        QColor(QStringLiteral("#6d4c41")), // brown
        QColor(QStringLiteral("#c2185b")), // pink
        QColor(QStringLiteral("#3949ab")), // indigo
        QColor(QStringLiteral("#9e9d24")), // olive
    };
    constexpr int count = static_cast<int>(sizeof(palette) / sizeof(palette[0]));
    static_assert(count == gitGraphLaneColorCount, "palette must match gitGraphLaneColorCount");
    const int index = ((colorIndex % count) + count) % count;
    return palette[index];
}

// Color for one lane of a row: the palette index recorded for it, or (for
// rows built without parallel color lists) the lane/column index itself.
QColor laneColorFor(const QList<int>& colors, qsizetype position, int fallbackLane)
{
    if (position >= 0 && position < colors.size())
    {
        const int colorIndex = colors.at(position);
        if (colorIndex >= 0 && colorIndex < gitGraphLaneColorCount)
        {
            return laneColor(colorIndex);
        }
    }
    return laneColor(fallbackLane);
}

QColor laneColorForRow(int colorIndex, int fallbackLane)
{
    return colorIndex >= 0 && colorIndex < gitGraphLaneColorCount ? laneColor(colorIndex)
                                                                  : laneColor(fallbackLane);
}

int lanePixelWidthForZoom(int zoomPercent)
{
    const int percent = std::clamp(zoomPercent, minGraphZoomPercent, maxGraphZoomPercent);
    return std::max(8, (baseLaneWidth * percent + 50) / 100);
}

int graphColumnWidthFor(int laneCount, int lanePixelWidth)
{
    const int lanes = std::max(1, laneCount);
    const int width = lanes * std::max(8, lanePixelWidth) + 2 * graphPadding;
    return std::min(maxGraphColumnWidth, std::max(36, width));
}

// Reads persisted column widths. Primary format is a QVariantList of ints
// (as written by saveColumnWidths); a single comma-separated string (which
// is how QSettings' INI format may surface a list) is accepted as well.
// Entry positions are preserved (unparseable entries become 0) so a
// malformed entry cannot shift the remaining columns; callers skip
// non-positive widths.
QList<int> parsePersistedWidths(const QVariant& stored)
{
    QList<int> widths;
    const auto appendText = [&widths](const QString& text) {
        const QStringList parts = text.split(u',', Qt::KeepEmptyParts);
        widths.clear();
        widths.reserve(parts.size());
        for (const QString& part : parts)
        {
            widths.append(part.trimmed().toInt());
        }
    };

    const QVariantList list = stored.toList();
    widths.reserve(list.size());
    for (const QVariant& entry : list)
    {
        widths.append(entry.toInt());
    }
    if (widths.size() == 1 && list.first().toString().contains(u','))
    {
        appendText(list.first().toString());
    }
    else if (widths.isEmpty())
    {
        const QString text = stored.toString();
        if (text.contains(u','))
        {
            appendText(text);
        }
    }
    return widths;
}

QList<GitCommitRecord> parseLogOutput(const QString& output)
{
    QList<GitCommitRecord> commits;
    const QStringList records = output.split(recordSeparator);
    commits.reserve(records.size());
    for (const QString& rawRecord : records)
    {
        const QString record = rawRecord.trimmed();
        if (record.isEmpty())
        {
            continue;
        }
        const QStringList fields = record.split(fieldSeparator);
        if (fields.size() != 6)
        {
            continue; // malformed record; skip rather than fail the whole view
        }
        GitCommitRecord commit;
        commit.hash = fields.at(0).trimmed();
        if (commit.hash.isEmpty())
        {
            continue;
        }
        commit.parents = fields.at(1).split(' ', Qt::SkipEmptyParts);
        commit.author = fields.at(2);
        const QString dateText = fields.at(3).trimmed();
        commit.date = QDateTime::fromString(dateText, Qt::ISODate);
        if (!commit.date.isValid())
        {
            commit.date = QDateTime::fromString(dateText, Qt::ISODateWithMs);
        }
        commit.subject = fields.at(4);
        commit.decorations = fields.at(5);
        commits.append(commit);
    }
    return commits;
}

} // namespace

GitHistoryModel::GitHistoryModel(QObject* parent)
    : QAbstractTableModel(parent)
{
}

int GitHistoryModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_filtered.size());
}

int GitHistoryModel::columnCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant GitHistoryModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid())
    {
        return {};
    }
    const GitCommitRecord* commit = commitAt(index.row());
    if (commit == nullptr)
    {
        return {};
    }

    if (role == Qt::DisplayRole)
    {
        switch (index.column())
        {
        case GraphColumn:
            return {}; // painted by GitGraphDelegate
        case HashColumn:
            return shortHash(commit->hash);
        case AuthorColumn:
            return commit->author;
        case DateColumn:
            return formatDate(commit->date);
        case SubjectColumn:
            return commit->subject;
        case RefsColumn:
            return commit->decorations;
        default:
            return {};
        }
    }
    if (role == Qt::ToolTipRole)
    {
        switch (index.column())
        {
        case HashColumn:
            return commit->hash;
        case AuthorColumn:
            return commit->author;
        case SubjectColumn:
            return commit->subject;
        case RefsColumn:
            return commit->decorations;
        case GraphColumn:
            return commit->hash;
        default:
            return {};
        }
    }
    if (role == Qt::FontRole && index.column() == HashColumn)
    {
        return QFontDatabase::systemFont(QFontDatabase::FixedFont);
    }
    if (role == Qt::UserRole)
    {
        return commit->hash;
    }
    return {};
}

QVariant GitHistoryModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
    {
        return QAbstractTableModel::headerData(section, orientation, role);
    }
    switch (section)
    {
    case GraphColumn:
        return tr("Graph");
    case HashColumn:
        return tr("Commit");
    case AuthorColumn:
        return tr("Author");
    case DateColumn:
        return tr("Date");
    case SubjectColumn:
        return tr("Subject");
    case RefsColumn:
        return tr("Refs");
    default:
        return {};
    }
}

void GitHistoryModel::setCommits(QList<GitCommitRecord> commits, QList<GitGraphRow> graph)
{
    beginResetModel();
    m_commits = std::move(commits);
    m_graph = std::move(graph);
    m_laneCount = gitGraphWidth(m_graph);
    rebuildFilter();
    endResetModel();
}

void GitHistoryModel::setFilterText(const QString& text)
{
    const QString needle = text.trimmed();
    if (needle == m_filterText)
    {
        return;
    }
    beginResetModel();
    m_filterText = needle;
    rebuildFilter();
    endResetModel();
}

const GitCommitRecord* GitHistoryModel::commitAt(int filteredRow) const
{
    if (filteredRow < 0 || filteredRow >= static_cast<int>(m_filtered.size()))
    {
        return nullptr;
    }
    const int index = m_filtered.at(filteredRow);
    if (index < 0 || index >= static_cast<int>(m_commits.size()))
    {
        return nullptr;
    }
    return &m_commits.at(index);
}

const GitGraphRow* GitHistoryModel::graphRowAt(int filteredRow) const
{
    if (filteredRow < 0 || filteredRow >= static_cast<int>(m_filtered.size()))
    {
        return nullptr;
    }
    const int index = m_filtered.at(filteredRow);
    if (index < 0 || index >= static_cast<int>(m_graph.size()))
    {
        return nullptr;
    }
    // computeGitGraph emits one row per commit, in order, so the row for a
    // commit lives at its index in the full list; filtering keeps it stable.
    return &m_graph.at(index);
}

int GitHistoryModel::commitCount() const
{
    return static_cast<int>(m_commits.size());
}

int GitHistoryModel::laneCount() const
{
    return m_laneCount;
}

QString GitHistoryModel::filterText() const
{
    return m_filterText;
}

void GitHistoryModel::rebuildFilter()
{
    m_filtered.clear();
    m_filtered.reserve(m_commits.size());
    const QString needle = m_filterText;
    for (int i = 0; i < m_commits.size(); ++i)
    {
        const GitCommitRecord& commit = m_commits.at(i);
        const bool matches = needle.isEmpty() || commit.hash.contains(needle, Qt::CaseInsensitive) ||
                             commit.author.contains(needle, Qt::CaseInsensitive) ||
                             commit.subject.contains(needle, Qt::CaseInsensitive) ||
                             commit.decorations.contains(needle, Qt::CaseInsensitive);
        if (matches)
        {
            m_filtered.append(i);
        }
    }
}

GitGraphDelegate::GitGraphDelegate(QObject* parent)
    : QStyledItemDelegate(parent)
{
}

void GitGraphDelegate::setLanePixelWidth(int width)
{
    m_lanePixelWidth = std::clamp(width, 8, 2 * baseLaneWidth);
}

int GitGraphDelegate::lanePixelWidth() const
{
    return m_lanePixelWidth;
}

void GitGraphDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    const auto* model = qobject_cast<const GitHistoryModel*>(index.model());
    const GitGraphRow* row = model != nullptr ? model->graphRowAt(index.row()) : nullptr;
    if (row == nullptr)
    {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    const GitCommitRecord* commit = model->commitAt(index.row());

    const QRect rect = option.rect;
    const int centerY = rect.top() + rect.height() / 2;
    const int laneWidthPx = std::max(8, m_lanePixelWidth);
    const auto xForLane = [&rect, laneWidthPx](int lane) {
        return rect.left() + graphPadding + lane * laneWidthPx + laneWidthPx / 2;
    };
    const int nodeX = xForLane(row->lane);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    QBrush background = option.backgroundBrush;
    if (background.style() == Qt::NoBrush)
    {
        background = option.palette.base();
    }
    painter->fillRect(rect, background);
    if (option.state & QStyle::State_Selected)
    {
        painter->fillRect(rect, option.palette.highlight());
    }
    painter->setClipRect(rect);

    const qreal edgeWidth = std::clamp(laneWidthPx / 9.0, 1.0, 2.5);
    const auto edgePen = [edgeWidth](const QColor& color) {
        QPen pen(color, edgeWidth);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        return pen;
    };
    // Corner from a lane at the top edge into the dot: leaves the lane
    // vertically, then bends into the dot at its centre height.
    const auto drawIncomingEdge = [painter, centerY, &edgePen](int laneX, int topY, int dotX, const QColor& color) {
        QPainterPath path;
        path.moveTo(laneX, topY);
        path.quadTo(laneX, centerY, dotX, centerY);
        painter->setPen(edgePen(color));
        painter->drawPath(path);
    };
    // Corner leaving the dot towards a parent lane: leaves the dot
    // horizontally towards the parent lane, then bends vertical and reaches
    // the bottom edge inside the parent lane.
    const auto drawOutgoingEdge = [painter, centerY, &edgePen](int dotX, int laneX, int bottomY,
                                                              const QColor& color) {
        QPainterPath path;
        path.moveTo(dotX, centerY);
        path.quadTo(laneX, centerY, laneX, bottomY);
        painter->setPen(edgePen(color));
        painter->drawPath(path);
    };

    // Passing-through lanes first, behind edges and dots.
    for (qsizetype i = 0; i < row->throughLanes.size(); ++i)
    {
        const int lane = row->throughLanes.at(i);
        painter->setPen(edgePen(laneColorFor(row->throughLaneColors, i, lane)));
        painter->drawLine(xForLane(lane), rect.top(), xForLane(lane), rect.bottom());
    }
    // Edges coming from children at the top edge into the dot.
    for (qsizetype i = 0; i < row->incomingLanes.size(); ++i)
    {
        const int lane = row->incomingLanes.at(i);
        const QColor color = laneColorFor(row->incomingLaneColors, i, lane);
        if (lane == row->lane)
        {
            painter->setPen(edgePen(color));
            painter->drawLine(xForLane(lane), rect.top(), nodeX, centerY);
        }
        else
        {
            drawIncomingEdge(xForLane(lane), rect.top(), nodeX, color);
        }
    }
    // Edges leaving the dot towards the bottom edge, one per parent lane.
    for (qsizetype i = 0; i < row->parentLanes.size(); ++i)
    {
        const int lane = row->parentLanes.at(i);
        const QColor color = laneColorFor(row->parentLaneColors, i, lane);
        if (lane == row->lane)
        {
            painter->setPen(edgePen(color));
            painter->drawLine(nodeX, centerY, xForLane(lane), rect.bottom());
        }
        else
        {
            drawOutgoingEdge(nodeX, xForLane(lane), rect.bottom(), color);
        }
    }

    // The commit dot: small for merges. HEAD gets an outer ring plus a
    // hollow centre; other decorated commits (branch/tag tips, whose names
    // are listed in the Refs column) get a lighter outer ring.
    const QColor color = laneColorForRow(row->laneColor, row->lane);
    const auto scaledRadius = [laneWidthPx](int baseRadius, int minimum) {
        return std::clamp((baseRadius * laneWidthPx + baseLaneWidth / 2) / baseLaneWidth, minimum, 10);
    };
    const int radius = row->isMerge ? scaledRadius(4, 2) : scaledRadius(6, 3);
    const bool isHead = commit != nullptr && commit->decorations.contains(QStringLiteral("HEAD"));
    const bool hasDecorations = commit != nullptr && !commit->decorations.trimmed().isEmpty();
    painter->setPen(QPen(color.darker(130), 1));
    painter->setBrush(color);
    painter->drawEllipse(QPoint(nodeX, centerY), radius, radius);
    if (isHead)
    {
        painter->setPen(QPen(color.darker(150), std::max<qreal>(1.5, edgeWidth)));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(QPoint(nodeX, centerY), radius + 3, radius + 3);
        painter->setPen(Qt::NoPen);
        painter->setBrush(option.palette.color(QPalette::Base));
        painter->drawEllipse(QPoint(nodeX, centerY), std::max(1, radius / 3), std::max(1, radius / 3));
    }
    else if (hasDecorations)
    {
        painter->setPen(QPen(color.darker(120), 1.5));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(QPoint(nodeX, centerY), radius + 2, radius + 2);
    }

    painter->restore();
}

QSize GitGraphDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    const QSize base = QStyledItemDelegate::sizeHint(option, index);
    const auto* model = qobject_cast<const GitHistoryModel*>(index.model());
    const int lanes = model != nullptr ? std::max(1, model->laneCount()) : 1;
    return QSize(graphColumnWidthFor(lanes, m_lanePixelWidth), base.height());
}

GitHistoryDialog::GitHistoryDialog(const QString& repositoryDirectory, QWidget* parent)
    : QDialog(parent), m_repositoryDirectory(repositoryDirectory.trimmed())
{
    setWindowTitle(tr("Git History"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(1100, 640);

    m_gitExecutable = QStandardPaths::findExecutable(QStringLiteral("git"));

    m_model = new GitHistoryModel(this);         // NOLINT: Qt-parented object
    m_delegate = new GitGraphDelegate(this);     // NOLINT: Qt-parented object

    auto* searchLabel = new QLabel(tr("&Search:"), this);
    m_searchEdit = new QLineEdit(this);          // NOLINT: Qt-parented widget
    m_searchEdit->setPlaceholderText(tr("Search hash, author, subject or refs..."));
    m_searchEdit->setClearButtonEnabled(true);
    m_searchEdit->setEnabled(false);
    searchLabel->setBuddy(m_searchEdit);

    m_refreshButton = new QPushButton(tr("&Refresh"), this); // NOLINT: Qt-parented widget
    m_fetchButton = new QPushButton(tr("&Fetch"), this);     // NOLINT: Qt-parented widget
    m_pullButton = new QPushButton(tr("P&ull"), this);       // NOLINT: Qt-parented widget
    m_pushButton = new QPushButton(tr("&Push"), this);       // NOLINT: Qt-parented widget
    m_fetchButton->setToolTip(tr("Run git fetch in this repository"));
    m_pullButton->setToolTip(tr("Run git pull --ff-only in this repository"));
    m_pushButton->setToolTip(tr("Run git push in this repository"));

    auto* zoomLabel = new QLabel(tr("Graph &zoom:"), this);
    m_graphZoomSlider = new QSlider(Qt::Horizontal, this); // NOLINT: Qt-parented widget
    m_graphZoomSlider->setRange(minGraphZoomPercent, maxGraphZoomPercent);
    m_graphZoomSlider->setSingleStep(5);
    m_graphZoomSlider->setPageStep(25);
    m_graphZoomSlider->setValue(defaultGraphZoomPercent);
    m_graphZoomSlider->setFixedWidth(140);
    m_graphZoomSlider->setToolTip(tr("Adjust the width of the graph lanes"));
    zoomLabel->setBuddy(m_graphZoomSlider);
    m_graphZoomLabel = new QLabel(QStringLiteral("100%"), this); // NOLINT: Qt-parented widget
    m_graphZoomLabel->setFixedWidth(40);
    m_resetWidthsButton = new QPushButton(tr("Reset column widths"), this); // NOLINT: Qt-parented widget
    m_resetWidthsButton->setToolTip(tr("Restore the default history column widths"));

    m_table = new QTableView(this);              // NOLINT: Qt-parented widget
    m_table->setModel(m_model);
    m_table->setItemDelegateForColumn(GitHistoryModel::GraphColumn, m_delegate);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setAlternatingRowColors(true);
    m_table->setWordWrap(false);
    m_table->setSortingEnabled(false);
    m_table->verticalHeader()->setVisible(false);
    // Interactive resize for every column but the graph, whose width is
    // derived from the lane count and zoom (see updateGraphColumnWidth()).
    m_table->horizontalHeader()->setSectionResizeMode(GitHistoryModel::GraphColumn, QHeaderView::Fixed);
    for (int column = GitHistoryModel::HashColumn; column < GitHistoryModel::ColumnCount; ++column)
    {
        m_table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::Interactive);
        m_table->setColumnWidth(column, defaultColumnWidths[column]);
    }
    const int storedZoom = Settings::instance()
                               .value(QStringLiteral("gitHistory/graphZoom"), defaultGraphZoomPercent)
                               .toInt();
    m_graphZoomSlider->setValue(std::clamp(storedZoom, minGraphZoomPercent, maxGraphZoomPercent));
    applyGraphZoom(m_graphZoomSlider->value());
    restoreColumnWidths();
    updateGraphColumnWidth();

    m_detailEdit = new QPlainTextEdit(this);     // NOLINT: Qt-parented widget
    m_detailEdit->setReadOnly(true);
    m_detailEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    m_detailEdit->setMinimumWidth(300);
    m_detailEdit->setPlaceholderText(tr("Select a commit to see its message and changed files."));

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(m_table);
    splitter->addWidget(m_detailEdit);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);

    m_statusLabel = new QLabel(this);            // NOLINT: Qt-parented widget
    m_statusLabel->setWordWrap(true);

    auto* closeButton = new QPushButton(tr("Close"), this);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);

    auto* searchLayout = new QHBoxLayout;
    searchLayout->addWidget(searchLabel);
    searchLayout->addWidget(m_searchEdit, 1);
    searchLayout->addWidget(m_refreshButton);
    searchLayout->addWidget(zoomLabel);
    searchLayout->addWidget(m_graphZoomSlider);
    searchLayout->addWidget(m_graphZoomLabel);
    searchLayout->addWidget(m_resetWidthsButton);

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->addWidget(m_fetchButton);
    buttonLayout->addWidget(m_pullButton);
    buttonLayout->addWidget(m_pushButton);
    buttonLayout->addStretch(1);
    buttonLayout->addWidget(closeButton);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addLayout(searchLayout);
    mainLayout->addWidget(splitter, 1);
    mainLayout->addWidget(m_statusLabel);
    mainLayout->addLayout(buttonLayout);

    connect(m_searchEdit, &QLineEdit::textChanged, this, [this](const QString& text) { applyFilter(text); });
    connect(m_refreshButton, &QPushButton::clicked, this, [this] { startLoad(); });
    connect(m_fetchButton, &QPushButton::clicked, this, [this] {
        const QString directory = m_repositoryDirectory.isEmpty() ? QStringLiteral(".") : m_repositoryDirectory;
        runRemoteOperation({QStringLiteral("-C"), directory, QStringLiteral("fetch")}, tr("Fetch"));
    });
    connect(m_pullButton, &QPushButton::clicked, this, [this] {
        const QString directory = m_repositoryDirectory.isEmpty() ? QStringLiteral(".") : m_repositoryDirectory;
        runRemoteOperation(
            {QStringLiteral("-C"), directory, QStringLiteral("pull"), QStringLiteral("--ff-only")}, tr("Pull"));
    });
    connect(m_pushButton, &QPushButton::clicked, this, [this] {
        const QString directory = m_repositoryDirectory.isEmpty() ? QStringLiteral(".") : m_repositoryDirectory;
        runRemoteOperation({QStringLiteral("-C"), directory, QStringLiteral("push")}, tr("Push"));
    });
    // Connected only after the initial restore above, so construction does
    // not persist transient widths; programmatic changes after this point
    // (zoom, reset) are additionally guarded by m_suspendColumnWidthSave.
    connect(m_table->horizontalHeader(), &QHeaderView::sectionResized, this,
            [this](int, int, int) { saveColumnWidths(); });
    connect(m_graphZoomSlider, &QSlider::valueChanged, this, [this](int percent) { applyGraphZoom(percent); });
    connect(m_resetWidthsButton, &QPushButton::clicked, this, [this] { resetColumnWidths(); });
    connect(m_table->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) { onCurrentChanged(current); });

    if (m_gitExecutable.isEmpty())
    {
        m_refreshButton->setEnabled(false);
        setRemoteButtonsEnabled(false);
        updateStatus(tr("Git was not found on PATH. Install Git and reopen this dialog."));
        clearDetail(tr("Git was not found on PATH. Install Git and reopen this dialog."));
        return;
    }

    startLoad();
}

GitHistoryDialog::~GitHistoryDialog()
{
    ++m_loadGeneration;
    ++m_detailGeneration;
    cancelProcesses();
}

void GitHistoryDialog::done(int result)
{
    saveColumnWidths();
    Settings::instance().setValue(QStringLiteral("gitHistory/graphZoom"), m_graphZoomPercent);
    ++m_loadGeneration;
    ++m_detailGeneration;
    cancelProcesses();
    QDialog::done(result);
}

void GitHistoryDialog::runGit(
    const QStringList& arguments,
    const std::function<void(int exitCode, const QString& stdOut, const QString& stdError)>& callback)
{
    auto* process = new QProcess(this); // NOLINT: Qt-parented object
    m_processes.append(process);
    process->setProgram(m_gitExecutable);
    process->setArguments(arguments);

    const auto fired = std::make_shared<bool>(false);
    const auto fire = [this, process, callback, fired](int exitCode, const QString& stdOut, const QString& stdError) {
        if (*fired)
        {
            return;
        }
        *fired = true;
        m_processes.removeOne(process);
        process->deleteLater();
        callback(exitCode, stdOut, stdError);
    };

    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process, fire](int exitCode, QProcess::ExitStatus) {
                const QString stdOut = QString::fromUtf8(process->readAllStandardOutput());
                const QString stdError = QString::fromUtf8(process->readAllStandardError());
                fire(exitCode, stdOut, stdError);
            });
    connect(process, &QProcess::errorOccurred, this, [process, fire](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
        {
            fire(-1, {}, process->errorString());
        }
    });

    process->start();
}

void GitHistoryDialog::runRemoteOperation(const QStringList& arguments, const QString& label)
{
    if (m_remoteBusy || m_gitExecutable.isEmpty())
    {
        return;
    }
    m_remoteBusy = true;
    setRemoteButtonsEnabled(false);
    updateStatus(tr("Running git %1...").arg(label));
    runGit(arguments, [this, label](int exitCode, const QString& stdOut, const QString& stdError) {
        m_remoteBusy = false;
        setRemoteButtonsEnabled(true);
        if (exitCode == 0)
        {
            updateStatus(tr("%1 completed.").arg(label));
            startLoad(); // refresh refs/history (the finished process is already untracked)
            return;
        }
        QString detail = stdError.trimmed();
        if (detail.isEmpty())
        {
            detail = stdOut.trimmed();
        }
        updateStatus(tr("%1 failed:\n%2")
                         .arg(label, detail.isEmpty() ? tr("git exited with code %1.").arg(exitCode) : detail));
    });
}

void GitHistoryDialog::setRemoteButtonsEnabled(bool enabled)
{
    if (m_fetchButton != nullptr)
    {
        m_fetchButton->setEnabled(enabled);
    }
    if (m_pullButton != nullptr)
    {
        m_pullButton->setEnabled(enabled);
    }
    if (m_pushButton != nullptr)
    {
        m_pushButton->setEnabled(enabled);
    }
}

void GitHistoryDialog::cancelProcesses()
{
    for (QProcess* process : std::as_const(m_processes))
    {
        process->disconnect(this);
        if (process->state() != QProcess::NotRunning)
        {
            process->kill();
        }
        process->deleteLater();
    }
    m_processes.clear();
}

void GitHistoryDialog::startLoad()
{
    cancelProcesses();
    ++m_detailGeneration;
    const quint64 generation = ++m_loadGeneration;

    clearDetail(tr("Select a commit to see its message and changed files."));

    if (m_gitExecutable.isEmpty())
    {
        m_refreshButton->setEnabled(false);
        setRemoteButtonsEnabled(false);
        updateStatus(tr("Git was not found on PATH. Install Git and reopen this dialog."));
        return;
    }

    const QString directory = m_repositoryDirectory.isEmpty() ? QStringLiteral(".") : m_repositoryDirectory;
    const QString displayDirectory =
        m_repositoryDirectory.isEmpty() ? tr("(no directory)") : QDir::toNativeSeparators(m_repositoryDirectory);

    m_refreshButton->setEnabled(false);
    updateStatus(tr("Checking repository %1...").arg(displayDirectory));

    runGit({QStringLiteral("-C"), directory, QStringLiteral("rev-parse"), QStringLiteral("--git-dir")},
           [this, generation, displayDirectory](int exitCode, const QString&, const QString& stdError) {
               if (generation != m_loadGeneration)
               {
                   return;
               }
               m_refreshButton->setEnabled(true);
               if (exitCode != 0)
               {
                   m_model->setCommits({}, {});
                   m_searchEdit->setEnabled(false);
                   const QString detail = stdError.trimmed();
                   updateStatus(tr("Not a Git repository: %1%2")
                                    .arg(displayDirectory,
                                         detail.isEmpty() ? QString{} : QStringLiteral("\n") + detail));
                   clearDetail(tr("Not a Git repository: %1").arg(displayDirectory));
                   return;
               }
               m_searchEdit->setEnabled(true);
               loadCommits(generation);
           });
}

void GitHistoryDialog::loadCommits(quint64 generation)
{
    const QString directory = m_repositoryDirectory.isEmpty() ? QStringLiteral(".") : m_repositoryDirectory;
    // %x1f/%x1e are the escapes git substitutes for the field/record
    // separators parsed by parseLogOutput().
    const QString logFormat = QStringLiteral("--format=%H%x1f%P%x1f%an%x1f%aI%x1f%s%x1f%D%x1e");

    m_refreshButton->setEnabled(false);
    updateStatus(tr("Loading commits..."));

    runGit({QStringLiteral("-C"), directory, QStringLiteral("log"), QStringLiteral("--all"),
            QStringLiteral("--topo-order"), logFormat, QStringLiteral("-n"), QString::number(maxCommits)},
           [this, generation](int exitCode, const QString& stdOut, const QString& stdError) {
               if (generation != m_loadGeneration)
               {
                   return;
               }
               m_refreshButton->setEnabled(true);

               const QString error = stdError.trimmed();
               const bool emptyRepository =
                   error.contains(QStringLiteral("does not have any commits"), Qt::CaseInsensitive);
               if (exitCode != 0 && !emptyRepository)
               {
                   updateStatus(tr("Could not load the Git history:\n%1")
                                    .arg(error.isEmpty() ? tr("git log failed.") : error));
                   return;
               }

               QList<GitCommitRecord> commits = parseLogOutput(stdOut);
               QList<GitGraphRow> graph = computeGitGraph(commits);
               m_model->setCommits(std::move(commits), std::move(graph));
               updateGraphColumnWidth();

               if (m_model->commitCount() == 0)
               {
                   updateStatus(tr("This repository has no commits yet."));
                   clearDetail(tr("This repository has no commits yet."));
                   return;
               }

               applyFilter(m_searchEdit->text());
               if (m_model->rowCount() > 0 && !m_table->currentIndex().isValid())
               {
                   m_table->selectRow(0);
               }
           });
}

void GitHistoryDialog::applyFilter(const QString& text)
{
    // The model reset below invalidates the current index; remember the
    // selected commit so it can be restored if it still matches the filter.
    QString selectedHash = m_selectedHash;
    if (m_table->currentIndex().isValid())
    {
        if (const GitCommitRecord* selected = m_model->commitAt(m_table->currentIndex().row()))
        {
            selectedHash = selected->hash;
        }
    }

    m_model->setFilterText(text);

    bool restored = false;
    if (!selectedHash.isEmpty())
    {
        for (int row = 0; row < m_model->rowCount(); ++row)
        {
            const GitCommitRecord* commit = m_model->commitAt(row);
            if (commit != nullptr && commit->hash == selectedHash)
            {
                m_table->selectRow(row);
                restored = true;
                break;
            }
        }
    }
    if (!restored && !m_table->currentIndex().isValid())
    {
        ++m_detailGeneration;
        clearDetail(tr("Select a commit to see its message and changed files."));
    }

    const int total = m_model->commitCount();
    const int shown = m_model->rowCount();
    const QString needle = m_model->filterText();
    if (total == 0)
    {
        updateStatus(tr("This repository has no commits yet."));
    }
    else if (needle.isEmpty())
    {
        updateStatus(tr("%1 commit(s)").arg(total));
    }
    else
    {
        updateStatus(tr("%1 of %2 commit(s) matching \"%3\"").arg(shown).arg(total).arg(needle));
    }
}

void GitHistoryDialog::onCurrentChanged(const QModelIndex& current)
{
    if (!current.isValid())
    {
        ++m_detailGeneration;
        clearDetail(tr("Select a commit to see its message and changed files."));
        return;
    }
    const GitCommitRecord* commit = m_model->commitAt(current.row());
    if (commit == nullptr)
    {
        ++m_detailGeneration;
        clearDetail(tr("Select a commit to see its message and changed files."));
        return;
    }
    m_selectedHash = commit->hash;
    loadDetail(*commit);
}

void GitHistoryDialog::loadDetail(const GitCommitRecord& commit)
{
    ++m_detailGeneration;
    const quint64 generation = m_detailGeneration;
    m_detailCommit = commit;
    m_detailMessage.clear();
    m_detailFiles.clear();
    m_detailMessageLoaded = false;
    m_detailFilesLoaded = false;
    renderDetail();

    if (commit.hash.isEmpty())
    {
        m_detailMessageLoaded = true;
        m_detailFilesLoaded = true;
        m_detailMessage = tr("(unknown commit)");
        m_detailFiles = tr("(unknown commit)");
        renderDetail();
        return;
    }

    const QString directory = m_repositoryDirectory.isEmpty() ? QStringLiteral(".") : m_repositoryDirectory;
    const QString hash = commit.hash;

    runGit({QStringLiteral("-C"), directory, QStringLiteral("show"), QStringLiteral("-s"),
            QStringLiteral("--format=%B"), hash},
           [this, generation, hash](int exitCode, const QString& stdOut, const QString& stdError) {
               if (generation != m_detailGeneration || hash != m_detailCommit.hash)
               {
                   return;
               }
               m_detailMessageLoaded = true;
               if (exitCode == 0)
               {
                   m_detailMessage = stdOut.trimmed();
               }
               else
               {
                   const QString detail = stdError.trimmed();
                   m_detailMessage = tr("(could not load the commit message)") +
                                     (detail.isEmpty() ? QString{} : QStringLiteral("\n") + detail);
               }
               renderDetail();
           });

    runGit({QStringLiteral("-C"), directory, QStringLiteral("show"), QStringLiteral("--name-status"),
            QStringLiteral("--format="), hash},
           [this, generation, hash](int exitCode, const QString& stdOut, const QString& stdError) {
               if (generation != m_detailGeneration || hash != m_detailCommit.hash)
               {
                   return;
               }
               m_detailFilesLoaded = true;
               if (exitCode == 0)
               {
                   m_detailFiles = stdOut.trimmed();
               }
               else
               {
                   const QString detail = stdError.trimmed();
                   m_detailFiles = tr("(could not load the changed files)") +
                                   (detail.isEmpty() ? QString{} : QStringLiteral("\n") + detail);
               }
               renderDetail();
           });
}

void GitHistoryDialog::renderDetail()
{
    QString text;
    text += (m_detailCommit.subject.isEmpty() ? tr("(no subject)") : m_detailCommit.subject) + QStringLiteral("\n\n");
    text += tr("Commit: %1\n").arg(m_detailCommit.hash);
    text += tr("Author: %1\n").arg(m_detailCommit.author.isEmpty() ? tr("(unknown)") : m_detailCommit.author);
    text += tr("Date: %1\n").arg(m_detailCommit.date.isValid() ? formatDate(m_detailCommit.date) : tr("(unknown)"));
    if (m_detailCommit.parents.isEmpty())
    {
        text += tr("Parents: (none)\n");
    }
    else
    {
        text += tr("Parents:\n");
        for (const QString& parent : m_detailCommit.parents)
        {
            text += QStringLiteral("  ") + parent + QStringLiteral("\n");
        }
    }
    if (!m_detailCommit.decorations.isEmpty())
    {
        text += tr("Refs: %1\n").arg(m_detailCommit.decorations);
    }

    text += QStringLiteral("\n") + tr("Message") + QStringLiteral("\n---\n");
    if (!m_detailMessageLoaded)
    {
        text += tr("Loading...");
    }
    else
    {
        text += m_detailMessage.isEmpty() ? tr("(empty message)") : m_detailMessage;
    }

    text += QStringLiteral("\n\n") + tr("Changed files") + QStringLiteral("\n---\n");
    if (!m_detailFilesLoaded)
    {
        text += tr("Loading...");
    }
    else
    {
        text += m_detailFiles.isEmpty() ? tr("(no files listed)") : m_detailFiles;
    }

    m_detailEdit->setPlainText(text);
}

void GitHistoryDialog::clearDetail(const QString& placeholder)
{
    m_detailCommit = {};
    m_detailMessage.clear();
    m_detailFiles.clear();
    m_detailMessageLoaded = false;
    m_detailFilesLoaded = false;
    m_detailEdit->setPlainText(placeholder);
}

void GitHistoryDialog::updateStatus(const QString& text)
{
    m_statusLabel->setText(text);
}

void GitHistoryDialog::updateGraphColumnWidth()
{
    if (m_table == nullptr)
    {
        return;
    }
    const int lanes = std::max(1, m_model != nullptr ? m_model->laneCount() : 1);
    const int lanePixelWidth = m_delegate != nullptr ? m_delegate->lanePixelWidth()
                                                     : lanePixelWidthForZoom(m_graphZoomPercent);
    const bool wasSuspended = m_suspendColumnWidthSave;
    m_suspendColumnWidthSave = true;
    m_table->setColumnWidth(GitHistoryModel::GraphColumn, graphColumnWidthFor(lanes, lanePixelWidth));
    m_suspendColumnWidthSave = wasSuspended;
}

void GitHistoryDialog::applyGraphZoom(int percent)
{
    m_graphZoomPercent = std::clamp(percent, minGraphZoomPercent, maxGraphZoomPercent);
    if (m_delegate != nullptr)
    {
        m_delegate->setLanePixelWidth(lanePixelWidthForZoom(m_graphZoomPercent));
    }
    if (m_graphZoomLabel != nullptr)
    {
        m_graphZoomLabel->setText(QStringLiteral("%1%").arg(m_graphZoomPercent));
    }
    updateGraphColumnWidth();
    // Repaint with the new lane width even where the capped column width
    // did not change.
    if (m_table != nullptr)
    {
        m_table->viewport()->update();
    }
    Settings::instance().setValue(QStringLiteral("gitHistory/graphZoom"), m_graphZoomPercent);
}

void GitHistoryDialog::saveColumnWidths()
{
    if (m_table == nullptr || m_suspendColumnWidthSave)
    {
        return;
    }
    QVariantList widths;
    widths.reserve(GitHistoryModel::ColumnCount);
    for (int column = 0; column < GitHistoryModel::ColumnCount; ++column)
    {
        widths.append(m_table->horizontalHeader()->sectionSize(column));
    }
    Settings::instance().setValue(QStringLiteral("gitHistory/columnWidths"), widths);
}

bool GitHistoryDialog::restoreColumnWidths()
{
    if (m_table == nullptr)
    {
        return false;
    }
    const QList<int> widths =
        parsePersistedWidths(Settings::instance().value(QStringLiteral("gitHistory/columnWidths")));
    if (widths.size() != GitHistoryModel::ColumnCount && widths.size() != GitHistoryModel::ColumnCount - 1)
    {
        return false;
    }
    // ColumnCount entries are in logical column order (the stored graph
    // width is superseded by the lane-count/zoom computation in
    // updateGraphColumnWidth()); ColumnCount-1 entries cover only the
    // resizable columns, in order.
    const bool includesGraph = widths.size() == GitHistoryModel::ColumnCount;

    const bool wasSuspended = m_suspendColumnWidthSave;
    m_suspendColumnWidthSave = true;
    for (int column = GitHistoryModel::HashColumn; column < GitHistoryModel::ColumnCount; ++column)
    {
        const int width = includesGraph ? widths.at(column) : widths.at(column - GitHistoryModel::HashColumn);
        if (width > 0)
        {
            m_table->setColumnWidth(column, std::clamp(width, 20, 4000));
        }
    }
    m_suspendColumnWidthSave = wasSuspended;
    return true;
}

void GitHistoryDialog::resetColumnWidths()
{
    if (m_table == nullptr)
    {
        return;
    }
    const bool wasSuspended = m_suspendColumnWidthSave;
    m_suspendColumnWidthSave = true;
    for (int column = GitHistoryModel::HashColumn; column < GitHistoryModel::ColumnCount; ++column)
    {
        m_table->setColumnWidth(column, defaultColumnWidths[column]);
    }
    if (m_graphZoomSlider != nullptr)
    {
        // Fires applyGraphZoom(); still suspended here, and
        // updateGraphColumnWidth() preserves the suspended state it finds.
        m_graphZoomSlider->setValue(defaultGraphZoomPercent);
    }
    applyGraphZoom(defaultGraphZoomPercent);
    m_suspendColumnWidthSave = wasSuspended;

    // Defaults apply from now on, whether or not the user resizes again.
    // (An empty QVariantList never matches the expected count on restore.)
    Settings::instance().setValue(QStringLiteral("gitHistory/columnWidths"), QVariantList{});
    Settings::instance().setValue(QStringLiteral("gitHistory/graphZoom"), defaultGraphZoomPercent);
}

} // namespace fc
