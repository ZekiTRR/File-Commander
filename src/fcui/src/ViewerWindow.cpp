#include "fcui/ViewerWindow.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcui/ExternalPreviewer.h"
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
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QMap>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QTransform>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabWidget>
#include <QToolBar>
#include <QVBoxLayout>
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
    QList<QPair<QString, QString>> peSections;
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

// PDF by extension (.pdf, case-insensitive) or by the "%PDF-" magic at
// offset 0 of the content (content is capped at maxFileBytes, which is
// plenty for the magic check), so misnamed PDFs are caught too.
bool looksLikePdf(const QString& path, const QByteArray& data)
{
    return QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0 ||
           data.startsWith("%PDF-");
}

// True when an external previewer can be reached: a preview command is
// configured in settings, or one is installed (detectCommand()). Mirrors
// the gating PanelWidget applies before following the selection in the
// external previewer (Settings previewCommand non-empty) — see the
// currentChanged handler in PanelWidget.cpp.
bool externalPreviewerAvailable()
{
    const QString configured = Settings::instance()
                                   .value(QLatin1String(settingsKey::previewCommand), QString())
                                   .toString()
                                   .trimmed();
    return !configured.isEmpty() || !ExternalPreviewer::detectCommand().isEmpty();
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

// Encoding codes match ViewerWindow::TextEncoding order:
// 0=Utf8, 1=Utf8Bom, 2=Utf16LeBom, 3=Utf16BeBom, 4=Local8Bit.
QString decodeText(const QByteArray& data, int* encodingOut = nullptr)
{
    const auto report = [encodingOut](int code) {
        if (encodingOut != nullptr)
        {
            *encodingOut = code;
        }
    };
    if (data.startsWith("\xEF\xBB\xBF"))
    {
        report(1);
        return QString::fromUtf8(data.sliced(3));
    }
    if (data.startsWith("\xFF\xFE"))
    {
        report(2);
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(data.constData() + 2),
                                 (data.size() - 2) / 2);
    }
    if (data.startsWith("\xFE\xFF"))
    {
        report(3);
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
        report(0);
        return text;
    }
    report(4);
    return QString::fromLocal8Bit(data); // ANSI fallback (native NLS, no ICU)
}

// Runs on the worker thread: builds the PE section texts and the Info
// sub-tab text for `path`. The PE inspector only runs when the loaded
// content starts with the MZ signature; hash failures are carried into the
// report as "error: ..." values (see buildInfoReport).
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
            loaded.peSections = peReportSections(*pe);
        }
        else
        {
            win::PeFileInfo notPe;
            notPe.isPe = false;
            notPe.notes << pe.error();
            loaded.peSections = peReportSections(notPe);
        }
    }
    else
    {
        win::PeFileInfo notPe;
        notPe.isPe = false;
        loaded.peSections = peReportSections(notPe);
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
    m_modeCombo->addItem(tr("PDF"), static_cast<int>(Mode::Pdf));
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

    const auto addTransformAction = [this, toolbar](const char* text, int kind) {
        auto* action = new QAction(tr(text), this);
        connect(action, &QAction::triggered, this, [this, kind] { transformImage(kind); });
        action->setEnabled(false);
        toolbar->addAction(action);
        m_imageTransformActions.append(action);
        return action;
    };
    addTransformAction("Rotate Right", 0);
    addTransformAction("Rotate Left", 1);
    addTransformAction("Flip Horizontal", 2);
    addTransformAction("Flip Vertical", 3);
    m_saveImageAction = new QAction(tr("Save Image"), this);
    connect(m_saveImageAction, &QAction::triggered, this, [this] { saveWithConfirmation(); });
    m_saveImageAction->setEnabled(false);
    toolbar->addAction(m_saveImageAction);

    m_text = new QPlainTextEdit(this);
    m_text->setReadOnly(true);
    m_text->setLineWrapMode(QPlainTextEdit::NoWrap);
    QFont textFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    textFont.setPointSize(10);
    m_text->setFont(textFont);
    connect(m_text, &QPlainTextEdit::textChanged, this, [this] { refreshSaveState(); });
    auto* textSaveShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_S), m_text);
    connect(textSaveShortcut, &QShortcut::activated, this, [this] { saveWithConfirmation(); });
    auto* textFindShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_F), m_text);
    connect(textFindShortcut, &QShortcut::activated, this, [this] {
        const QString needle = QInputDialog::getText(this, tr("Find Text"), tr("Find:"));
        if (!needle.isEmpty())
        {
            m_text->find(needle);
        }
    });

    // PE page: one sub-tab per peReportSections() section (titles fixed
    // here, in section order), plus a final "Info" sub-tab holding the
    // buildInfoReport() text. Editors are filled in applyPeSections().
    m_pePage = new QWidget(this);
    auto* peLayout = new QVBoxLayout(m_pePage);
    peLayout->setContentsMargins(0, 0, 0, 0);
    m_peTabs = new QTabWidget(m_pePage);
    peLayout->addWidget(m_peTabs);

    const auto addPeSectionTab = [this, &textFont](const QString& title) {
        auto* editor = new QPlainTextEdit(m_peTabs);
        editor->setReadOnly(true);
        editor->setLineWrapMode(QPlainTextEdit::NoWrap);
        editor->setFont(textFont);
        editor->setPlainText(tr("Loading..."));
        m_peTabs->addTab(editor, title);
        m_peSectionEditors.append(editor);
    };
    addPeSectionTab(tr("Headers"));
    addPeSectionTab(tr("Sections"));
    addPeSectionTab(tr("Imports"));
    addPeSectionTab(tr("Exports"));
    addPeSectionTab(tr("TLS & Relocations"));
    addPeSectionTab(tr("Debug"));
    addPeSectionTab(tr("Resources"));
    addPeSectionTab(tr("Version Info"));
    addPeSectionTab(tr("Certificate & Signature"));

    m_infoEditor = new QPlainTextEdit(m_peTabs);
    m_infoEditor->setReadOnly(true);
    m_infoEditor->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_infoEditor->setFont(textFont);
    m_infoEditor->setPlainText(tr("Loading..."));
    m_peTabs->addTab(m_infoEditor, tr("Info"));

    m_hexEditor = new HexEditorView(this);
    connect(m_hexEditor, &HexEditorView::modifiedChanged, this, [this](bool) { refreshSaveState(); });
    connect(m_hexEditor, &HexEditorView::saveRequested, this, [this] { saveWithConfirmation(); });
    m_imagePage = new ImagePage(this);

    // PDF page (added last, so Mode::Pdf == 4): PDFs are rendered by the
    // external previewer, not here. The page always renders (even with no
    // previewer installed); the button stays enabled and reports the
    // problem on the status label when no previewer can be reached. The
    // raw bytes remain reachable via the Text/Hex pages.
    m_pdfPage = new QWidget(this);
    auto* pdfLayout = new QVBoxLayout(m_pdfPage);
    auto* pdfLabel = new QLabel(
        tr("This file is a PDF. PDFs are rendered by the external previewer (qlite/QuickLook), "
           "not by the built-in viewer. Use the button below to open it there, or pick Text or Hex "
           "above to inspect the raw bytes."),
        m_pdfPage);
    pdfLabel->setAlignment(Qt::AlignCenter);
    pdfLabel->setWordWrap(true);
    pdfLayout->addStretch(1);
    pdfLayout->addWidget(pdfLabel);
    auto* pdfOpenButton = new QPushButton(tr("Open in External Previewer"), m_pdfPage);
    connect(pdfOpenButton, &QPushButton::clicked, this, [this] { openPdfInExternalPreviewer(); });
    pdfLayout->addWidget(pdfOpenButton, 0, Qt::AlignHCenter);
    m_pdfStatusLabel = new QLabel(m_pdfPage);
    m_pdfStatusLabel->setAlignment(Qt::AlignCenter);
    m_pdfStatusLabel->setWordWrap(true);
    pdfLayout->addWidget(m_pdfStatusLabel);
    pdfLayout->addStretch(1);

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(m_text);
    m_stack->addWidget(m_hexEditor);
    m_stack->addWidget(m_imagePage);
    m_stack->addWidget(m_pePage);
    m_stack->addWidget(m_pdfPage);
    setCentralWidget(m_stack);

    // F3 / Ctrl+Q close this viewer itself (closeEvent() still guards any
    // unsaved hex edits). WidgetWithChildrenShortcut so they also fire while
    // a child editor has focus; the hex editor does not use these keys.
    auto* closeOnCtrlQ = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q), this);
    closeOnCtrlQ->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeOnCtrlQ, &QShortcut::activated, this, [this] { close(); });
    auto* closeOnF3 = new QShortcut(QKeySequence(Qt::Key_F3), this);
    closeOnF3->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeOnF3, &QShortcut::activated, this, [this] { close(); });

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
            applyPeSections({{QStringLiteral("Headers"), tr("Not a PE file.")}},
                            tr("Could not read file:\n%1").arg(result.error()));
            setMode(Mode::Text);
            return;
        }
        applyContent(result->content, result->peSections, result->infoReport);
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

void ViewerWindow::applyPeSections(const QList<QPair<QString, QString>>& peSections, const QString& infoReport)
{
    // Canonical peReportSections() titles, in the order the sub-tabs were
    // created in the constructor. Matching is by these (untranslated) titles
    // so a translated tab label cannot misroute a section; a section whose
    // title is unknown falls back to its position (a lone non-PE section
    // therefore lands in the first tab).
    static const QStringList sectionTitles = {QStringLiteral("Headers"), QStringLiteral("Sections"),
                                              QStringLiteral("Imports"), QStringLiteral("Exports"),
                                              QStringLiteral("TLS & Relocations"), QStringLiteral("Debug"),
                                              QStringLiteral("Resources"), QStringLiteral("Version Info"),
                                              QStringLiteral("Certificate & Signature")};

    for (QPlainTextEdit* editor : m_peSectionEditors)
    {
        if (editor != nullptr)
        {
            editor->clear();
        }
    }
    int position = 0;
    for (const auto& section : peSections)
    {
        int index = sectionTitles.indexOf(section.first);
        if (index < 0)
        {
            index = position;
        }
        if (index >= 0 && index < m_peSectionEditors.size() && m_peSectionEditors.at(index) != nullptr)
        {
            m_peSectionEditors.at(index)->setPlainText(section.second);
        }
        ++position;
    }
    if (m_infoEditor != nullptr)
    {
        m_infoEditor->setPlainText(infoReport);
    }
}

void ViewerWindow::applyContent(const QByteArray& content, const QList<QPair<QString, QString>>& peSections,
                                const QString& infoReport)
{
    // Fill the PE page (including its Info sub-tab) unconditionally (before
    // the mode decisions below, which may return early for images). The
    // current mode is not forced: the automatic Text/Hex/Image choice below
    // still decides, and PE is reached by selecting it in the combo.
    applyPeSections(peSections, infoReport);

    m_imageData = QImage();
    m_imageModified = false;
    refreshImageEditState();

    m_hexEditor->setData(content, m_path);
    // The buffer holds at most maxFileBytes; never allow saving a truncated
    // view over the real file.
    const bool truncated = QFileInfo(m_path).size() > content.size();
    m_hexEditor->setReadOnly(truncated);
    m_saveButton->setEnabled(false);

    // PDFs delegate to the external previewer. Detect them before the
    // image/text decisions below (extension or "%PDF-" magic); the hex
    // data above (and the text buffer below) is still filled so the raw
    // bytes stay inspectable via the combo.
    const bool isPdf = looksLikePdf(m_path, content);

    // Images open in Image mode: try by extension, and also by content for
    // misnamed/extensionless files. When Qt has no plugin for the format,
    // fall back to the Windows Imaging Component decoders.
    const bool binaryContent = !looksLikeText(content);
    bool imageLoaded = false;
    if (!isPdf && (looksLikeImage(m_path) || binaryContent))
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
            refreshImageEditState();
        }
    }
    if (imageLoaded)
    {
        setMode(Mode::Image);
        return;
    }
    if (!isPdf && looksLikeImage(m_path))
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
        int encodingCode = 0;
        const QString decoded = decodeText(textData, &encodingCode);
        m_textEncoding = static_cast<TextEncoding>(encodingCode);
        m_textCrLf = decoded.contains(u"\r\n");
        {
            const QSignalBlocker blocker(m_text);
            m_text->setPlainText(decoded);
            if (content.size() > maxTextBytes)
            {
                m_text->appendPlainText(tr("\n[text truncated at %1 MB; use Hex for the rest]")
                                            .arg(maxTextBytes / (1024 * 1024)));
            }
            m_savedText = m_text->toPlainText();
        }
        // Editing (and saving back) is only offered for the fully loaded
        // text: a truncated view must never overwrite the real file. A PDF
        // that merely looks text-like stays read-only here too (the Text
        // page remains available for inspection; Hex is the byte editor).
        m_textEditable = !isPdf && !truncated && content.size() <= maxTextBytes;
        m_text->setReadOnly(!m_textEditable);
        refreshSaveState();
        if (isPdf)
        {
            enterPdfMode();
        }
        else
        {
            setMode(Mode::Text);
        }
    }
    else if (isPdf)
    {
        enterPdfMode();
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

void ViewerWindow::enterPdfMode()
{
    const bool available = externalPreviewerAvailable();
    if (m_pdfStatusLabel != nullptr)
    {
        m_pdfStatusLabel->setText(available ? QString{}
                                            : tr("No external previewer found (install qlite/QuickLook or set "
                                                 "the preview command)"));
    }
    if (available)
    {
        // Follow the file in an already-open external preview (the Switch
        // message is a no-op for the receiver when nothing is previewing),
        // mirroring PanelWidget's selection-following behaviour.
        ExternalPreviewer::switchViaRunningInstance(QDir::cleanPath(m_path));
    }
    setMode(Mode::Pdf);
}

void ViewerWindow::openPdfInExternalPreviewer()
{
    // Same show API as PanelWidget::previewCurrent(): preview() asks the
    // running qlite/QuickLook instance first and otherwise launches the
    // configured previewer. The button stays enabled when nothing is
    // available; the status label then explains what to install/set.
    const bool shown = externalPreviewerAvailable() && ExternalPreviewer::preview(QDir::cleanPath(m_path));
    if (m_pdfStatusLabel != nullptr)
    {
        m_pdfStatusLabel->setText(shown ? QString{}
                                        : tr("No external previewer found (install qlite/QuickLook or set the "
                                             "preview command)"));
    }
}

bool ViewerWindow::isTextModified() const
{
    return m_text != nullptr && m_textEditable && m_text->toPlainText() != m_savedText;
}

void ViewerWindow::refreshSaveState()
{
    const bool hexModified = m_hexEditor != nullptr && m_hexEditor->isModified() && !m_hexEditor->isReadOnly();
    const bool modified = hexModified || isTextModified() || m_imageModified;
    if (m_saveButton != nullptr)
    {
        m_saveButton->setEnabled(modified);
    }
    setWindowTitle(modified ? QStringLiteral("*") + QDir::toNativeSeparators(m_path)
                            : QDir::toNativeSeparators(m_path));
}

std::optional<QString> ViewerWindow::saveTextBuffer()
{
    QString text = m_text->toPlainText();
    if (m_textCrLf)
    {
        text = text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"))
                     .replace(QStringLiteral("\n"), QStringLiteral("\r\n"));
    }

    QByteArray bytes;
    switch (m_textEncoding)
    {
    case TextEncoding::Utf8:
        bytes = text.toUtf8();
        break;
    case TextEncoding::Utf8Bom:
        bytes = QByteArray("\xEF\xBB\xBF", 3) + text.toUtf8();
        break;
    case TextEncoding::Local8Bit:
        bytes = text.toLocal8Bit();
        break;
    case TextEncoding::Utf16LeBom:
    case TextEncoding::Utf16BeBom: {
        const std::u16string wide = text.toStdU16String();
        bytes = m_textEncoding == TextEncoding::Utf16LeBom ? QByteArray("\xFF\xFE", 2) : QByteArray("\xFE\xFF", 2);
        const qsizetype byteCount = static_cast<qsizetype>(wide.size() * 2);
        bytes.append(reinterpret_cast<const char*>(wide.data()), byteCount);
        if (m_textEncoding == TextEncoding::Utf16BeBom)
        {
            for (qsizetype i = 2; i + 1 < bytes.size(); i += 2)
            {
                std::swap(bytes[i], bytes[i + 1]);
            }
        }
        break;
    }
    }

    QFile file(toWin32Path(m_path));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return file.errorString();
    }
    const bool written = file.write(bytes) == bytes.size() && file.flush();
    const QString error = file.errorString();
    file.close();
    if (!written)
    {
        return error.isEmpty() ? tr("Failed to write the file.") : error;
    }
    m_savedText = m_text->toPlainText();
    return std::nullopt;
}

void ViewerWindow::refreshImageEditState()
{
    const bool hasImage = !m_imageData.isNull();
    for (QAction* action : m_imageTransformActions)
    {
        action->setEnabled(hasImage);
    }
    if (m_saveImageAction != nullptr)
    {
        m_saveImageAction->setEnabled(hasImage && m_imageModified);
    }
}

void ViewerWindow::transformImage(int kind)
{
    if (m_imageData.isNull())
    {
        return;
    }
    QImage transformed;
    switch (kind)
    {
    case 0:
        transformed = m_imageData.transformed(QTransform().rotate(90));
        break;
    case 1:
        transformed = m_imageData.transformed(QTransform().rotate(270));
        break;
    case 2:
        transformed = m_imageData.mirrored(true, false);
        break;
    default:
        transformed = m_imageData.mirrored(false, true);
        break;
    }
    if (transformed.isNull())
    {
        return;
    }
    m_imageData = transformed;
    m_imageModified = true;
    static_cast<ImagePage*>(m_imagePage)->setImage(m_imageData);
    refreshImageEditState();
    refreshSaveState();
}

std::optional<QString> ViewerWindow::saveImageBuffer()
{
    if (m_imageData.isNull())
    {
        return tr("No image to save.");
    }
    if (!m_imageData.save(toWin32Path(m_path)))
    {
        return tr("Could not write %1 (unsupported format or write failure).").arg(QDir::toNativeSeparators(m_path));
    }
    m_imageModified = false;
    refreshImageEditState();
    refreshSaveState();
    return std::nullopt;
}

bool ViewerWindow::saveWithConfirmation()
{
    const bool hexModified = m_hexEditor != nullptr && m_hexEditor->isModified();
    const bool textModified = isTextModified();
    const bool imageModified = m_imageModified && !m_imageData.isNull();
    if (!hexModified && !textModified && !imageModified)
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
    QFile::remove(toWin32Path(backupPath));
    if (!QFile::copy(toWin32Path(m_path), toWin32Path(backupPath)))
    {
        QMessageBox::warning(this, tr("Save changes"), tr("Could not create backup copy %1.").arg(QDir::toNativeSeparators(backupPath)));
        return false;
    }
    if (hexModified && !m_hexEditor->save())
    {
        QMessageBox::warning(this, tr("Save changes"),
                             tr("Could not write %1: %2").arg(nativePath, m_hexEditor->lastError()));
        return false;
    }
    if (textModified)
    {
        if (const std::optional<QString> error = saveTextBuffer())
        {
            QMessageBox::warning(this, tr("Save changes"), tr("Could not write %1: %2").arg(nativePath, *error));
            return false;
        }
    }
    if (imageModified)
    {
        if (const std::optional<QString> error = saveImageBuffer())
        {
            QMessageBox::warning(this, tr("Save changes"), *error);
            return false;
        }
    }
    // Resync both views with what is on disk now.
    load();
    return true;
}

void ViewerWindow::closeEvent(QCloseEvent* event)
{
    if ((m_hexEditor != nullptr && m_hexEditor->isModified()) || isTextModified() || m_imageModified)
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
