#include "fcui/FindPanel.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "fcsearch/FileIndex.h"
#include "fcui/UiStyle.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStringView>
#include <QTableView>
#include <QTimeEdit>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <functional>
#include <utility>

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
    return (time.toMSecsSinceEpoch() + 11644473600000LL) * 10000LL;
}

QString leafName(const QString& path)
{
    const qsizetype slash = std::max(path.lastIndexOf(u'/'), path.lastIndexOf(u'\\'));
    return slash >= 0 ? path.mid(slash + 1) : path;
}

QStringView leafNameView(QStringView path)
{
    const qsizetype slash = std::max(path.lastIndexOf(u'/'), path.lastIndexOf(u'\\'));
    return slash >= 0 ? path.mid(slash + 1) : path;
}

bool regexMatchesView(const QRegularExpression& expression, QStringView view)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    return expression.matchView(view).hasMatch();
#else
    return expression.match(view).hasMatch();
#endif
}

// Type filter shared between the GUI thread and the index worker thread.
// mode matches FindPanel::TypeMode: 0 all, 1 files, 2 folders, 3 archives,
// 4 custom wildcard patterns.
bool typeAllowsRecord(int mode,
                      const QStringList& archiveExtensions,
                      const QList<QRegularExpression>& patterns,
                      QStringView path,
                      bool isDirectory)
{
    switch (mode)
    {
    case 0:
        return true;
    case 1:
        return !isDirectory;
    case 2:
        return isDirectory;
    case 3:
    {
        if (isDirectory)
        {
            return false;
        }
        const QStringView leaf = leafNameView(path);
        const qsizetype dot = leaf.lastIndexOf(u'.');
        if (dot < 0)
        {
            return false;
        }
        const QStringView suffix = leaf.mid(dot + 1);
        for (const QString& extension : archiveExtensions)
        {
            if (suffix.compare(extension, Qt::CaseInsensitive) == 0)
            {
                return true;
            }
        }
        return false;
    }
    case 4:
    {
        if (isDirectory)
        {
            return false;
        }
        const QStringView name = leafNameView(path);
        for (const QRegularExpression& expression : patterns)
        {
            if (regexMatchesView(expression, name))
            {
                return true;
            }
        }
        return false;
    }
    default:
        return true;
    }
}

// Standard wrapping flow layout used by the chip boxes (Look in / Exclude).
class FlowLayout final : public QLayout
{
public:
    explicit FlowLayout(QWidget* parent = nullptr, int hSpacing = 4, int vSpacing = 4)
        : QLayout(parent)
        , m_hSpacing(hSpacing)
        , m_vSpacing(vSpacing)
    {
    }

    ~FlowLayout() override
    {
        while (QLayoutItem* item = takeAt(0))
        {
            delete item;
        }
    }

    void addItem(QLayoutItem* item) override { m_items.append(item); }
    [[nodiscard]] int horizontalSpacing() const { return m_hSpacing; }
    [[nodiscard]] int verticalSpacing() const { return m_vSpacing; }
    [[nodiscard]] Qt::Orientations expandingDirections() const override { return {}; }
    [[nodiscard]] bool hasHeightForWidth() const override { return true; }
    [[nodiscard]] int heightForWidth(int width) const override { return doLayout(QRect(0, 0, width, 0), true); }
    [[nodiscard]] int count() const override { return static_cast<int>(m_items.size()); }

    [[nodiscard]] QLayoutItem* itemAt(int index) const override
    {
        return index >= 0 && index < static_cast<int>(m_items.size()) ? m_items.at(index) : nullptr;
    }

    [[nodiscard]] QSize minimumSize() const override
    {
        QSize size;
        for (const QLayoutItem* item : m_items)
        {
            size = size.expandedTo(item->minimumSize());
        }
        const QMargins margins = contentsMargins();
        size += QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
        return size;
    }

    void setGeometry(const QRect& rect) override
    {
        QLayout::setGeometry(rect);
        doLayout(rect, false);
    }

    [[nodiscard]] QSize sizeHint() const override { return minimumSize(); }

    QLayoutItem* takeAt(int index) override
    {
        if (index < 0 || index >= static_cast<int>(m_items.size()))
        {
            return nullptr;
        }
        return m_items.takeAt(index);
    }

private:
    int doLayout(const QRect& rect, bool testOnly) const
    {
        const QMargins margins = contentsMargins();
        const QRect effective = rect.adjusted(margins.left(), margins.top(), -margins.right(), -margins.bottom());
        int x = effective.x();
        int y = effective.y();
        int lineHeight = 0;
        for (QLayoutItem* item : m_items)
        {
            const QSize itemSize = item->sizeHint();
            int nextX = x + itemSize.width() + m_hSpacing;
            if (nextX - m_hSpacing > effective.right() + 1 && lineHeight > 0)
            {
                x = effective.x();
                y = y + lineHeight + m_vSpacing;
                nextX = x + itemSize.width() + m_hSpacing;
                lineHeight = 0;
            }
            if (!testOnly)
            {
                item->setGeometry(QRect(QPoint(x, y), itemSize));
            }
            x = nextX;
            lineHeight = std::max(lineHeight, itemSize.height());
        }
        return y + lineHeight - rect.y() + margins.bottom();
    }

    QList<QLayoutItem*> m_items;
    int m_hSpacing = 4;
    int m_vSpacing = 4;
};

} // namespace

// Bordered, wrapping box of removable chips with a trailing "+" button.
// Used for the "Look in" folders and the "Exclude" patterns.
class ChipBox final : public QWidget
{
public:
    explicit ChipBox(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("fcFindChipBox"));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        m_flow = new FlowLayout(this, 4, 4);
        m_flow->setContentsMargins(6, 5, 6, 5);
        m_addButton = new QToolButton(this);
        m_addButton->setText(QStringLiteral("+"));
        m_addButton->setAutoRaise(true);
        m_addButton->setFixedSize(22, 22);
        m_addButton->setCursor(Qt::PointingHandCursor);
        m_addButton->setToolTip(tr("Add"));
        m_addButton->setAccessibleName(tr("Add"));
        connect(m_addButton, &QToolButton::clicked, this, [this] {
            if (!addProvider)
            {
                return;
            }
            const QString value = addProvider();
            if (!value.isEmpty())
            {
                addItem(value);
            }
        });
        setMinimumHeight(42);
        m_flow->addWidget(m_addButton);
    }

    void setPaths(bool paths) { m_paths = paths; }

    void setItems(const QStringList& items)
    {
        m_items = items;
        rebuild();
    }

    void addItem(const QString& item)
    {
        const QString clean = item.trimmed();
        if (clean.isEmpty() || m_items.contains(clean, Qt::CaseInsensitive))
        {
            return;
        }
        m_items.append(clean);
        rebuild();
        if (onChanged)
        {
            onChanged();
        }
    }

    [[nodiscard]] QStringList items() const { return m_items; }

    std::function<QString()> addProvider;
    std::function<void()> onChanged;

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const uistyle::Tokens t = uistyle::tokens();
        QPainterPath path;
        path.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 3.0, 3.0);
        painter.fillPath(path, t.surface);
        painter.setPen(QPen(t.line, 1.0));
        painter.drawPath(path);
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        updateHeight();
    }

private:
    void updateHeight()
    {
        if (m_flow == nullptr)
        {
            return;
        }
        const int needed = std::max(42, m_flow->heightForWidth(width()));
        if (minimumHeight() != needed)
        {
            setMinimumHeight(needed);
        }
    }

    void rebuild()
    {
        while (QLayoutItem* item = m_flow->takeAt(0))
        {
            if (QWidget* widget = item->widget(); widget != nullptr && widget != m_addButton)
            {
                widget->deleteLater();
            }
            delete item;
        }
        const uistyle::Tokens t = uistyle::tokens();
        const QString chipSheet =
            QStringLiteral("QFrame#fcFindChip { border: 1px solid %1; border-radius: 3px; background: %2; }")
                .arg(t.line.name(), t.raised.name());
        for (const QString& value : m_items)
        {
            auto* chip = new QFrame(this);
            chip->setObjectName(QStringLiteral("fcFindChip"));
            chip->setStyleSheet(chipSheet);
            auto* chipLayout = new QHBoxLayout(chip);
            chipLayout->setContentsMargins(6, 2, 2, 2);
            chipLayout->setSpacing(4);
            if (m_paths)
            {
                auto* icon = new QLabel(chip);
                icon->setPixmap(style()->standardIcon(QStyle::SP_DirIcon).pixmap(14, 14));
                chipLayout->addWidget(icon);
            }
            const QString display = m_paths ? QDir::toNativeSeparators(value) : value;
            auto* label = new QLabel(chip);
            label->setText(fontMetrics().elidedText(display, Qt::ElideMiddle, 280));
            label->setToolTip(display);
            chipLayout->addWidget(label);
            auto* remove = new QToolButton(chip);
            remove->setText(QStringLiteral("\u00d7"));
            remove->setAutoRaise(true);
            remove->setFixedSize(18, 18);
            remove->setCursor(Qt::PointingHandCursor);
            remove->setToolTip(tr("Remove"));
            remove->setAccessibleName(tr("Remove %1").arg(display));
            connect(remove, &QToolButton::clicked, this, [this, value] {
                m_items.removeAll(value);
                rebuild();
                if (onChanged)
                {
                    onChanged();
                }
            });
            chipLayout->addWidget(remove);
            m_flow->addWidget(chip);
        }
        m_flow->addWidget(m_addButton);
        m_addButton->show();
        updateHeight();
        updateGeometry();
    }

    FlowLayout* m_flow = nullptr;
    QToolButton* m_addButton = nullptr;
    QStringList m_items;
    bool m_paths = true;
};

// Plain table model over the search matches; no widgets are ever placed in
// cells.
class FindPanel::ResultsModel final : public QAbstractTableModel
{
public:
    enum Column
    {
        NameColumn,
        FolderColumn,
        SizeColumn,
        ModifiedColumn,
        TypeColumn,
        ColumnCount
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
        addMatchesRange(matches, 0, matches.size());
    }

    void addMatchesRange(const QList<SearchMatchRecord>& matches, qsizetype offset, qsizetype count)
    {
        if (offset < 0 || offset >= matches.size() || count <= 0)
        {
            return;
        }
        count = std::min(count, matches.size() - offset);
        const int first = static_cast<int>(m_rows.size());
        beginInsertRows(QModelIndex(), first, first + static_cast<int>(count) - 1);
        const std::size_t newSize = m_rows.size() + static_cast<std::size_t>(count);
        if (newSize > m_rows.capacity())
        {
            const std::size_t newCapacity = std::max(newSize, std::max<std::size_t>(m_rows.capacity() * 2, 64));
            m_rows.reserve(newCapacity);
        }
        for (qsizetype i = offset; i < offset + count; ++i)
        {
            const SearchMatchRecord& match = matches.at(i);
            Row row;
            row.path = match.path;
            row.name = leafName(match.path);
            row.folder = parentDirectory(match.path);
            row.size = match.size;
            row.modifiedTicks = match.modifiedTicks;
            row.isDirectory = match.isDirectory;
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
                return QDir::toNativeSeparators(row.folder);
            case SizeColumn:
                return row.isDirectory ? QString() : formatSize(row.size);
            case ModifiedColumn:
                return fileTimeToDateTime(row.modifiedTicks).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
            case TypeColumn:
            {
                if (row.isDirectory)
                {
                    return tr("Folder");
                }
                const QString suffix = QFileInfo(row.name).suffix();
                return suffix.isEmpty() ? tr("File") : tr("%1 File").arg(suffix.toUpper());
            }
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
            return tr("Name");
        case FolderColumn:
            return tr("Folder");
        case SizeColumn:
            return tr("Size");
        case ModifiedColumn:
            return tr("Modified");
        case TypeColumn:
            return tr("Type");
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
        bool isDirectory = false;
    };

    std::vector<Row> m_rows;
};

FindPanel::FindPanel(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("fcFindPanel"));

    // The whole panel lives in a scroll area: when the dock is too short
    // for all controls/results, one vertical scrollbar reaches everything.
    // A vertical splitter between the form and the results lets the user
    // give either part any height they want.
    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    auto* formContainer = new QWidget(this);
    formContainer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* formLayout = new QVBoxLayout(formContainer);
    formLayout->setContentsMargins(10, 8, 10, 8);
    formLayout->setSpacing(6);

    auto* columns = new QHBoxLayout();
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(18);
    QWidget* left = buildLeftColumn(this);
    QWidget* right = buildRightColumn(this);
    left->setMinimumWidth(460);
    left->setMaximumWidth(620);
    columns->addWidget(left, 2);
    columns->addWidget(right, 3);
    formLayout->addLayout(columns);

    auto* bottomRow = new QHBoxLayout();
    bottomRow->setContentsMargins(0, 0, 0, 0);
    bottomRow->setSpacing(6);
    m_statusLabel = new QLabel(tr("Ready"), this);
    m_statusLabel->setTextFormat(Qt::PlainText);
    m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    bottomRow->addWidget(m_statusLabel, 1);
    m_refineButton = new QPushButton(tr("Refine"), this);
    m_refineButton->setEnabled(false);
    m_findButton = new QPushButton(tr("Find"), this);
    uistyle::setKind(m_findButton, "primary");
    bottomRow->addWidget(m_refineButton);
    bottomRow->addWidget(m_findButton);
    formLayout->addLayout(bottomRow);

    m_resultsContainer = buildResultsArea(this);
    m_resultsContainer->setMinimumHeight(100);
    m_resultsContainer->hide();

    m_contentSplitter = new QSplitter(Qt::Vertical, this);
    m_contentSplitter->setObjectName(QStringLiteral("fcFindSplitter"));
    m_contentSplitter->setChildrenCollapsible(false);
    m_contentSplitter->addWidget(formContainer);
    m_contentSplitter->addWidget(m_resultsContainer);
    m_contentSplitter->setStretchFactor(0, 0);
    m_contentSplitter->setStretchFactor(1, 1);
    m_contentSplitter->setHandleWidth(6);

    m_scrollArea = new QScrollArea(this);
    m_scrollArea->setObjectName(QStringLiteral("fcFindScrollArea"));
    m_scrollArea->setFrameShape(QFrame::NoFrame);
    m_scrollArea->setWidgetResizable(true);
    m_scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_scrollArea->setWidget(m_contentSplitter);
    rootLayout->addWidget(m_scrollArea, 1);

    m_engine = new SearchEngine(this);
    m_index = new FileIndex(this);
    m_flushTimer = new QTimer(this);
    m_flushTimer->setSingleShot(true);
    m_flushTimer->setInterval(50);
    connect(m_flushTimer, &QTimer::timeout, this, &FindPanel::flushPendingMatches);
    m_liveFilterTimer = new QTimer(this);
    m_liveFilterTimer->setSingleShot(true);
    m_liveFilterTimer->setInterval(120);
    connect(m_liveFilterTimer, &QTimer::timeout, this, &FindPanel::onLiveFilterTimeout);
    m_indexChunkTimer = new QTimer(this);
    m_indexChunkTimer->setSingleShot(true);
    m_indexChunkTimer->setInterval(0);
    connect(m_indexChunkTimer, &QTimer::timeout, this, &FindPanel::processIndexChunk);
    connect(m_engine, &SearchEngine::matchesFound, this, [this](const QList<SearchMatchRecord>& batch) {
        if (!m_closing && m_searching && !m_cancelRequested)
        {
            handleMatches(batch);
        }
    });
    connect(m_engine, &SearchEngine::progressChanged, this,
            [this](const QString& directory, int scannedFiles, int matches) {
                if (m_closing || !m_searching || m_cancelRequested)
                {
                    return;
                }
                Q_UNUSED(matches);
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (now - m_lastProgressMsec < 100)
                {
                    return;
                }
                m_lastProgressMsec = now;
                setStatusPlain(tr("Scanning %1 - %2 files, %3 matches")
                                   .arg(QDir::toNativeSeparators(directory))
                                   .arg(scannedFiles)
                                   .arg(m_displayedMatches));
            });
    connect(m_engine, &SearchEngine::finished, this,
            [this](int scannedFiles, int matches, bool cancelled) {
                if (m_closing || !m_searching)
                {
                    return;
                }
                if (!cancelled && !m_cancelRequested)
                {
                    flushPendingMatches();
                }
                else
                {
                    if (m_flushTimer != nullptr)
                    {
                        m_flushTimer->stop();
                    }
                    m_pendingMatches.clear();
                }
                handleFinished(scannedFiles, matches, cancelled);
            });

    connect(m_refineButton, &QPushButton::clicked, this, [this] {
        if (!m_searching)
        {
            startFind();
        }
    });
    connect(m_findButton, &QPushButton::clicked, this, [this] {
        if (m_searching)
        {
            stopFind();
        }
        else
        {
            startFind();
        }
    });
    connect(m_resultsSourceCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        emit floatRequested(index == 1);
    });
    connect(m_resultsViewCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        const bool compact = index == 1;
        if (m_resultsView != nullptr)
        {
            m_resultsView->setColumnHidden(ResultsModel::SizeColumn, compact);
            m_resultsView->setColumnHidden(ResultsModel::ModifiedColumn, compact);
            m_resultsView->setColumnHidden(ResultsModel::TypeColumn, compact);
        }
    });

    auto* escapeShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    escapeShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escapeShortcut, &QShortcut::activated, this, &FindPanel::closeRequested);

    updateTypeFields();
    updateDateTimeSizeFields();
    updateButtons();
}

FindPanel::~FindPanel()
{
    m_closing = true;
    m_cancelRequested = true;
    ++m_indexSearchToken;
    ++m_validateToken;
    if (m_liveFilterTimer != nullptr)
    {
        m_liveFilterTimer->stop();
    }
    if (m_flushTimer != nullptr)
    {
        m_flushTimer->stop();
    }
    if (m_indexChunkTimer != nullptr)
    {
        m_indexChunkTimer->stop();
    }
    m_pendingMatches.clear();
    m_indexPendingRecords.clear();
    if (m_indexCancelFlag)
    {
        *m_indexCancelFlag = true;
    }
    if (m_validateWatcher != nullptr)
    {
        // Detach instead of destroying the watcher while its future still
        // runs; it deletes itself once the worker has finished.
        auto* watcher = std::exchange(m_validateWatcher, nullptr);
        watcher->disconnect(this);
        watcher->cancel();
        watcher->setParent(nullptr);
        if (watcher->isFinished())
        {
            watcher->deleteLater();
        }
        else
        {
            QObject::connect(watcher, &QFutureWatcherBase::finished, watcher,
                             [watcher] { watcher->deleteLater(); });
        }
    }
    if (m_indexWatcher != nullptr)
    {
        // Never block the GUI and never destroy the watcher or the index
        // while the worker may still dereference them. The cancel flag makes
        // the SQLite query stop early; both objects stay alive (detached from
        // this panel) until the finished signal arrives.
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

QWidget* FindPanel::buildLeftColumn(QWidget* parent)
{
    auto* column = new QWidget(parent);
    auto* grid = new QGridLayout(column);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(6);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(2, 1);
    grid->setColumnStretch(3, 1);

    // --- Name row -----------------------------------------------------------
    auto* nameLabel = new QLabel(tr("Name:"), column);
    m_nameCombo = new QComboBox(column);
    m_nameCombo->setEditable(true);
    m_nameCombo->setInsertPolicy(QComboBox::NoInsert);
    m_nameCombo->lineEdit()->setClearButtonEnabled(true);
    m_nameCombo->lineEdit()->setPlaceholderText(tr("Text, *mask or regular expression (live filter)"));
    m_nameCombo->setAccessibleName(tr("Name"));
    m_nameCombo->setToolTip(tr("Live filter of the active panel as you type.\n"
                               "Text is a prefix match, * and ? are wildcards, regex syntax is a regular expression."));
    grid->addWidget(nameLabel, 0, 0);
    grid->addWidget(m_nameCombo, 0, 1, 1, 3);

    m_nameWildcards = new QCheckBox(tr("Wildcards"), column);
    m_nameAnyWord = new QCheckBox(tr("Any word"), column);
    m_nameCase = new QCheckBox(tr("Case sensitive"), column);
    m_nameRegex = new QCheckBox(tr("Regular expressions"), column);
    m_nameDiacritics = new QCheckBox(tr("Ignore diacritics"), column);
    m_namePartial = new QCheckBox(tr("Partial match"), column);
    m_namePartial->setChecked(true);
    m_nameWildcards->setToolTip(tr("Treat the name pattern as wildcards (* and ?)"));
    m_nameRegex->setToolTip(tr("Treat the name pattern as a regular expression"));
    m_namePartial->setToolTip(tr("Text matches from the start of the name; uncheck for an exact whole-name match"));
    auto* nameOptions = new QWidget(column);
    auto* nameOptionsGrid = new QGridLayout(nameOptions);
    nameOptionsGrid->setContentsMargins(0, 0, 0, 0);
    nameOptionsGrid->setHorizontalSpacing(8);
    nameOptionsGrid->setVerticalSpacing(4);
    nameOptionsGrid->addWidget(m_nameWildcards, 0, 0);
    nameOptionsGrid->addWidget(m_nameAnyWord, 0, 1);
    nameOptionsGrid->addWidget(m_nameCase, 0, 2);
    nameOptionsGrid->addWidget(m_nameRegex, 1, 0);
    nameOptionsGrid->addWidget(m_nameDiacritics, 1, 1);
    nameOptionsGrid->addWidget(m_namePartial, 1, 2);
    nameOptionsGrid->setColumnStretch(3, 1);
    grid->addWidget(nameOptions, 1, 1, 1, 3);

    // --- Contains row -------------------------------------------------------
    auto* containsLabel = new QLabel(tr("Contains:"), column);
    m_containsCombo = new QComboBox(column);
    m_containsCombo->setEditable(true);
    m_containsCombo->setInsertPolicy(QComboBox::NoInsert);
    m_containsCombo->lineEdit()->setClearButtonEnabled(true);
    m_containsCombo->lineEdit()->setPlaceholderText(tr("Text or pattern inside files (used by Find)"));
    m_containsCombo->setAccessibleName(tr("Contains"));
    m_containsCombo->setObjectName(QStringLiteral("fcContainsCombo"));
    grid->addWidget(containsLabel, 2, 0);
    grid->addWidget(m_containsCombo, 2, 1, 1, 3);

    m_containsWildcards = new QCheckBox(tr("Wildcards"), column);
    m_containsAnyWord = new QCheckBox(tr("Any word"), column);
    m_containsCase = new QCheckBox(tr("Case sensitive"), column);
    m_containsUtf8 = new QCheckBox(tr("UTF-8"), column);
    m_containsUtf8->setChecked(true);
    m_containsRegex = new QCheckBox(tr("Regular expressions"), column);
    m_containsDiacritics = new QCheckBox(tr("Ignore diacritics"), column);
    m_containsPartial = new QCheckBox(tr("Partial match"), column);
    m_containsPartial->setObjectName(QStringLiteral("fcContainsPartial"));
    m_containsPartial->setChecked(true);
    m_containsPartial->setToolTip(tr("Uncheck to require the whole file content to match the pattern"));
    auto* containsOptions = new QWidget(column);
    auto* containsGrid = new QGridLayout(containsOptions);
    containsGrid->setContentsMargins(0, 0, 0, 0);
    containsGrid->setHorizontalSpacing(8);
    containsGrid->setVerticalSpacing(4);
    containsGrid->addWidget(m_containsWildcards, 0, 0);
    containsGrid->addWidget(m_containsAnyWord, 0, 1);
    containsGrid->addWidget(m_containsCase, 0, 2);
    containsGrid->addWidget(m_containsUtf8, 0, 3);
    containsGrid->addWidget(m_containsRegex, 1, 0);
    containsGrid->addWidget(m_containsDiacritics, 1, 1);
    containsGrid->addWidget(m_containsPartial, 1, 2);
    containsGrid->setColumnStretch(4, 1);
    grid->addWidget(containsOptions, 3, 1, 1, 3);

    // --- Type ---------------------------------------------------------------
    auto* typeLabel = new QLabel(tr("Type:"), column);
    m_typeCombo = new QComboBox(column);
    m_typeCombo->addItem(tr("All files and folders"), AllEntries);
    m_typeCombo->addItem(tr("Files only"), FilesOnly);
    m_typeCombo->addItem(tr("Folders only"), FoldersOnly);
    m_typeCombo->addItem(tr("Archives"), ArchivesOnly);
    m_typeCombo->addItem(tr("Custom extensions..."), CustomExtensions);
    m_typeExtCombo = new QComboBox(column);
    m_typeExtCombo->setEditable(true);
    m_typeExtCombo->setInsertPolicy(QComboBox::NoInsert);
    m_typeExtCombo->lineEdit()->setClearButtonEnabled(true);
    m_typeExtCombo->setToolTip(tr("Extension masks for Custom extensions, e.g. *.exe; *.dll"));
    auto* typeRow = new QWidget(column);
    auto* typeRowLayout = new QHBoxLayout(typeRow);
    typeRowLayout->setContentsMargins(0, 0, 0, 0);
    typeRowLayout->setSpacing(6);
    typeRowLayout->addWidget(m_typeCombo, 0);
    typeRowLayout->addWidget(m_typeExtCombo, 1);
    grid->addWidget(typeLabel, 4, 0);
    grid->addWidget(typeRow, 4, 1, 1, 3);

    // --- Date ---------------------------------------------------------------
    auto* dateLabel = new QLabel(tr("Date:"), column);
    m_dateCombo = new QComboBox(column);
    m_dateCombo->addItem(tr("Ignore"));
    m_dateCombo->addItem(tr("Newer than"));
    m_dateCombo->addItem(tr("Older than"));
    m_dateEdit = new QDateEdit(QDate::currentDate(), column);
    m_dateEdit->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
    m_dateEdit->setCalendarPopup(true);
    auto* dateRow = new QWidget(column);
    auto* dateRowLayout = new QHBoxLayout(dateRow);
    dateRowLayout->setContentsMargins(0, 0, 0, 0);
    dateRowLayout->setSpacing(6);
    dateRowLayout->addWidget(m_dateCombo, 0);
    dateRowLayout->addWidget(m_dateEdit, 1);
    grid->addWidget(dateLabel, 5, 0);
    grid->addWidget(dateRow, 5, 1, 1, 3);

    // --- Time ---------------------------------------------------------------
    auto* timeLabel = new QLabel(tr("Time:"), column);
    m_timeCombo = new QComboBox(column);
    m_timeCombo->addItem(tr("Ignore"));
    m_timeCombo->addItem(tr("After"));
    m_timeCombo->addItem(tr("Before"));
    m_timeEdit = new QTimeEdit(QTime(12, 0), column);
    m_timeEdit->setDisplayFormat(QStringLiteral("HH:mm"));
    auto* timeRow = new QWidget(column);
    auto* timeRowLayout = new QHBoxLayout(timeRow);
    timeRowLayout->setContentsMargins(0, 0, 0, 0);
    timeRowLayout->setSpacing(6);
    timeRowLayout->addWidget(m_timeCombo, 0);
    timeRowLayout->addWidget(m_timeEdit, 1);
    grid->addWidget(timeLabel, 6, 0);
    grid->addWidget(timeRow, 6, 1, 1, 3);

    // --- Size ---------------------------------------------------------------
    auto* sizeLabel = new QLabel(tr("Size:"), column);
    m_sizeCombo = new QComboBox(column);
    m_sizeCombo->addItem(tr("Ignore"));
    m_sizeCombo->addItem(tr("At least"));
    m_sizeCombo->addItem(tr("At most"));
    m_sizeCombo->addItem(tr("Between"));
    m_sizeMinSpin = new QSpinBox(column);
    m_sizeMinSpin->setRange(0, 2000000000);
    m_sizeMinSpin->setValue(1);
    m_sizeMaxSpin = new QSpinBox(column);
    m_sizeMaxSpin->setRange(0, 2000000000);
    m_sizeMaxSpin->setValue(100);
    m_sizeToLabel = new QLabel(tr("to"), column);
    m_sizeUnitCombo = new QComboBox(column);
    m_sizeUnitCombo->addItem(tr("KB"), 1024LL);
    m_sizeUnitCombo->addItem(tr("MB"), 1024LL * 1024LL);
    m_sizeUnitCombo->addItem(tr("GB"), 1024LL * 1024LL * 1024LL);
    m_sizeUnitCombo->setCurrentIndex(1);
    auto* sizeRow = new QWidget(column);
    auto* sizeRowLayout = new QHBoxLayout(sizeRow);
    sizeRowLayout->setContentsMargins(0, 0, 0, 0);
    sizeRowLayout->setSpacing(6);
    sizeRowLayout->addWidget(m_sizeCombo, 0);
    sizeRowLayout->addWidget(m_sizeMinSpin);
    sizeRowLayout->addWidget(m_sizeToLabel);
    sizeRowLayout->addWidget(m_sizeMaxSpin);
    sizeRowLayout->addWidget(m_sizeUnitCombo);
    sizeRowLayout->addStretch(1);
    grid->addWidget(sizeLabel, 7, 0);
    grid->addWidget(sizeRow, 7, 1, 1, 3);
    grid->setRowStretch(8, 1);

    // --- Signals ------------------------------------------------------------
    // QLineEdit::textEdited is emitted synchronously before textChanged (and
    // therefore before QComboBox::editTextChanged) only for user edits. Use
    // it to coalesce fast typing; programmatic/preset edits apply at once.
    connect(m_nameCombo->lineEdit(), &QLineEdit::textEdited, this, [this](const QString&) {
        m_nameTextEdited = true;
    });
    connect(m_nameCombo, &QComboBox::editTextChanged, this, [this](const QString&) {
        const bool typed = std::exchange(m_nameTextEdited, false);
        onNameEdited(typed);
    });
    connect(m_nameCombo->lineEdit(), &QLineEdit::returnPressed, this, &FindPanel::startFind);
    connect(m_containsCombo->lineEdit(), &QLineEdit::returnPressed, this, &FindPanel::startFind);

    connect(m_nameWildcards, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked && m_nameRegex->isChecked())
        {
            const QSignalBlocker blocker(m_nameRegex);
            m_nameRegex->setChecked(false);
        }
        onNameEdited(false);
    });
    connect(m_nameRegex, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked && m_nameWildcards->isChecked())
        {
            const QSignalBlocker blocker(m_nameWildcards);
            m_nameWildcards->setChecked(false);
        }
        onNameEdited(false);
    });
    for (QCheckBox* check : {m_nameAnyWord, m_nameCase, m_nameDiacritics, m_namePartial})
    {
        connect(check, &QCheckBox::toggled, this, [this](bool) { onNameEdited(false); });
    }
    connect(m_containsWildcards, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked && m_containsRegex->isChecked())
        {
            const QSignalBlocker blocker(m_containsRegex);
            m_containsRegex->setChecked(false);
        }
    });
    connect(m_containsRegex, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked && m_containsWildcards->isChecked())
        {
            const QSignalBlocker blocker(m_containsWildcards);
            m_containsWildcards->setChecked(false);
        }
    });
    connect(m_typeCombo, &QComboBox::currentIndexChanged, this, [this](int) { updateTypeFields(); });
    connect(m_dateCombo, &QComboBox::currentIndexChanged, this, [this](int) { updateDateTimeSizeFields(); });
    connect(m_timeCombo, &QComboBox::currentIndexChanged, this, [this](int) { updateDateTimeSizeFields(); });
    connect(m_sizeCombo, &QComboBox::currentIndexChanged, this, [this](int) { updateDateTimeSizeFields(); });

    return column;
}

QWidget* FindPanel::buildRightColumn(QWidget* parent)
{
    auto* column = new QWidget(parent);
    auto* grid = new QGridLayout(column);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(6);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(2, 1);

    // --- Look in ------------------------------------------------------------
    auto* lookLabel = new QLabel(tr("Look in:"), column);
    m_locations = new ChipBox(column);
    m_locations->setPaths(true);
    m_locations->addProvider = [this] {
        const QString start = m_activePanelPath.isEmpty() ? QDir::homePath() : m_activePanelPath;
        const QString directory = QFileDialog::getExistingDirectory(this, tr("Add search folder"), start);
        return directory.isEmpty() ? QString() : QDir::toNativeSeparators(QDir::cleanPath(directory));
    };
    grid->addWidget(lookLabel, 0, 0, Qt::AlignTop);
    grid->addWidget(m_locations, 0, 1, 1, 2);

    auto* lookOptions = new QWidget(column);
    auto* lookOptionsLayout = new QVBoxLayout(lookOptions);
    lookOptionsLayout->setContentsMargins(0, 0, 0, 0);
    lookOptionsLayout->setSpacing(4);
    auto* lookRow1 = new QHBoxLayout();
    lookRow1->setContentsMargins(0, 0, 0, 0);
    lookRow1->setSpacing(14);
    m_subdirsCheck = new QCheckBox(tr("Include subfolders"), lookOptions);
    m_subdirsCheck->setChecked(true);
    m_archivesCheck = new QCheckBox(tr("Search in archives"), lookOptions);
    m_archivesCheck->setToolTip(tr("Also search inside supported archive files (one nesting level)"));
    lookRow1->addWidget(m_subdirsCheck);
    lookRow1->addWidget(m_archivesCheck);
    lookRow1->addStretch(1);
    auto* lookRow2 = new QHBoxLayout();
    lookRow2->setContentsMargins(0, 0, 0, 0);
    m_hideUacCheck = new QCheckBox(tr("Hide UAC prompts"), lookOptions);
    m_hideUacCheck->setChecked(true);
    m_hideUacCheck->setToolTip(tr("Skip protected system folders that would trigger UAC prompts"));
    lookRow2->addWidget(m_hideUacCheck);
    lookRow2->addStretch(1);
    lookOptionsLayout->addLayout(lookRow1);
    lookOptionsLayout->addLayout(lookRow2);
    grid->addWidget(lookOptions, 1, 1, 1, 2);

    // --- Exclude ------------------------------------------------------------
    auto* excludeLabel = new QLabel(tr("Exclude:"), column);
    m_excludes = new ChipBox(column);
    m_excludes->setPaths(false);
    m_excludes->setItems({QStringLiteral("$Recycle.Bin\\*"), QStringLiteral("System Volume Information\\*")});
    m_excludes->addProvider = [this] {
        bool ok = false;
        const QString pattern = QInputDialog::getText(this, tr("Exclude"), tr("Wildcard mask (e.g. *.tmp or build\\*):"),
                                                      QLineEdit::Normal, QString(), &ok)
                                    .trimmed();
        return ok ? pattern : QString();
    };
    grid->addWidget(excludeLabel, 2, 0, Qt::AlignTop);
    grid->addWidget(m_excludes, 2, 1, 1, 2);

    // --- Index --------------------------------------------------------------
    auto* indexLabel = new QLabel(tr("Search with index:"), column);
    m_indexCombo = new QComboBox(column);
    m_indexCombo->addItem(tr("Off (live search)"));
    m_indexCombo->addItem(tr("Use file index (if built)"));
    m_indexCombo->setToolTip(tr("Use the fast file index for this folder when it exists; "
                                "unsupported queries fall back to a live search"));
    grid->addWidget(indexLabel, 3, 0);
    grid->addWidget(m_indexCombo, 3, 1, 1, 2);

    // --- Show results in ----------------------------------------------------
    auto* resultsLabel = new QLabel(tr("Show results in:"), column);
    m_resultsSourceCombo = new QComboBox(column);
    m_resultsSourceCombo->addItem(tr("Find panel"));
    m_resultsSourceCombo->addItem(tr("Floating window"));
    m_resultsViewCombo = new QComboBox(column);
    m_resultsViewCombo->addItem(tr("Search results"));
    m_resultsViewCombo->addItem(tr("Compact list"));
    auto* resultsRow = new QHBoxLayout();
    resultsRow->setContentsMargins(0, 0, 0, 0);
    resultsRow->setSpacing(6);
    resultsRow->addWidget(m_resultsSourceCombo, 1);
    resultsRow->addWidget(m_resultsViewCombo, 1);
    grid->addWidget(resultsLabel, 4, 0);
    grid->addLayout(resultsRow, 4, 1, 1, 2);

    m_clearPreviousCheck = new QCheckBox(tr("Clear previous results"), column);
    m_clearPreviousCheck->setChecked(true);
    grid->addWidget(m_clearPreviousCheck, 5, 1, 1, 2);
    grid->setRowStretch(6, 1);

    return column;
}

QWidget* FindPanel::buildResultsArea(QWidget* parent)
{
    auto* container = new QWidget(parent);
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 4, 0, 0);
    layout->setSpacing(0);
    m_model = new ResultsModel(this);
    m_resultsView = new QTableView(container);
    m_resultsView->setModel(m_model);
    m_resultsView->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_resultsView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_resultsView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_resultsView->setAlternatingRowColors(true);
    m_resultsView->setWordWrap(false);
    m_resultsView->setTextElideMode(Qt::ElideMiddle);
    m_resultsView->verticalHeader()->hide();
    auto* header = m_resultsView->horizontalHeader();
    header->setStretchLastSection(false);
    header->setSectionResizeMode(ResultsModel::NameColumn, QHeaderView::Stretch);
    header->setSectionResizeMode(ResultsModel::FolderColumn, QHeaderView::Stretch);
    // Interactive + sensible fixed widths: ResizeToContents recalculated the
    // whole column on every inserted batch (quadratic on big result sets).
    header->setSectionResizeMode(ResultsModel::SizeColumn, QHeaderView::Interactive);
    header->setSectionResizeMode(ResultsModel::ModifiedColumn, QHeaderView::Interactive);
    header->setSectionResizeMode(ResultsModel::TypeColumn, QHeaderView::Interactive);
    const QFontMetrics metrics = fontMetrics();
    header->resizeSection(ResultsModel::SizeColumn,
                          std::max(72, metrics.horizontalAdvance(QStringLiteral("9999.9 MB")) + 24));
    header->resizeSection(ResultsModel::ModifiedColumn,
                          std::max(124, metrics.horizontalAdvance(QStringLiteral("2026-12-18 23:59")) + 24));
    header->resizeSection(ResultsModel::TypeColumn,
                          std::max(90, metrics.horizontalAdvance(QStringLiteral("TAR.GZ File")) + 24));
    m_resultsView->setAccessibleName(tr("Search results"));
    m_resultsView->setAccessibleDescription(tr("Activate a result to open its folder in the active panel"));
    connect(m_resultsView, &QTableView::activated, this, [this](const QModelIndex& index) {
        if (!index.isValid())
        {
            return;
        }
        const QString path = m_model->pathAt(index.row());
        if (!path.isEmpty())
        {
            emit resultActivated(path);
        }
    });
    layout->addWidget(m_resultsView, 1);
    return container;
}

void FindPanel::focusNameField()
{
    m_nameCombo->setFocus(Qt::ShortcutFocusReason);
    m_nameCombo->lineEdit()->selectAll();
}

void FindPanel::ensureLocation(const QString& path)
{
    if (path.isEmpty())
    {
        return;
    }
    const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(path));
    if (cleaned.isEmpty())
    {
        return;
    }
    const QString display = QDir::toNativeSeparators(cleaned);
    const QStringList current = m_locations->items();
    if (current.isEmpty())
    {
        m_locations->addItem(display);
        m_autoLocation = display;
        return;
    }
    // The chip auto-filled from the previous active folder follows the
    // active panel until the user adds or removes chips themselves.
    if (!m_autoLocation.isEmpty() && current.size() == 1
        && current.first().compare(m_autoLocation, Qt::CaseInsensitive) == 0
        && current.first().compare(display, Qt::CaseInsensitive) != 0)
    {
        m_locations->setItems({display});
        m_autoLocation = display;
    }
}

void FindPanel::syncNameFilter(const NameFilter& filter)
{
    if (m_liveFilterTimer != nullptr)
    {
        m_liveFilterTimer->stop();
    }
    m_hasPendingLiveFilter = false;
    m_syncingName = true;
    {
        const QSignalBlocker comboBlocker(m_nameCombo);
        const QSignalBlocker editBlocker(m_nameCombo->lineEdit());
        if (m_nameCombo->currentText() != filter.pattern())
        {
            m_nameCombo->setEditText(filter.pattern());
        }
        const NameFilterOptions& options = filter.options();
        const QSignalBlocker b1(m_nameWildcards);
        const QSignalBlocker b2(m_nameRegex);
        const QSignalBlocker b3(m_nameAnyWord);
        const QSignalBlocker b4(m_nameCase);
        const QSignalBlocker b5(m_nameDiacritics);
        const QSignalBlocker b6(m_namePartial);
        m_nameWildcards->setChecked(options.wildcards && !options.regex);
        m_nameRegex->setChecked(options.regex);
        m_nameAnyWord->setChecked(options.anyWord);
        m_nameCase->setChecked(options.caseSensitive);
        m_nameDiacritics->setChecked(options.ignoreDiacritics);
        m_namePartial->setChecked(options.partial);
    }
    m_syncingName = false;
    m_lastLiveFilterEmpty = filter.isEmpty();
    updateFilterStatus(currentNameFilter());
}

void FindPanel::setActivePanelPath(const QString& path)
{
    m_activePanelPath = path;
}

NameFilterOptions FindPanel::nameOptions() const
{
    NameFilterOptions options;
    options.regex = m_nameRegex->isChecked();
    options.wildcards = m_nameWildcards->isChecked() && !options.regex;
    options.caseSensitive = m_nameCase->isChecked();
    options.anyWord = m_nameAnyWord->isChecked();
    options.ignoreDiacritics = m_nameDiacritics->isChecked();
    options.partial = m_namePartial->isChecked();
    options.smart = !options.regex && !options.wildcards;
    return options;
}

NameFilter FindPanel::currentNameFilter() const
{
    return NameFilter(m_nameCombo->currentText(), nameOptions());
}

bool FindPanel::isSearching() const
{
    return m_searching || m_validating || m_indexWorkerActive;
}

void FindPanel::onNameEdited(bool typed)
{
    if (m_syncingName || m_closing)
    {
        return;
    }
    const NameFilter filter = currentNameFilter();
    updateFilterStatus(filter);
    if (filter.isEmpty() && !m_lastLiveFilterEmpty)
    {
        // Clearing the field (or switching empty options after something was
        // applied) takes effect at once and drops any queued debounce work.
        if (m_liveFilterTimer != nullptr)
        {
            m_liveFilterTimer->stop();
        }
        m_hasPendingLiveFilter = false;
        applyLiveFilter(filter);
        return;
    }
    if (!filter.isEmpty() && typed && m_liveFilterTimer != nullptr)
    {
        if (m_liveFilterTimer->isActive())
        {
            // Fast typing burst: coalesce and apply once the user pauses.
            m_pendingLiveFilter = filter;
            m_hasPendingLiveFilter = true;
            m_liveFilterTimer->start();
            return;
        }
        // Leading edge keeps a single keystroke instant, then the timer
        // coalesces the rest of the burst.
        applyLiveFilter(filter);
        m_liveFilterTimer->start();
        return;
    }
    if (m_liveFilterTimer != nullptr)
    {
        m_liveFilterTimer->stop();
    }
    m_hasPendingLiveFilter = false;
    applyLiveFilter(filter);
}

void FindPanel::onLiveFilterTimeout()
{
    if (m_closing || !m_hasPendingLiveFilter)
    {
        return;
    }
    m_hasPendingLiveFilter = false;
    applyLiveFilter(m_pendingLiveFilter);
}

void FindPanel::applyLiveFilter(const NameFilter& filter)
{
    if (m_closing)
    {
        return;
    }
    // Toggling name options with an empty pattern is semantically a no-op;
    // do not force the panels through a useless reset for it.
    if (filter.isEmpty() && m_lastLiveFilterEmpty)
    {
        return;
    }
    m_lastLiveFilterEmpty = filter.isEmpty();
    emit liveFilterChanged(filter);
}

void FindPanel::flushPendingLiveFilter()
{
    if (m_liveFilterTimer != nullptr)
    {
        m_liveFilterTimer->stop();
    }
    if (m_hasPendingLiveFilter)
    {
        m_hasPendingLiveFilter = false;
        applyLiveFilter(m_pendingLiveFilter);
    }
}

void FindPanel::setStatusPlain(const QString& text)
{
    if (m_statusLabel == nullptr)
    {
        return;
    }
    if (m_statusLabel->text() != text)
    {
        m_statusLabel->setText(text);
    }
}

void FindPanel::setStatusError(const QString& text)
{
    if (m_statusLabel == nullptr)
    {
        return;
    }
    if (!m_statusInvalid)
    {
        const uistyle::Tokens t = uistyle::tokens();
        m_statusLabel->setStyleSheet(QStringLiteral("color: %1;").arg(t.danger.name()));
        m_statusInvalid = true;
    }
    setStatusPlain(text);
}

void FindPanel::clearStatusError()
{
    if (m_statusLabel != nullptr && m_statusInvalid)
    {
        m_statusLabel->setStyleSheet(QString());
        m_statusInvalid = false;
    }
}

void FindPanel::updateFilterStatus(const NameFilter& filter)
{
    if (m_statusLabel == nullptr)
    {
        return;
    }
    if (!filter.isValid())
    {
        setStatusError(tr("Invalid regular expression: %1").arg(filter.errorString()));
        return;
    }
    if (m_statusInvalid)
    {
        clearStatusError();
        if (!m_searching)
        {
            setStatusPlain(tr("Ready"));
        }
    }
}

void FindPanel::updateTypeFields()
{
    const auto mode = static_cast<TypeMode>(m_typeCombo->currentData().toInt());
    const bool custom = mode == CustomExtensions;
    m_typeExtCombo->setEnabled(custom);
    if (custom)
    {
        m_typeExtCombo->lineEdit()->setPlaceholderText(tr("*.exe; *.dll"));
    }
    else if (mode == ArchivesOnly)
    {
        m_typeExtCombo->lineEdit()->setPlaceholderText(archiveExtensions().join(QStringLiteral(", ")));
    }
    else
    {
        m_typeExtCombo->lineEdit()->setPlaceholderText(tr("No extension filter"));
    }
}

void FindPanel::updateDateTimeSizeFields()
{
    const bool dateActive = m_dateCombo->currentIndex() != 0;
    m_dateEdit->setVisible(dateActive);
    m_dateEdit->setEnabled(dateActive);
    const bool timeActive = m_timeCombo->currentIndex() != 0;
    m_timeEdit->setVisible(timeActive);
    m_timeEdit->setEnabled(timeActive);

    const int sizeMode = m_sizeCombo->currentIndex();
    const bool sizeActive = sizeMode != 0;
    m_sizeMinSpin->setVisible(sizeActive && (sizeMode == 1 || sizeMode == 3));
    m_sizeMaxSpin->setVisible(sizeActive && (sizeMode == 2 || sizeMode == 3));
    m_sizeToLabel->setVisible(sizeMode == 3);
    m_sizeUnitCombo->setVisible(sizeActive);
}

void FindPanel::updateButtons()
{
    if (m_findButton != nullptr)
    {
        m_findButton->setText(m_searching ? tr("Stop") : tr("Find"));
    }
    if (m_refineButton != nullptr)
    {
        m_refineButton->setEnabled(!m_searching && m_model != nullptr && m_model->rowCount(QModelIndex()) > 0);
    }
}

QStringList FindPanel::archiveExtensions() const
{
    return {QStringLiteral("zip"), QStringLiteral("7z"),  QStringLiteral("rar"), QStringLiteral("tar"),
            QStringLiteral("gz"),  QStringLiteral("bz2"), QStringLiteral("xz"),  QStringLiteral("cab"),
            QStringLiteral("iso"), QStringLiteral("wim"), QStringLiteral("tgz"), QStringLiteral("tbz"),
            QStringLiteral("txz"), QStringLiteral("zst"), QStringLiteral("lzh")};
}

QString FindPanel::compiledContentPattern(QString* error) const
{
    const QString text = m_containsCombo->currentText();
    if (text.isEmpty())
    {
        return {};
    }
    const bool useRegex = m_containsRegex->isChecked();
    const bool useWildcards = !useRegex && m_containsWildcards->isChecked();
    const bool anyWord = m_containsAnyWord->isChecked();
    if (!useRegex && !useWildcards && !anyWord)
    {
        return {}; // plain literal, handled by contentText + caseSensitive
    }
    const bool caseSensitive = m_containsCase->isChecked();
    QStringList parts;
    if (anyWord)
    {
        parts = text.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    }
    if (parts.isEmpty())
    {
        parts.append(text);
    }
    QStringList sources;
    for (const QString& part : parts)
    {
        if (part.isEmpty())
        {
            continue;
        }
        QString source;
        if (useRegex)
        {
            source = part;
        }
        else if (useWildcards)
        {
            source = QRegularExpression::wildcardToRegularExpression(part);
        }
        else
        {
            source = QRegularExpression::escape(part);
        }
        // Partial match off: the expression must match the entire content.
        if (!m_containsPartial->isChecked())
        {
            source = QRegularExpression::anchoredPattern(source);
        }
        sources.append(QStringLiteral("(?:%1)").arg(source));
    }
    const QString source = (caseSensitive ? QStringLiteral("(?-i)") : QStringLiteral("(?i)")) + sources.join(u'|');
    const QRegularExpression expression(source);
    if (!expression.isValid())
    {
        if (error != nullptr)
        {
            *error = tr("The content regular expression is not valid: %1").arg(expression.errorString());
        }
        return {};
    }
    return source;
}

void FindPanel::buildQueryForRoot(const QString& root, SearchQuery& query, QString* error) const
{
    // Set every mode flag explicitly: the search engine relies on these
    // exact values, and a default-constructed query must never inherit a
    // stale "empty directories only" state from the caller's stack.
    query.includeFiles = true;
    query.includeDirectories = false;
    query.skipSystemDirectories = false;
    query.findDuplicates = false;
    query.emptyFilesOnly = false;
    query.emptyDirectoriesOnly = false;
    query.rootPath = QDir::cleanPath(QDir::fromNativeSeparators(root.trimmed()));

    const NameFilter nameFilter = currentNameFilter();
    if (!nameFilter.isValid())
    {
        if (error != nullptr)
        {
            *error = tr("The regular expression is not valid: %1").arg(nameFilter.errorString());
        }
        return;
    }
    if (!nameFilter.isEmpty())
    {
        const QString source = nameFilter.toRegexPattern();
        if (!source.isEmpty())
        {
            query.nameRegex = (nameFilter.options().caseSensitive ? QStringLiteral("(?-i)") : QStringLiteral("(?i)"))
                              + source;
        }
    }

    // Content filter. Literal text uses contentText + caseSensitive; regex,
    // wildcard and any-word modes compile to contentRegex with an inline
    // case flag so the name and content case options stay independent.
    const QString contentText = m_containsCombo->currentText();
    if (!contentText.isEmpty())
    {
        QString contentError;
        const QString regexSource = compiledContentPattern(&contentError);
        if (!contentError.isEmpty())
        {
            if (error != nullptr)
            {
                *error = contentError;
            }
            return;
        }
        if (!regexSource.isEmpty())
        {
            query.contentRegex = true;
            query.contentText = regexSource;
        }
        else
        {
            query.contentText = contentText;
            query.caseSensitive = m_containsCase->isChecked();
        }
        query.contentUtf8Only = m_containsUtf8->isChecked();
        query.contentIgnoreDiacritics = m_containsDiacritics->isChecked();
        query.contentWholeMatch = !m_containsPartial->isChecked();
    }

    const auto typeMode = static_cast<TypeMode>(m_typeCombo->currentData().toInt());
    query.includeFiles = typeMode != FoldersOnly;
    query.includeDirectories = typeMode == AllEntries || typeMode == FoldersOnly;
    if (typeMode == CustomExtensions && m_typeExtCombo->currentText().trimmed().isEmpty())
    {
        if (error != nullptr)
        {
            *error = tr("Enter at least one extension mask for Custom extensions (e.g. *.exe; *.dll).");
        }
        return;
    }

    if (m_dateCombo->currentIndex() == 1)
    {
        query.modifiedAfter = QDateTime(m_dateEdit->date(), QTime(0, 0));
    }
    else if (m_dateCombo->currentIndex() == 2)
    {
        query.modifiedBefore = QDateTime(m_dateEdit->date(), QTime(23, 59, 59, 999));
    }
    if (m_timeCombo->currentIndex() == 1)
    {
        query.timeAfterSeconds = m_timeEdit->time().msecsSinceStartOfDay() / 1000;
    }
    else if (m_timeCombo->currentIndex() == 2)
    {
        query.timeBeforeSeconds = m_timeEdit->time().msecsSinceStartOfDay() / 1000;
    }

    const qint64 unit = m_sizeUnitCombo->currentData().toLongLong();
    const auto bytesOf = [unit](int value) {
        return static_cast<std::uint64_t>(std::max(0, value)) * static_cast<std::uint64_t>(unit);
    };
    switch (m_sizeCombo->currentIndex())
    {
    case 1:
        query.minSize = bytesOf(m_sizeMinSpin->value());
        break;
    case 2:
        query.maxSize = bytesOf(m_sizeMaxSpin->value());
        break;
    case 3:
    {
        std::uint64_t low = bytesOf(m_sizeMinSpin->value());
        std::uint64_t high = bytesOf(m_sizeMaxSpin->value());
        if (low > high)
        {
            std::swap(low, high);
        }
        query.minSize = low;
        query.maxSize = high;
        break;
    }
    default:
        break;
    }

    query.includeSubdirectories = m_subdirsCheck->isChecked();
    query.searchInsideArchives = m_archivesCheck->isChecked();
    query.archiveDepth = 1;
    query.skipSystemDirectories = m_hideUacCheck->isChecked();

    for (const QString& raw : m_excludes->items())
    {
        QString mask = raw.trimmed();
        if (mask.isEmpty())
        {
            continue;
        }
        mask.replace(u'\\', u'/');
        while (mask.endsWith(u'/'))
        {
            mask.chop(1);
        }
        if (mask.endsWith(QStringLiteral("/*")))
        {
            const QString directory = mask.left(mask.size() - 2);
            if (!directory.isEmpty())
            {
                query.excludeDirectories.append(directory);
            }
        }
        else if (!mask.isEmpty())
        {
            query.excludeDirectories.append(mask);
            query.excludeNameMask =
                query.excludeNameMask.isEmpty() ? mask : query.excludeNameMask + u';' + mask;
        }
    }
}

bool FindPanel::typeAllows(const QString& path, bool isDirectory) const
{
    return typeAllowsRecord(static_cast<int>(m_runningTypeMode), m_runningArchiveExtensions,
                            m_runningTypePatterns, path, isDirectory);
}

bool FindPanel::canUseIndex(const SearchQuery& query, const NameFilter& filter, QString* nameContains) const
{
    if (m_indexCombo->currentIndex() != 1 || m_rootsTotal != 1)
    {
        return false;
    }
    if (!query.includeFiles || query.includeDirectories || query.searchInsideArchives)
    {
        return false;
    }
    if (!query.contentText.isEmpty() || query.timeAfterSeconds >= 0 || query.timeBeforeSeconds >= 0)
    {
        return false;
    }
    if (query.findDuplicates || query.emptyFilesOnly || query.emptyDirectoriesOnly)
    {
        return false;
    }
    if (!query.metadataPredicates.isEmpty())
    {
        return false;
    }
    // The index worker does not post-filter exclusions: only the two default
    // directory exclusions (already unreachable for the indexer) are allowed.
    const QStringList excludes = m_excludes->items();
    const QStringList defaults{QStringLiteral("$Recycle.Bin\\*"), QStringLiteral("System Volume Information\\*")};
    for (const QString& item : excludes)
    {
        if (!defaults.contains(item))
        {
            return false;
        }
    }

    // Name: map literal / simple wildcard patterns to a substring needle;
    // full regex, any-word and diacritics modes need the live engine.
    QString needle;
    if (!filter.isEmpty())
    {
        const NameFilterOptions& options = filter.options();
        if (options.regex || options.anyWord || options.ignoreDiacritics)
        {
            return false;
        }
        QString core = filter.pattern();
        if (options.wildcards || core.contains(u'*') || core.contains(u'?'))
        {
            while (core.startsWith(u'*'))
            {
                core.remove(0, 1);
            }
            while (core.endsWith(u'*'))
            {
                core.chop(1);
            }
            if (core.contains(u'*') || core.contains(u'?') || core.contains(u'[') || core.contains(u']'))
            {
                return false;
            }
        }
        needle = core;
    }
    if (nameContains != nullptr)
    {
        *nameContains = needle;
    }
    return true;
}

void FindPanel::clearResults()
{
    if (m_flushTimer != nullptr)
    {
        m_flushTimer->stop();
    }
    m_pendingMatches.clear();
    m_displayedMatches = 0;
    if (m_model != nullptr)
    {
        m_model->clear();
    }
    updateButtons();
}

void FindPanel::startFind()
{
    if (m_searching)
    {
        return;
    }
    if (m_validating)
    {
        cancelValidation();
    }
    flushPendingLiveFilter();
    const NameFilter nameFilter = currentNameFilter();
    if (!nameFilter.isValid())
    {
        updateFilterStatus(nameFilter);
        focusNameField();
        return;
    }

    QStringList roots;
    for (const QString& item : m_locations->items())
    {
        const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(item));
        if (!cleaned.isEmpty() && !roots.contains(cleaned, Qt::CaseInsensitive))
        {
            roots.append(cleaned);
        }
    }
    if (roots.isEmpty() && !m_activePanelPath.isEmpty())
    {
        ensureLocation(m_activePanelPath);
        const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(m_activePanelPath));
        if (!cleaned.isEmpty())
        {
            roots.append(cleaned);
        }
    }
    if (roots.isEmpty())
    {
        clearStatusError();
        setStatusPlain(tr("Add at least one folder to look in."));
        return;
    }

    // QFileInfo::isDir() can hang on offline network shares, so validate the
    // roots on a worker thread and continue once the result arrives.
    const quint64 token = ++m_validateToken;
    m_validating = true;
    auto* watcher = new QFutureWatcher<QString>(this);
    m_validateWatcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token, roots] {
        if (watcher == m_validateWatcher)
        {
            m_validateWatcher = nullptr;
        }
        // Read the result before scheduling deletion: deleteLater() does not
        // run until the event loop returns, but this keeps the access obviously
        // valid regardless of the watcher's lifetime.
        const QString invalidRoot = watcher->result();
        watcher->deleteLater();
        if (m_closing || token != m_validateToken)
        {
            return;
        }
        m_validating = false;
        if (!invalidRoot.isEmpty())
        {
            clearStatusError();
            setStatusPlain(tr("Folder does not exist: %1").arg(QDir::toNativeSeparators(invalidRoot)));
            updateButtons();
            return;
        }
        const NameFilter currentFilter = currentNameFilter();
        if (!currentFilter.isValid())
        {
            updateFilterStatus(currentFilter);
            focusNameField();
            updateButtons();
            return;
        }
        beginFindWithRoots(roots, currentFilter);
    });
    watcher->setFuture(QtConcurrent::run([roots] {
        for (const QString& root : roots)
        {
            if (!QFileInfo(root).isDir())
            {
                return root;
            }
        }
        return QString{};
    }));
}

void FindPanel::cancelValidation()
{
    ++m_validateToken;
    m_validating = false;
    if (m_validateWatcher != nullptr)
    {
        auto* watcher = std::exchange(m_validateWatcher, nullptr);
        watcher->disconnect(this);
        watcher->cancel();
        watcher->setParent(nullptr);
        if (watcher->isFinished())
        {
            watcher->deleteLater();
        }
        else
        {
            QObject::connect(watcher, &QFutureWatcherBase::finished, watcher,
                             [watcher] { watcher->deleteLater(); });
        }
    }
}

void FindPanel::beginFindWithRoots(const QStringList& roots, const NameFilter& nameFilter)
{
    if (m_closing || m_searching)
    {
        return;
    }
    for (const QString& root : roots)
    {
        QString error;
        SearchQuery probe;
        buildQueryForRoot(root, probe, &error);
        if (!error.isEmpty())
        {
            clearStatusError();
            setStatusPlain(error);
            return;
        }
    }

    if (m_clearPreviousCheck->isChecked())
    {
        clearResults();
    }
    {
        const QSignalBlocker comboBlocker(m_nameCombo);
        const QSignalBlocker editBlocker(m_nameCombo->lineEdit());
        if (!m_nameCombo->currentText().isEmpty() && m_nameCombo->findText(m_nameCombo->currentText()) < 0)
        {
            m_nameCombo->insertItem(0, m_nameCombo->currentText());
            m_nameCombo->setCurrentIndex(0);
        }
    }

    m_pendingRootPaths = roots;
    m_rootsTotal = static_cast<int>(roots.size());
    m_rootsDone = 0;
    m_runningNameFilter = nameFilter;
    m_runningTypeMode = static_cast<TypeMode>(m_typeCombo->currentData().toInt());
    m_runningArchiveExtensions.clear();
    for (const QString& extension : archiveExtensions())
    {
        m_runningArchiveExtensions.append(extension.toLower());
    }
    m_runningTypePatterns.clear();
    if (m_runningTypeMode == CustomExtensions)
    {
        const QStringList tokens =
            m_typeExtCombo->currentText().split(QRegularExpression(QStringLiteral("[;,]")), Qt::SkipEmptyParts);
        for (const QString& raw : tokens)
        {
            QString mask = raw.trimmed();
            if (mask.isEmpty())
            {
                continue;
            }
            if (!mask.contains(u'*') && !mask.contains(u'?') && !mask.contains(u'.'))
            {
                mask = QStringLiteral("*.") + mask;
            }
            else if (mask.startsWith(u'.') && !mask.contains(u'*') && !mask.contains(u'?'))
            {
                mask.prepend(u'*');
            }
            m_runningTypePatterns.append(QRegularExpression(
                QRegularExpression::anchoredPattern(QRegularExpression::wildcardToRegularExpression(mask)),
                QRegularExpression::CaseInsensitiveOption));
        }
    }

    m_searching = true;
    m_cancelRequested = false;
    m_lastProgressMsec = 0;
    clearStatusError();
    setStatusPlain(tr("Searching..."));
    updateButtons();
    if (m_resultsContainer != nullptr && !m_resultsContainer->isVisible())
    {
        m_resultsContainer->show();
        emit resultsVisibilityChanged(true);
    }
    startNextRoot();
}

void FindPanel::stopFind()
{
    if (m_validating)
    {
        cancelValidation();
        setStatusPlain(tr("Ready"));
        updateButtons();
        return;
    }
    if (!m_searching)
    {
        return;
    }
    m_cancelRequested = true;
    m_pendingRootPaths.clear();
    if (m_indexWorkerActive)
    {
        // The QtConcurrent query cannot be cancelled in place; invalidate its
        // token, ask the post-filter to stop early and wait for the watcher
        // finished signal before allowing another search to start.
        ++m_indexSearchToken;
        if (m_indexCancelFlag)
        {
            *m_indexCancelFlag = true;
        }
        if (m_indexWatcher != nullptr)
        {
            m_indexWatcher->cancel();
        }
        if (m_findButton != nullptr)
        {
            m_findButton->setEnabled(false);
        }
        setStatusPlain(tr("Stopping..."));
        return;
    }
    if (!m_indexPendingRecords.isEmpty()
        || (m_indexChunkTimer != nullptr && m_indexChunkTimer->isActive()))
    {
        if (m_indexChunkTimer != nullptr)
        {
            m_indexChunkTimer->stop();
        }
        m_indexPendingRecords.clear();
        m_indexPendingPos = 0;
        finishSearch(true);
        return;
    }
    if (m_engine == nullptr || !m_engine->isRunning())
    {
        finishSearch(true);
        return;
    }
    if (m_findButton != nullptr)
    {
        m_findButton->setEnabled(false);
    }
    setStatusPlain(tr("Stopping..."));
    m_engine->cancel();
}

void FindPanel::startNextRoot()
{
    if (m_pendingRootPaths.isEmpty())
    {
        finishSearch(false);
        return;
    }
    const QString root = m_pendingRootPaths.takeFirst();
    SearchQuery query;
    QString error;
    buildQueryForRoot(root, query, &error);
    if (!error.isEmpty())
    {
        setStatusPlain(error);
        finishSearch(true);
        return;
    }
    QString nameContains;
    if (canUseIndex(query, m_runningNameFilter, &nameContains))
    {
        startIndexedSearch(query, nameContains);
        return;
    }
    setStatusPlain(m_rootsTotal > 1 ? tr("Searching %1 (%2 of %3)...")
                                          .arg(QDir::toNativeSeparators(query.rootPath))
                                          .arg(m_rootsDone + 1)
                                          .arg(m_rootsTotal)
                                    : tr("Searching %1...").arg(QDir::toNativeSeparators(query.rootPath)));
    m_engine->start(query);
}

void FindPanel::startIndexedSearch(const SearchQuery& query, const QString& nameContains)
{
    if (m_indexWorkerActive)
    {
        setStatusPlain(tr("Index unavailable for this folder - live search"));
        m_engine->start(query);
        return;
    }
    const QString cleanedRoot = QDir::cleanPath(QDir::fromNativeSeparators(query.rootPath));
    const bool sameRoot = m_index->rootPath().compare(cleanedRoot, Qt::CaseInsensitive) == 0;
    // open() mutates FileIndex state and must not run while a query worker is
    // reading it; m_indexWorkerActive above guarantees that. Reusing the
    // already-opened root avoids needless opens too.
    if (!QFileInfo::exists(FileIndex::databasePathForRoot(cleanedRoot))
        || (!sameRoot && !m_index->open(cleanedRoot)) || m_index->isBusy())
    {
        setStatusPlain(tr("Index unavailable for this folder - live search"));
        m_engine->start(query);
        return;
    }

    FileIndexQuery indexQuery;
    indexQuery.nameContains = nameContains;
    const auto typeMode = static_cast<TypeMode>(m_typeCombo->currentData().toInt());
    if (typeMode == ArchivesOnly)
    {
        indexQuery.extensions = m_runningArchiveExtensions;
    }
    else if (typeMode == CustomExtensions)
    {
        const QStringList tokens =
            m_typeExtCombo->currentText().split(QRegularExpression(QStringLiteral("[;,]")), Qt::SkipEmptyParts);
        for (const QString& raw : tokens)
        {
            QString mask = raw.trimmed();
            if (mask.isEmpty())
            {
                continue;
            }
            while (mask.startsWith(u'*'))
            {
                mask.remove(0, 1);
            }
            if (mask.startsWith(u'.'))
            {
                mask.remove(0, 1);
            }
            if (!mask.isEmpty() && !mask.contains(u'*') && !mask.contains(u'?') && !mask.contains(u'['))
            {
                indexQuery.extensions.append(mask.toLower());
            }
        }
        if (indexQuery.extensions.isEmpty())
        {
            setStatusPlain(tr("Index cannot serve these extension masks - live search"));
            m_engine->start(query);
            return;
        }
    }
    indexQuery.minSize = static_cast<qint64>(std::min<std::uint64_t>(query.minSize, 0x7fffffffffffffffULL));
    indexQuery.maxSize = query.maxSize == 0
                             ? 0
                             : static_cast<qint64>(std::min<std::uint64_t>(query.maxSize, 0x7fffffffffffffffULL));
    if (query.modifiedAfter.isValid())
    {
        indexQuery.modifiedAfterTicks = ticksFromDateTime(query.modifiedAfter);
    }
    if (query.modifiedBefore.isValid())
    {
        indexQuery.modifiedBeforeTicks = ticksFromDateTime(query.modifiedBefore);
    }
    indexQuery.attributeRequired = query.attributeRequired;
    indexQuery.attributeForbidden = query.attributeForbidden;

    const quint64 token = ++m_indexSearchToken;
    if (m_indexWatcher != nullptr)
    {
        m_indexWatcher->deleteLater();
        m_indexWatcher = nullptr;
    }
    m_indexCancelFlag = std::make_shared<std::atomic_bool>(false);
    m_indexWorkerActive = true;
    setStatusPlain(tr("Searching index..."));
    auto* watcher = new QFutureWatcher<QList<SearchMatchRecord>>(this);
    m_indexWatcher = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, token] {
        if (m_closing || watcher != m_indexWatcher)
        {
            return;
        }
        m_indexWatcher = nullptr;
        m_indexWorkerActive = false;
        const bool stale = token != m_indexSearchToken || m_cancelRequested;
        if (stale || watcher->isCanceled() || !m_searching)
        {
            watcher->deleteLater();
            if (m_searching)
            {
                finishSearch(true);
            }
            return;
        }
        m_indexPendingRecords = watcher->result();
        watcher->deleteLater();
        m_indexPendingPos = 0;
        if (m_indexPendingRecords.isEmpty())
        {
            handleFinished(-1, 0, false);
            return;
        }
        setStatusPlain(tr("Adding results..."));
        m_indexChunkTimer->start(0);
    });
    const NameFilter nameFilter = m_runningNameFilter;
    const int typeModeValue = static_cast<int>(m_runningTypeMode);
    const QStringList archiveExts = m_runningArchiveExtensions;
    const QList<QRegularExpression> typePatterns = m_runningTypePatterns;
    const std::shared_ptr<std::atomic_bool> cancelFlag = m_indexCancelFlag;
    watcher->setFuture(QtConcurrent::run([index = m_index, indexQuery, nameFilter, typeModeValue, archiveExts,
                                          typePatterns, cancelFlag] {
        QList<SearchMatchRecord> kept;
        if (cancelFlag->load(std::memory_order_relaxed))
        {
            return kept;
        }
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
            if (!nameFilter.isEmpty() && !nameFilter.matches(leafNameView(match.path)))
            {
                continue;
            }
            if (!typeAllowsRecord(typeModeValue, archiveExts, typePatterns, match.path, false))
            {
                continue;
            }
            kept.append(SearchMatchRecord{match.path, match.size, match.modifiedTicks, false});
        }
        return kept;
    }));
}

void FindPanel::processIndexChunk()
{
    if (m_closing || !m_searching)
    {
        if (m_indexChunkTimer != nullptr)
        {
            m_indexChunkTimer->stop();
        }
        m_indexPendingRecords.clear();
        m_indexPendingPos = 0;
        return;
    }
    if (m_cancelRequested)
    {
        if (m_indexChunkTimer != nullptr)
        {
            m_indexChunkTimer->stop();
        }
        m_indexPendingRecords.clear();
        m_indexPendingPos = 0;
        finishSearch(true);
        return;
    }
    constexpr qsizetype kChunkSize = 512;
    const qsizetype total = m_indexPendingRecords.size();
    if (m_indexPendingPos < total)
    {
        const qsizetype count = std::min(kChunkSize, total - m_indexPendingPos);
        m_model->addMatchesRange(m_indexPendingRecords, m_indexPendingPos, count);
        m_indexPendingPos += count;
        m_displayedMatches += static_cast<int>(count);
    }
    if (m_indexPendingPos >= total)
    {
        m_indexPendingRecords.clear();
        m_indexPendingPos = 0;
        handleFinished(-1, static_cast<int>(total), false);
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastProgressMsec >= 100)
    {
        m_lastProgressMsec = now;
        setStatusPlain(tr("Adding results... %1 / %2").arg(m_indexPendingPos).arg(total));
    }
    m_indexChunkTimer->start(0);
}

void FindPanel::handleMatches(const QList<SearchMatchRecord>& batch)
{
    if (batch.isEmpty() || m_closing || !m_searching || m_cancelRequested)
    {
        return;
    }
    // The live engine already applied the name regex and the
    // files/folders selection built into the query; only the extension-
    // based type modes (archives/custom masks) are UI-side filters.
    if (m_runningTypeMode != ArchivesOnly && m_runningTypeMode != CustomExtensions)
    {
        queueMatches(batch);
        return;
    }
    QList<SearchMatchRecord> kept;
    kept.reserve(batch.size());
    for (const SearchMatchRecord& record : batch)
    {
        if (!typeAllows(record.path, record.isDirectory))
        {
            continue;
        }
        kept.append(record);
    }
    queueMatches(kept);
}

void FindPanel::queueMatches(const QList<SearchMatchRecord>& batch)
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
        m_flushTimer->start();
    }
}

void FindPanel::flushPendingMatches()
{
    if (m_pendingMatches.isEmpty())
    {
        return;
    }
    if (m_flushTimer != nullptr)
    {
        m_flushTimer->stop();
    }
    QList<SearchMatchRecord> batch = std::move(m_pendingMatches);
    m_pendingMatches.clear();
    m_model->addMatches(batch);
    m_displayedMatches += static_cast<int>(batch.size());
    updateButtons();
}

void FindPanel::handleFinished(int scannedFiles, int matches, bool cancelled)
{
    if (!m_searching)
    {
        return;
    }
    Q_UNUSED(matches);
    if (cancelled || m_cancelRequested)
    {
        finishSearch(true);
        return;
    }
    ++m_rootsDone;
    if (!m_pendingRootPaths.isEmpty())
    {
        startNextRoot();
        return;
    }
    clearStatusError();
    setStatusPlain(scannedFiles < 0
                       ? tr("Finished (index): %1 matches").arg(m_displayedMatches)
                       : tr("Finished: %1 files scanned, %2 matches")
                             .arg(scannedFiles)
                             .arg(m_displayedMatches));
    finishSearch(false);
}

void FindPanel::finishSearch(bool cancelled)
{
    m_searching = false;
    m_cancelRequested = false;
    m_pendingRootPaths.clear();
    if (m_flushTimer != nullptr)
    {
        m_flushTimer->stop();
    }
    if (cancelled)
    {
        m_pendingMatches.clear();
    }
    if (m_findButton != nullptr)
    {
        m_findButton->setEnabled(true);
    }
    if (cancelled)
    {
        clearStatusError();
        setStatusPlain(tr("Search stopped: %1 matches").arg(m_displayedMatches));
    }
    updateButtons();
}

void FindPanel::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    if (m_liveFilterTimer != nullptr)
    {
        m_liveFilterTimer->stop();
    }
    m_hasPendingLiveFilter = false;
    if (m_closing)
    {
        return;
    }
    if (m_validating)
    {
        cancelValidation();
    }
    if (m_searching)
    {
        stopFind();
    }
}

QSize FindPanel::sizeHint() const
{
    const bool resultsVisible = m_resultsContainer != nullptr && m_resultsContainer->isVisible();
    return QSize(1000, resultsVisible ? 420 : 196);
}

} // namespace fc
