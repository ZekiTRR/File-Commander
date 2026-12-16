#include "fcui/SyncDialog.h"

#include "fccore/CancelToken.h"
#include "fccore/DirectorySnapshot.h"
#include "fccore/Entry.h"
#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fccore/TimeUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMutex>
#include <QMutexLocker>
#include <QPalette>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStringList>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace fc {
namespace {

constexpr QLatin1String syncProfilesKey{"sync/profiles"};
constexpr int progressIntervalMs = 100;
// Copied timestamps are preserved with millisecond precision (QFile::setFileTime
// takes a QDateTime), so mtimes within 1 ms are treated as equal.
constexpr std::int64_t mtimeEqualToleranceTicks = 10000;

enum class RowState : std::uint8_t
{
    Identical,
    Different,
    OnlyLeft,
    OnlyRight,
};

// One relative file path present in at least one tree. Directories are not
// rows: they are created on demand while copying and pruned after mirroring.
struct SyncRow
{
    QString relativePath;
    std::uint64_t leftSize = 0;
    std::uint64_t rightSize = 0;
    std::int64_t leftModified = 0;   // FILETIME ticks
    std::int64_t rightModified = 0;  // FILETIME ticks
    bool leftExists = false;
    bool rightExists = false;
    RowState state = RowState::Identical;
};

struct Profile
{
    QString name;
    QString left;
    QString right;
    bool mirrorDelete = false;
};

std::vector<Profile> loadProfiles()
{
    std::vector<Profile> profiles;
    const QString stored = Settings::instance().value(syncProfilesKey, QString{}).toString();
    if (stored.trimmed().isEmpty()) {
        return profiles;
    }
    const QJsonDocument document = QJsonDocument::fromJson(stored.toUtf8());
    if (!document.isArray()) {
        return profiles;
    }
    for (const QJsonValue& value : document.array()) {
        if (!value.isObject()) {
            continue;
        }
        const QJsonObject object = value.toObject();
        Profile profile;
        profile.name = object.value(QStringLiteral("name")).toString();
        profile.left = object.value(QStringLiteral("left")).toString();
        profile.right = object.value(QStringLiteral("right")).toString();
        profile.mirrorDelete = object.value(QStringLiteral("mirrorDelete")).toBool(false);
        if (!profile.name.isEmpty()) {
            profiles.push_back(std::move(profile));
        }
    }
    return profiles;
}

void persistProfiles(const std::vector<Profile>& profiles)
{
    QJsonArray array;
    for (const Profile& profile : profiles) {
        QJsonObject object;
        object.insert(QStringLiteral("name"), profile.name);
        object.insert(QStringLiteral("left"), profile.left);
        object.insert(QStringLiteral("right"), profile.right);
        object.insert(QStringLiteral("mirrorDelete"), profile.mirrorDelete);
        array.append(object);
    }
    Settings::instance().setValue(syncProfilesKey,
                                  QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

// Progress shared with the workers (atomics only, no QObject access).
struct ProgressState
{
    std::atomic<int> phase{0};  // compare: 1 = reading left, 2 = reading right, 3 = merging
    std::atomic<int> entriesCompared{0};
    std::atomic<int> opsDone{0};
    std::atomic<int> opsTotal{0};
    QMutex mutex;
    int action = 0;  // 1 = copying, 2 = deleting file, 3 = deleting folder
    QString currentPath;
};

void setCurrentOperation(const std::shared_ptr<ProgressState>& progress, int action, const QString& relativePath)
{
    QMutexLocker<QMutex> locker(&progress->mutex);
    progress->action = action;
    progress->currentPath = relativePath;
}

struct CompareOutcome
{
    bool cancelled = false;
    QString error;
    std::vector<SyncRow> rows;
    std::vector<QString> leftDirectories;
    std::vector<QString> rightDirectories;
};

CompareOutcome runCompare(const QString& leftRoot, const QString& rightRoot, const CancelToken& token,
                          const std::shared_ptr<ProgressState>& progress)
{
    CompareOutcome outcome;
    struct FileMeta
    {
        QString relativePath;
        std::uint64_t size = 0;
        std::int64_t modified = 0;
    };

    const auto collectSide = [&outcome](const DirectorySnapshotPtr& snapshot, std::vector<FileMeta>& files,
                                        std::vector<QString>& directories) {
        files.reserve(snapshot->size());
        for (const Entry& entry : snapshot->entries()) {
            if (entry.kind == EntryKind::File) {
                files.push_back({snapshot->name(entry).toString(), entry.size, entry.times.modified});
            } else if (entry.kind == EntryKind::Directory) {
                directories.push_back(snapshot->name(entry).toString());
            }
        }
    };

    progress->phase.store(1, std::memory_order_relaxed);
    const auto leftRead = win::readDirectoryRecursiveDetailed(leftRoot);
    if (!leftRead) {
        outcome.error = SyncDialog::tr("Cannot read the left directory (%1): %2")
                            .arg(QDir::toNativeSeparators(leftRoot), leftRead.error().message);
        return outcome;
    }
    if (leftRead->truncated) {
        // A partial listing would make existing files look absent on this
        // side, and Mirror would then delete them on the other side.
        outcome.error = SyncDialog::tr("The left directory is too large to compare completely (%1)")
                            .arg(QDir::toNativeSeparators(leftRoot));
        return outcome;
    }
    if (token.isCancelled()) {
        outcome.cancelled = true;
        return outcome;
    }

    progress->phase.store(2, std::memory_order_relaxed);
    const auto rightRead = win::readDirectoryRecursiveDetailed(rightRoot);
    if (!rightRead) {
        outcome.error = SyncDialog::tr("Cannot read the right directory (%1): %2")
                            .arg(QDir::toNativeSeparators(rightRoot), rightRead.error().message);
        return outcome;
    }
    if (rightRead->truncated) {
        outcome.error = SyncDialog::tr("The right directory is too large to compare completely (%1)")
                            .arg(QDir::toNativeSeparators(rightRoot));
        return outcome;
    }
    if (token.isCancelled()) {
        outcome.cancelled = true;
        return outcome;
    }

    progress->phase.store(3, std::memory_order_relaxed);
    std::vector<FileMeta> leftFiles;
    std::vector<FileMeta> rightFiles;
    collectSide(leftRead->snapshot, leftFiles, outcome.leftDirectories);
    collectSide(rightRead->snapshot, rightFiles, outcome.rightDirectories);

    QHash<QString, std::size_t> rightIndexByPath;
    rightIndexByPath.reserve(static_cast<int>(rightFiles.size()));
    for (std::size_t i = 0; i < rightFiles.size(); ++i) {
        rightIndexByPath.insert(rightFiles[i].relativePath.toCaseFolded(), i);
    }
    std::vector<char> rightMatched(rightFiles.size(), 0);

    int processed = 0;
    const auto counted = [&progress, &token, &processed]() {
        ++processed;
        if ((processed & 0x3FF) == 0) {
            progress->entriesCompared.store(processed, std::memory_order_relaxed);
            return !token.isCancelled();
        }
        return true;
    };

    outcome.rows.reserve(leftFiles.size() + rightFiles.size());
    for (const FileMeta& leftFile : leftFiles) {
        if (!counted()) {
            outcome.cancelled = true;
            return outcome;
        }
        SyncRow row;
        row.relativePath = leftFile.relativePath;
        row.leftExists = true;
        row.leftSize = leftFile.size;
        row.leftModified = leftFile.modified;
        const auto it = rightIndexByPath.constFind(leftFile.relativePath.toCaseFolded());
        if (it != rightIndexByPath.constEnd()) {
            const std::size_t rightIndex = it.value();
            rightMatched[rightIndex] = 1;
            const FileMeta& rightFile = rightFiles[rightIndex];
            row.rightExists = true;
            row.rightSize = rightFile.size;
            row.rightModified = rightFile.modified;
            const std::int64_t mtimeDifference = leftFile.modified >= rightFile.modified
                                                     ? leftFile.modified - rightFile.modified
                                                     : rightFile.modified - leftFile.modified;
            row.state = (leftFile.size == rightFile.size && mtimeDifference <= mtimeEqualToleranceTicks)
                            ? RowState::Identical
                            : RowState::Different;
        } else {
            row.state = RowState::OnlyLeft;
        }
        outcome.rows.push_back(std::move(row));
    }

    for (std::size_t i = 0; i < rightFiles.size(); ++i) {
        if (rightMatched[i] != 0) {
            continue;
        }
        if (!counted()) {
            outcome.cancelled = true;
            return outcome;
        }
        SyncRow row;
        row.relativePath = rightFiles[i].relativePath;
        row.rightExists = true;
        row.rightSize = rightFiles[i].size;
        row.rightModified = rightFiles[i].modified;
        row.state = RowState::OnlyRight;
        outcome.rows.push_back(std::move(row));
    }

    std::ranges::sort(outcome.rows, [](const SyncRow& first, const SyncRow& second) {
        return first.relativePath.compare(second.relativePath, Qt::CaseInsensitive) < 0;
    });
    return outcome;
}

struct CopyOperation
{
    QString relativePath;
    std::int64_t sourceModified = 0;  // FILETIME ticks
};

struct ExecutePlan
{
    QString leftRoot;
    QString rightRoot;
    bool toRight = true;
    std::vector<CopyOperation> copies;
    std::vector<QString> deleteFiles;    // relative paths, target side only
    std::vector<QString> deleteFolders;  // relative paths, deepest first
};

struct ExecuteOutcome
{
    int copied = 0;
    int deletedFiles = 0;
    int deletedFolders = 0;
    int errors = 0;
    bool cancelled = false;
    bool deletionsSkipped = false;
    QStringList failures;
};

void addFailure(ExecuteOutcome& outcome, const QString& text)
{
    ++outcome.errors;
    if (outcome.failures.size() < 100) {
        outcome.failures.append(text);
    }
}

// Plain copies never delete; mirror deletions run only after every copy
// succeeded. Stops between files when cancelled.
ExecuteOutcome runExecute(const ExecutePlan& plan, const CancelToken& token,
                          const std::shared_ptr<ProgressState>& progress)
{
    ExecuteOutcome outcome;
    const QString& sourceRoot = plan.toRight ? plan.leftRoot : plan.rightRoot;
    const QString& targetRoot = plan.toRight ? plan.rightRoot : plan.leftRoot;
    progress->opsTotal.store(static_cast<int>(plan.copies.size() + plan.deleteFiles.size() + plan.deleteFolders.size()),
                             std::memory_order_relaxed);
    int opsDone = 0;
    const auto markDone = [&progress, &opsDone] {
        ++opsDone;
        progress->opsDone.store(opsDone, std::memory_order_relaxed);
    };

    for (const CopyOperation& operation : plan.copies) {
        if (token.isCancelled()) {
            outcome.cancelled = true;
            break;
        }
        setCurrentOperation(progress, 1, operation.relativePath);
        const QString sourcePath = joinPath(sourceRoot, operation.relativePath);
        const QString targetPath = joinPath(targetRoot, operation.relativePath);

        const QString parent = parentDirectory(targetPath);
        if (!parent.isEmpty() && !QFileInfo::exists(toWin32Path(parent)) && !QDir().mkpath(toWin32Path(parent))) {
            addFailure(outcome, SyncDialog::tr("%1: cannot create the target folder").arg(operation.relativePath));
            markDone();
            continue;
        }

        const QFileInfo targetInfo(toWin32Path(targetPath));
        if (targetInfo.isDir() && !targetInfo.isSymLink()) {
            addFailure(outcome, SyncDialog::tr("%1: the target is a folder").arg(operation.relativePath));
        } else if (targetInfo.exists() && !QFile::remove(toWin32Path(targetPath))) {
            addFailure(outcome, SyncDialog::tr("%1: cannot replace the target file").arg(operation.relativePath));
        } else {
            QFile sourceFile(toWin32Path(sourcePath));
            if (!sourceFile.copy(toWin32Path(targetPath))) {
                addFailure(outcome, SyncDialog::tr("%1: %2").arg(operation.relativePath, sourceFile.errorString()));
            } else {
                // Keep the timestamp so the next comparison sees the file as identical.
                if (operation.sourceModified > 0) {
                    QFile timeFile(toWin32Path(targetPath));
                    if (timeFile.open(QIODevice::ReadWrite)) {
                        timeFile.setFileTime(fileTimeToDateTime(operation.sourceModified),
                                             QFileDevice::FileModificationTime);
                    }
                }
                ++outcome.copied;
            }
        }
        markDone();
    }

    const bool wantDeletions = !plan.deleteFiles.empty() || !plan.deleteFolders.empty();
    if (!outcome.cancelled && wantDeletions && outcome.errors == 0) {
        for (const QString& relativePath : plan.deleteFiles) {
            if (token.isCancelled()) {
                outcome.cancelled = true;
                break;
            }
            setCurrentOperation(progress, 2, relativePath);
            const QString targetPath = joinPath(targetRoot, relativePath);
            if (QFileInfo::exists(toWin32Path(targetPath))) {
                if (QFile::remove(toWin32Path(targetPath))) {
                    ++outcome.deletedFiles;
                } else {
                    addFailure(outcome, SyncDialog::tr("%1: cannot delete the file").arg(relativePath));
                }
            }
            markDone();
        }
        if (!outcome.cancelled) {
            for (const QString& relativePath : plan.deleteFolders) {
                if (token.isCancelled()) {
                    outcome.cancelled = true;
                    break;
                }
                setCurrentOperation(progress, 3, relativePath);
                QDir directory(toWin32Path(joinPath(targetRoot, relativePath)));
                if (directory.exists()) {
                    if (directory.removeRecursively()) {
                        ++outcome.deletedFolders;
                    } else {
                        addFailure(outcome, SyncDialog::tr("%1: cannot delete the folder").arg(relativePath));
                    }
                }
                markDone();
            }
        }
    } else if (!outcome.cancelled && wantDeletions && outcome.errors > 0) {
        outcome.deletionsSkipped = true;
    }
    return outcome;
}

QString formatSize(std::uint64_t bytes)
{
    constexpr std::uint64_t kilobyte = 1024;
    constexpr std::uint64_t megabyte = kilobyte * 1024;
    constexpr std::uint64_t gigabyte = megabyte * 1024;
    if (bytes >= gigabyte) {
        return SyncDialog::tr("%1 GB").arg(
            QString::number(static_cast<double>(bytes) / static_cast<double>(gigabyte), 'f', 2));
    }
    if (bytes >= megabyte) {
        return SyncDialog::tr("%1 MB").arg(
            QString::number(static_cast<double>(bytes) / static_cast<double>(megabyte), 'f', 1));
    }
    if (bytes >= kilobyte) {
        return SyncDialog::tr("%1 KB").arg(
            QString::number(static_cast<double>(bytes) / static_cast<double>(kilobyte), 'f', 1));
    }
    return SyncDialog::tr("%1 B").arg(bytes);
}

// "1.2 MB  2026-01-02 03:04" for an existing file, a dash otherwise.
QString sizeDateText(bool exists, std::uint64_t size, std::int64_t modifiedTicks)
{
    if (!exists) {
        return QString(QChar(0x2014));
    }
    QString text = formatSize(size);
    const QDateTime modified = fileTimeToDateTime(modifiedTicks);
    if (modified.isValid()) {
        text += u"  ";
        text += modified.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
    return text;
}

QString stateText(RowState state)
{
    switch (state) {
    case RowState::Identical:
        return SyncDialog::tr("Identical");
    case RowState::Different:
        return SyncDialog::tr("Different");
    case RowState::OnlyLeft:
        return SyncDialog::tr("Only left");
    case RowState::OnlyRight:
        return SyncDialog::tr("Only right");
    }
    return {};
}

// Light-theme colors keep at least 4.5:1 contrast on a white Base; the dark
// variants stay readable against a dark Base.
QColor stateColor(RowState state, bool darkTheme)
{
    if (darkTheme) {
        switch (state) {
        case RowState::Identical:
            return QColor(111, 207, 124); // #6FCF7C
        case RowState::Different:
            return QColor(255, 180, 84); // #FFB454
        case RowState::OnlyLeft:
            return QColor(110, 168, 255); // #6EA8FF
        case RowState::OnlyRight:
            return QColor(197, 138, 249); // #C58AF9
        }
    }
    switch (state) {
    case RowState::Identical:
        return QColor(46, 125, 50);
    case RowState::Different:
        return QColor(160, 88, 0); // darkened from (198, 110, 0) for >= 4.5:1 on white
    case RowState::OnlyLeft:
        return QColor(37, 99, 214);
    case RowState::OnlyRight:
        return QColor(150, 60, 180);
    }
    return {};
}

bool isSameOrNested(const QString& first, const QString& second)
{
    const QString firstKey = first.toCaseFolded();
    const QString secondKey = second.toCaseFolded();
    const auto inside = [](const QString& path, const QString& root) {
        const QString prefix = root.endsWith(u'/') ? root : root + u'/';
        return path.startsWith(prefix);
    };
    return firstKey == secondKey || inside(firstKey, secondKey) || inside(secondKey, firstKey);
}

}  // namespace

struct SyncDialog::Impl
{
    enum class Phase
    {
        Idle,
        Comparing,
        Executing,
    };

    Impl(SyncDialog* dialog, const QString& leftDirectory, const QString& rightDirectory) : q(dialog)
    {
        buildUi(leftDirectory, rightDirectory);
        QString leftRoot;
        QString rightRoot;
        if (normalizedRoots(leftRoot, rightRoot) && leftRoot.compare(rightRoot, Qt::CaseInsensitive) != 0) {
            QTimer::singleShot(0, q, [this] { startCompare(); });
        }
    }

    void buildUi(const QString& leftDirectory, const QString& rightDirectory)
    {
        q->setWindowTitle(SyncDialog::tr("Synchronize Directories"));
        q->setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        q->resize(1120, 680);

        m_profileCombo = new QComboBox(q);                                             // NOLINT: Qt-parented widget
        m_saveProfileButton = new QPushButton(SyncDialog::tr("Save Profile"), q);      // NOLINT
        m_deleteProfileButton = new QPushButton(SyncDialog::tr("Delete Profile"), q);  // NOLINT
        auto* profileLabel = new QLabel(SyncDialog::tr("&Profile:"), q);               // NOLINT
        profileLabel->setBuddy(m_profileCombo);

        m_leftEdit = new QLineEdit(leftDirectory, q);    // NOLINT: Qt-parented widget
        m_rightEdit = new QLineEdit(rightDirectory, q);  // NOLINT: Qt-parented widget
        m_leftEdit->setClearButtonEnabled(true);
        m_rightEdit->setClearButtonEnabled(true);
        m_browseLeftButton = new QPushButton(SyncDialog::tr("Browse..."), q);   // NOLINT
        m_browseRightButton = new QPushButton(SyncDialog::tr("Browse..."), q);  // NOLINT
        auto* leftLabel = new QLabel(SyncDialog::tr("&Left:"), q);              // NOLINT: Qt-parented widget
        auto* rightLabel = new QLabel(SyncDialog::tr("&Right:"), q);            // NOLINT
        leftLabel->setBuddy(m_leftEdit);
        rightLabel->setBuddy(m_rightEdit);

        // Plain copy buttons never delete. This checkbox arms the mirror
        // buttons (see the tooltip); a mirror run always deletes its extras.
        m_mirrorCheck = new QCheckBox(SyncDialog::tr("Delete extras on target (mirror)"), q);  // NOLINT
        m_mirrorCheck->setToolTip(SyncDialog::tr("Must be checked to enable the mirror buttons. Mirror operations "
                                                 "delete extra files and folders on the target after copying; "
                                                 "plain copy operations never delete anything."));

        m_timerCheck = new QCheckBox(SyncDialog::tr("Re-run comparison every"), q);  // NOLINT: Qt-parented widget
        m_timerSpin = new QSpinBox(q);                                               // NOLINT
        m_timerSpin->setRange(1, 1440);
        m_timerSpin->setValue(5);
        auto* timerLabel = new QLabel(SyncDialog::tr("minutes while open"), q);  // NOLINT: Qt-parented widget

        m_compareButton = new QPushButton(SyncDialog::tr("&Compare"), q);  // NOLINT: Qt-parented widget
        m_compareButton->setDefault(true);
        m_stopButton = new QPushButton(SyncDialog::tr("St&op"), q);                                         // NOLINT
        m_copyToRightButton = new QPushButton(SyncDialog::tr("Copy Left %1 Right").arg(QChar(0x2192)), q);  // NOLINT
        m_copyToLeftButton = new QPushButton(SyncDialog::tr("Copy Right %1 Left").arg(QChar(0x2192)), q);   // NOLINT
        m_mirrorToRightButton =
            new QPushButton(SyncDialog::tr("Mirror Left %1 Right").arg(QChar(0x2192)), q);                     // NOLINT
        m_mirrorToLeftButton = new QPushButton(SyncDialog::tr("Mirror Right %1 Left").arg(QChar(0x2192)), q);  // NOLINT

        m_summaryLabel = new QLabel(q);  // NOLINT: Qt-parented widget
        m_summaryLabel->setTextFormat(Qt::PlainText);
        m_summaryLabel->setWordWrap(true);

        m_table = new QTableWidget(q);  // NOLINT: Qt-parented widget
        m_table->setColumnCount(4);
        m_table->setHorizontalHeaderLabels({SyncDialog::tr("Relative path"), SyncDialog::tr("Left size/date"),
                                            SyncDialog::tr("Right size/date"), SyncDialog::tr("State")});
        m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
        m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        m_table->setAlternatingRowColors(true);
        m_table->setWordWrap(false);
        m_table->setTextElideMode(Qt::ElideMiddle);
        m_table->verticalHeader()->setVisible(false);
        auto* header = m_table->horizontalHeader();
        header->setSectionResizeMode(0, QHeaderView::Stretch);
        header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        header->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        header->setSectionResizeMode(3, QHeaderView::ResizeToContents);

        m_progress = new QProgressBar(q);  // NOLINT: Qt-parented widget
        m_progress->setRange(0, 1);
        m_progress->setValue(0);
        m_progress->setTextVisible(false);

        m_statusLabel = new QLabel(SyncDialog::tr("Ready."), q);  // NOLINT: Qt-parented widget
        m_statusLabel->setTextFormat(Qt::PlainText);
        m_statusLabel->setWordWrap(true);

        auto* closeButton = new QPushButton(SyncDialog::tr("Close"), q);  // NOLINT: Qt-parented widget

        m_progressTimer = new QTimer(q);  // NOLINT: Qt-parented object
        m_progressTimer->setInterval(progressIntervalMs);
        m_repeatTimer = new QTimer(q);  // NOLINT: Qt-parented object

        auto* profileRow = new QHBoxLayout;
        profileRow->addWidget(profileLabel);
        profileRow->addWidget(m_profileCombo, 1);
        profileRow->addWidget(m_saveProfileButton);
        profileRow->addWidget(m_deleteProfileButton);

        auto* leftRow = new QHBoxLayout;
        leftRow->addWidget(leftLabel);
        leftRow->addWidget(m_leftEdit, 1);
        leftRow->addWidget(m_browseLeftButton);

        auto* rightRow = new QHBoxLayout;
        rightRow->addWidget(rightLabel);
        rightRow->addWidget(m_rightEdit, 1);
        rightRow->addWidget(m_browseRightButton);

        auto* timerRow = new QHBoxLayout;
        timerRow->addWidget(m_timerCheck);
        timerRow->addWidget(m_timerSpin);
        timerRow->addWidget(timerLabel);
        timerRow->addStretch(1);

        auto* compareRow = new QHBoxLayout;
        compareRow->addWidget(m_compareButton);
        compareRow->addWidget(m_stopButton);
        compareRow->addStretch(1);

        auto* executeRow = new QHBoxLayout;
        executeRow->addWidget(m_copyToRightButton);
        executeRow->addWidget(m_copyToLeftButton);
        executeRow->addSpacing(12);
        executeRow->addWidget(m_mirrorToRightButton);
        executeRow->addWidget(m_mirrorToLeftButton);
        executeRow->addStretch(1);

        auto* bottomRow = new QHBoxLayout;
        bottomRow->addStretch(1);
        bottomRow->addWidget(closeButton);

        auto* mainLayout = new QVBoxLayout(q);
        mainLayout->addLayout(profileRow);
        mainLayout->addLayout(leftRow);
        mainLayout->addLayout(rightRow);
        mainLayout->addWidget(m_mirrorCheck);
        mainLayout->addLayout(timerRow);
        mainLayout->addLayout(compareRow);
        mainLayout->addLayout(executeRow);
        mainLayout->addWidget(m_summaryLabel);
        mainLayout->addWidget(m_table, 1);
        mainLayout->addWidget(m_progress);
        mainLayout->addWidget(m_statusLabel);
        mainLayout->addLayout(bottomRow);

        connect(m_browseLeftButton, &QPushButton::clicked, q, [this] { browseInto(m_leftEdit); });
        connect(m_browseRightButton, &QPushButton::clicked, q, [this] { browseInto(m_rightEdit); });
        connect(m_profileCombo, &QComboBox::currentIndexChanged, q, [this](int index) { applyProfile(index); });
        connect(m_saveProfileButton, &QPushButton::clicked, q, [this] { saveProfile(); });
        connect(m_deleteProfileButton, &QPushButton::clicked, q, [this] { deleteProfile(); });
        connect(m_mirrorCheck, &QCheckBox::toggled, q, [this](bool) { updateControls(); });
        connect(m_timerCheck, &QCheckBox::toggled, q, [this](bool) { updateRepeatTimer(); });
        connect(m_timerSpin, &QSpinBox::valueChanged, q, [this](int) { updateRepeatTimer(); });
        connect(m_compareButton, &QPushButton::clicked, q, [this] { startCompare(); });
        connect(m_stopButton, &QPushButton::clicked, q, [this] { stopWork(); });
        connect(m_copyToRightButton, &QPushButton::clicked, q, [this] { startExecute(true, false); });
        connect(m_copyToLeftButton, &QPushButton::clicked, q, [this] { startExecute(false, false); });
        connect(m_mirrorToRightButton, &QPushButton::clicked, q, [this] { startExecute(true, true); });
        connect(m_mirrorToLeftButton, &QPushButton::clicked, q, [this] { startExecute(false, true); });
        connect(m_progressTimer, &QTimer::timeout, q, [this] { pollProgress(); });
        connect(m_repeatTimer, &QTimer::timeout, q, [this] {
            QString leftRoot;
            QString rightRoot;
            if (m_phase == Phase::Idle && normalizedRoots(leftRoot, rightRoot) &&
                leftRoot.compare(rightRoot, Qt::CaseInsensitive) != 0) {
                startCompare();
            }
        });
        connect(closeButton, &QPushButton::clicked, q, [this] { q->reject(); });
        connect(&Settings::instance(), &Settings::changed, q, [this](const QString& key) {
            if (key == QLatin1String(syncProfilesKey)) {
                reloadProfiles(currentProfileName());
            }
        });

        reloadProfiles(QString());
        // Connected last so the initial texts above do not clear the (empty) results.
        connect(m_leftEdit, &QLineEdit::textChanged, q, [this](const QString&) { invalidateResults(); });
        connect(m_rightEdit, &QLineEdit::textChanged, q, [this](const QString&) { invalidateResults(); });
        updateControls();
    }

    void cancelWork()
    {
        ++m_compareGeneration;
        ++m_executeGeneration;
        stopWork();
        if (m_progressTimer != nullptr) {
            m_progressTimer->stop();
        }
        if (m_repeatTimer != nullptr) {
            m_repeatTimer->stop();
        }
    }

    void browseInto(QLineEdit* edit)
    {
        const QString directory =
            QFileDialog::getExistingDirectory(q, SyncDialog::tr("Select directory"), edit->text());
        if (!directory.isEmpty()) {
            edit->setText(QDir::toNativeSeparators(directory));
        }
    }

    [[nodiscard]] bool normalizedRoots(QString& leftRoot, QString& rightRoot) const
    {
        leftRoot = QDir::cleanPath(QDir::fromNativeSeparators(m_leftEdit->text().trimmed()));
        rightRoot = QDir::cleanPath(QDir::fromNativeSeparators(m_rightEdit->text().trimmed()));
        return !leftRoot.isEmpty() && !rightRoot.isEmpty();
    }

    [[nodiscard]] QString currentProfileName() const
    {
        return m_profileCombo != nullptr && m_profileCombo->currentIndex() > 0 ? m_profileCombo->currentText()
                                                                               : QString();
    }

    void reloadProfiles(const QString& selectName)
    {
        m_profiles = loadProfiles();
        const QSignalBlocker blocker(m_profileCombo);
        m_profileCombo->clear();
        m_profileCombo->addItem(SyncDialog::tr("(No profile)"));
        int selected = 0;
        for (std::size_t i = 0; i < m_profiles.size(); ++i) {
            m_profileCombo->addItem(m_profiles[i].name);
            if (m_profiles[i].name.compare(selectName, Qt::CaseInsensitive) == 0) {
                selected = static_cast<int>(i) + 1;
            }
        }
        m_profileCombo->setCurrentIndex(selected);
        updateControls();
    }

    void applyProfile(int index)
    {
        if (index <= 0 || static_cast<std::size_t>(index - 1) >= m_profiles.size()) {
            return;
        }
        const Profile& profile = m_profiles[static_cast<std::size_t>(index - 1)];
        m_mirrorCheck->setChecked(profile.mirrorDelete);
        m_leftEdit->setText(profile.left);
        m_rightEdit->setText(profile.right);
        m_statusLabel->setText(SyncDialog::tr("Profile \"%1\" loaded.").arg(profile.name));
    }

    void saveProfile()
    {
        QString leftRoot;
        QString rightRoot;
        if (!normalizedRoots(leftRoot, rightRoot)) {
            QMessageBox::warning(q, SyncDialog::tr("Synchronize Directories"),
                                 SyncDialog::tr("Select both directories first."));
            return;
        }
        bool accepted = false;
        const QString name = QInputDialog::getText(q, SyncDialog::tr("Save profile"), SyncDialog::tr("Profile name:"),
                                                   QLineEdit::Normal, currentProfileName(), &accepted)
                                 .trimmed();
        if (!accepted) {
            return;
        }
        if (name.isEmpty()) {
            QMessageBox::warning(q, SyncDialog::tr("Save profile"), SyncDialog::tr("Enter a profile name."));
            return;
        }
        Profile profile;
        profile.name = name;
        profile.left = m_leftEdit->text().trimmed();
        profile.right = m_rightEdit->text().trimmed();
        profile.mirrorDelete = m_mirrorCheck->isChecked();
        bool replaced = false;
        for (Profile& existing : m_profiles) {
            if (existing.name.compare(name, Qt::CaseInsensitive) == 0) {
                existing = profile;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            m_profiles.push_back(std::move(profile));
        }
        persistProfiles(m_profiles);
        reloadProfiles(name);
        m_statusLabel->setText(SyncDialog::tr("Profile \"%1\" saved.").arg(name));
    }

    void deleteProfile()
    {
        const QString name = currentProfileName();
        if (name.isEmpty()) {
            QMessageBox::information(q, SyncDialog::tr("Delete profile"),
                                     SyncDialog::tr("Select a profile to delete."));
            return;
        }
        if (QMessageBox::question(q, SyncDialog::tr("Delete profile"),
                                  SyncDialog::tr("Delete profile \"%1\"?").arg(name),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        std::erase_if(m_profiles,
                      [&name](const Profile& profile) { return profile.name.compare(name, Qt::CaseInsensitive) == 0; });
        persistProfiles(m_profiles);
        reloadProfiles(QString());
        m_statusLabel->setText(SyncDialog::tr("Profile \"%1\" deleted.").arg(name));
    }

    void startCompare()
    {
        if (m_phase != Phase::Idle) {
            return;
        }
        QString leftRoot;
        QString rightRoot;
        if (!normalizedRoots(leftRoot, rightRoot)) {
            QMessageBox::warning(q, SyncDialog::tr("Synchronize Directories"),
                                 SyncDialog::tr("Select both directories first."));
            return;
        }
        if (leftRoot.compare(rightRoot, Qt::CaseInsensitive) == 0) {
            QMessageBox::information(q, SyncDialog::tr("Synchronize Directories"),
                                     SyncDialog::tr("The two directories are the same."));
            return;
        }

        ++m_compareGeneration;
        const quint64 generation = m_compareGeneration;
        m_phase = Phase::Comparing;
        m_compareCancel = std::make_shared<CancelSource>();
        m_progressState = std::make_shared<ProgressState>();
        m_progressState->phase.store(1, std::memory_order_relaxed);
        invalidateResults();

        m_progress->setRange(0, 0);
        m_statusLabel->setText(SyncDialog::tr("Reading left directory..."));
        m_progressTimer->start();
        updateControls();

        const CancelToken token = m_compareCancel->token();
        auto* watcher = new QFutureWatcher<CompareOutcome>(q);  // NOLINT: Qt-parented object
        connect(watcher, &QFutureWatcher<CompareOutcome>::finished, q, [this, watcher, generation] {
            CompareOutcome outcome = watcher->result();
            watcher->deleteLater();
            handleCompareFinished(std::move(outcome), generation);
        });
        watcher->setFuture(QtConcurrent::run([leftRoot, rightRoot, token, progress = m_progressState] {
            return runCompare(leftRoot, rightRoot, token, progress);
        }));
    }

    void handleCompareFinished(CompareOutcome outcome, quint64 generation)
    {
        if (generation != m_compareGeneration) {
            return;
        }
        m_phase = Phase::Idle;
        m_progressTimer->stop();
        m_compareCancel.reset();
        m_progressState.reset();
        m_progress->setRange(0, 1);
        m_progress->setValue(0);

        if (outcome.cancelled) {
            invalidateResults();
            m_statusLabel->setText(SyncDialog::tr("Comparison stopped."));
            updateControls();
            return;
        }
        if (!outcome.error.isEmpty()) {
            invalidateResults();
            m_statusLabel->setText(outcome.error);
            QMessageBox::warning(q, SyncDialog::tr("Synchronize Directories"), outcome.error);
            updateControls();
            return;
        }

        m_rows = std::move(outcome.rows);
        m_leftDirectories = std::move(outcome.leftDirectories);
        m_rightDirectories = std::move(outcome.rightDirectories);
        fillTable();

        int identical = 0;
        int different = 0;
        int onlyLeft = 0;
        int onlyRight = 0;
        for (const SyncRow& row : m_rows) {
            switch (row.state) {
            case RowState::Identical:
                ++identical;
                break;
            case RowState::Different:
                ++different;
                break;
            case RowState::OnlyLeft:
                ++onlyLeft;
                break;
            case RowState::OnlyRight:
                ++onlyRight;
                break;
            }
        }
        m_summaryLabel->setText(
            SyncDialog::tr("Comparison finished: %1 identical, %2 different, %3 only left, %4 only right.")
                .arg(identical)
                .arg(different)
                .arg(onlyLeft)
                .arg(onlyRight));
        m_statusLabel->setText(SyncDialog::tr("Ready."));
        updateControls();
    }

    void fillTable()
    {
        const bool darkTheme = q->palette().color(QPalette::Base).lightness() < 128;
        m_table->setRowCount(static_cast<int>(m_rows.size()));
        for (int i = 0; i < static_cast<int>(m_rows.size()); ++i) {
            const SyncRow& row = m_rows[static_cast<std::size_t>(i)];

            auto* pathItem = new QTableWidgetItem(QDir::toNativeSeparators(row.relativePath));
            pathItem->setToolTip(row.relativePath);
            m_table->setItem(i, 0, pathItem);

            auto* leftItem = new QTableWidgetItem(sizeDateText(row.leftExists, row.leftSize, row.leftModified));
            leftItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            m_table->setItem(i, 1, leftItem);

            auto* rightItem = new QTableWidgetItem(sizeDateText(row.rightExists, row.rightSize, row.rightModified));
            rightItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            m_table->setItem(i, 2, rightItem);

            auto* stateItem = new QTableWidgetItem(stateText(row.state));
            stateItem->setForeground(stateColor(row.state, darkTheme));
            m_table->setItem(i, 3, stateItem);
        }
    }

    void startExecute(bool toRight, bool mirror)
    {
        if (m_phase != Phase::Idle) {
            return;
        }
        QString leftRoot;
        QString rightRoot;
        if (!normalizedRoots(leftRoot, rightRoot)) {
            QMessageBox::warning(q, SyncDialog::tr("Synchronize Directories"),
                                 SyncDialog::tr("Select both directories first."));
            return;
        }
        if (isSameOrNested(leftRoot, rightRoot)) {
            QMessageBox::warning(q, SyncDialog::tr("Synchronize Directories"),
                                 SyncDialog::tr("One directory is inside the other. Synchronization is not allowed "
                                                "for nested directories."));
            return;
        }
        if (m_rows.empty()) {
            QMessageBox::information(q, SyncDialog::tr("Synchronize Directories"),
                                     SyncDialog::tr("Run a comparison first."));
            return;
        }

        ExecutePlan plan;
        plan.leftRoot = leftRoot;
        plan.rightRoot = rightRoot;
        plan.toRight = toRight;
        int overwrites = 0;
        std::uint64_t bytesTotal = 0;
        for (const SyncRow& row : m_rows) {
            const bool sourceExists = toRight ? row.leftExists : row.rightExists;
            const bool targetExists = toRight ? row.rightExists : row.leftExists;
            if (sourceExists && row.state != RowState::Identical) {
                CopyOperation operation;
                operation.relativePath = row.relativePath;
                operation.sourceModified = toRight ? row.leftModified : row.rightModified;
                plan.copies.push_back(std::move(operation));
                bytesTotal += toRight ? row.leftSize : row.rightSize;
                if (targetExists) {
                    ++overwrites;
                }
            } else if (mirror && targetExists && !sourceExists) {
                plan.deleteFiles.push_back(row.relativePath);
            }
        }
        if (mirror) {
            const std::vector<QString>& sourceDirectories = toRight ? m_leftDirectories : m_rightDirectories;
            const std::vector<QString>& targetDirectories = toRight ? m_rightDirectories : m_leftDirectories;
            QSet<QString> sourceKeys;
            sourceKeys.reserve(static_cast<int>(sourceDirectories.size()));
            for (const QString& directory : sourceDirectories) {
                sourceKeys.insert(directory.toCaseFolded());
            }
            for (const QString& directory : targetDirectories) {
                if (!sourceKeys.contains(directory.toCaseFolded())) {
                    plan.deleteFolders.push_back(directory);
                }
            }
            // Deepest folders first so children are gone before their parents.
            std::ranges::sort(plan.deleteFolders, [](const QString& first, const QString& second) {
                const int firstDepth = first.count(u'/');
                const int secondDepth = second.count(u'/');
                return firstDepth != secondDepth ? firstDepth > secondDepth : first.size() > second.size();
            });
        }

        const int copiesCount = static_cast<int>(plan.copies.size());
        const int deleteFilesCount = static_cast<int>(plan.deleteFiles.size());
        const int deleteFoldersCount = static_cast<int>(plan.deleteFolders.size());
        if (copiesCount == 0 && deleteFilesCount == 0 && deleteFoldersCount == 0) {
            QMessageBox::information(q, SyncDialog::tr("Synchronize Directories"),
                                     mirror ? SyncDialog::tr("Nothing to mirror: both directories already match.")
                                            : SyncDialog::tr("Nothing to copy: there are no differing or "
                                                             "one-sided files on the source side."));
            return;
        }

        const QString sourceText = QDir::toNativeSeparators(toRight ? leftRoot : rightRoot);
        const QString targetText = QDir::toNativeSeparators(toRight ? rightRoot : leftRoot);
        QString text = mirror ? SyncDialog::tr("Mirror %1 file(s) (%2) from\n%3\nto\n%4?")
                                    .arg(copiesCount)
                                    .arg(formatSize(bytesTotal))
                                    .arg(sourceText, targetText)
                              : SyncDialog::tr("Copy %1 file(s) (%2) from\n%3\nto\n%4?")
                                    .arg(copiesCount)
                                    .arg(formatSize(bytesTotal))
                                    .arg(sourceText, targetText);
        text += QStringLiteral("\n\n");
        if (mirror) {
            text += (deleteFilesCount > 0 || deleteFoldersCount > 0)
                        ? SyncDialog::tr("Warning: %1 extra file(s) and %2 extra folder(s) on the target will be "
                                         "deleted after copying.")
                              .arg(deleteFilesCount)
                              .arg(deleteFoldersCount)
                        : SyncDialog::tr("No extra items on the target will be deleted.");
        }
        if (overwrites > 0) {
            text += QStringLiteral("\n");
            text += SyncDialog::tr("%1 existing file(s) will be overwritten.").arg(overwrites);
        }
        if (QMessageBox::question(q, mirror ? SyncDialog::tr("Mirror directories") : SyncDialog::tr("Copy files"), text,
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }

        ++m_executeGeneration;
        const quint64 generation = m_executeGeneration;
        m_phase = Phase::Executing;
        m_executeCancel = std::make_shared<CancelSource>();
        m_progressState = std::make_shared<ProgressState>();
        const int total = copiesCount + deleteFilesCount + deleteFoldersCount;
        m_progressState->opsTotal.store(total, std::memory_order_relaxed);
        m_progress->setRange(0, total > 0 ? total : 1);
        m_progress->setValue(0);
        m_statusLabel->setText(mirror ? SyncDialog::tr("Mirroring...") : SyncDialog::tr("Copying..."));
        m_progressTimer->start();
        updateControls();

        const CancelToken token = m_executeCancel->token();
        auto* watcher = new QFutureWatcher<ExecuteOutcome>(q);  // NOLINT: Qt-parented object
        connect(watcher, &QFutureWatcher<ExecuteOutcome>::finished, q, [this, watcher, generation] {
            ExecuteOutcome outcome = watcher->result();
            watcher->deleteLater();
            handleExecuteFinished(std::move(outcome), generation);
        });
        watcher->setFuture(QtConcurrent::run(
            [plan = std::move(plan), token, progress = m_progressState] { return runExecute(plan, token, progress); }));
    }

    void handleExecuteFinished(ExecuteOutcome outcome, quint64 generation)
    {
        if (generation != m_executeGeneration) {
            return;
        }
        m_phase = Phase::Idle;
        m_progressTimer->stop();
        m_executeCancel.reset();
        m_progressState.reset();
        m_progress->setRange(0, 1);
        m_progress->setValue(0);

        QString text = outcome.cancelled ? SyncDialog::tr("Execution stopped") : SyncDialog::tr("Finished");
        text += SyncDialog::tr(": %1 file(s) copied, %2 file(s) deleted").arg(outcome.copied).arg(outcome.deletedFiles);
        if (outcome.deletedFolders > 0) {
            text += SyncDialog::tr(", %1 folder(s) deleted").arg(outcome.deletedFolders);
        }
        text += SyncDialog::tr(", %1 error(s).").arg(outcome.errors);
        if (outcome.deletionsSkipped) {
            text += u' ';
            text += SyncDialog::tr("Extras were not deleted because of errors.");
        }
        m_statusLabel->setText(text);

        if (!outcome.failures.isEmpty()) {
            constexpr int maxShownFailures = 10;
            QStringList lines =
                outcome.failures.sliced(0, std::min<int>(maxShownFailures, static_cast<int>(outcome.failures.size())));
            if (static_cast<int>(outcome.failures.size()) > maxShownFailures) {
                lines.append(SyncDialog::tr("... and %1 more.")
                                 .arg(static_cast<int>(outcome.failures.size()) - maxShownFailures));
            }
            QMessageBox::warning(q, SyncDialog::tr("Synchronize Directories"), lines.join(u'\n'));
        }

        if (outcome.copied > 0 || outcome.deletedFiles > 0 || outcome.deletedFolders > 0) {
            emit q->changed();
        }
        updateControls();

        if (outcome.cancelled) {
            // Partial copy: the shown results no longer match the disks.
            invalidateResults();
            m_statusLabel->setText(text);
            return;
        }
        startCompare();
    }

    void stopWork()
    {
        if (m_compareCancel != nullptr) {
            m_compareCancel->cancel();
        }
        if (m_executeCancel != nullptr) {
            m_executeCancel->cancel();
        }
    }

    void invalidateResults()
    {
        m_rows.clear();
        m_leftDirectories.clear();
        m_rightDirectories.clear();
        if (m_table != nullptr) {
            m_table->setRowCount(0);
        }
        if (m_summaryLabel != nullptr) {
            m_summaryLabel->clear();
        }
        if (m_statusLabel != nullptr && m_phase == Phase::Idle) {
            m_statusLabel->setText(SyncDialog::tr("Directories changed. Run a comparison."));
        }
        updateControls();
    }

    void updateRepeatTimer()
    {
        if (m_timerCheck->isChecked()) {
            m_repeatTimer->setInterval(m_timerSpin->value() * 60 * 1000);
            m_repeatTimer->start();
        } else {
            m_repeatTimer->stop();
        }
    }

    void pollProgress()
    {
        if (m_progressState == nullptr) {
            return;
        }
        if (m_phase == Phase::Comparing) {
            const int phase = m_progressState->phase.load(std::memory_order_relaxed);
            if (phase == 1) {
                m_statusLabel->setText(SyncDialog::tr("Reading left directory..."));
            } else if (phase == 2) {
                m_statusLabel->setText(SyncDialog::tr("Reading right directory..."));
            } else {
                m_statusLabel->setText(SyncDialog::tr("Comparing... %1 entries")
                                           .arg(m_progressState->entriesCompared.load(std::memory_order_relaxed)));
            }
            return;
        }
        if (m_phase != Phase::Executing) {
            return;
        }
        const int done = m_progressState->opsDone.load(std::memory_order_relaxed);
        const int total = m_progressState->opsTotal.load(std::memory_order_relaxed);
        if (total > 0) {
            m_progress->setValue(std::min(done, total));
        }
        int action = 0;
        QString currentPath;
        {
            QMutexLocker<QMutex> locker(&m_progressState->mutex);
            action = m_progressState->action;
            currentPath = m_progressState->currentPath;
        }
        QString verb = SyncDialog::tr("Working");
        if (action == 1) {
            verb = SyncDialog::tr("Copying");
        } else if (action == 2) {
            verb = SyncDialog::tr("Deleting");
        } else if (action == 3) {
            verb = SyncDialog::tr("Deleting folder");
        }
        if (currentPath.isEmpty()) {
            m_statusLabel->setText(verb);
        } else if (total > 0) {
            m_statusLabel->setText(SyncDialog::tr("%1 %2 of %3: %4")
                                       .arg(verb)
                                       .arg(std::min(done + 1, total))
                                       .arg(total)
                                       .arg(QDir::toNativeSeparators(currentPath)));
        } else {
            m_statusLabel->setText(SyncDialog::tr("%1: %2").arg(verb, QDir::toNativeSeparators(currentPath)));
        }
    }

    void updateControls()
    {
        if (m_compareButton == nullptr) {
            return;
        }
        const bool busy = m_phase != Phase::Idle;
        m_compareButton->setEnabled(!busy);
        m_stopButton->setEnabled(busy);
        m_leftEdit->setEnabled(!busy);
        m_rightEdit->setEnabled(!busy);
        m_browseLeftButton->setEnabled(!busy);
        m_browseRightButton->setEnabled(!busy);
        m_profileCombo->setEnabled(!busy);
        m_saveProfileButton->setEnabled(!busy);
        m_deleteProfileButton->setEnabled(!busy && m_profileCombo->currentIndex() > 0);
        m_mirrorCheck->setEnabled(!busy);
        m_timerCheck->setEnabled(!busy);
        m_timerSpin->setEnabled(!busy);

        bool canCopyToRight = false;
        bool canCopyToLeft = false;
        bool canMirrorToRight = false;
        bool canMirrorToLeft = false;
        for (const SyncRow& row : m_rows) {
            if (row.state == RowState::Identical) {
                continue;
            }
            canCopyToRight = canCopyToRight || row.leftExists;
            canCopyToLeft = canCopyToLeft || row.rightExists;
            canMirrorToRight = canMirrorToRight || row.state == RowState::OnlyRight;
            canMirrorToLeft = canMirrorToLeft || row.state == RowState::OnlyLeft;
        }
        const bool mirrorArmed = m_mirrorCheck->isChecked();
        m_copyToRightButton->setEnabled(!busy && canCopyToRight);
        m_copyToLeftButton->setEnabled(!busy && canCopyToLeft);
        m_mirrorToRightButton->setEnabled(!busy && mirrorArmed && (canCopyToRight || canMirrorToRight));
        m_mirrorToLeftButton->setEnabled(!busy && mirrorArmed && (canCopyToLeft || canMirrorToLeft));
    }

    SyncDialog* q = nullptr;
    QComboBox* m_profileCombo = nullptr;           // NOLINT: Qt-parented widget
    QPushButton* m_saveProfileButton = nullptr;    // NOLINT
    QPushButton* m_deleteProfileButton = nullptr;  // NOLINT
    QLineEdit* m_leftEdit = nullptr;               // NOLINT: Qt-parented widget
    QLineEdit* m_rightEdit = nullptr;              // NOLINT
    QPushButton* m_browseLeftButton = nullptr;     // NOLINT
    QPushButton* m_browseRightButton = nullptr;    // NOLINT
    QCheckBox* m_mirrorCheck = nullptr;            // NOLINT: Qt-parented widget
    QCheckBox* m_timerCheck = nullptr;             // NOLINT: Qt-parented widget
    QSpinBox* m_timerSpin = nullptr;               // NOLINT: Qt-parented widget
    QPushButton* m_compareButton = nullptr;        // NOLINT: Qt-parented widget
    QPushButton* m_stopButton = nullptr;           // NOLINT
    QPushButton* m_copyToRightButton = nullptr;    // NOLINT
    QPushButton* m_copyToLeftButton = nullptr;     // NOLINT
    QPushButton* m_mirrorToRightButton = nullptr;  // NOLINT
    QPushButton* m_mirrorToLeftButton = nullptr;   // NOLINT
    QLabel* m_summaryLabel = nullptr;              // NOLINT: Qt-parented widget
    QTableWidget* m_table = nullptr;               // NOLINT: Qt-parented widget
    QProgressBar* m_progress = nullptr;            // NOLINT: Qt-parented widget
    QLabel* m_statusLabel = nullptr;               // NOLINT: Qt-parented widget
    QTimer* m_progressTimer = nullptr;             // NOLINT: Qt-parented object
    QTimer* m_repeatTimer = nullptr;               // NOLINT: Qt-parented object

    std::vector<Profile> m_profiles;
    std::vector<SyncRow> m_rows;
    std::vector<QString> m_leftDirectories;
    std::vector<QString> m_rightDirectories;

    std::shared_ptr<CancelSource> m_compareCancel;
    std::shared_ptr<CancelSource> m_executeCancel;
    std::shared_ptr<ProgressState> m_progressState;
    quint64 m_compareGeneration = 0;
    quint64 m_executeGeneration = 0;
    Phase m_phase = Phase::Idle;
};

SyncDialog::SyncDialog(const QString& leftDirectory, const QString& rightDirectory, QWidget* parent)
    : QDialog(parent), m_impl(std::make_unique<Impl>(this, leftDirectory, rightDirectory))
{}

SyncDialog::~SyncDialog()
{
    m_impl->cancelWork();
}

void SyncDialog::done(int result)
{
    m_impl->cancelWork();
    QDialog::done(result);
}

}  // namespace fc
