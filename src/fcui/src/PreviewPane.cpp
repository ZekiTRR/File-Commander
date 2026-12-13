#include "fcui/PreviewPane.h"

#include "fcui/ViewerWindow.h" // isPdfPath/isVideoPath/isAudioPath + documentPageCountFromShell
#include "fcwin/ShellProperties.h"
#include "fcwin/WicImage.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QImage>
#include <QImageReader>
#include <QLabel>
#include <QMap>
#include <QPixmap>
#include <QPushButton>
#include <QSize>
#include <QSizePolicy>
#include <QStringConverter>
#include <QStringList>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

#include <algorithm>
#include <array>
#include <cstdint>

namespace fc {
namespace {

constexpr qsizetype maxContentBytes = 64 * 1024;
constexpr qsizetype maxHexDumpBytes = 2048;
constexpr int maxPreviewDimension = 640;

// Mirrors formatSize() in FileTableModel.cpp.
QString formatSize(std::uint64_t bytes)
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

QString formatDateTime(const QDateTime& dateTime)
{
    return dateTime.isValid() ? dateTime.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : QString{};
}

bool isImageFile(const QFileInfo& info)
{
    static const QStringList extensions = {QStringLiteral("jpg"),  QStringLiteral("jpeg"),
                                           QStringLiteral("png"),  QStringLiteral("gif"),
                                           QStringLiteral("bmp"),  QStringLiteral("webp"),
                                           QStringLiteral("ico"),  QStringLiteral("tif"),
                                           QStringLiteral("tiff"), QStringLiteral("svg"),
                                           QStringLiteral("apng")};
    return extensions.contains(info.suffix().toLower());
}

// File name component of a virtual archive path such as
// "archive:///C:/a.zip/inner.txt" (QFileInfo cannot be trusted there).
QString archiveEntryName(const QString& path)
{
    QString trimmed = path;
    while (trimmed.endsWith(u'/') || trimmed.endsWith(u'\\'))
    {
        trimmed.chop(1);
    }
    const qsizetype separator = std::max(trimmed.lastIndexOf(u'/'), trimmed.lastIndexOf(u'\\'));
    return separator >= 0 ? trimmed.sliced(separator + 1) : trimmed;
}

QString decodeText(const QByteArray& data)
{
    if (data.startsWith("\xFF\xFE"))
    {
        const QByteArray body = data.sliced(2);
        QStringDecoder decoder(QStringDecoder::Utf16LE);
        const QString text = decoder.decode(body);
        return text;
    }
    if (data.startsWith("\xFE\xFF"))
    {
        const QByteArray body = data.sliced(2);
        QStringDecoder decoder(QStringDecoder::Utf16BE);
        const QString text = decoder.decode(body);
        return text;
    }
    if (data.startsWith("\xEF\xBB\xBF"))
    {
        return QString::fromUtf8(data.sliced(3));
    }
    QStringDecoder decoder(QStringDecoder::Utf8);
    const QString text = decoder.decode(data);
    // finalize() flushes a truncated/invalid trailing sequence as an error;
    // decode() alone may only buffer it as incomplete.
    const auto finalized = decoder.finalize();
    return (decoder.hasError() || finalized.error != decltype(finalized)::Error::NoError)
               ? QString::fromLocal8Bit(data)
               : text;
}

QString hexDump(const QByteArray& data)
{
    constexpr qsizetype bytesPerRow = 16;
    const qsizetype limit = std::min(data.size(), maxHexDumpBytes);
    QStringList lines;
    for (qsizetype offset = 0; offset < limit; offset += bytesPerRow)
    {
        const qsizetype rowBytes = std::min(bytesPerRow, limit - offset);
        QString hex;
        hex.reserve(51);
        QString ascii;
        ascii.reserve(static_cast<qsizetype>(bytesPerRow));
        for (qsizetype i = 0; i < bytesPerRow; ++i)
        {
            if (i > 0 && i % 4 == 0)
            {
                hex += u' ';
            }
            if (i < rowBytes)
            {
                const auto byte = static_cast<unsigned char>(data.at(offset + i));
                hex += QString::number(byte, 16).rightJustified(2, u'0').toUpper();
                ascii += (byte >= 32 && byte < 127) ? QChar::fromLatin1(static_cast<char>(byte)) : u'.';
            }
            else
            {
                hex += u"  ";
                ascii += u' ';
            }
            hex += u' ';
        }
        const QString offsetText = QString::number(offset, 16).rightJustified(8, u'0').toUpper();
        lines.append(offsetText + u"  " + hex + u"  " + ascii);
    }
    return lines.join(u'\n');
}

QString formatDuration(qint64 totalSeconds)
{
    return QStringLiteral("%1:%2").arg(totalSeconds / 60).arg(totalSeconds % 60, 2, 10, u'0');
}

// Interesting shell properties as "Label: value" lines, when present.
QStringList shellPropertyLines(const QMap<QString, QString>& properties)
{
    QStringList lines;
    const auto appendTranslated = [&lines, &properties](const char* key, const QString& format) {
        const QString value = properties.value(QString::fromLatin1(key));
        if (!value.isEmpty())
        {
            lines.append(format.arg(value));
        }
    };

    appendTranslated("exif.datetime", QCoreApplication::translate("PreviewPane", "Date taken: %1"));

    QStringList cameraParts;
    for (const char* key : {"exif.make", "exif.model"})
    {
        const QString part = properties.value(QString::fromLatin1(key));
        if (!part.isEmpty())
        {
            cameraParts.append(part);
        }
    }
    if (!cameraParts.isEmpty())
    {
        lines.append(QCoreApplication::translate("PreviewPane", "Camera: %1")
                         .arg(cameraParts.join(u' ')));
    }

    const QString width = properties.value(QStringLiteral("exif.width"));
    const QString height = properties.value(QStringLiteral("exif.height"));
    if (!width.isEmpty() && !height.isEmpty())
    {
        lines.append(QCoreApplication::translate("PreviewPane", "Dimensions: %1 x %2").arg(width, height));
    }
    else
    {
        const QString mediaWidth = properties.value(QStringLiteral("media.width"));
        const QString mediaHeight = properties.value(QStringLiteral("media.height"));
        if (!mediaWidth.isEmpty() && !mediaHeight.isEmpty())
        {
            lines.append(
                QCoreApplication::translate("PreviewPane", "Dimensions: %1 x %2").arg(mediaWidth, mediaHeight));
        }
    }

    QString durationText = properties.value(QStringLiteral("media.duration"));
    if (durationText.isEmpty())
    {
        durationText = properties.value(QStringLiteral("audio.duration"));
    }
    bool durationOk = false;
    const qint64 durationSeconds = durationText.toLongLong(&durationOk);
    if (durationOk && durationSeconds >= 0)
    {
        lines.append(QCoreApplication::translate("PreviewPane", "Duration: %1")
                         .arg(formatDuration(durationSeconds)));
    }

    appendTranslated("audio.artist", QCoreApplication::translate("PreviewPane", "Artist: %1"));
    appendTranslated("audio.title", QCoreApplication::translate("PreviewPane", "Title: %1"));
    appendTranslated("audio.album", QCoreApplication::translate("PreviewPane", "Album: %1"));
    appendTranslated("audio.year", QCoreApplication::translate("PreviewPane", "Year: %1"));
    appendTranslated("audio.track", QCoreApplication::translate("PreviewPane", "Track: %1"));
    return lines;
}

} // namespace

PreviewPane::PreviewPane(QWidget* parent)
    : QWidget(parent)
    , m_titleLabel(new QLabel(this))
    , m_imageLabel(new QLabel(this))
    , m_infoLabel(new QLabel(this))
    , m_textBrowser(new QTextBrowser(this))
    , m_openExternalButton(new QPushButton(tr("Open externally"), this))
    , m_debounceTimer(new QTimer(this))
{
    QFont titleFont = m_titleLabel->font();
    titleFont.setBold(true);
    m_titleLabel->setFont(titleFont);
    m_titleLabel->setTextFormat(Qt::PlainText);
    m_titleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    m_imageLabel->setAlignment(Qt::AlignCenter);
    m_imageLabel->setMinimumHeight(160);
    m_imageLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_imageLabel->hide();

    m_infoLabel->setWordWrap(true);
    m_infoLabel->setTextFormat(Qt::PlainText);
    m_infoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_infoLabel->setText(tr("No file selected"));

    m_textBrowser->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_textBrowser->setReadOnly(true);
    m_textBrowser->setOpenLinks(false);
    m_textBrowser->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_textBrowser->hide();

    // Shown only for PDF/audio/video selections (see showPath()).
    m_openExternalButton->hide();
    connect(m_openExternalButton, &QPushButton::clicked, this, [this] { openExternally(); });

    m_debounceTimer->setSingleShot(true);
    m_debounceTimer->setInterval(100);
    connect(m_debounceTimer, &QTimer::timeout, this, [this] { showPath(m_pendingPath); });

    // Decoding/content reads run on a worker (never on the UI thread);
    // finished results are applied only if still current (generation).
    m_watcher = new QFutureWatcher<PreviewResult>(this);
    connect(m_watcher, &QFutureWatcherBase::finished, this, &PreviewPane::applyPreviewResult);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(m_titleLabel);
    layout->addWidget(m_imageLabel);
    layout->addWidget(m_infoLabel);
    layout->addWidget(m_openExternalButton, 0, Qt::AlignLeft);
    layout->addWidget(m_textBrowser, 1);
}

void PreviewPane::cancelInFlightPreview()
{
    if (m_previewCancel != nullptr)
    {
        m_previewCancel->store(true, std::memory_order_relaxed);
    }
    if (m_watcher != nullptr)
    {
        m_watcher->cancel(); // no-op when idle/finished; drops queued tasks
    }
}

void PreviewPane::setFilePath(const QString& path)
{
    // Invalidate the previous selection's worker immediately, not only when
    // the debounced load starts: its result must not repaint the pane for a
    // file the cursor has already left.
    ++m_generation;
    cancelInFlightPreview();
    m_pendingPath = path;
    m_debounceTimer->start(); // (re)starts the single-shot debounce interval
}

void PreviewPane::clearPreview()
{
    ++m_generation; // invalidate any in-flight worker result
    cancelInFlightPreview();
    m_debounceTimer->stop();
    m_pendingPath.clear();
    m_titleLabel->clear();
    m_titleLabel->setToolTip(QString());
    m_imageLabel->clear();
    m_imageLabel->hide();
    m_infoLabel->clear();
    m_textBrowser->clear();
    m_textBrowser->hide();
    m_openExternalButton->hide();
    m_externalPath.clear();
}

void PreviewPane::openExternally()
{
    if (!m_externalPath.isEmpty())
    {
        (void)QDesktopServices::openUrl(QUrl::fromLocalFile(m_externalPath));
    }
}

void PreviewPane::showPath(const QString& path)
{
    ++m_generation; // invalidate any in-flight worker result
    cancelInFlightPreview();
    // Clear previous content first.
    m_titleLabel->clear();
    m_titleLabel->setToolTip(QString());
    m_imageLabel->clear();
    m_imageLabel->hide();
    m_infoLabel->clear();
    m_textBrowser->clear();
    m_textBrowser->hide();
    m_openExternalButton->hide();
    m_externalPath.clear();

    const auto setTitle = [this](const QString& text) {
        m_titleLabel->setToolTip(text);
        const int available = m_titleLabel->width();
        if (available > 0)
        {
            const QFontMetrics metrics(m_titleLabel->font());
            m_titleLabel->setText(metrics.elidedText(text, Qt::ElideRight, available));
        }
        else
        {
            m_titleLabel->setText(text);
        }
    };

    if (path.isEmpty())
    {
        m_infoLabel->setText(tr("No file selected"));
        return;
    }

    if (path.contains(QStringLiteral("archive://"), Qt::CaseInsensitive))
    {
        const QString name = archiveEntryName(path);
        setTitle(name);
        QStringList lines;
        if (!name.isEmpty())
        {
            lines.append(name);
        }
        lines.append(tr("Archive entry"));
        m_infoLabel->setText(lines.join(u'\n'));
        return;
    }

    const QFileInfo info(path);
    if (!info.exists())
    {
        m_infoLabel->setText(tr("No file selected"));
        return;
    }

    if (info.isDir())
    {
        setTitle(info.fileName().isEmpty() ? QDir::toNativeSeparators(info.absoluteFilePath())
                                            : info.fileName());
        QStringList lines;
        lines.append(tr("Path: %1").arg(QDir::toNativeSeparators(info.absoluteFilePath())));
        lines.append(tr("Type: %1").arg(tr("Folder")));
        if (info.lastModified().isValid())
        {
            lines.append(tr("Modified: %1").arg(formatDateTime(info.lastModified())));
        }
        m_infoLabel->setText(lines.join(u'\n'));
        return;
    }

    setTitle(info.fileName());

    if (isImageFile(info))
    {
        QStringList lines;
        lines.append(tr("Name: %1").arg(info.fileName()));
        lines.append(tr("Size: %1").arg(formatSize(static_cast<std::uint64_t>(
            std::max<qint64>(info.size(), 0)))));
        if (info.lastModified().isValid())
        {
            lines.append(tr("Modified: %1").arg(formatDateTime(info.lastModified())));
        }
        m_baseInfoLines = lines;
        m_infoLabel->setText(lines.join(u'\n'));

        const quint64 generation = m_generation;
        auto cancelled = std::make_shared<std::atomic<bool>>(false);
        m_previewCancel = cancelled;
        m_watcher->setFuture(QtConcurrent::run([path, generation, cancelled]() -> PreviewResult {
            PreviewResult result;
            result.generation = generation;
            const auto isCancelled = [&cancelled] { return cancelled->load(std::memory_order_relaxed); };
            QImageReader reader(path);
            reader.setAutoTransform(true);
            QImageReader::setAllocationLimit(256); // API takes megabytes (256 MB)
            QImage image = reader.read();
            result.dimensions = reader.size().isValid() ? reader.size() : image.size();
            if (isCancelled())
            {
                return result; // superseded while decoding: skip WIC + scaling
            }
            if (image.isNull())
            {
                QFile file(path);
                if (file.open(QIODevice::ReadOnly))
                {
                    image = win::decodeImageWithWic(file.readAll());
                }
            }
            if (isCancelled())
            {
                return result;
            }
            if (!image.isNull())
            {
                QSize scaledSize = image.size();
                if (scaledSize.width() > maxPreviewDimension || scaledSize.height() > maxPreviewDimension)
                {
                    scaledSize.scale(maxPreviewDimension, maxPreviewDimension, Qt::KeepAspectRatio);
                }
                result.image = (scaledSize == image.size())
                                   ? image
                                   : image.scaled(scaledSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                result.hasImage = true;
            }
            return result;
        }));
        return;
    }

    // PDF / audio / video: no embedded rendering (no PDF renderer, no
    // MFPlay hosting in this build), so instead of the hex dump these
    // get shell metadata (page count / duration / tags) and an
    // "Open externally" button. Classification is by extension (via
    // ViewerWindow's shared predicates); the worker only reads shell
    // properties, never the file content.
    const bool pdfFile = ViewerWindow::isPdfPath(path);
    const bool videoFile = ViewerWindow::isVideoPath(path);
    const bool audioFile = ViewerWindow::isAudioPath(path);
    if (pdfFile || videoFile || audioFile)
    {
        QStringList lines;
        lines.append(tr("Name: %1").arg(info.fileName()));
        lines.append(tr("Size: %1").arg(formatSize(static_cast<std::uint64_t>(
            std::max<qint64>(info.size(), 0)))));
        lines.append(tr("Type: %1").arg(pdfFile ? tr("PDF")
                                                : videoFile ? tr("Video")
                                                            : tr("Audio")));
        if (info.lastModified().isValid())
        {
            lines.append(tr("Modified: %1").arg(formatDateTime(info.lastModified())));
        }
        m_baseInfoLines = lines;
        m_infoLabel->setText(lines.join(u'\n'));
        m_externalPath = path;
        m_openExternalButton->show();

        const quint64 generation = m_generation;
        auto cancelled = std::make_shared<std::atomic<bool>>(false);
        m_previewCancel = cancelled;
        m_watcher->setFuture(QtConcurrent::run(
            [path, generation, cancelled, pdfFile, videoFile]() -> PreviewResult {
                PreviewResult result;
                result.generation = generation;
                result.externalKind = pdfFile ? 1 : (videoFile ? 2 : 3);
                if (cancelled->load(std::memory_order_relaxed))
                {
                    return result;
                }
                if (pdfFile)
                {
                    result.pageCount = ViewerWindow::documentPageCountFromShell(path);
                }
                else
                {
                    result.shellLines = shellPropertyLines(win::shellFileProperties(path));
                }
                return result;
            }));
        return;
    }

    QStringList lines;
    lines.append(tr("Name: %1").arg(info.fileName()));
    lines.append(tr("Path: %1").arg(QDir::toNativeSeparators(info.absoluteFilePath())));
    lines.append(tr("Size: %1").arg(formatSize(static_cast<std::uint64_t>(
        std::max<qint64>(info.size(), 0)))));
    const QString suffix = info.suffix();
    lines.append(tr("Type: %1").arg(suffix.isEmpty() ? tr("File")
                                                      : tr("%1 File").arg(suffix.toUpper())));
    if (info.lastModified().isValid())
    {
        lines.append(tr("Modified: %1").arg(formatDateTime(info.lastModified())));
    }
    if (info.birthTime().isValid())
    {
        lines.append(tr("Created: %1").arg(formatDateTime(info.birthTime())));
    }
    if (info.isSymLink())
    {
        lines.append(tr("Link target: %1").arg(QDir::toNativeSeparators(info.symLinkTarget())));
    }

    m_baseInfoLines = lines;
    m_infoLabel->setText(lines.join(u'\n'));

    // Content sniffing runs on a worker: text (incl. UTF-16 BOM) is shown
    // decoded, a NUL in the first 4 KB marks the file binary and shows a
    // hex dump; non-text files also get shell metadata lines from there.
    const quint64 generation = m_generation;
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    m_previewCancel = cancelled;
    m_watcher->setFuture(QtConcurrent::run([path, generation, cancelled]() -> PreviewResult {
        PreviewResult result;
        result.generation = generation;
        const auto isCancelled = [&cancelled] { return cancelled->load(std::memory_order_relaxed); };
        QByteArray content;
        QFile file(path);
        const bool opened = file.open(QIODevice::ReadOnly);
        if (opened)
        {
            content = file.read(maxContentBytes);
            file.close();
        }

        const bool hasUtf16Bom = content.startsWith("\xFF\xFE") || content.startsWith("\xFE\xFF");
        bool binary = false;
        if (!hasUtf16Bom)
        {
            const qsizetype probeBytes = std::min(content.size(), qsizetype{4096});
            for (qsizetype i = 0; i < probeBytes; ++i)
            {
                if (content.at(i) == '\0')
                {
                    binary = true;
                    break;
                }
            }
        }

        if (isCancelled())
        {
            return result; // superseded: skip decoding and the shell lookup
        }
        if (opened && !content.isEmpty() && !binary)
        {
            result.textContent = decodeText(content);
            result.hasText = true;
        }
        else
        {
            result.shellLines = shellPropertyLines(win::shellFileProperties(path));
            if (binary)
            {
                result.textContent = hexDump(content);
                result.hasText = true;
            }
        }
        return result;
    }));
}

void PreviewPane::applyPreviewResult()
{
    const PreviewResult result = m_watcher->result();
    if (result.generation != m_generation)
    {
        return; // stale: a newer selection superseded this load
    }
    if (result.hasImage && !result.image.isNull())
    {
        m_imageLabel->setPixmap(QPixmap::fromImage(result.image));
        m_imageLabel->show();
    }
    if (result.hasText && !result.textContent.isEmpty())
    {
        m_textBrowser->setPlainText(result.textContent);
        m_textBrowser->show();
    }
    QStringList lines = m_baseInfoLines;
    if (result.dimensions.isValid() && result.dimensions.width() > 0 && result.dimensions.height() > 0)
    {
        lines.insert(qMin(2, static_cast<int>(lines.size())),
                     tr("Dimensions: %1 x %2").arg(result.dimensions.width()).arg(result.dimensions.height()));
    }
    if (result.externalKind == 1)
    {
        lines.append(tr("Pages: %1")
                         .arg(result.pageCount.has_value() ? QString::number(*result.pageCount)
                                                          : tr("unknown")));
        lines.append(tr("PDF is not rendered in the preview pane; open it externally or in the viewer."));
        m_openExternalButton->show();
    }
    else if (result.externalKind == 2 || result.externalKind == 3)
    {
        lines.append(tr("Playback is not embedded in the preview pane; open it externally to play."));
        m_openExternalButton->show();
    }
    lines << result.shellLines;
    m_infoLabel->setText(lines.join(u'\n'));
}

} // namespace fc
