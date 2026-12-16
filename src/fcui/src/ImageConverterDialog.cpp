#include "fcui/ImageConverterDialog.h"

#include "fcwin/WicImage.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QImage>
#include <QImageIOHandler>
#include <QImageReader>
#include <QImageWriter>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <memory>
#include <utility>

namespace fc {
namespace {

struct OutputFormat
{
    const char* label;
    const char* writerFormat; // QImageWriter format name (extension: jpeg -> jpg)
};

// Shortlist intersected with QImageWriter::supportedImageFormats() in
// the constructor, so e.g. WebP only appears when its plugin is present
// in this Qt build.
constexpr OutputFormat outputFormats[] = {
    {"PNG (.png)", "png"},
    {"JPEG (.jpg)", "jpeg"},
    {"BMP (.bmp)", "bmp"},
    {"WebP (.webp)", "webp"},
    {"TIFF (.tiff)", "tiff"},
};

constexpr qint64 maxWicInputBytes = 512LL * 1024 * 1024; // mirrors ImageDecodeService

QString sanitizeSuffix(QString suffix)
{
    suffix = suffix.trimmed();
    suffix.remove(u'/');
    suffix.remove(u'\\');
    return suffix;
}

bool samePathCaseInsensitive(const QString& left, const QString& right)
{
    return QDir::cleanPath(left).compare(QDir::cleanPath(right), Qt::CaseInsensitive) == 0;
}

// Mirrors ImageDecodeService's decode order (scaled hint aside): Qt
// reader first, WIC fallback for formats Qt has no plugin for in this
// build. Runs on the conversion worker thread; each call creates its own
// reader/WIC instance and touches no shared state.
QImage decodeImage(const QString& path, QString* errorOut)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    QImage image = reader.read();
    if (!image.isNull())
    {
        return image;
    }
    *errorOut = reader.errorString();

    const QFileInfo info(path);
    if (info.isFile() && info.size() >= 0 && info.size() <= maxWicInputBytes)
    {
        QFile file(path);
        if (file.open(QIODevice::ReadOnly))
        {
            image = win::decodeImageWithWic(file.readAll());
        }
    }
    return image; // null when neither decoder accepted the file
}

} // namespace

struct ImageConverterDialog::ConversionJob
{
    QString sourcePath;
    QString outputPath;
};

struct ImageConverterDialog::ConversionOutcome
{
    bool cancelled = false;
    int converted = 0;
    QStringList errors;
};

struct ImageConverterDialog::ConversionState
{
    std::atomic_bool cancel{false};
    std::atomic_int done{0};
};

ImageConverterDialog::ImageConverterDialog(const QStringList& files, QWidget* parent)
    : QDialog(parent)
{
    for (const QString& file : files)
    {
        if (QFileInfo(file).isFile() && !m_files.contains(file))
        {
            m_files.append(file);
        }
    }
    buildUi();
}

ImageConverterDialog::~ImageConverterDialog()
{
    cancelAndWait();
}

bool ImageConverterDialog::convertImages(const QStringList& files, QWidget* parent)
{
    if (files.isEmpty())
    {
        return false;
    }
    ImageConverterDialog dialog(files, parent);
    dialog.exec();
    return dialog.convertedCount() > 0;
}

void ImageConverterDialog::buildUi()
{
    setWindowTitle(tr("Convert Images"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);

    m_fileList = new QListWidget(this);
    m_fileList->setSelectionMode(QAbstractItemView::NoSelection);
    for (const QString& file : m_files)
    {
        m_fileList->addItem(QDir::toNativeSeparators(file));
    }

    m_formatCombo = new QComboBox(this);
    const QList<QByteArray> writable = QImageWriter::supportedImageFormats();
    for (const OutputFormat& format : outputFormats)
    {
        if (writable.contains(QByteArray(format.writerFormat)))
        {
            m_formatCombo->addItem(tr(format.label), QString::fromLatin1(format.writerFormat));
        }
    }
    connect(m_formatCombo, &QComboBox::currentIndexChanged, this,
            [this](int) { refreshQualityState(); });

    m_qualitySpin = new QSpinBox(this);
    m_qualitySpin->setRange(1, 100);
    m_qualitySpin->setValue(90);
    m_qualitySpin->setSuffix(QStringLiteral(" %"));

    m_resizeCheck = new QCheckBox(tr("Resize longest side to at most:"), this);
    m_maxDimensionSpin = new QSpinBox(this);
    m_maxDimensionSpin->setRange(16, 16384);
    m_maxDimensionSpin->setValue(1920);
    m_maxDimensionSpin->setSuffix(tr(" px"));
    m_maxDimensionSpin->setEnabled(false);
    connect(m_resizeCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_maxDimensionSpin->setEnabled(checked && !m_running);
    });
    auto* resizeLayout = new QHBoxLayout();
    resizeLayout->addWidget(m_resizeCheck);
    resizeLayout->addWidget(m_maxDimensionSpin);
    resizeLayout->addStretch(1);

    QString defaultFolder;
    if (!m_files.isEmpty())
    {
        defaultFolder = QFileInfo(m_files.first()).absolutePath();
    }
    m_outputFolderEdit = new QLineEdit(QDir::toNativeSeparators(defaultFolder), this);
    m_browseButton = new QPushButton(tr("Browse..."), this);
    connect(m_browseButton, &QPushButton::clicked, this, [this] { browseOutputFolder(); });
    auto* outputLayout = new QHBoxLayout();
    outputLayout->addWidget(m_outputFolderEdit, 1);
    outputLayout->addWidget(m_browseButton);

    m_suffixEdit = new QLineEdit(QStringLiteral("_converted"), this);

    auto* note = new QLabel(tr("Existing files are never overwritten: an output file that already "
                               "exists (or would be the source file itself) is skipped and reported."),
                            this);
    note->setWordWrap(true);

    auto* form = new QFormLayout();
    form->addRow(tr("Format:"), m_formatCombo);
    form->addRow(tr("Quality:"), m_qualitySpin);
    form->addRow(tr("Resize:"), resizeLayout);
    form->addRow(tr("Output folder:"), outputLayout);
    form->addRow(tr("Name suffix:"), m_suffixEdit);

    m_convertButton = new QPushButton(tr("Convert"), this);
    m_convertButton->setDefault(true);
    m_convertButton->setEnabled(!m_files.isEmpty() && m_formatCombo->count() > 0);
    m_cancelButton = new QPushButton(tr("Cancel"), this);
    connect(m_cancelButton, &QPushButton::clicked, this, [this] {
        if (m_running)
        {
            requestCancel();
        }
        else
        {
            reject();
        }
    });
    connect(m_convertButton, &QPushButton::clicked, this, [this] { runConversion(); });

    m_statusLabel = new QLabel(this);
    m_statusLabel->setTextFormat(Qt::PlainText);
    m_statusLabel->setWordWrap(true);
    m_progressBar = new QProgressBar(this);
    m_progressBar->setRange(0, 1);
    m_progressBar->setValue(0);
    m_progressBar->setVisible(false);

    m_progressTimer = new QTimer(this);
    m_progressTimer->setInterval(100);
    connect(m_progressTimer, &QTimer::timeout, this, &ImageConverterDialog::pollProgress);

    m_watcher = new QFutureWatcher<ConversionOutcome>(this);
    connect(m_watcher, &QFutureWatcher<ConversionOutcome>::finished, this,
            &ImageConverterDialog::handleConversionFinished);

    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);
    buttons->addWidget(m_convertButton);
    buttons->addWidget(m_cancelButton);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new QLabel(tr("Files to convert:"), this));
    layout->addWidget(m_fileList);
    layout->addLayout(form);
    layout->addWidget(note);
    layout->addWidget(m_statusLabel);
    layout->addWidget(m_progressBar);
    layout->addLayout(buttons);

    refreshQualityState();
    resize(560, 420);
}

void ImageConverterDialog::browseOutputFolder()
{
    const QString current = m_outputFolderEdit->text().trimmed();
    const QString dir =
        QFileDialog::getExistingDirectory(this, tr("Output Folder"),
                                          current.isEmpty() ? QString() : QDir::fromNativeSeparators(current));
    if (!dir.isEmpty())
    {
        m_outputFolderEdit->setText(QDir::toNativeSeparators(dir));
    }
}

void ImageConverterDialog::refreshQualityState()
{
    bool enabled = false;
    if (m_formatCombo != nullptr && m_formatCombo->currentIndex() >= 0)
    {
        QImageWriter writer;
        writer.setFormat(m_formatCombo->currentData().toString().toLatin1());
        enabled = writer.supportsOption(QImageIOHandler::Quality);
    }
    if (m_qualitySpin != nullptr)
    {
        m_qualitySpin->setEnabled(enabled && !m_running);
    }
}

QString ImageConverterDialog::outputPathFor(const QString& sourcePath, const QString& extension) const
{
    const QString folder = QDir::fromNativeSeparators(m_outputFolderEdit->text().trimmed());
    const QString suffix = sanitizeSuffix(m_suffixEdit->text());
    QString baseName = QFileInfo(sourcePath).completeBaseName();
    if (baseName.isEmpty())
    {
        baseName = QStringLiteral("image");
    }
    return QDir(folder).filePath(QStringLiteral("%1%2.%3").arg(baseName, suffix, extension));
}

void ImageConverterDialog::runConversion()
{
    if (m_running)
    {
        return;
    }
    if (m_formatCombo->currentIndex() < 0)
    {
        return;
    }
    if (m_files.isEmpty())
    {
        return;
    }
    const QString format = m_formatCombo->currentData().toString();
    const QString extension = format == QStringLiteral("jpeg") ? QStringLiteral("jpg") : format;
    const int quality = m_qualitySpin->value();
    const bool resize = m_resizeCheck->isChecked();
    const int maxDimension = m_maxDimensionSpin->value();
    const QString outputFolder = QDir::fromNativeSeparators(m_outputFolderEdit->text().trimmed());
    if (outputFolder.isEmpty() || !QFileInfo(outputFolder).isDir())
    {
        QMessageBox::warning(this, tr("Convert Images"),
                             tr("Choose an existing output folder."));
        return;
    }

    QList<ConversionJob> jobs;
    jobs.reserve(m_files.size());
    for (const QString& sourcePath : m_files)
    {
        ConversionJob job;
        job.sourcePath = sourcePath;
        job.outputPath = outputPathFor(sourcePath, extension);
        jobs.append(std::move(job));
    }

    m_running = true;
    m_activeTotal = static_cast<int>(jobs.size());
    m_activeOutputFolder = QDir::toNativeSeparators(outputFolder);
    m_convertedCount = 0;
    m_state = std::make_shared<ConversionState>();
    setBusy(true);
    m_progressBar->setRange(0, m_activeTotal);
    m_progressBar->setValue(0);
    m_progressBar->setVisible(true);
    m_statusLabel->setText(tr("Converting 1 / %1...").arg(m_activeTotal));
    m_progressTimer->start();

    // API takes megabytes (256 MB); set once on the GUI thread before decoding.
    QImageReader::setAllocationLimit(256);
    const std::shared_ptr<ConversionState> state = m_state;
    m_watcher->setFuture(QtConcurrent::run([jobs = std::move(jobs), format, quality, resize, maxDimension, state] {
        ConversionOutcome outcome;
        for (const ConversionJob& job : jobs)
        {
            if (state->cancel.load(std::memory_order_relaxed))
            {
                outcome.cancelled = true;
                break;
            }
            const QString nativeSource = QDir::toNativeSeparators(job.sourcePath);
            if (samePathCaseInsensitive(job.outputPath, job.sourcePath))
            {
                outcome.errors.append(
                    ImageConverterDialog::tr("%1: output would overwrite the source file.").arg(nativeSource));
            }
            else if (QFile::exists(job.outputPath))
            {
                outcome.errors.append(ImageConverterDialog::tr("%1: %2 already exists and was not overwritten.")
                                          .arg(nativeSource, QDir::toNativeSeparators(job.outputPath)));
            }
            else
            {
                QString decodeError;
                QImage image = decodeImage(job.sourcePath, &decodeError);
                if (image.isNull())
                {
                    outcome.errors.append(
                        ImageConverterDialog::tr("%1: could not decode the image%2.")
                            .arg(nativeSource,
                                 decodeError.isEmpty() ? QString()
                                                       : ImageConverterDialog::tr(" (%1)").arg(decodeError)));
                }
                else
                {
                    if (resize && (image.width() > maxDimension || image.height() > maxDimension))
                    {
                        image = image.scaled(QSize(maxDimension, maxDimension), Qt::KeepAspectRatio,
                                             Qt::SmoothTransformation);
                    }
                    QImageWriter writer(job.outputPath);
                    writer.setFormat(format.toLatin1());
                    if (writer.supportsOption(QImageIOHandler::Quality))
                    {
                        writer.setQuality(quality);
                    }
                    if (!writer.write(image))
                    {
                        QFile::remove(job.outputPath); // drop any partial output
                        outcome.errors.append(
                            ImageConverterDialog::tr("%1: could not write %2 (%3).")
                                .arg(nativeSource, QDir::toNativeSeparators(job.outputPath), writer.errorString()));
                    }
                    else
                    {
                        ++outcome.converted;
                    }
                }
            }
            state->done.fetch_add(1, std::memory_order_relaxed);
        }
        return outcome;
    }));
}

void ImageConverterDialog::requestCancel()
{
    if (!m_running)
    {
        return;
    }
    if (m_state != nullptr)
    {
        m_state->cancel.store(true, std::memory_order_relaxed);
    }
    if (m_cancelButton != nullptr)
    {
        m_cancelButton->setEnabled(false);
    }
    if (m_statusLabel != nullptr)
    {
        m_statusLabel->setText(tr("Cancelling..."));
    }
}

void ImageConverterDialog::setBusy(bool busy)
{
    m_formatCombo->setEnabled(!busy);
    m_resizeCheck->setEnabled(!busy);
    m_maxDimensionSpin->setEnabled(!busy && m_resizeCheck->isChecked());
    m_outputFolderEdit->setEnabled(!busy);
    if (m_browseButton != nullptr)
    {
        m_browseButton->setEnabled(!busy);
    }
    m_suffixEdit->setEnabled(!busy);
    m_convertButton->setEnabled(!busy && !m_files.isEmpty() && m_formatCombo->count() > 0);
    if (m_cancelButton != nullptr)
    {
        m_cancelButton->setEnabled(true);
    }
    if (busy)
    {
        m_qualitySpin->setEnabled(false);
    }
    else
    {
        refreshQualityState();
    }
}

void ImageConverterDialog::pollProgress()
{
    if (!m_running || m_state == nullptr)
    {
        return;
    }
    const int done = std::min(m_state->done.load(std::memory_order_relaxed), m_activeTotal);
    if (m_progressBar != nullptr)
    {
        m_progressBar->setValue(done);
    }
    if (m_statusLabel != nullptr && !m_state->cancel.load(std::memory_order_relaxed))
    {
        m_statusLabel->setText(tr("Converting %1 / %2...").arg(std::min(done + 1, m_activeTotal)).arg(m_activeTotal));
    }
}

void ImageConverterDialog::handleConversionFinished()
{
    if (!m_running)
    {
        return;
    }
    m_running = false;
    if (m_progressTimer != nullptr)
    {
        m_progressTimer->stop();
    }
    const ConversionOutcome outcome = m_watcher->result();
    const int processed = m_state != nullptr
        ? std::min(m_state->done.load(std::memory_order_relaxed), m_activeTotal)
        : m_activeTotal;
    m_state.reset();
    m_convertedCount = outcome.converted;
    if (m_progressBar != nullptr)
    {
        m_progressBar->setRange(0, m_activeTotal > 0 ? m_activeTotal : 1);
        m_progressBar->setValue(outcome.cancelled ? processed : m_activeTotal);
    }
    setBusy(false);

    if (outcome.cancelled)
    {
        if (m_statusLabel != nullptr)
        {
            m_statusLabel->setText(tr("Conversion cancelled."));
        }
        return;
    }

    if (!outcome.errors.isEmpty())
    {
        const int shownCount = static_cast<int>(std::min<qsizetype>(outcome.errors.size(), 20));
        QStringList shown = outcome.errors.mid(0, shownCount);
        if (outcome.errors.size() > static_cast<qsizetype>(shownCount))
        {
            shown.append(tr("... and %1 more.").arg(outcome.errors.size() - shownCount));
        }
        const QString details = shown.join(u'\n');
        const QString outputFolder = QDir::toNativeSeparators(m_activeOutputFolder);
        if (outcome.converted > 0)
        {
            if (m_statusLabel != nullptr)
            {
                m_statusLabel->setText(tr("Converted %1 file(s). Some files were skipped.").arg(outcome.converted));
            }
            QMessageBox::warning(this, tr("Convert Images"),
                                 tr("Converted %1 file(s) to %2. Some files were skipped:\n\n%3")
                                     .arg(outcome.converted)
                                     .arg(outputFolder, details));
            accept();
            return;
        }
        if (m_statusLabel != nullptr)
        {
            m_statusLabel->setText(tr("No files were converted."));
        }
        QMessageBox::warning(this, tr("Convert Images"),
                             tr("No files were converted:\n\n%1").arg(details));
        return; // stay open so the output folder/suffix can be fixed
    }

    if (m_statusLabel != nullptr)
    {
        m_statusLabel->setText(tr("Converted %1 file(s).").arg(outcome.converted));
    }
    accept();
}

void ImageConverterDialog::cancelAndWait()
{
    if (m_state != nullptr)
    {
        m_state->cancel.store(true, std::memory_order_relaxed);
    }
    if (m_progressTimer != nullptr)
    {
        m_progressTimer->stop();
    }
    if (m_watcher != nullptr && m_watcher->isRunning())
    {
        m_watcher->future().waitForFinished();
        QObject::disconnect(m_watcher, nullptr, this, nullptr);
    }
    m_running = false;
    m_state.reset();
}

void ImageConverterDialog::done(int result)
{
    if (m_running || (m_watcher != nullptr && m_watcher->isRunning()))
    {
        cancelAndWait();
    }
    QDialog::done(result);
}

} // namespace fc
