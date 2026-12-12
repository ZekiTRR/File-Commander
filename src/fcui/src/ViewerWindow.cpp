#include "fcui/ViewerWindow.h"

#include "fcui/HexEditorView.h"
#include "fcui/PeReport.h"
#include "fcwin/FileSecurityInfo.h"
#include "fcwin/Hash.h"
#include "fcwin/PeInspector.h"
#include "fcwin/SignatureVerifier.h"
#include "fcwin/WicImage.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QMap>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QToolBar>
#include <QtConcurrentRun>

#include <algorithm>
#include <expected>
#include <optional>
#include <utility>

namespace fc {
namespace {

struct LoadedFile
{
    QByteArray content;
    QString peReport;
    QString infoReport;
};

using LoadResult = std::expected<LoadedFile, QString>;

constexpr qint64 maxFileBytes = 64 * 1024 * 1024;
constexpr qsizetype maxTextBytes = 8 * 1024 * 1024;

bool looksLikeImage(const QString& path)
{
    static const QStringList extensions = {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                          QStringLiteral("bmp"), QStringLiteral("gif"), QStringLiteral("webp"),
                                          QStringLiteral("ico"), QStringLiteral("tif"), QStringLiteral("tiff")};
    return extensions.contains(QFileInfo(path).suffix().toLower());
}

bool looksLikeText(const QByteArray& data)
{
    if (data.startsWith("\xEF\xBB\xBF") || data.startsWith("\xFF\xFE") || data.startsWith("\xFE\xFF"))
    {
        return true;
    }
    const qsizetype probe = std::min<qsizetype>(data.size(), 4096);
    for (qsizetype i = 0; i < probe; ++i)
    {
        if (data[i] == '\0')
        {
            return false;
        }
    }
    return true;
}

QString decodeText(const QByteArray& data)
{
    if (data.startsWith("\xEF\xBB\xBF"))
    {
        return QString::fromUtf8(data.sliced(3));
    }
    if (data.startsWith("\xFF\xFE"))
    {
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(data.constData() + 2),
                                 (data.size() - 2) / 2);
    }
    if (data.startsWith("\xFE\xFF"))
    {
        QByteArray copy = data.sliced(2);
        for (qsizetype i = 0; i + 1 < copy.size(); i += 2)
        {
            std::swap(copy[i], copy[i + 1]);
        }
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(copy.constData()), copy.size() / 2);
    }
    const QString text = QString::fromUtf8(data);
    if (!text.contains(QChar::ReplacementCharacter))
    {
        return text;
    }
    return QString::fromLocal8Bit(data); // ANSI fallback (native NLS, no ICU)
}

// Runs on the worker thread: builds the PE and Info page texts for `path`.
// The PE inspector only runs when the loaded content starts with the MZ
// signature; hash failures are carried into the report as "error: ..."
// values (see buildInfoReport).
LoadedFile analyzeFile(const QString& path, QByteArray content)
{
    LoadedFile loaded;
    const bool hasMz = content.size() >= 2 && content[0] == 'M' && content[1] == 'Z';
    loaded.content = std::move(content);

    if (hasMz)
    {
        auto pe = win::inspectPeFile(path);
        if (pe)
        {
            loaded.peReport = buildPeReport(*pe);
        }
        else
        {
            win::PeFileInfo notPe;
            notPe.isPe = false;
            notPe.notes << pe.error();
            loaded.peReport = buildPeReport(notPe);
        }
    }
    else
    {
        loaded.peReport = QStringLiteral("Not a PE file.");
    }

    std::optional<win::FileSecurityInfo> security;
    if (auto result = win::fileSecurityInfo(path))
    {
        security = *result;
    }
    const win::SignatureInfo signature = win::verifyFileSignature(path);

    QMap<QString, QString> hashes;
    for (const QString& algorithm : {QStringLiteral("MD5"), QStringLiteral("SHA1"), QStringLiteral("SHA256"),
                                     QStringLiteral("SHA512")})
    {
        auto digest = win::hashFile(path, algorithm);
        if (digest)
        {
            hashes.insert(algorithm, *digest);
        }
        else
        {
            QString error = digest.error().message.isEmpty() ? QStringLiteral("hash computation failed")
                                                             : digest.error().message;
            if (digest.error().code != 0)
            {
                error += QStringLiteral(" (0x") + QString::number(digest.error().code, 16).toUpper() + u')';
            }
            hashes.insert(algorithm, QStringLiteral("error: %1").arg(error));
        }
    }

    loaded.infoReport = buildInfoReport(path, security ? &*security : nullptr, signature, hashes);
    return loaded;
}

// Draws the image centered and aspect-preserving; repaints on resize.
class ImagePage final : public QWidget
{
public:
    explicit ImagePage(QWidget* parent = nullptr)
        : QWidget(parent)
    {
    }

    void setImage(const QImage& image)
    {
        m_image = image;
        update();
    }

    void setErrorText(const QString& text)
    {
        m_errorText = text;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        if (m_image.isNull())
        {
            if (!m_errorText.isEmpty())
            {
                QPainter painter(this);
                painter.fillRect(rect(), palette().base());
                painter.drawText(rect().adjusted(24, 24, -24, -24),
                                 Qt::AlignCenter | Qt::TextWordWrap, m_errorText);
            }
            return;
        }
        QPainter painter(this);
        painter.fillRect(rect(), palette().base());
        const QSize scaled = m_image.size().scaled(size(), Qt::KeepAspectRatio);
        const QRect target(QPoint((width() - scaled.width()) / 2, (height() - scaled.height()) / 2), scaled);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(target, m_image);
    }

private:
    QImage m_image;
    QString m_errorText;
};

} // namespace

ViewerWindow::ViewerWindow(const QString& path, QWidget* parent)
    : QMainWindow(parent)
    , m_path(path)
{
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(QDir::toNativeSeparators(path));
    resize(900, 600);

    m_modeCombo = new QComboBox(this);
    m_modeCombo->addItem(tr("Text"), static_cast<int>(Mode::Text));
    m_modeCombo->addItem(tr("Hex"), static_cast<int>(Mode::Hex));
    m_modeCombo->addItem(tr("Image"), static_cast<int>(Mode::Image));
    m_modeCombo->addItem(tr("PE"), static_cast<int>(Mode::Pe));
    m_modeCombo->addItem(tr("Info"), static_cast<int>(Mode::Info));
    connect(m_modeCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        setMode(static_cast<Mode>(m_modeCombo->itemData(index).toInt()));
    });

    m_saveButton = new QPushButton(tr("Save"), this);
    m_saveButton->setEnabled(false);
    connect(m_saveButton, &QPushButton::clicked, this, [this] { saveWithConfirmation(); });

    auto* toolbar = addToolBar(tr("View"));
    toolbar->setMovable(false);
    toolbar->addWidget(m_modeCombo);
    toolbar->addWidget(m_saveButton);

    m_text = new QPlainTextEdit(this);
    m_text->setReadOnly(true);
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
    QFont textFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    textFont.setPointSize(10);
    m_text->setFont(textFont);

    m_peView = new QPlainTextEdit(this);
    m_peView->setReadOnly(true);
    m_peView->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_peView->setFont(textFont);
    m_peView->setPlainText(tr("Loading..."));

    m_infoView = new QPlainTextEdit(this);
    m_infoView->setReadOnly(true);
    m_infoView->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_infoView->setFont(textFont);
    m_infoView->setPlainText(tr("Loading..."));

    m_hexEditor = new HexEditorView(this);
    connect(m_hexEditor, &HexEditorView::modifiedChanged, this, [this](bool modified) {
        m_saveButton->setEnabled(modified && !m_hexEditor->isReadOnly());
        setWindowTitle(modified ? QStringLiteral("*") + QDir::toNativeSeparators(m_path)
                                : QDir::toNativeSeparators(m_path));
    });
    connect(m_hexEditor, &HexEditorView::saveRequested, this, [this] { saveWithConfirmation(); });
    m_imagePage = new ImagePage(this);

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(m_text);
    m_stack->addWidget(m_hexEditor);
    m_stack->addWidget(m_imagePage);
    m_stack->addWidget(m_peView);
    m_stack->addWidget(m_infoView);
    setCentralWidget(m_stack);

    load();
}

void ViewerWindow::load()
{
    auto* watcher = new QFutureWatcher<LoadResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        const LoadResult result = watcher->result();
        watcher->deleteLater();
        if (!result)
        {
            m_text->setPlainText(tr("Could not read file:\n%1").arg(result.error()));
            if (m_peView != nullptr)
            {
                m_peView->setPlainText(tr("Not a PE file."));
            }
            if (m_infoView != nullptr)
            {
                m_infoView->setPlainText(tr("Could not read file:\n%1").arg(result.error()));
            }
            setMode(Mode::Text);
            return;
        }
        applyContent(result->content, result->peReport, result->infoReport);
    });
    watcher->setFuture(QtConcurrent::run([path = m_path]() -> LoadResult {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
        {
            return std::unexpected(file.errorString());
        }
        return analyzeFile(path, file.read(maxFileBytes));
    }));
}

void ViewerWindow::applyContent(const QByteArray& content, const QString& peReport, const QString& infoReport)
{
    // Fill the PE/Info pages unconditionally (before the mode decisions
    // below, which may return early for images). The current mode is not
    // forced: the automatic Text/Hex/Image choice below still decides, and
    // PE/Info are reached by selecting them in the combo.
    if (m_peView != nullptr)
    {
        m_peView->setPlainText(peReport);
    }
    if (m_infoView != nullptr)
    {
        m_infoView->setPlainText(infoReport);
    }

    m_hexEditor->setData(content, m_path);
    // The buffer holds at most maxFileBytes; never allow saving a truncated
    // view over the real file.
    const bool truncated = QFileInfo(m_path).size() > content.size();
    m_hexEditor->setReadOnly(truncated);
    m_saveButton->setEnabled(false);

    // Images open in Image mode: try by extension, and also by content for
    // misnamed/extensionless files. When Qt has no plugin for the format,
    // fall back to the Windows Imaging Component decoders.
    const bool binaryContent = !looksLikeText(content);
    bool imageLoaded = false;
    if (looksLikeImage(m_path) || binaryContent)
    {
        QImage image;
        if (!image.loadFromData(content))
        {
            image = win::decodeImageWithWic(content);
        }
        if (!image.isNull())
        {
            m_imageData = image;
            m_imageError.clear();
            // m_imagePage is the ImagePage created in the constructor.
            auto* page = static_cast<ImagePage*>(m_imagePage);
            page->setErrorText(QString{});
            page->setImage(image);
            imageLoaded = true;
        }
    }
    if (imageLoaded)
    {
        setMode(Mode::Image);
        return;
    }
    if (looksLikeImage(m_path))
    {
        // The extension promises an image but no decoder accepted it: show
        // the Image page with an explanation instead of silently landing
        // in Hex (the bytes remain one click away in Hex mode).
        m_imageError = tr("Could not decode this image (unsupported format or missing codec):\n%1")
                           .arg(QDir::toNativeSeparators(m_path));
        static_cast<ImagePage*>(m_imagePage)->setErrorText(m_imageError);
        setMode(Mode::Image);
        return;
    }

    if (looksLikeText(content))
    {
        const QByteArray textData = content.size() > maxTextBytes ? content.first(maxTextBytes) : content;
        m_text->setPlainText(decodeText(textData));
        if (content.size() > maxTextBytes)
        {
            m_text->appendPlainText(tr("\n[text truncated at %1 MB; use Hex for the rest]")
                                        .arg(maxTextBytes / (1024 * 1024)));
        }
        setMode(Mode::Text);
    }
    else
    {
        setMode(Mode::Hex);
    }
}

void ViewerWindow::setMode(Mode mode)
{
    if (mode == Mode::Image && m_imageData.isNull())
    {
        // Stay on the Image page and explain there instead of bouncing to
        // Hex (which made the tab look broken).
        static_cast<ImagePage*>(m_imagePage)->setErrorText(
            m_imageError.isEmpty() ? tr("No decodable image data.") : m_imageError);
    }
    m_stack->setCurrentIndex(static_cast<int>(mode));
    const int comboIndex = m_modeCombo->findData(static_cast<int>(mode));
    if (comboIndex >= 0 && m_modeCombo->currentIndex() != comboIndex)
    {
        const QSignalBlocker blocker(m_modeCombo);
        m_modeCombo->setCurrentIndex(comboIndex);
    }
}

bool ViewerWindow::saveWithConfirmation()
{
    if (m_hexEditor == nullptr || !m_hexEditor->isModified())
    {
        return true;
    }
    const QString nativePath = QDir::toNativeSeparators(m_path);
    if (QMessageBox::question(this, tr("Save changes"),
                              tr("Save changes to %1?\n\nA backup copy (.bak) will be created next to the file "
                                 "before writing.")
                                  .arg(nativePath),
                              QMessageBox::Save | QMessageBox::Cancel, QMessageBox::Save)
        != QMessageBox::Save)
    {
        return false;
    }
    const QString backupPath = m_path + QStringLiteral(".bak");
    QFile::remove(backupPath);
    if (!QFile::copy(m_path, backupPath))
    {
        QMessageBox::warning(this, tr("Save changes"), tr("Could not create backup copy %1.").arg(QDir::toNativeSeparators(backupPath)));
        return false;
    }
    if (!m_hexEditor->save())
    {
        QMessageBox::warning(this, tr("Save changes"),
                             tr("Could not write %1: %2").arg(nativePath, m_hexEditor->lastError()));
        return false;
    }
    return !m_hexEditor->isModified();
}

void ViewerWindow::closeEvent(QCloseEvent* event)
{
    if (m_hexEditor != nullptr && m_hexEditor->isModified())
    {
        const QMessageBox::StandardButton answer =
            QMessageBox::question(this, tr("Unsaved changes"),
                                  tr("The file has unsaved changes. Save them before closing?"),
                                  QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                                  QMessageBox::Save);
        if (answer == QMessageBox::Cancel)
        {
            event->ignore();
            return;
        }
        if (answer == QMessageBox::Save && !saveWithConfirmation())
        {
            event->ignore();
            return;
        }
    }
    QMainWindow::closeEvent(event);
}

} // namespace fc
