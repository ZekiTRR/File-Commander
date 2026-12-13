#include "fcui/ImageConverterDialog.h"

#include "fcwin/WicImage.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImage>
#include <QImageIOHandler>
#include <QImageReader>
#include <QImageWriter>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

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
// build. Runs on the GUI thread; batch sizes are expected to be small.
QImage decodeImage(const QString& path, QString* errorOut)
{
    QImageReader reader(path);
    reader.setAutoTransform(true);
    QImageReader::setAllocationLimit(256); // API takes megabytes (256 MB)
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
        m_maxDimensionSpin->setEnabled(checked);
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
    auto* browseButton = new QPushButton(tr("Browse..."), this);
    connect(browseButton, &QPushButton::clicked, this, [this] { browseOutputFolder(); });
    auto* outputLayout = new QHBoxLayout();
    outputLayout->addWidget(m_outputFolderEdit, 1);
    outputLayout->addWidget(browseButton);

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
    auto* cancelButton = new QPushButton(tr("Cancel"), this);
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_convertButton, &QPushButton::clicked, this, [this] { runConversion(); });

    auto* buttons = new QHBoxLayout();
    buttons->addStretch(1);
    buttons->addWidget(m_convertButton);
    buttons->addWidget(cancelButton);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new QLabel(tr("Files to convert:"), this));
    layout->addWidget(m_fileList);
    layout->addLayout(form);
    layout->addWidget(note);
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
        m_qualitySpin->setEnabled(enabled);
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
    if (m_formatCombo->currentIndex() < 0)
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

    QStringList errors;
    int converted = 0;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    for (const QString& sourcePath : m_files)
    {
        const QString outputPath = outputPathFor(sourcePath, extension);
        const QString nativeSource = QDir::toNativeSeparators(sourcePath);
        if (samePathCaseInsensitive(outputPath, sourcePath))
        {
            errors.append(tr("%1: output would overwrite the source file.").arg(nativeSource));
            continue;
        }
        if (QFile::exists(outputPath))
        {
            errors.append(tr("%1: %2 already exists and was not overwritten.")
                              .arg(nativeSource, QDir::toNativeSeparators(outputPath)));
            continue;
        }

        QString decodeError;
        QImage image = decodeImage(sourcePath, &decodeError);
        if (image.isNull())
        {
            errors.append(tr("%1: could not decode the image%2.")
                              .arg(nativeSource,
                                   decodeError.isEmpty() ? QString() : tr(" (%1)").arg(decodeError)));
            continue;
        }
        if (resize && (image.width() > maxDimension || image.height() > maxDimension))
        {
            image = image.scaled(QSize(maxDimension, maxDimension), Qt::KeepAspectRatio,
                                 Qt::SmoothTransformation);
        }

        QImageWriter writer(outputPath);
        writer.setFormat(format.toLatin1());
        if (writer.supportsOption(QImageIOHandler::Quality))
        {
            writer.setQuality(quality);
        }
        if (!writer.write(image))
        {
            QFile::remove(outputPath); // drop any partial output
            errors.append(tr("%1: could not write %2 (%3).")
                              .arg(nativeSource, QDir::toNativeSeparators(outputPath), writer.errorString()));
            continue;
        }
        ++converted;
    }
    QApplication::restoreOverrideCursor();
    m_convertedCount = converted;

    if (!errors.isEmpty())
    {
        const int shownCount = qMin(errors.size(), 20);
        QStringList shown = errors.mid(0, shownCount);
        if (errors.size() > shownCount)
        {
            shown.append(tr("... and %1 more.").arg(errors.size() - shownCount));
        }
        const QString details = shown.join(u'\n');
        if (converted > 0)
        {
            QMessageBox::warning(this, tr("Convert Images"),
                                 tr("Converted %1 file(s) to %2. Some files were skipped:\n\n%3")
                                     .arg(converted)
                                     .arg(QDir::toNativeSeparators(outputFolder), details));
        }
        else
        {
            QMessageBox::warning(this, tr("Convert Images"),
                                 tr("No files were converted:\n\n%1").arg(details));
            return; // stay open so the output folder/suffix can be fixed
        }
    }
    accept();
}

} // namespace fc
