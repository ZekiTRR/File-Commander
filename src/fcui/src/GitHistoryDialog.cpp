#include "fcui/GitHistoryDialog.h"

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
#include <QSplitter>
#include <QStandardPaths>
#include <QTableView>
#include <QVBoxLayout>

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
constexpr int laneWidth = 18;
constexpr int graphPadding = 6;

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

QColor laneColor(int lane)
{
    static const QColor palette[] = {
        QColor(QStringLiteral("#e53935")), QColor(QStringLiteral("#1e88e5")),
        QColor(QStringLiteral("#2e7d32")), QColor(QStringLiteral("#ef6c00")),
        QColor(QStringLiteral("#8e24aa")), QColor(QStringLiteral("#00897b")),
        QColor(QStringLiteral("#6d4c41")), QColor(QStringLiteral("#c2185b")),
    };
    constexpr int count = static_cast<int>(sizeof(palette) / sizeof(palette[0]));
    const int index = ((lane % count) + count) % count;
    return palette[index];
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
    const auto xForLane = [&rect](int lane) { return rect.left() + graphPadding + lane * laneWidth + laneWidth / 2; };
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

    const auto drawEdge = [painter, centerY](int fromX, int fromY, int toX, int toY, const QColor& color) {
        QPainterPath path;
        path.moveTo(fromX, fromY);
        path.quadTo(fromX, centerY, toX, toY);
        painter->setPen(QPen(color, 2));
        painter->drawPath(path);
    };

    // Lanes passing straight through this row.
    for (const int lane : row->throughLanes)
    {
        painter->setPen(QPen(laneColor(lane), 2));
        painter->drawLine(xForLane(lane), rect.top(), xForLane(lane), rect.bottom());
    }
    // Edges coming from children at the top edge into the dot.
    for (const int lane : row->incomingLanes)
    {
        if (lane == row->lane)
        {
            painter->setPen(QPen(laneColor(lane), 2));
            painter->drawLine(xForLane(lane), rect.top(), nodeX, centerY);
        }
        else
        {
            drawEdge(xForLane(lane), rect.top(), nodeX, centerY, laneColor(lane));
        }
    }
    // Edges leaving the dot towards the bottom edge, one per parent lane.
    for (const int lane : row->parentLanes)
    {
        if (lane == row->lane)
        {
            painter->setPen(QPen(laneColor(lane), 2));
            painter->drawLine(nodeX, centerY, xForLane(lane), rect.bottom());
        }
        else
        {
            drawEdge(nodeX, centerY, xForLane(lane), rect.bottom(), laneColor(lane));
        }
    }

    // The commit dot: small for merges, with a hollow centre at HEAD.
    const QColor color = laneColor(row->lane);
    const int radius = row->isMerge ? 4 : 6;
    painter->setPen(QPen(color.darker(130), 1));
    painter->setBrush(color);
    painter->drawEllipse(QPoint(nodeX, centerY), radius, radius);
    if (commit != nullptr && commit->decorations.contains(QStringLiteral("HEAD")))
    {
        painter->setPen(Qt::NoPen);
        painter->setBrush(option.palette.color(QPalette::Base));
        painter->drawEllipse(QPoint(nodeX, centerY), 2, 2);
    }

    painter->restore();
}

QSize GitGraphDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const
{
    const QSize base = QStyledItemDelegate::sizeHint(option, index);
    const auto* model = qobject_cast<const GitHistoryModel*>(index.model());
    const int lanes = model != nullptr ? std::max(1, model->laneCount()) : 1;
    const int width = std::max(36, lanes * laneWidth + 2 * graphPadding);
    return QSize(width, base.height());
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
    m_table->horizontalHeader()->setSectionResizeMode(GitHistoryModel::GraphColumn, QHeaderView::Fixed);
    m_table->horizontalHeader()->setSectionResizeMode(GitHistoryModel::HashColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(GitHistoryModel::AuthorColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(GitHistoryModel::DateColumn, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(GitHistoryModel::SubjectColumn, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(GitHistoryModel::RefsColumn, QHeaderView::ResizeToContents);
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

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->addStretch(1);
    buttonLayout->addWidget(closeButton);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addLayout(searchLayout);
    mainLayout->addWidget(splitter, 1);
    mainLayout->addWidget(m_statusLabel);
    mainLayout->addLayout(buttonLayout);

    connect(m_searchEdit, &QLineEdit::textChanged, this, [this](const QString& text) { applyFilter(text); });
    connect(m_refreshButton, &QPushButton::clicked, this, [this] { startLoad(); });
    connect(m_table->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) { onCurrentChanged(current); });

    if (m_gitExecutable.isEmpty())
    {
        m_refreshButton->setEnabled(false);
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
    const int lanes = std::max(1, m_model != nullptr ? m_model->laneCount() : 1);
    const int width = std::min(420, std::max(36, lanes * laneWidth + 2 * graphPadding));
    m_table->setColumnWidth(GitHistoryModel::GraphColumn, width);
}

} // namespace fc
