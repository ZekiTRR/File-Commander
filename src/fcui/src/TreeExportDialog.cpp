#include "fcui/TreeExportDialog.h"

#include "fccore/CancelToken.h"
#include "fccore/DirectorySnapshot.h"
#include "fccore/NaturalCompare.h"
#include "fccore/TimeUtils.h"
#include "fcwin/DirectoryReader.h"

#include <QCheckBox>
#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSet>
#include <QSpinBox>
#include <QStringConverter>
#include <QTextStream>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <utility>
#include <vector>

namespace fc {
namespace {

struct ExportOptions
{
    QString rootPath;
    int maxDepth = 0; // 0 = unlimited
    bool includeFiles = true;
    bool includeSizes = true;
    bool includeDates = true;
    CancelToken token;
};

struct ExportOutcome
{
    bool cancelled = false;
    bool truncatedByDepth = false;
    QString text;
    QString error;
    int entryCount = 0;
};

struct ExportItem
{
    QStringList segments; // relative path split on '/'
    bool isDirectory = false;
    std::uint64_t size = 0;
    std::int64_t modified = 0; // FILETIME ticks

    [[nodiscard]] bool segmentIsDirectory(int index) const
    {
        return index < segments.size() - 1 || isDirectory;
    }
    [[nodiscard]] QString relativePath() const { return segments.join(u'/'); }
};

QString formatSize(std::uint64_t bytes)
{
    constexpr std::uint64_t kilobyte = 1024;
    constexpr std::uint64_t megabyte = kilobyte * 1024;
    constexpr std::uint64_t gigabyte = megabyte * 1024;

    if (bytes >= gigabyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(gigabyte);
        return TreeExportDialog::tr("%1 GB").arg(QString::number(value, 'f', 2));
    }
    if (bytes >= megabyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(megabyte);
        return TreeExportDialog::tr("%1 MB").arg(QString::number(value, 'f', 1));
    }
    if (bytes >= kilobyte)
    {
        const double value = static_cast<double>(bytes) / static_cast<double>(kilobyte);
        return TreeExportDialog::tr("%1 KB").arg(QString::number(value, 'f', 1));
    }
    return TreeExportDialog::tr("%1 B").arg(QString::number(bytes));
}

QString metadataSuffix(const ExportItem& item, bool includeSizes, bool includeDates)
{
    QStringList parts;
    if (includeSizes && !item.isDirectory)
    {
        parts.append(formatSize(item.size));
    }
    if (includeDates && item.modified > 0)
    {
        const QDateTime dateTime = fileTimeToDateTime(item.modified);
        if (dateTime.isValid())
        {
            parts.append(dateTime.toString(QStringLiteral("yyyy-MM-dd")));
        }
    }
    return parts.isEmpty() ? QString{}
                           : TreeExportDialog::tr(" (%1)").arg(parts.join(QStringLiteral(", ")));
}

// Runs on a worker thread: reads the recursive snapshot and renders the
// indented tree text from the relative entry names.
ExportOutcome buildTreeText(const ExportOptions& options)
{
    ExportOutcome outcome;

    const auto snapshotResult = win::readDirectoryRecursive(options.rootPath);
    if (!snapshotResult)
    {
        outcome.error = TreeExportDialog::tr("Cannot read %1: %2")
                            .arg(QDir::toNativeSeparators(options.rootPath),
                                 snapshotResult.error().message);
        return outcome;
    }
    if (options.token.isCancelled())
    {
        outcome.cancelled = true;
        return outcome;
    }

    const DirectorySnapshotPtr snapshot = *snapshotResult;
    std::vector<ExportItem> items;
    items.reserve(snapshot->size());

    const auto& entries = snapshot->entries();
    for (std::size_t index = 0; index < entries.size(); ++index)
    {
        if ((index & 0x3FF) == 0 && options.token.isCancelled())
        {
            outcome.cancelled = true;
            return outcome;
        }
        const Entry& entry = entries[index];
        const QString relative = snapshot->name(entry).toString();
        if (relative.isEmpty())
        {
            continue;
        }
        const int depth = relative.count(u'/') + 1;
        if (options.maxDepth > 0 && depth > options.maxDepth)
        {
            outcome.truncatedByDepth = true;
            continue;
        }
        const bool isDirectory = entry.isDirectory();
        if (!isDirectory && !options.includeFiles)
        {
            continue;
        }
        ExportItem item;
        item.segments = relative.split(u'/');
        item.isDirectory = isDirectory;
        item.size = entry.size;
        item.modified = entry.times.modified;
        items.push_back(std::move(item));
    }

    // Segment-wise natural order; directories before files at the same
    // parent, so children cluster under their directory.
    std::sort(items.begin(), items.end(), [](const ExportItem& left, const ExportItem& right) {
        const int common = std::min(left.segments.size(), right.segments.size());
        for (int index = 0; index < common; ++index)
        {
            const bool leftDir = left.segmentIsDirectory(index);
            const bool rightDir = right.segmentIsDirectory(index);
            if (leftDir != rightDir)
            {
                return leftDir;
            }
            const int compared = naturalCompare(left.segments[index], right.segments[index]);
            if (compared != 0)
            {
                return compared < 0;
            }
        }
        return left.segments.size() < right.segments.size();
    });

    if (options.token.isCancelled())
    {
        outcome.cancelled = true;
        return outcome;
    }

    QString rootName = QFileInfo(options.rootPath).fileName();
    if (rootName.isEmpty())
    {
        rootName = QDir::cleanPath(options.rootPath);
    }
    QString text = rootName + u'/';

    // Directories synthesized from file paths (and real directory entries)
    // are emitted once, before their first child.
    QSet<QString> emittedDirectories;
    const auto appendLine = [&text, &outcome](int depth, const QString& line) {
        text += u'\n';
        text += QString(static_cast<qsizetype>(depth) * 2, u' ');
        text += line;
        ++outcome.entryCount;
    };

    for (std::size_t index = 0; index < items.size(); ++index)
    {
        if ((index & 0x3FF) == 0 && options.token.isCancelled())
        {
            outcome.cancelled = true;
            outcome.text.clear();
            return outcome;
        }
        const ExportItem& item = items[index];

        for (int prefixLength = 1; prefixLength < item.segments.size(); ++prefixLength)
        {
            const QString prefix =
                item.segments.mid(0, prefixLength).join(u'/');
            if (!emittedDirectories.contains(prefix))
            {
                emittedDirectories.insert(prefix);
                appendLine(prefixLength - 1, item.segments[prefixLength - 1] + u'/');
            }
        }

        const int depth = static_cast<int>(item.segments.size()) - 1;
        QString line = item.segments.back();
        if (item.isDirectory)
        {
            line += u'/';
        }
        line += metadataSuffix(item, options.includeSizes, options.includeDates);
        appendLine(depth, line);

        if (item.isDirectory)
        {
            emittedDirectories.insert(item.relativePath());
        }
    }

    if (options.token.isCancelled())
    {
        outcome.cancelled = true;
        outcome.text.clear();
        return outcome;
    }
    text += u'\n';
    outcome.text = std::move(text);
    return outcome;
}

} // namespace

TreeExportDialog::TreeExportDialog(const QString& rootPath, QWidget* parent)
    : QDialog(parent)
    , m_rootPath(rootPath)
{
    setWindowTitle(tr("Export Folder Tree"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(720, 560);

    auto* rootLabel = new QLabel(
        tr("Root: %1").arg(QDir::toNativeSeparators(m_rootPath)), this);
    rootLabel->setToolTip(QDir::toNativeSeparators(m_rootPath));
    rootLabel->setTextFormat(Qt::PlainText);
    rootLabel->setWordWrap(true);

    auto* depthLabel = new QLabel(tr("Max &depth:"), this);
    m_depthSpin = new QSpinBox(this);
    m_depthSpin->setRange(0, 999);
    m_depthSpin->setSpecialValueText(tr("Unlimited"));
    m_depthSpin->setValue(0);
    m_depthSpin->setToolTip(tr("Maximum depth below the root (1 = immediate children only)."));
    depthLabel->setBuddy(m_depthSpin);

    m_includeFilesCheck = new QCheckBox(tr("Include &files"), this);
    m_includeFilesCheck->setChecked(true);
    m_includeSizesCheck = new QCheckBox(tr("Include &sizes"), this);
    m_includeSizesCheck->setChecked(true);
    m_includeDatesCheck = new QCheckBox(tr("Include &dates"), this);
    m_includeDatesCheck->setChecked(true);

    auto* optionsRow = new QHBoxLayout;
    optionsRow->addWidget(depthLabel);
    optionsRow->addWidget(m_depthSpin);
    optionsRow->addSpacing(12);
    optionsRow->addWidget(m_includeFilesCheck);
    optionsRow->addWidget(m_includeSizesCheck);
    optionsRow->addWidget(m_includeDatesCheck);
    optionsRow->addStretch(1);

    m_preview = new QPlainTextEdit(this);
    m_preview->setReadOnly(true);
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    font.setPointSize(10);
    m_preview->setFont(font);
    m_preview->setPlaceholderText(tr("Generating..."));

    m_progressLabel = new QLabel(this);
    m_progressLabel->setWordWrap(true);
    m_progressLabel->setText(tr("Generating..."));

    m_generateButton = new QPushButton(tr("&Generate"), this);
    m_cancelButton = new QPushButton(tr("Ca&ncel"), this);
    m_cancelButton->setEnabled(false);
    m_copyButton = new QPushButton(tr("&Copy to Clipboard"), this);
    m_saveButton = new QPushButton(tr("&Save to File..."), this);
    m_copyButton->setEnabled(false);
    m_saveButton->setEnabled(false);
    auto* closeButton = new QPushButton(tr("Close"), this);
    closeButton->setDefault(true);

    auto* buttonRow = new QHBoxLayout;
    buttonRow->addWidget(m_generateButton);
    buttonRow->addWidget(m_cancelButton);
    buttonRow->addStretch(1);
    buttonRow->addWidget(m_copyButton);
    buttonRow->addWidget(m_saveButton);
    buttonRow->addWidget(closeButton);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(rootLabel);
    mainLayout->addLayout(optionsRow);
    mainLayout->addWidget(m_preview, 1);
    mainLayout->addWidget(m_progressLabel);
    mainLayout->addLayout(buttonRow);

    connect(m_generateButton, &QPushButton::clicked, this, &TreeExportDialog::startGeneration);
    connect(m_cancelButton, &QPushButton::clicked, this, [this] {
        if (m_cancelSource)
        {
            m_cancelSource->cancel();
        }
        m_progressLabel->setText(tr("Cancelling..."));
        updateControls();
    });
    connect(m_copyButton, &QPushButton::clicked, this, &TreeExportDialog::copyToClipboard);
    connect(m_saveButton, &QPushButton::clicked, this, &TreeExportDialog::saveToFile);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_depthSpin, &QSpinBox::valueChanged, this, [this](int) { startGeneration(); });
    connect(m_includeFilesCheck, &QCheckBox::toggled, this, [this](bool) { startGeneration(); });
    connect(m_includeSizesCheck, &QCheckBox::toggled, this, [this](bool) { startGeneration(); });
    connect(m_includeDatesCheck, &QCheckBox::toggled, this, [this](bool) { startGeneration(); });

    startGeneration();
}

TreeExportDialog::~TreeExportDialog()
{
    cancelGeneration();
}

void TreeExportDialog::done(int result)
{
    cancelGeneration();
    QDialog::done(result);
}

void TreeExportDialog::startGeneration()
{
    ++m_generation;
    const std::uint64_t generation = m_generation;
    if (m_cancelSource)
    {
        m_cancelSource->cancel();
    }
    m_cancelSource = std::make_shared<CancelSource>();

    ExportOptions options;
    options.rootPath = m_rootPath;
    options.maxDepth = m_depthSpin->value();
    options.includeFiles = m_includeFilesCheck->isChecked();
    options.includeSizes = m_includeSizesCheck->isChecked();
    options.includeDates = m_includeDatesCheck->isChecked();
    options.token = m_cancelSource->token();

    m_running = true;
    m_hasResult = false;
    m_resultText.clear();
    m_preview->clear();
    m_progressLabel->setText(tr("Generating..."));
    updateControls();

    auto* watcher = new QFutureWatcher<ExportOutcome>(this); // NOLINT: Qt-parented object
    connect(watcher, &QFutureWatcher<ExportOutcome>::finished, this,
            [this, watcher, generation] {
                ExportOutcome outcome = watcher->result();
                watcher->deleteLater();
                if (generation != m_generation)
                {
                    return;
                }
                m_running = false;
                m_cancelSource.reset();
                if (outcome.cancelled)
                {
                    m_hasResult = false;
                    m_resultText.clear();
                    m_preview->clear();
                    m_progressLabel->setText(tr("Generation cancelled."));
                }
                else if (!outcome.error.isEmpty())
                {
                    m_hasResult = false;
                    m_resultText.clear();
                    m_preview->clear();
                    m_progressLabel->setText(outcome.error);
                }
                else
                {
                    m_resultText = outcome.text;
                    m_preview->setPlainText(m_resultText);
                    m_hasResult = true;
                    QString message = tr("Done: %1 entries.").arg(outcome.entryCount);
                    if (outcome.truncatedByDepth)
                    {
                        message += u' ';
                        message += tr("(limited to the maximum depth)");
                    }
                    m_progressLabel->setText(message);
                }
                updateControls();
            });
    watcher->setFuture(QtConcurrent::run([options] { return buildTreeText(options); }));
}

void TreeExportDialog::cancelGeneration()
{
    ++m_generation;
    if (m_cancelSource)
    {
        m_cancelSource->cancel();
        m_cancelSource.reset();
    }
    m_running = false;
}

void TreeExportDialog::updateControls()
{
    m_cancelButton->setEnabled(m_running);
    const bool canUseResult = !m_running && m_hasResult;
    m_copyButton->setEnabled(canUseResult);
    m_saveButton->setEnabled(canUseResult);
}

void TreeExportDialog::copyToClipboard()
{
    if (!m_hasResult)
    {
        return;
    }
    if (QClipboard* clipboard = QGuiApplication::clipboard())
    {
        clipboard->setText(m_resultText);
    }
    m_progressLabel->setText(tr("Copied to the clipboard."));
}

void TreeExportDialog::saveToFile()
{
    if (!m_hasResult)
    {
        return;
    }
    QString baseName = QFileInfo(m_rootPath).fileName();
    if (baseName.isEmpty())
    {
        baseName = QStringLiteral("tree");
    }
    const QString suggested = QDir(m_rootPath).filePath(baseName + QStringLiteral(".txt"));
    const QString fileName =
        QFileDialog::getSaveFileName(this, tr("Save Tree"), suggested,
                                     tr("Text files (*.txt);;All files (*)"));
    if (fileName.isEmpty())
    {
        return;
    }

    QSaveFile file(fileName);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        QMessageBox::warning(this, tr("Save Tree"),
                             tr("Could not open %1 for writing:\n%2")
                                 .arg(fileName, file.errorString()));
        return;
    }
    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    stream << m_resultText;
    if (!file.commit())
    {
        QMessageBox::warning(this, tr("Save Tree"),
                             tr("Could not save %1:\n%2").arg(fileName, file.errorString()));
        return;
    }
    m_progressLabel->setText(tr("Saved to %1.").arg(QDir::toNativeSeparators(fileName)));
}

} // namespace fc
