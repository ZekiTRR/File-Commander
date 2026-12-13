#include "fcui/ViewerWindow.h"

#include "fccore/PathUtils.h"
#include "fccore/Settings.h"
#include "fcui/HexEditorView.h"
#include "fcui/ImageDecodeService.h"
#include "fcui/ImageViewerWidget.h"
#include "fcui/PeReport.h"
#include "fcwin/FileSecurityInfo.h"
#include "fcwin/Hash.h"
#include "fcwin/PeInspector.h"
#include "fcwin/PluginSdk.h"
#include "fcwin/ShellProperties.h"
#include "fcwin/SignatureVerifier.h"
#include "fcwin/WicImage.h"

#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QMap>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QWindow>
#include <QStatusBar>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

// For readDocumentPageCountFromShell() below (System.Document.PageCount).
// NOMINMAX keeps the Qt/std headers above unaffected by min/max macros.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <wrl/client.h>

#include <windows.h>
#include <propidl.h>
#include <propkey.h>
#include <propsys.h>
#include <shobjidl.h>

#include <algorithm>
#include <climits>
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
    bool analysisSkipped = false; // images/PDFs: PE analysis deferred (lazy)
};

using LoadResult = std::expected<LoadedFile, QString>;

constexpr qint64 maxFileBytes = 64 * 1024 * 1024;
constexpr qsizetype maxTextBytes = 8 * 1024 * 1024;

bool looksLikeImage(const QString& path)
{
    static const QStringList extensions = {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
                                          QStringLiteral("bmp"), QStringLiteral("gif"), QStringLiteral("webp"),
                                          QStringLiteral("ico"), QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("svg"),
                                           QStringLiteral("apng"), QStringLiteral("avif"), QStringLiteral("heic"),
                                           QStringLiteral("heif"), QStringLiteral("jxl"), QStringLiteral("cur"),
                                           QStringLiteral("tga"), QStringLiteral("dds"), QStringLiteral("exr"),
                                           QStringLiteral("hdr"), QStringLiteral("raw"), QStringLiteral("cr2"),
                                           QStringLiteral("nef"), QStringLiteral("arw"), QStringLiteral("dng"),
                                           QStringLiteral("orf"), QStringLiteral("rw2"), QStringLiteral("pef"),
                                           QStringLiteral("srw"), QStringLiteral("mrw"), QStringLiteral("raf"),
                                           QStringLiteral("x3f")};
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

// Extension lists mirror FolderIntelligenceDialog.cpp (the codebase has
// one such list per consumer). Media files get a metadata stub page:
// this build has no Qt Multimedia / Media Foundation playback hosting.
bool looksLikeVideo(const QString& path)
{
    static const QStringList extensions = {QStringLiteral("mp4"),  QStringLiteral("mkv"), QStringLiteral("avi"),
                                           QStringLiteral("mov"),  QStringLiteral("wmv"), QStringLiteral("flv"),
                                           QStringLiteral("webm"), QStringLiteral("m4v"), QStringLiteral("mpg"),
                                           QStringLiteral("mpeg"), QStringLiteral("3gp"), QStringLiteral("ts")};
    return extensions.contains(QFileInfo(path).suffix().toLower());
}

bool looksLikeAudio(const QString& path)
{
    static const QStringList extensions = {QStringLiteral("mp3"),  QStringLiteral("wav"),  QStringLiteral("flac"),
                                           QStringLiteral("ogg"),  QStringLiteral("m4a"),  QStringLiteral("aac"),
                                           QStringLiteral("wma"),  QStringLiteral("opus"), QStringLiteral("aif"),
                                           QStringLiteral("aiff")};
    return extensions.contains(QFileInfo(path).suffix().toLower());
}

bool looksLikeMedia(const QString& path)
{
    return looksLikeVideo(path) || looksLikeAudio(path);
}

QString formatDurationSeconds(qint64 totalSeconds)
{
    const qint64 hours = totalSeconds / 3600;
    const qint64 minutes = (totalSeconds % 3600) / 60;
    const qint64 seconds = totalSeconds % 60;
    if (hours > 0)
    {
        return QStringLiteral("%1:%2:%3")
            .arg(hours)
            .arg(minutes, 2, 10, u'0')
            .arg(seconds, 2, 10, u'0');
    }
    return QStringLiteral("%1:%2").arg(minutes).arg(seconds, 2, 10, u'0');
}

// Per-call COM apartment (MTA), mirroring fcwin/ShellProperties.cpp:
// safe from worker threads; RPC_E_CHANGED_MODE (STA thread) is usable
// but must not be CoUninitialize()d by us.
class ShellComApartment final
{
public:
    ShellComApartment()
        : m_result(CoInitializeEx(nullptr, COINIT_MULTITHREADED))
    {
    }

    ~ShellComApartment()
    {
        if (SUCCEEDED(m_result))
        {
            CoUninitialize();
        }
    }

    ShellComApartment(const ShellComApartment&) = delete;
    ShellComApartment& operator=(const ShellComApartment&) = delete;

    [[nodiscard]] bool usable() const noexcept
    {
        return SUCCEEDED(m_result) || m_result == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT m_result;
};

struct PropVariantGuard
{
    PROPVARIANT value{};
    ~PropVariantGuard()
    {
        PropVariantClear(&value);
    }
    PropVariantGuard() = default;
    PropVariantGuard(const PropVariantGuard&) = delete;
    PropVariantGuard& operator=(const PropVariantGuard&) = delete;
};

// System.Document.PageCount (PKEY_Document_PageCount) via the shell
// property store. fcwin::shellFileProperties() exposes no page-count
// key, so the page count is read here instead (fcwin is outside this
// change's ownership). nullopt when the shell reports none.
std::optional<int> readDocumentPageCountFromShell(const QString& path)
{
    if (path.isEmpty())
    {
        return std::nullopt;
    }
    ShellComApartment com;
    if (!com.usable())
    {
        return std::nullopt;
    }
    // Shell parsing names want native separators; a \\?\ prefix is not
    // a valid parsing name (same note as ShellProperties.cpp).
    const QString nativePath = QDir::toNativeSeparators(QDir::cleanPath(path));
    Microsoft::WRL::ComPtr<IShellItem2> shellItem;
    if (FAILED(SHCreateItemFromParsingName(reinterpret_cast<LPCWSTR>(nativePath.utf16()), nullptr,
                                          IID_PPV_ARGS(&shellItem))) ||
        shellItem == nullptr)
    {
        return std::nullopt;
    }
    Microsoft::WRL::ComPtr<IPropertyStore> store;
    if (FAILED(shellItem->GetPropertyStore(GPS_DEFAULT, IID_PPV_ARGS(&store))) || store == nullptr)
    {
        return std::nullopt;
    }
    constexpr PROPERTYKEY pageCountKey = INIT_PKEY_Document_PageCount;
    PropVariantGuard value;
    if (FAILED(store->GetValue(pageCountKey, &value.value)) || value.value.vt == VT_EMPTY)
    {
        return std::nullopt;
    }
    qint64 count = 0;
    switch (value.value.vt)
    {
    case VT_UI4:
    case VT_UINT:
        count = static_cast<qint64>(value.value.ulVal);
        break;
    case VT_UI8:
        count = value.value.uhVal.QuadPart;
        break;
    case VT_I4:
    case VT_INT:
        count = value.value.lVal;
        break;
    case VT_I8:
        count = value.value.hVal.QuadPart;
        break;
    case VT_UI2:
        count = value.value.uiVal;
        break;
    case VT_I2:
        count = value.value.iVal;
        break;
    default:
        return std::nullopt;
    }
    if (count <= 0 || count > INT_MAX)
    {
        return std::nullopt;
    }
    return static_cast<int>(count);
}

// Process-wide plugin manager: WLX hosts (plugin DLLs) are loaded once
// on first use and their open viewers are tracked centrally, so every
// ViewerWindow shares the same hosts. Individual windows only ever
// closeViewer() their own child -- unloadAll() belongs to the manager
// (settings changes / process shutdown), never to a single window.
// First use is on the GUI thread (applyContent/onImageDecoded), which
// also keeps the lazy-initialisation flag race-free. Load failures are
// ignored quietly: plugins are optional, and loadViewerWithPlugins()
// on an empty host list simply declines.
win::PluginManager& sharedPluginManager()
{
    // Single process-wide instance lives in fcwin (shared with other
    // consumers such as multi-rename WDX fields).
    return win::sharedPluginManager();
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

} // namespace

bool ViewerWindow::isImagePath(const QString& path)
{
    return looksLikeImage(path);
}

bool ViewerWindow::isPdfPath(const QString& path)
{
    return QFileInfo(path).suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) == 0;
}

bool ViewerWindow::isVideoPath(const QString& path)
{
    return looksLikeVideo(path);
}

bool ViewerWindow::isAudioPath(const QString& path)
{
    return looksLikeAudio(path);
}

std::optional<int> ViewerWindow::documentPageCountFromShell(const QString& path)
{
    return readDocumentPageCountFromShell(path);
}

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
    m_modeCombo->addItem(tr("Media"), static_cast<int>(Mode::Media));
    m_modeCombo->addItem(tr("Plugin"), static_cast<int>(Mode::Plugin));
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

    toolbar->addSeparator();
    const auto addViewAction = [this, toolbar](const QString& text) {
        auto* action = new QAction(text, this);
        action->setEnabled(false);
        toolbar->addAction(action);
        m_imageViewActions.append(action);
        return action;
    };
    auto* fitAction = addViewAction(tr("Fit to Window"));
    connect(fitAction, &QAction::triggered, this, [this] { m_imageView->zoomFit(); });
    auto* actualAction = addViewAction(tr("Actual Size"));
    connect(actualAction, &QAction::triggered, this, [this] { m_imageView->zoomActual(); });
    m_slideshowAction = addViewAction(tr("Slideshow"));
    m_slideshowAction->setCheckable(true);
    connect(m_slideshowAction, &QAction::toggled, this, [this](bool checked) { setSlideshow(checked); });
    auto* fullscreenAction = addViewAction(tr("Fullscreen"));
    fullscreenAction->setCheckable(true);
    connect(fullscreenAction, &QAction::toggled, this, [this](bool checked) { toggleFullscreen(checked); });
    m_saveAsImageAction = addViewAction(tr("Save As..."));
    connect(m_saveAsImageAction, &QAction::triggered, this, [this] { saveImageAs(); });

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

    m_imagePage = new QWidget(this);
    auto* imageLayout = new QVBoxLayout(m_imagePage);
    imageLayout->setContentsMargins(0, 0, 0, 0);
    imageLayout->setSpacing(0);
    m_imageView = new ImageViewerWidget(m_imagePage);
    imageLayout->addWidget(m_imageView, 1);
    m_imageInfoLabel = new QLabel(m_imagePage);
    m_imageInfoLabel->setWordWrap(true);
    m_imageInfoLabel->setContentsMargins(6, 2, 6, 2);
    imageLayout->addWidget(m_imageInfoLabel);

    // PDF/Media stub pages: an info label plus Open externally. There
    // is no built-in PDF renderer (no C++/WinRT Windows.Data.Pdf, no
    // IPreviewHandler hosting) and no embedded player (no Qt Multimedia
    // / MFPlay) in this build, so when no configured WLX plugin claims
    // the file these pages show shell metadata and hand the file to its
    // default application instead of faking a render or a playback.
    // Both are filled by showPdfPage()/showMediaPage() on load.
    const auto makeStubPage = [this](QLabel*& infoLabel, QPushButton*& openButton,
                                     const QString& placeholder) {
        auto* page = new QWidget(this);
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(12, 12, 12, 12);
        infoLabel = new QLabel(placeholder, page);
        infoLabel->setWordWrap(true);
        infoLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        infoLabel->setAlignment(Qt::AlignTop | Qt::AlignLeft);
        layout->addWidget(infoLabel);
        openButton = new QPushButton(tr("Open externally"), page);
        openButton->setEnabled(false);
        connect(openButton, &QPushButton::clicked, this, [this] { openExternally(); });
        layout->addWidget(openButton, 0, Qt::AlignLeft);
        layout->addStretch(1);
        return page;
    };
    m_pdfPage = makeStubPage(m_pdfInfoLabel, m_pdfOpenButton, tr("No PDF selected."));
    m_mediaPage = makeStubPage(m_mediaInfoLabel, m_mediaOpenButton, tr("No audio or video selected."));

    // WLX plugin page: empty until tryShowPluginViewer() embeds a
    // plugin child window here via createWindowContainer().
    m_pluginPage = new QWidget(this);
    m_pluginPageLayout = new QVBoxLayout(m_pluginPage);
    m_pluginPageLayout->setContentsMargins(0, 0, 0, 0);
    m_pluginPageLayout->setSpacing(0);
    m_pluginPlaceholderLabel = new QLabel(
        tr("No WLX plugin is showing this file. Plugins are offered only for files the built-in "
           "viewer cannot render (PDF, audio/video and undecoded binary files)."),
        m_pluginPage);
    m_pluginPlaceholderLabel->setWordWrap(true);
    m_pluginPlaceholderLabel->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_pluginPageLayout->addWidget(m_pluginPlaceholderLabel);

    m_imageService = new ImageDecodeService(this);
    m_imageService->setCacheBudgetMb(
        Settings::instance().value(QStringLiteral("viewer/cacheMb"), 256).toInt());
    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key == QStringLiteral("viewer/cacheMb"))
        {
            m_imageService->setCacheBudgetMb(
                Settings::instance().value(key, 256).toInt());
        }
    });
    connect(m_imageView, &ImageViewerWidget::transformModifiedChanged, this, [this](bool modified) {
        m_imageModified = modified;
        refreshImageEditState();
        refreshSaveState();
    });
    connect(m_imageView, &ImageViewerWidget::frameStepRequested, this, [this](int delta) {
        const int nextFrame = std::clamp(m_currentFrame + delta, 0, qMax(0, m_frameCount - 1));
        if (nextFrame != m_currentFrame)
        {
            m_currentFrame = nextFrame;
            startImageDecode(true);
        }
    });
    connect(m_imageView, &ImageViewerWidget::pixelPicked, this,
            [this](const QColor& color, const QPointF& position) {
                statusBar()->showMessage(
                    tr("RGB %1 %2 %3 at %4,%5")
                        .arg(color.red())
                        .arg(color.green())
                        .arg(color.blue())
                        .arg(qRound(position.x()))
                        .arg(qRound(position.y())),
                    5000);
            });

    m_slideshowTimer = new QTimer(this);
    m_slideshowTimer->setInterval(
        qMax(1, Settings::instance().value(QStringLiteral("viewer/slideshowIntervalSec"), 3).toInt()) * 1000);
    connect(m_slideshowTimer, &QTimer::timeout, this, [this] {
        if (m_imageModified)
        {
            setSlideshow(false);
            return;
        }
        if (!m_navigationPaths.isEmpty())
        {
            navigateToIndex((m_navigationIndex + 1) % m_navigationPaths.size());
        }
    });

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(m_text);
    m_stack->addWidget(m_hexEditor);
    m_stack->addWidget(m_imagePage);
    m_stack->addWidget(m_pePage);
    m_stack->addWidget(m_pdfPage);
    m_stack->addWidget(m_mediaPage);
    m_stack->addWidget(m_pluginPage);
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

    // Folder navigation in Image mode (enabled by setMode()). Space is
    // intentionally not bound: it is the panel-side preview toggle.
    const auto addNavigationShortcut = [this](const QKeySequence& sequence, auto&& slot) {
        auto* shortcut = new QShortcut(sequence, this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        shortcut->setEnabled(false);
        connect(shortcut, &QShortcut::activated, this, slot);
        m_navigationShortcuts.append(shortcut);
        return shortcut;
    };
    addNavigationShortcut(QKeySequence(Qt::Key_Right), [this] { navigateNext(); });
    addNavigationShortcut(QKeySequence(Qt::Key_PageDown), [this] { navigateNext(); });
    addNavigationShortcut(QKeySequence(Qt::Key_Left), [this] { navigatePrevious(); });
    addNavigationShortcut(QKeySequence(Qt::Key_PageUp), [this] { navigatePrevious(); });
    addNavigationShortcut(QKeySequence(Qt::Key_Home), [this] { navigateToIndex(0); });
    addNavigationShortcut(QKeySequence(Qt::Key_End), [this] {
        navigateToIndex(static_cast<int>(m_navigationPaths.size()) - 1);
    });

    load();
}

ViewerWindow::~ViewerWindow()
{
    // Still in the derived destructor: Qt children (the plugin
    // container and its page) are alive, so the plugin can be closed
    // through its host before anything it windows into is destroyed.
    // The shared PluginManager itself is not unloaded here -- other
    // viewer windows may still have plugin viewers open.
    closePluginViewer();
}

void ViewerWindow::load()
{
    closePluginViewer(); // previous file's plugin viewer, if any
    const quint64 generation = ++m_loadGeneration;
    m_peAnalysisDone = false;
    auto* watcher = new QFutureWatcher<LoadResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        const LoadResult result = watcher->result();
        watcher->deleteLater();
        if (generation != m_loadGeneration)
        {
            return; // superseded by a newer load()/navigation
        }
        if (!result)
        {
            m_text->setPlainText(tr("Could not read file:\n%1").arg(result.error()));
            applyPeSections({{QStringLiteral("Headers"), tr("Not a PE file.")}},
                            tr("Could not read file:\n%1").arg(result.error()));
            m_peAnalysisDone = true;
            setMode(Mode::Text);
            return;
        }
        applyContent(result->content, result->peSections, result->infoReport, result->analysisSkipped);
    });
    watcher->setFuture(QtConcurrent::run([path = m_path]() -> LoadResult {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
        {
            return std::unexpected(file.errorString());
        }
        QByteArray content = file.read(maxFileBytes);
        // Images, PDFs and media display without waiting for the PE
        // analysis (signature + four full-file hash passes); the PE
        // page fills lazily via ensurePeAnalysis() when opened.
        if (looksLikeImage(path) || looksLikePdf(path, content) || looksLikeMedia(path))
        {
            LoadedFile loaded;
            loaded.content = std::move(content);
            loaded.analysisSkipped = true;
            return loaded;
        }
        return analyzeFile(path, std::move(content));
    }));
}

void ViewerWindow::ensurePeAnalysis()
{
    if (m_peAnalysisDone)
    {
        return;
    }
    m_peAnalysisDone = true; // prevents duplicate triggers; filled below
    const quint64 generation = m_loadGeneration;
    auto* watcher = new QFutureWatcher<LoadResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        const LoadResult result = watcher->result();
        watcher->deleteLater();
        if (generation != m_loadGeneration || !result)
        {
            return;
        }
        applyPeSections(result->peSections, result->infoReport);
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
                                const QString& infoReport, bool analysisSkipped)
{
    // Fill the PE page (including its Info sub-tab) when analysis ran;
    // for images/PDFs it was skipped at load time and fills lazily via
    // ensurePeAnalysis() when the user opens the PE page.
    m_peAnalysisDone = !analysisSkipped;
    if (analysisSkipped)
    {
        applyPeSections({}, tr("Loading..."));
    }
    else
    {
        applyPeSections(peSections, infoReport);
    }

    if (m_imageView != nullptr)
    {
        m_imageView->clearImage();
    }
    m_imageError.clear();
    m_imageModified = false;
    refreshImageEditState();
    if (m_imageInfoLabel != nullptr)
    {
        m_imageInfoLabel->clear();
    }
    if (m_pdfInfoLabel != nullptr)
    {
        m_pdfInfoLabel->clear();
    }
    if (m_pdfOpenButton != nullptr)
    {
        m_pdfOpenButton->setEnabled(false);
    }
    if (m_mediaInfoLabel != nullptr)
    {
        m_mediaInfoLabel->clear();
    }
    if (m_mediaOpenButton != nullptr)
    {
        m_mediaOpenButton->setEnabled(false);
    }

    m_hexEditor->setData(content, m_path);
    // The buffer holds at most maxFileBytes; never allow saving a truncated
    // view over the real file.
    const bool truncated = QFileInfo(m_path).size() > content.size();
    m_hexEditor->setReadOnly(truncated);
    m_saveButton->setEnabled(false);

    // PDFs are not rendered internally and audio/video is not played
    // internally (no WinRT/IPreviewHandler/MFPlay in this build): both
    // land on their metadata stub page, with the raw views populated
    // underneath (read-only) so the bytes stay one combo-click away.
    const bool isPdf = looksLikePdf(m_path, content);
    const bool isMedia = looksLikeMedia(m_path);
    if (isPdf || isMedia)
    {
        applyTextOrHex(content, isPdf, truncated, false);
        // Fill the stub page first (it stays meaningful if a plugin
        // takes over the current view), then give a configured WLX
        // plugin (e.g. a PDF or media lister -- the only in-process
        // renderer available for these files) first claim on showing
        // the file. Without one claiming it, the stub page is shown.
        if (isPdf)
        {
            showPdfPage();
        }
        else
        {
            showMediaPage();
        }
        (void)tryShowPluginViewer();
        return;
    }

    // Images decode asynchronously off the UI thread (ImageDecodeService:
    // QImageReader scaled decode -> WIC -> shell thumbnail). The mode
    // decision lands in onImageDecoded(): success shows Image, failure
    // for a known image extension shows the error page, failure for a
    // merely binary-looking file falls through to Text/Hex below.
    const bool binaryContent = !looksLikeText(content);
    if (!isPdf && (looksLikeImage(m_path) || binaryContent))
    {
        m_pendingContent = content;
        m_pendingIsPdf = isPdf;
        m_pendingTruncated = truncated;
        m_currentFrame = 0;
        startImageDecode(false);
        return;
    }

    applyTextOrHex(content, isPdf, truncated);
}

void ViewerWindow::applyTextOrHex(const QByteArray& content, bool isPdf, bool truncated, bool switchToMode)
{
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
        if (switchToMode)
        {
            setMode(Mode::Text);
        }
    }
    else
    {
        if (!switchToMode)
        {
            // Stub page stays current; clear any previous file's text
            // so the Text page cannot show stale content for this file.
            const QSignalBlocker blocker(m_text);
            m_text->clear();
            m_savedText.clear();
            m_textEditable = false;
            refreshSaveState();
        }
        else
        {
            setMode(Mode::Hex);
        }
    }
}

QStringList ViewerWindow::externalInfoLines(bool isPdf, const QMap<QString, QString>& properties,
                                              const std::optional<int>& pageCount, bool shellLoaded) const
{
    const QFileInfo info(m_path);
    QStringList lines;
    lines.append(tr("Name: %1").arg(info.fileName()));
    lines.append(tr("Size: %1").arg(QLocale().formattedDataSize(qMax<qint64>(info.size(), 0))));
    if (info.lastModified().isValid())
    {
        lines.append(tr("Modified: %1").arg(info.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
    }

    if (isPdf)
    {
        lines.append(tr("Type: PDF"));
        if (shellLoaded)
        {
            lines.append(tr("Pages: %1")
                             .arg(pageCount.has_value() ? QString::number(*pageCount) : tr("unknown")));
        }
        lines.append(tr("PDF pages are not rendered by the built-in viewer: this build has no "
                        "C++/WinRT (Windows.Data.Pdf) and no IPreviewHandler hosting (a WLX plugin "
                        "can be configured to show them instead)."));
        lines.append(tr("The raw bytes remain available on the Text and Hex pages."));
    }
    else
    {
        lines.append(tr("Type: %1").arg(isVideoPath(m_path) ? tr("Video") : tr("Audio")));
        if (shellLoaded)
        {
            QString durationText = properties.value(QStringLiteral("media.duration"));
            if (durationText.isEmpty())
            {
                durationText = properties.value(QStringLiteral("audio.duration"));
            }
            bool durationOk = false;
            const qint64 durationSeconds = durationText.toLongLong(&durationOk);
            if (durationOk && durationSeconds >= 0)
            {
                lines.append(tr("Duration: %1").arg(formatDurationSeconds(durationSeconds)));
            }
            QString width = properties.value(QStringLiteral("media.width"));
            QString height = properties.value(QStringLiteral("media.height"));
            if (width.isEmpty() || height.isEmpty())
            {
                width = properties.value(QStringLiteral("exif.width"));
                height = properties.value(QStringLiteral("exif.height"));
            }
            if (!width.isEmpty() && !height.isEmpty())
            {
                lines.append(tr("Dimensions: %1 x %2").arg(width, height));
            }
            const auto appendTranslated = [&lines, &properties](const char* key, const QString& format) {
                const QString value = properties.value(QString::fromLatin1(key));
                if (!value.isEmpty())
                {
                    lines.append(format.arg(value));
                }
            };
            appendTranslated("audio.artist", tr("Artist: %1"));
            appendTranslated("audio.title", tr("Title: %1"));
            appendTranslated("audio.album", tr("Album: %1"));
            appendTranslated("audio.year", tr("Year: %1"));
            appendTranslated("audio.track", tr("Track: %1"));
        }
        lines.append(tr("Audio/video playback is not embedded in the built-in viewer: this build has "
                        "no Qt Multimedia and no Media Foundation (MFPlay) hosting."));
        lines.append(tr("The raw bytes remain available on the Text and Hex pages."));
    }

    if (!shellLoaded)
    {
        lines.append(tr("Loading shell metadata..."));
    }
    return lines;
}

void ViewerWindow::showPdfPage()
{
    if (m_pdfInfoLabel != nullptr)
    {
        m_pdfInfoLabel->setText(externalInfoLines(true, {}, std::nullopt, false).join(u'\n'));
    }
    if (m_pdfOpenButton != nullptr)
    {
        m_pdfOpenButton->setEnabled(true);
    }
    setMode(Mode::Pdf);
    startExternalInfoLoad(true);
}

void ViewerWindow::showMediaPage()
{
    if (m_mediaInfoLabel != nullptr)
    {
        m_mediaInfoLabel->setText(externalInfoLines(false, {}, std::nullopt, false).join(u'\n'));
    }
    if (m_mediaOpenButton != nullptr)
    {
        m_mediaOpenButton->setEnabled(true);
    }
    setMode(Mode::Media);
    startExternalInfoLoad(false);
}

void ViewerWindow::startExternalInfoLoad(bool isPdf)
{
    struct ExternalInfoResult
    {
        quint64 generation = 0;
        QString path;
        bool isPdf = false;
        QMap<QString, QString> properties;
        std::optional<int> pageCount;
    };
    const quint64 generation = m_loadGeneration;
    auto* watcher = new QFutureWatcher<ExternalInfoResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation, isPdf] {
        const ExternalInfoResult result = watcher->result();
        watcher->deleteLater();
        if (generation != m_loadGeneration || result.path != m_path)
        {
            return; // superseded by a newer load()/navigation
        }
        const QStringList lines = externalInfoLines(isPdf, result.properties, result.pageCount, true);
        if (isPdf)
        {
            if (m_pdfInfoLabel != nullptr)
            {
                m_pdfInfoLabel->setText(lines.join(u'\n'));
            }
        }
        else if (m_mediaInfoLabel != nullptr)
        {
            m_mediaInfoLabel->setText(lines.join(u'\n'));
        }
    });
    watcher->setFuture(QtConcurrent::run([path = m_path, generation, isPdf]() -> ExternalInfoResult {
        ExternalInfoResult result;
        result.generation = generation;
        result.path = path;
        result.isPdf = isPdf;
        result.properties = win::shellFileProperties(path);
        if (isPdf)
        {
            result.pageCount = readDocumentPageCountFromShell(path);
        }
        return result;
    }));
}

void ViewerWindow::openExternally()
{
    if (m_path.isEmpty())
    {
        return;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(m_path)))
    {
        statusBar()->showMessage(
            tr("Could not open %1 in its default application.").arg(QDir::toNativeSeparators(m_path)), 5000);
    }
}

bool ViewerWindow::tryShowPluginViewer()
{
    if (m_pluginPage == nullptr || m_path.isEmpty())
    {
        return false;
    }
    win::PluginManager& manager = sharedPluginManager();
    if (manager.wlxHosts().empty())
    {
        return false; // no WLX plugin configured/loaded: behaviour unchanged
    }

    closePluginViewer(); // defensive: at most one plugin viewer per window
    // Show the (still empty) plugin page first so the plugin creates
    // its child in a visible, sized parent window.
    const int previousMode = m_stack != nullptr ? m_stack->currentIndex() : -1;
    setMode(Mode::Plugin);
    void* const parentHwnd = reinterpret_cast<void*>(m_pluginPage->winId());
    void* const childHwnd = manager.loadViewerWithPlugins(parentHwnd, m_path, true);
    if (childHwnd == nullptr)
    {
        // Every host declined: restore the page that was current
        // (stub page for PDF/media, caller's fallback otherwise).
        if (previousMode >= 0 && previousMode < static_cast<int>(Mode::Plugin))
        {
            setMode(static_cast<Mode>(previousMode));
        }
        return false;
    }
    m_pluginChildHwnd = childHwnd;
    auto* pluginWindow = QWindow::fromWinId(reinterpret_cast<WId>(childHwnd));
    m_pluginContainer = QWidget::createWindowContainer(pluginWindow, m_pluginPage);
    if (m_pluginPageLayout != nullptr)
    {
        m_pluginPageLayout->addWidget(m_pluginContainer);
    }
    if (m_pluginPlaceholderLabel != nullptr)
    {
        m_pluginPlaceholderLabel->hide();
    }
    return true;
}

void ViewerWindow::closePluginViewer()
{
    if (m_pluginChildHwnd != nullptr)
    {
        // ListCloseWindow on the owning host, while the container and
        // its parent window still exist. The shared manager (and its
        // loaded plugin DLLs) deliberately stays loaded for other
        // viewer windows.
        sharedPluginManager().closeViewer(m_pluginChildHwnd);
        m_pluginChildHwnd = nullptr;
    }
    if (m_pluginContainer != nullptr)
    {
        if (m_pluginPageLayout != nullptr)
        {
            m_pluginPageLayout->removeWidget(m_pluginContainer);
        }
        delete m_pluginContainer; // only after closeViewer() above
        m_pluginContainer = nullptr;
    }
    if (m_pluginPlaceholderLabel != nullptr)
    {
        m_pluginPlaceholderLabel->show();
    }
}

void ViewerWindow::startImageDecode(bool keepViewState)
{
    m_imageKeepViewState = keepViewState;
    if (m_imageView != nullptr && !m_imageView->hasImage())
    {
        m_imageView->setErrorText(tr("Loading image..."));
    }
    QSize hint(4096, 4096);
    if (m_imageView != nullptr && m_imageView->width() > 0 && m_imageView->height() > 0)
    {
        const qreal dpr = m_imageView->devicePixelRatioF();
        hint = QSize(qBound(1024, qRound(m_imageView->width() * 2 * dpr), 8192),
                     qBound(1024, qRound(m_imageView->height() * 2 * dpr), 8192));
    }
    m_imageService->load(m_path, hint, m_currentFrame, [this](const ImageDecodeResult& result) {
        onImageDecoded(result, m_pendingContent, m_pendingIsPdf, m_pendingTruncated);
    });
}

void ViewerWindow::onImageDecoded(const ImageDecodeResult& result, const QByteArray& fallbackContent,
                                  bool fallbackIsPdf, bool fallbackTruncated)
{
    if (!result.ok)
    {
        m_imageError = tr("Could not decode this image (unsupported format or missing codec):\n%1")
                           .arg(QDir::toNativeSeparators(m_path));
        if (looksLikeImage(m_path))
        {
            // No built-in decoder accepted it: a WLX plugin may still
            // claim the file before the error page below is shown.
            if (tryShowPluginViewer())
            {
                return;
            }
            // The extension promises an image but no decoder accepted it:
            // show the Image page with an explanation instead of silently
            // landing in Hex (the bytes remain one click away in Hex).
            if (m_imageView != nullptr)
            {
                m_imageView->setErrorText(m_imageError);
            }
            refreshImageEditState();
            setMode(Mode::Image);
            return;
        }
        // Binary file no decoder claimed: give WLX plugins a chance
        // before the raw Text/Hex fallback (unchanged when declined).
        if (tryShowPluginViewer())
        {
            return;
        }
        applyTextOrHex(fallbackContent, fallbackIsPdf, fallbackTruncated);
        return;
    }

    bool animated = false;
    if (m_currentFrame == 0 && result.frameCount > 1 && !result.fromShellThumbnail)
    {
        animated = m_imageView->setAnimatedFile(m_path);
    }
    if (!animated)
    {
        m_imageView->setImage(result.image, m_imageKeepViewState);
    }
    m_frameCount = animated ? m_imageView->frameCount() : qMax(1, result.frameCount);
    m_imageError.clear();
    updateImageInfo(result);
    refreshImageEditState();
    setMode(Mode::Image);
    prefetchNeighbors();
}

void ViewerWindow::updateImageInfo(const ImageDecodeResult& result)
{
    if (m_imageInfoLabel == nullptr)
    {
        return;
    }
    const QSize shownSize = result.sourceSize.isValid() ? result.sourceSize : result.image.size();
    QStringList parts;
    parts.append(tr("%1 × %2").arg(shownSize.width()).arg(shownSize.height()));
    if (!result.format.isEmpty())
    {
        parts.append(result.format.toUpper());
    }
    if (result.fromShellThumbnail)
    {
        parts.append(tr("thumbnail preview"));
    }
    const qint64 fileBytes = QFileInfo(m_path).size();
    if (fileBytes > 0)
    {
        parts.append(tr("%1").arg(QLocale().formattedDataSize(fileBytes)));
    }
    if (m_frameCount > 1)
    {
        parts.append(tr("Frame %1/%2").arg(m_currentFrame + 1).arg(m_frameCount));
    }
    m_imageInfoLabel->setText(parts.join(QStringLiteral(" · ")));
}

void ViewerWindow::prefetchNeighbors()
{
    if (m_navigationPaths.isEmpty() || m_imageService == nullptr)
    {
        return;
    }
    const QSize hint(4096, 4096);
    if (m_navigationIndex > 0)
    {
        m_imageService->prefetch(m_navigationPaths.at(m_navigationIndex - 1), hint);
    }
    if (m_navigationIndex >= 0 && m_navigationIndex + 1 < m_navigationPaths.size())
    {
        m_imageService->prefetch(m_navigationPaths.at(m_navigationIndex + 1), hint);
    }
}

void ViewerWindow::setNavigationContext(const QStringList& imagePaths, int index)
{
    m_navigationPaths = imagePaths;
    m_navigationIndex = index;
    if (m_navigationIndex < 0)
    {
        m_navigationIndex = m_navigationPaths.indexOf(m_path);
    }
}

void ViewerWindow::setPath(const QString& path)
{
    if (path.isEmpty() || path == m_path || m_imageModified)
    {
        return;
    }
    m_path = path;
    m_navigationIndex = m_navigationPaths.indexOf(path);
    m_currentFrame = 0;
    setWindowTitle(QDir::toNativeSeparators(m_path));
    load();
}

void ViewerWindow::navigateNext()
{
    navigateToIndex(m_navigationIndex + 1);
}

void ViewerWindow::navigatePrevious()
{
    navigateToIndex(m_navigationIndex - 1);
}

void ViewerWindow::navigateToIndex(int index)
{
    if (index < 0 || index >= m_navigationPaths.size() || index == m_navigationIndex)
    {
        return;
    }
    if (!confirmDiscardChanges())
    {
        return;
    }
    m_navigationIndex = index;
    m_path = m_navigationPaths.at(index);
    m_currentFrame = 0;
    setWindowTitle(QDir::toNativeSeparators(m_path));
    load();
}

bool ViewerWindow::confirmDiscardChanges()
{
    const bool hexModified = m_hexEditor != nullptr && m_hexEditor->isModified() && !m_hexEditor->isReadOnly();
    if (!hexModified && !isTextModified() && !m_imageModified)
    {
        return true;
    }
    return QMessageBox::question(this, tr("Discard changes"),
                                 tr("Unsaved changes will be lost. Continue?"),
                                 QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel)
           == QMessageBox::Discard;
}

void ViewerWindow::setSlideshow(bool enabled)
{
    if (m_slideshowAction != nullptr && m_slideshowAction->isChecked() != enabled)
    {
        m_slideshowAction->setChecked(enabled);
    }
    if (enabled)
    {
        m_slideshowTimer->start();
    }
    else
    {
        m_slideshowTimer->stop();
    }
}

void ViewerWindow::toggleFullscreen(bool enabled)
{
    m_fullscreen = enabled;
    if (enabled)
    {
        showFullScreen();
    }
    else
    {
        showNormal();
    }
}

void ViewerWindow::saveImageAs()
{
    if (m_imageView == nullptr || !m_imageView->hasImage())
    {
        return;
    }
    const QString selected = QFileDialog::getSaveFileName(
        this, tr("Save Image As"), QFileInfo(m_path).absolutePath() + QStringLiteral("/") +
                                       QFileInfo(m_path).completeBaseName(),
        tr("PNG Image (*.png);;JPEG Image (*.jpg);;BMP Image (*.bmp);;WebP Image (*.webp);;TIFF Image "
           "(*.tiff)"));
    if (selected.isEmpty())
    {
        return;
    }
    if (!m_imageView->transformedImage().save(selected))
    {
        QMessageBox::warning(this, tr("Save Image As"),
                             tr("Could not write %1 (unsupported format or write failure).")
                                 .arg(QDir::toNativeSeparators(selected)));
    }
}

void ViewerWindow::setMode(Mode mode)
{
    if (mode == Mode::Image && (m_imageView == nullptr || !m_imageView->hasImage()))
    {
        // Stay on the Image page and explain there instead of bouncing to
        // Hex (which made the tab look broken).
        if (m_imageView != nullptr)
        {
            m_imageView->setErrorText(
                m_imageError.isEmpty() ? tr("No decodable image data.") : m_imageError);
        }
    }
    if (mode == Mode::Pe)
    {
        ensurePeAnalysis();
    }
    m_stack->setCurrentIndex(static_cast<int>(mode));
    const int comboIndex = m_modeCombo->findData(static_cast<int>(mode));
    if (comboIndex >= 0 && m_modeCombo->currentIndex() != comboIndex)
    {
        const QSignalBlocker blocker(m_modeCombo);
        m_modeCombo->setCurrentIndex(comboIndex);
    }
    const bool navigationEnabled = mode == Mode::Image && !m_navigationPaths.isEmpty();
    for (QShortcut* shortcut : m_navigationShortcuts)
    {
        shortcut->setEnabled(navigationEnabled);
    }
    if (mode != Mode::Image && m_slideshowTimer != nullptr && m_slideshowTimer->isActive())
    {
        setSlideshow(false);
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
    const bool hasImage = m_imageView != nullptr && m_imageView->hasImage();
    for (QAction* action : m_imageTransformActions)
    {
        action->setEnabled(hasImage);
    }
    for (QAction* action : m_imageViewActions)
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
    if (m_imageView == nullptr || !m_imageView->hasImage())
    {
        return;
    }
    switch (kind)
    {
    case 0:
        m_imageView->rotateClockwise();
        break;
    case 1:
        m_imageView->rotateCounterClockwise();
        break;
    case 2:
        m_imageView->flipHorizontal();
        break;
    default:
        m_imageView->flipVertical();
        break;
    }
    // transformModifiedChanged drives m_imageModified/refresh states.
}

std::optional<QString> ViewerWindow::saveImageBuffer()
{
    if (m_imageView == nullptr || !m_imageView->hasImage())
    {
        return tr("No image to save.");
    }
    if (!m_imageView->transformedImage().save(toWin32Path(m_path)))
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
    const bool imageModified = m_imageModified && m_imageView != nullptr && m_imageView->hasImage();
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
    // Only once the close is actually going ahead (a cancelled unsaved-
    // changes prompt above keeps the plugin viewer alive): close the
    // plugin window through its host before this window -- container
    // included -- is torn down. Plugins are not unloaded here.
    closePluginViewer();
    QMainWindow::closeEvent(event);
}

} // namespace fc
