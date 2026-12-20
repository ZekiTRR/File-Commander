#include "fcui/ViewerWindow.h"
#include "ViewerFindBar.h"
#include "ViewerSyntax.h"
#include "ViewerTextEdit.h"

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

#include <QAbstractNativeEventFilter>
#include <QAction>
#include <QApplication>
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
#include <QHash>
#include <QInputDialog>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QShortcut>
#include <QSignalBlocker>
#include <QWindow>
#include <QStatusBar>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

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
#include <memory>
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

// WLX plugin viewer state is kept in a side table keyed by the window
// instead of ViewerWindow data members: ViewerWindow's class layout (and
// therefore sizeof(ViewerWindow)) must stay unchanged so every translation
// unit that includes ViewerWindow.h remains ABI-compatible even when an
// incremental build does not recompile it after a header edit.
struct WlxViewerState;

// Native keyboard filter installed on qApp while a WLX viewer is embedded.
// The plugin's child HWND has its own window procedure (inside the plugin
// DLL), so Qt shortcuts (Esc/F3/Ctrl+Q) do not fire while focus is in the
// plugin window. This filter sees the thread's Win32 messages, consumes
// only Esc, F3 and Ctrl+Q addressed to the embedded plugin window (or its
// children) and lets every other key reach the plugin untouched.
class WlxNativeKeyFilter final : public QAbstractNativeEventFilter
{
public:
    explicit WlxNativeKeyFilter(ViewerWindow* window) noexcept
        : m_window(window)
    {
    }

    void setTargetHwnd(void* hwnd) noexcept
    {
        m_targetHwnd = hwnd;
    }

    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override
    {
        if (eventType != "windows_generic_MSG" && eventType != "windows_dispatcher_MSG")
        {
            return false;
        }
        if (message == nullptr || m_window == nullptr || m_targetHwnd == nullptr)
        {
            return false;
        }
        auto* const msg = static_cast<MSG*>(message);
        if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN)
        {
            return false;
        }
        const HWND pluginWindow = static_cast<HWND>(m_targetHwnd);
        if (!::IsWindow(pluginWindow) || (msg->hwnd != pluginWindow && !::IsChild(pluginWindow, msg->hwnd)))
        {
            return false;
        }
        const bool ctrlDown = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool altDown = (::GetKeyState(VK_MENU) & 0x8000) != 0;
        const bool shiftDown = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const UINT key = static_cast<UINT>(msg->wParam);
        const bool plainModifiers = !ctrlDown && !altDown && !shiftDown;
        const bool closeKey = (key == VK_ESCAPE && plainModifiers)
            || (key == VK_F3 && plainModifiers)
            || (key == static_cast<UINT>('Q') && ctrlDown && !altDown && !shiftDown);
        if (!closeKey)
        {
            return false; // every other key belongs to the plugin
        }
        if (result != nullptr)
        {
            *result = 0;
        }
        ViewerWindow* const window = m_window;
        // Defer the close to the event loop: close() runs the same
        // closeEvent()/closedByUser() path as the Qt-side shortcuts.
        QTimer::singleShot(0, window, [window] { window->close(); });
        return true; // consumed: the plugin must not also handle it
    }

private:
    ViewerWindow* m_window = nullptr;
    void* m_targetHwnd = nullptr;
};

struct WlxViewerState
{
    win::WlxPluginHost* host = nullptr; // host that owns m_pluginChildHwnd
    // True while built-in pages are refreshed in the background after a
    // successful ListLoadNext(): keeps the Plugin page visible.
    bool pinned = false;
    // True while tryShowPluginViewer() is running: guards setMode(Plugin)
    // from re-entering plugin activation.
    bool activating = false;
    WlxNativeKeyFilter* keyFilter = nullptr; // installed on qApp while active
    QString lastSearch;
    QList<QAction*> actions; // toolbar actions shown only in Plugin mode
};

QHash<const ViewerWindow*, WlxViewerState>& wlxViewerStates()
{
    static QHash<const ViewerWindow*, WlxViewerState> states;
    return states;
}

WlxViewerState& wlxViewerState(const ViewerWindow* window)
{
    return wlxViewerStates()[window];
}

void installPluginKeyFilter(ViewerWindow* window, void* childHwnd)
{
    if (qApp == nullptr || window == nullptr || childHwnd == nullptr)
    {
        return;
    }
    WlxViewerState& state = wlxViewerState(window);
    if (state.keyFilter == nullptr)
    {
        state.keyFilter = new WlxNativeKeyFilter(window);
        qApp->installNativeEventFilter(state.keyFilter);
    }
    state.keyFilter->setTargetHwnd(childHwnd);
}

void removePluginKeyFilter(WlxViewerState* state)
{
    if (state == nullptr || state->keyFilter == nullptr)
    {
        return;
    }
    if (qApp != nullptr)
    {
        qApp->removeNativeEventFilter(state->keyFilter);
    }
    delete state->keyFilter;
    state->keyFilter = nullptr;
}

bool pluginViewerDarkMode()
{
    // Approximate the active theme the same way the app palette does: a
    // dark window background means dark mode (covers Dark/System/Custom).
    const QColor windowColor = QApplication::palette().color(QPalette::Window);
    return windowColor.isValid() && windowColor.lightness() < 128;
}

const WlxViewerState* findWlxViewerState(const ViewerWindow* window)
{
    const auto& states = wlxViewerStates();
    const auto it = states.constFind(window);
    return it == states.constEnd() ? nullptr : &it.value();
}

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

// Non-overlapping occurrences of query in the text document (bounded so the
// GUI stays responsive on large files). Search itself never edits the document.
// *truncated is set when at least one further match exists beyond the limit.
QList<QTextCursor> collectTextMatches(ViewerTextEdit* editor, const QString& query, bool* truncated = nullptr)
{
    if (truncated != nullptr)
    {
        *truncated = false;
    }
    QList<QTextCursor> matches;
    if (editor == nullptr || query.isEmpty())
    {
        return matches;
    }
    QTextDocument* document = editor->document();
    if (document == nullptr)
    {
        return matches;
    }
    constexpr qsizetype maxMatches = 1000;
    const int documentEnd = qMax(0, document->characterCount() - 1);
    int from = 0;
    while (from <= documentEnd)
    {
        const QTextCursor found = document->find(query, from);
        if (found.isNull())
        {
            break;
        }
        const int start = found.selectionStart();
        const int end = found.selectionEnd();
        if (end <= start || end <= from)
        {
            break;
        }
        if (matches.size() >= maxMatches)
        {
            if (truncated != nullptr)
            {
                *truncated = true;
            }
            break;
        }
        matches.append(found);
        from = end;
    }
    return matches;
}

bool cursorRangeVisible(const QTextDocument* document, const QTextCursor& cursor)
{
    if (document == nullptr || cursor.isNull() || cursor.document() != document || !cursor.hasSelection())
    {
        return false;
    }
    const int start = cursor.selectionStart();
    const int end = cursor.selectionEnd();
    if (end <= start)
    {
        return false;
    }
    const QTextBlock first = document->findBlock(start);
    const QTextBlock last = document->findBlock(qMax(start, end - 1));
    return first.isValid() && first.isVisible() && last.isValid() && last.isVisible();
}

} // namespace

bool ViewerWindow::isImagePath(const QString& path)
{
    return looksLikeImage(path);
}

bool ViewerWindow::isVideoPath(const QString& path)
{
    return looksLikeVideo(path);
}

bool ViewerWindow::isAudioPath(const QString& path)
{
    return looksLikeAudio(path);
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

    // WLX plugin action group: visible only while a plugin viewer is
    // embedded and the Plugin page is current. Their shortcuts do not clash
    // with the built-in pages because the actions are disabled there.
    toolbar->addSeparator();
    const auto addPluginAction = [this, toolbar](const QString& text, const QKeySequence& shortcut, auto&& slot) {
        auto* action = new QAction(text, this);
        if (!shortcut.isEmpty())
        {
            action->setShortcut(shortcut);
            action->setShortcutContext(Qt::WindowShortcut);
        }
        action->setVisible(false);
        action->setEnabled(false);
        connect(action, &QAction::triggered, this, slot);
        toolbar->addAction(action);
        wlxViewerState(this).actions.append(action);
        return action;
    };
    addPluginAction(tr("Find in Plugin..."), QKeySequence(Qt::CTRL | Qt::Key_F), [this] { pluginFind(false); });
    addPluginAction(tr("Find Next in Plugin"), QKeySequence(Qt::CTRL | Qt::Key_G), [this] { pluginFind(true); });
    addPluginAction(tr("Copy from Plugin"), QKeySequence(Qt::CTRL | Qt::Key_C),
                    [this] { pluginSendCommand(win::lc_copy); });
    addPluginAction(tr("Select All in Plugin"), QKeySequence(Qt::CTRL | Qt::Key_A),
                    [this] { pluginSendCommand(win::lc_selectall); });
    addPluginAction(tr("Print..."), QKeySequence(Qt::CTRL | Qt::Key_P), [this] { pluginPrint(); });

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

    m_text = new ViewerTextEdit(this);
    m_syntax = new ViewerSyntax(m_text);
    m_text->setReadOnly(true);
    QFont textFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    textFont.setPointSize(10);
    m_text->setFont(textFont);
    // Total Commander [Lister] ports for the Text page: Wrap and the
    // Left/Right/Top/BottomMargin block. The widget's own default document
    // margin is remembered so marginsPx=0 can restore it live.
    m_defaultTextMargin = m_text->document()->documentMargin();
    applyTextWordWrap(Settings::instance().value(QStringLiteral("viewer/wordWrap"), false).toBool());
    connect(m_text, &QPlainTextEdit::textChanged, this, [this] { refreshSaveState(); });
    auto* textSaveShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_S), m_text);
    connect(textSaveShortcut, &QShortcut::activated, this, [this] { saveWithConfirmation(); });
    auto* textFindShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_F), m_text);
    textFindShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(textFindShortcut, &QShortcut::activated, this, [this] { showFindBar(false); });

    // Line-number toggle sits right after Save in the viewer toolbar and is
    // only meaningful on the Text page.
    m_lineNumbersAction = new QAction(tr("Line Numbers"), this);
    m_lineNumbersAction->setObjectName(QStringLiteral("viewerLineNumbersAction"));
    m_lineNumbersAction->setCheckable(true);
    m_lineNumbersAction->setChecked(m_text->lineNumbersVisible());
    connect(m_lineNumbersAction, &QAction::toggled, this, [this](bool checked) {
        if (m_text != nullptr)
        {
            m_text->setLineNumbersVisible(checked);
        }
    });
    connect(m_text, &ViewerTextEdit::lineNumbersVisibilityChanged, this, [this](bool visible) {
        if (m_lineNumbersAction != nullptr && m_lineNumbersAction->isChecked() != visible)
        {
            const QSignalBlocker blocker(m_lineNumbersAction);
            m_lineNumbersAction->setChecked(visible);
        }
    });
    if (!m_imageTransformActions.isEmpty())
    {
        toolbar->insertAction(m_imageTransformActions.constFirst(), m_lineNumbersAction);
    }
    else
    {
        toolbar->addAction(m_lineNumbersAction);
    }

    // Non-modal find bar, hidden until Ctrl+F is pressed in Text or Hex.
    m_findBar = new ViewerFindBar(this);
    m_findBar->setObjectName(QStringLiteral("viewerFindBar"));
    m_findBarAction = toolbar->addWidget(m_findBar);
    m_findBarAction->setObjectName(QStringLiteral("viewerFindBarAction"));
    m_findBarAction->setVisible(false);
    m_findBar->hideBar();

    m_findDebounce = new QTimer(this);
    m_findDebounce->setSingleShot(true);
    m_findDebounce->setInterval(160);
    connect(m_findDebounce, &QTimer::timeout, this, [this] { updateTextFindHighlights(); });

    connect(m_findBar, &ViewerFindBar::nextRequested, this, [this] {
        if (m_findBar != nullptr && m_findBar->kind() == ViewerFindBar::Kind::Hex)
        {
            findHexNext(false);
        }
        else
        {
            findTextNext(false);
        }
    });
    connect(m_findBar, &ViewerFindBar::previousRequested, this, [this] {
        if (m_findBar != nullptr && m_findBar->kind() == ViewerFindBar::Kind::Hex)
        {
            findHexNext(true);
        }
        else
        {
            findTextNext(true);
        }
    });
    connect(m_findBar, &ViewerFindBar::closed, this, [this] { hideFindBar(); });
    connect(m_findBar, &ViewerFindBar::queryChanged, this, [this] {
        if (m_findBar == nullptr || m_findDebounce == nullptr)
        {
            return;
        }
        if (m_findBar->kind() != ViewerFindBar::Kind::Text)
        {
            m_findDebounce->stop();
            return;
        }
        if (m_findBar->query().isEmpty())
        {
            m_findDebounce->stop();
            if (m_text != nullptr)
            {
                m_text->clearSearchHighlights();
            }
            m_findBar->setStatus(QString());
            return;
        }
        if (m_findBar->isVisible())
        {
            m_findDebounce->start();
        }
    });
    connect(m_findBar, &ViewerFindBar::modeChanged, this, [this] {
        if (m_findDebounce != nullptr)
        {
            m_findDebounce->stop();
        }
        if (m_text != nullptr)
        {
            m_text->clearSearchHighlights();
        }
        if (m_findBar != nullptr && m_findBar->isVisible()
            && m_findBar->kind() == ViewerFindBar::Kind::Text
            && !m_findBar->query().isEmpty() && m_findDebounce != nullptr)
        {
            m_findDebounce->start();
        }
    });
    connect(m_text, &ViewerTextEdit::foldChanged, this, [this] {
        if (m_findNavigation || m_findBar == nullptr || m_findDebounce == nullptr)
        {
            return;
        }
        if (m_findBar->isVisible() && m_findBar->kind() == ViewerFindBar::Kind::Text)
        {
            // Folding changes block visibility immediately; refresh highlights
            // and status synchronously instead of waiting for the debounce.
            m_findDebounce->stop();
            updateTextFindHighlights();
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
    applyTextMargins(Settings::instance().value(QStringLiteral("viewer/marginsPx"), 0).toInt());

    m_hexEditor = new HexEditorView(this);
    connect(m_hexEditor, &HexEditorView::modifiedChanged, this, [this](bool) { refreshSaveState(); });
    connect(m_hexEditor, &HexEditorView::saveRequested, this, [this] { saveWithConfirmation(); });
    auto* hexFindShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_F), m_hexEditor);
    hexFindShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(hexFindShortcut, &QShortcut::activated, this, [this] { showFindBar(true); });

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

    // Media stub page: an info label plus Open externally. There is no
    // embedded player (no Qt Multimedia / MFPlay) in this build, so
    // when no configured WLX plugin claims the file the page shows
    // shell metadata and hands the file to its default application
    // instead of faking playback. Filled by showMediaPage() on load.
    // (PDFs intentionally have no dedicated page: raw Text/Hex, or a
    // WLX plugin when one is configured.)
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
    m_mediaPage = makeStubPage(m_mediaInfoLabel, m_mediaOpenButton, tr("No audio or video selected."));

    // WLX plugin page: empty until tryShowPluginViewer() embeds a
    // plugin child window here via createWindowContainer().
    m_pluginPage = new QWidget(this);
    m_pluginPageLayout = new QVBoxLayout(m_pluginPage);
    m_pluginPageLayout->setContentsMargins(0, 0, 0, 0);
    m_pluginPageLayout->setSpacing(0);
    m_pluginPlaceholderLabel = new QLabel(
        tr("No WLX plugin is showing this file. Select Plugin to try opening it with a WLX plugin, or "
           "install/enable WLX plugins in Settings."),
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
        else if (key == QStringLiteral("viewer/wordWrap"))
        {
            const bool wrap = Settings::instance().value(key, false).toBool();
            applyTextWordWrap(wrap);
            notifyPluginViewer(win::itm_wrap, wrap ? 1 : 0, 0);
        }
        else if (key == QStringLiteral("viewer/marginsPx"))
        {
            applyTextMargins(Settings::instance().value(key, 0).toInt());
        }
        else if (key == QStringLiteral("view/fontZoom"))
        {
            // ListSendCommand(lc_setpercent) passes TC's zoom percent to
            // the active viewer; itm_percent mirrors TC's notification.
            const int percent = qBound(50, Settings::instance().value(key, 100).toInt(), 250);
            pluginSendCommand(win::lc_setpercent, percent);
            notifyPluginViewer(win::itm_percent, percent, 0);
            pluginSendCommand(win::lc_newparams, 0);
        }
        else if (key == QLatin1String(settingsKey::appearanceTheme)
                 || key == QLatin1String(settingsKey::appearanceFontFamily)
                 || key == QLatin1String(settingsKey::appearanceFontSize))
        {
            // Plugins have no direct colour/font feed; ListNotificationReceived
            // (itm_fontstyle) plus ListSendCommand(lc_newparams) asks the active
            // viewer to reload its display settings after a theme/font change.
            notifyPluginViewer(win::itm_fontstyle, 0, 0);
            pluginSendCommand(win::lc_newparams, 0);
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
    m_stack->addWidget(m_mediaPage);
    m_stack->addWidget(m_pluginPage);
    setCentralWidget(m_stack);
    applyImageActionVisibility();

    // F3 / Ctrl+Q close this viewer itself (closeEvent() still guards any
    // unsaved hex edits). WidgetWithChildrenShortcut so they also fire while
    // a child editor has focus; the hex editor does not use these keys.
    auto* closeOnCtrlQ = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Q), this);
    closeOnCtrlQ->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeOnCtrlQ, &QShortcut::activated, this, [this] { close(); });
    auto* closeOnF3 = new QShortcut(QKeySequence(Qt::Key_F3), this);
    closeOnF3->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeOnF3, &QShortcut::activated, this, [this] { close(); });
    // Esc closes the viewer too (closeEvent still guards unsaved edits).
    auto* closeOnEsc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    closeOnEsc->setContext(Qt::WidgetWithChildrenShortcut);
    connect(closeOnEsc, &QShortcut::activated, this, [this] { close(); });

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
    // Drop the side-table entry for this window (the window pointer may be
    // reused by a later ViewerWindow).
    wlxViewerStates().remove(this);
}

void ViewerWindow::load()
{
    wlxViewerState(this).pinned = false;
    closePluginViewer(); // previous file's plugin viewer, if any
    loadContent();
}

void ViewerWindow::loadContent()
{
    m_syntax->setPath({});
    const quint64 generation = ++m_loadGeneration;
    m_peAnalysisDone = false;
    if (QFileInfo(m_path).isDir())
    {
        // A directory is never read through QFile: folder-capable WLX
        // plugins (detect-matching hosts and catch-all hosts such as
        // VisualSpace) get first claim; otherwise show an explanatory
        // page instead of a "Could not read file" error.
        if (tryShowPluginViewer())
        {
            return;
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
        if (m_mediaInfoLabel != nullptr)
        {
            m_mediaInfoLabel->clear();
        }
        if (m_mediaOpenButton != nullptr)
        {
            m_mediaOpenButton->setEnabled(false);
        }
        m_hexEditor->setData(QByteArray(), m_path);
        m_loadTruncated = false;
        m_loadContentSize = 0;
        m_loadIsPdf = false;
        m_hexEditor->setReadOnly(true);
        m_saveButton->setEnabled(false);
        m_textLoaded = false;
        m_textEditable = false;
        {
            const QSignalBlocker blocker(m_text);
            m_text->setPlainText(tr("This is a folder:\n%1\n\nNo WLX plugin that can display folders is "
                                    "installed or enabled. Enable a folder-capable WLX plugin (such as "
                                    "VisualSpace) in Settings to view folders here.")
                                     .arg(QDir::toNativeSeparators(m_path)));
        }
        m_savedText = m_text->toPlainText();
        m_text->setReadOnly(true);
        refreshSaveState();
        applyPeSections({{QStringLiteral("Headers"), tr("Not a PE file.")}},
                        tr("Not a PE file: this is a folder."));
        m_peAnalysisDone = true;
        setMode(Mode::Text);
        return;
    }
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
            if (wlxViewerState(this).pinned)
            {
                wlxViewerState(this).pinned = false;
                closePluginViewer();
            }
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
    // view over the real file. View mode (F3) is always read-only.
    const bool truncated = QFileInfo(m_path).size() > content.size();
    m_loadTruncated = truncated;
    m_loadContentSize = content.size();
    m_hexEditor->setReadOnly(truncated || !m_editMode);
    m_saveButton->setEnabled(false);

    // No dedicated PDF viewer by design: PDFs show their raw bytes
    // (read-only) on Text/Hex; a configured WLX plugin may claim them
    // afterwards. Audio/video is not played internally (no MFPlay in
    // this build): it lands on the metadata stub page, with the raw
    // views populated underneath (read-only).
    const bool isPdf = looksLikePdf(m_path, content);
    m_loadIsPdf = isPdf;
    const bool isMedia = looksLikeMedia(m_path);
    // A pinned plugin viewer means ListLoadNext() just reused the existing
    // plugin window for this file: refresh the built-in pages underneath
    // without switching away from the Plugin page or closing the viewer.
    const bool keepPluginView = wlxViewerState(this).pinned && pluginViewerActive();
    // Detect-string priority: when a loaded WLX host claims this file via
    // its detect string (pass 1 only, never a catch-all), it wins over
    // Text/Hex/Image/Media. PDFs and media already offer plugins first in
    // their branches below, so only the other files are tried here. If
    // ListLoad declines, the normal built-in pipeline still runs.
    if (!keepPluginView && !isPdf && !isMedia && sharedPluginManager().hasViewerPluginForPath(m_path))
    {
        wlxViewerState(this).pinned = false;
        if (tryShowPluginViewer())
        {
            return;
        }
    }
    if (isPdf)
    {
        applyTextOrHex(content, true, truncated, !keepPluginView);
        wlxViewerState(this).pinned = false;
        if (keepPluginView)
        {
            setMode(Mode::Plugin);
        }
        else
        {
            (void)tryShowPluginViewer();
        }
        return;
    }
    if (isMedia)
    {
        applyTextOrHex(content, false, truncated, false);
        // Fill the stub page first (it stays meaningful if a plugin
        // takes over the current view), then give a configured WLX
        // plugin first claim on showing the file.
        showMediaPage(!keepPluginView);
        wlxViewerState(this).pinned = false;
        if (keepPluginView)
        {
            setMode(Mode::Plugin);
        }
        else
        {
            (void)tryShowPluginViewer();
        }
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

    applyTextOrHex(content, isPdf, truncated, !keepPluginView);
    wlxViewerState(this).pinned = false;
    if (keepPluginView)
    {
        setMode(Mode::Plugin);
    }
}

void ViewerWindow::applyTextOrHex(const QByteArray& content, bool isPdf, bool truncated, bool switchToMode)
{
    if (looksLikeText(content))
    {
        m_textLoaded = true;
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
        m_textEditable = m_editMode && !isPdf && !truncated && content.size() <= maxTextBytes;
        m_text->setReadOnly(!m_textEditable);
        m_syntax->setPath(m_path);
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
            m_text->setReadOnly(true);
            refreshSaveState();
        }
        else
        {
            setMode(Mode::Hex);
        }
    }
}

QStringList ViewerWindow::externalInfoLines(const QMap<QString, QString>& properties, bool shellLoaded) const
{
    const QFileInfo info(m_path);
    QStringList lines;
    lines.append(tr("Name: %1").arg(info.fileName()));
    lines.append(tr("Size: %1").arg(QLocale().formattedDataSize(qMax<qint64>(info.size(), 0))));
    if (info.lastModified().isValid())
    {
        lines.append(tr("Modified: %1").arg(info.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
    }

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

void ViewerWindow::showMediaPage(bool switchToMode)
{
    if (m_mediaInfoLabel != nullptr)
    {
        m_mediaInfoLabel->setText(externalInfoLines({}, false).join(u'\n'));
    }
    if (m_mediaOpenButton != nullptr)
    {
        m_mediaOpenButton->setEnabled(true);
    }
    if (switchToMode)
    {
        setMode(Mode::Media);
    }
    startExternalInfoLoad();
}

void ViewerWindow::startExternalInfoLoad()
{
    struct ExternalInfoResult
    {
        quint64 generation = 0;
        QString path;
        QMap<QString, QString> properties;
    };
    const quint64 generation = m_loadGeneration;
    auto* watcher = new QFutureWatcher<ExternalInfoResult>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        const ExternalInfoResult result = watcher->result();
        watcher->deleteLater();
        if (generation != m_loadGeneration || result.path != m_path)
        {
            return; // superseded by a newer load()/navigation
        }
        if (m_mediaInfoLabel != nullptr)
        {
            m_mediaInfoLabel->setText(externalInfoLines(result.properties, true).join(u'\n'));
        }
    });
    watcher->setFuture(QtConcurrent::run([path = m_path, generation]() -> ExternalInfoResult {
        ExternalInfoResult result;
        result.generation = generation;
        result.path = path;
        result.properties = win::shellFileProperties(path);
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

bool ViewerWindow::tryShowPluginViewer(bool keepPluginPageOnFailure)
{
    if (m_pluginPage == nullptr || m_path.isEmpty())
    {
        return false;
    }
    WlxViewerState& state = wlxViewerState(this);
    if (state.pinned && pluginViewerActive())
    {
        return true; // ListLoadNext() already owns the plugin page
    }
    if (state.activating)
    {
        return false; // re-entry from setMode(Mode::Plugin)
    }
    win::PluginManager& manager = sharedPluginManager();
    (void)manager.ensurePluginsLoaded(win::PluginKind::Wlx, nullptr);
    if (manager.wlxHosts().empty())
    {
        return false; // no WLX plugin configured/loaded: behaviour unchanged
    }
    if (pluginViewerActive())
    {
        return true; // a plugin viewer is already embedded
    }

    closePluginViewer(); // defensive: at most one plugin viewer per window
    // Show the (still empty) plugin page first so the plugin creates
    // its child in a visible, sized parent window.
    const int previousMode = m_stack != nullptr ? m_stack->currentIndex() : -1;
    state.activating = true;
    const auto resetActivating = qScopeGuard([&state] { state.activating = false; });
    setMode(Mode::Plugin);
    void* const parentHwnd = reinterpret_cast<void*>(m_pluginPage->winId());
    win::WlxPluginHost* usedHost = nullptr;
    void* const childHwnd =
        manager.loadViewerWithPlugins(parentHwnd, m_path, true, &usedHost, nullptr, pluginViewerDarkMode());
    if (childHwnd == nullptr || !::IsWindow(static_cast<HWND>(childHwnd)))
    {
        if (childHwnd != nullptr)
        {
            manager.forgetViewer(childHwnd);
        }
        // Every host declined: restore the page that was current
        // (stub page for media, caller's fallback otherwise) unless the
        // user explicitly picked Mode::Plugin (keep the placeholder).
        state.host = nullptr;
        if (!keepPluginPageOnFailure && previousMode >= 0 && previousMode < static_cast<int>(Mode::Plugin))
        {
            setMode(static_cast<Mode>(previousMode));
        }
        return false;
    }
    m_pluginChildHwnd = childHwnd;
    state.host = usedHost;
    state.pinned = false;
    installPluginKeyFilter(this, childHwnd);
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
    updatePluginActions();
    return true;
}

bool ViewerWindow::pluginViewerActive() const
{
    // Const lookup: never create a side-table entry just to query state.
    const WlxViewerState* const state = findWlxViewerState(this);
    if (m_pluginChildHwnd == nullptr || state == nullptr || state->host == nullptr)
    {
        return false;
    }
    // A dead HWND means the plugin destroyed its own window behind our
    // back: drop the stale tracking record so no later closeViewer()/
    // unloadAll() hands the dead handle to ListCloseWindow.
    if (!::IsWindow(static_cast<HWND>(m_pluginChildHwnd)))
    {
        sharedPluginManager().forgetViewer(m_pluginChildHwnd);
        return false;
    }
    // Check the manager tracking map before touching the host pointer: a
    // manager unloadAll() closes viewers and frees hosts, so a stale host
    // pointer must never be dereferenced.
    if (!sharedPluginManager().openViewers().contains(m_pluginChildHwnd))
    {
        return false;
    }
    return true;
}

bool ViewerWindow::switchPluginViewerToFile(const QString& path)
{
    if (!pluginViewerActive() || m_pluginPage == nullptr || path.isEmpty())
    {
        return false;
    }
    // Never call ListLoadNext for a file the plugin's detect string
    // rejects: close it and let the normal load path pick a plugin/view.
    if (!wlxViewerState(this).host->matchesFile(path, win::lcp_wraptext))
    {
        return false;
    }
    // ListLoadNext(W) expects the same parent HWND ListLoad received.
    void* const parentHwnd = reinterpret_cast<void*>(m_pluginPage->winId());
    QString error;
    void* const child = wlxViewerState(this).host->loadNextViewer(parentHwnd, m_pluginChildHwnd, path, true, &error,
                                                                 pluginViewerDarkMode());
    // The host returns the existing child window only for LISTPLUGIN_OK;
    // nullptr means the plugin declined/failed and the caller falls back
    // to closing this viewer and loading through the manager.
    return child != nullptr && child == m_pluginChildHwnd;
}

void ViewerWindow::pluginFind(bool findNext)
{
    if (!pluginViewerActive())
    {
        return;
    }
    // Total Commander semantics: ListSearchDialog shows the plugin's own
    // search dialog (findNext=0 opens it, 1 repeats the last search).
    if (wlxViewerState(this).host->searchDialog(m_pluginChildHwnd, findNext ? 1 : 0) == win::LISTPLUGIN_OK)
    {
        return;
    }
    // Fallback for plugins without ListSearchDialog: use ListSearchText(W)
    // with a query prompted here (the previous query is reused for Find
    // Next).
    QString query = wlxViewerState(this).lastSearch;
    if (!findNext || query.isEmpty())
    {
        bool ok = false;
        query = QInputDialog::getText(this, tr("Find in plugin"), tr("Search for:"), QLineEdit::Normal,
                                      wlxViewerState(this).lastSearch, &ok);
        if (!ok || query.isEmpty())
        {
            return;
        }
        wlxViewerState(this).lastSearch = query;
    }
    QString error;
    const int result = wlxViewerState(this).host->searchText(m_pluginChildHwnd, query, win::lcs_findfirst, &error);
    if (result == win::LISTPLUGIN_ERROR && statusBar() != nullptr)
    {
        statusBar()->showMessage(
            error.isEmpty() ? tr("The plugin could not search this file.") : error, 5000);
    }
}

void ViewerWindow::pluginSendCommand(int command, int parameter)
{
    if (!pluginViewerActive())
    {
        return;
    }
    (void)wlxViewerState(this).host->sendCommand(m_pluginChildHwnd, command, parameter);
}

void ViewerWindow::pluginPrint()
{
    if (!pluginViewerActive() || m_path.isEmpty())
    {
        return;
    }
    const int result = wlxViewerState(this).host->print(m_pluginChildHwnd, m_path, QString{}, 0, nullptr);
    if (result == win::LISTPLUGIN_ERROR && statusBar() != nullptr)
    {
        statusBar()->showMessage(tr("The plugin could not print this file."), 5000);
    }
}

void ViewerWindow::notifyPluginViewer(int message, int wParam, int lParam)
{
    if (!pluginViewerActive())
    {
        return;
    }
    (void)wlxViewerState(this).host->notificationReceived(m_pluginChildHwnd, message, wParam, lParam);
}

void ViewerWindow::updatePluginActions()
{
    const bool pluginMode = m_stack != nullptr
        && static_cast<Mode>(m_stack->currentIndex()) == Mode::Plugin;
    const bool show = pluginMode && pluginViewerActive();
    for (QAction* action : std::as_const(wlxViewerState(this).actions))
    {
        if (action != nullptr)
        {
            action->setVisible(show);
            action->setEnabled(show);
        }
    }
}

void ViewerWindow::closePluginViewer()
{
    WlxViewerState& state = wlxViewerState(this);
    removePluginKeyFilter(&state);
    if (m_pluginChildHwnd != nullptr)
    {
        win::PluginManager& manager = sharedPluginManager();
        const bool tracked = manager.openViewers().contains(m_pluginChildHwnd);
        const bool alive = ::IsWindow(static_cast<HWND>(m_pluginChildHwnd)) != FALSE;
        if (!alive)
        {
            // A dead handle means the plugin already destroyed its own
            // window (e.g. a WM_CLOSE handled inside the plugin): never
            // call ListCloseWindow with a stale HWND, just drop the
            // manager's tracking entry and our own state.
            manager.forgetViewer(m_pluginChildHwnd);
        }
        else if (tracked)
        {
            // ListCloseWindow on the owning host, while the container and
            // its parent window still exist. closeViewer() drops the handle
            // from the manager before calling the plugin, so the viewer is
            // never closed twice. The shared manager (and its loaded plugin
            // DLLs) deliberately stays loaded for other windows.
            manager.closeViewer(m_pluginChildHwnd);
        }
        else if (state.host != nullptr)
        {
            // Not tracked (e.g. the manager unloaded its host already):
            // only close through the host if it is still loaded, to avoid
            // dereferencing a freed plugin object.
            bool hostLoaded = false;
            for (const std::unique_ptr<win::WlxPluginHost>& host : manager.wlxHosts())
            {
                if (host.get() == state.host)
                {
                    hostLoaded = true;
                    break;
                }
            }
            if (hostLoaded)
            {
                state.host->closeViewer(m_pluginChildHwnd);
            }
        }
        m_pluginChildHwnd = nullptr;
    }
    state.host = nullptr;
    state.pinned = false;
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
    updatePluginActions();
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
    const bool keepPluginView = wlxViewerState(this).pinned && pluginViewerActive();
    if (!result.ok)
    {
        if (m_imageService != nullptr)
        {
            m_imageService->setAdaptiveBudgetForImage({}); // back to the configured limit
        }
        m_imageError = tr("Could not decode this image (unsupported format or missing codec):\n%1")
                           .arg(QDir::toNativeSeparators(m_path));
        if (keepPluginView)
        {
            // A ListLoadNext() plugin window stays visible; the built-in
            // pages were refreshed/cleared underneath.
            wlxViewerState(this).pinned = false;
            setMode(Mode::Plugin);
            return;
        }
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

    // Adapt the decode-cache budget to a few frames of this image; the
    // decoded pixel size is the cache cost basis and viewer/cacheMb stays
    // the upper limit. Animated files decode frames separately, so frame 0
    // (result.image) remains the representative cached frame.
    if (m_imageService != nullptr && result.image.size().isValid())
    {
        m_imageService->setAdaptiveBudgetForImage(result.image.size());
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
    if (keepPluginView)
    {
        wlxViewerState(this).pinned = false;
        setMode(Mode::Plugin);
    }
    else
    {
        setMode(Mode::Image);
    }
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
    switchToPath(path, m_navigationPaths.indexOf(path));
}

void ViewerWindow::switchToPath(const QString& path, int navigationIndex)
{
    hideFindBar();
    resetFindState();
    m_currentFrame = 0;
    if (pluginViewerActive() && switchPluginViewerToFile(path))
    {
        // ListLoadNext(W) reused the plugin window: keep the Plugin page
        // visible and refresh the built-in pages for the new file in the
        // background.
        wlxViewerState(this).pinned = true;
        m_path = path;
        m_navigationIndex = navigationIndex;
        setWindowTitle(QDir::toNativeSeparators(m_path));
        loadContent();
        return;
    }
    if (m_pluginChildHwnd != nullptr || wlxViewerState(this).host != nullptr)
    {
        // Detect mismatch, no ListLoadNext export, or ListLoadNext()
        // failed: close the old viewer and load the new file normally (the
        // manager tries plugins again, and the built-in viewer takes over
        // if none claims the file). Never leave an empty Plugin page.
        wlxViewerState(this).pinned = false;
        closePluginViewer();
    }
    m_path = path;
    m_navigationIndex = navigationIndex;
    setWindowTitle(QDir::toNativeSeparators(m_path));
    load();
}

void ViewerWindow::openForEditing()
{
    m_editMode = true;
    setMode(Mode::Text);
    // Called after the async load already landed (tests, future callers):
    // re-apply editability from the remembered load classification. The
    // F4 path calls this synchronously after construction, before the
    // load callback can run, so this is a no-op there.
    if (m_textLoaded && m_text != nullptr)
    {
        m_textEditable = !m_loadIsPdf && !m_loadTruncated && m_loadContentSize <= maxTextBytes;
        m_text->setReadOnly(!m_textEditable);
        refreshSaveState();
    }
    if (m_hexEditor != nullptr)
    {
        m_hexEditor->setReadOnly(m_loadTruncated);
    }
    refreshImageEditState();
    if (m_text != nullptr)
    {
        m_text->setFocus(Qt::OtherFocusReason);
    }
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
    switchToPath(m_navigationPaths.at(index), index);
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
    // Manual Plugin selection: if no plugin viewer is embedded yet, try to
    // start one now (detect-matching hosts for files, also catch-all hosts
    // for folders). On failure the Plugin page stays visible with its
    // placeholder text. The activating flag prevents tryShowPluginViewer()
    // -> setMode(Mode::Plugin) recursion.
    if (mode == Mode::Plugin && !pluginViewerActive() && !wlxViewerState(this).activating)
    {
        (void)tryShowPluginViewer(true);
    }
    // Leaving the Plugin page closes the embedded WLX viewer (ListCloseWindow
    // via the manager) before the page is hidden. Programmatic page switches
    // during a ListLoadNext() refresh never call setMode(non-Plugin).
    if (mode != Mode::Plugin && m_stack != nullptr
        && m_stack->currentIndex() == static_cast<int>(Mode::Plugin) && m_pluginChildHwnd != nullptr)
    {
        wlxViewerState(this).pinned = false;
        closePluginViewer();
    }
    m_stack->setCurrentIndex(static_cast<int>(mode));
    applyImageActionVisibility();
    updatePluginActions();
    if (m_lineNumbersAction != nullptr)
    {
        m_lineNumbersAction->setVisible(mode == Mode::Text);
    }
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
    hideFindBar();
    resetFindState();
}

void ViewerWindow::showFindBar(bool hex)
{
    if (m_findBar == nullptr || m_findBarAction == nullptr)
    {
        return;
    }
    m_findBarAction->setVisible(true);
    if (hex)
    {
        clearFindHighlights();
        m_findBar->showForMode(ViewerFindBar::Kind::Hex);
        return;
    }
    if (m_text == nullptr)
    {
        return;
    }
    const QTextCursor cursor = m_text->textCursor();
    QString initial;
    if (cursor.hasSelection())
    {
        const QString selected = cursor.selectedText();
        if (!selected.isEmpty() && !selected.contains(QChar(u'\n')) && !selected.contains(QChar(u'\r'))
            && !selected.contains(QChar(QChar::ParagraphSeparator))
            && !selected.contains(QChar(QChar::LineSeparator)))
        {
            initial = selected;
        }
    }
    if (initial.isNull())
    {
        m_findBar->showForMode(ViewerFindBar::Kind::Text);
    }
    else
    {
        m_findBar->showForMode(ViewerFindBar::Kind::Text, initial);
    }
    if (m_findDebounce != nullptr)
    {
        m_findDebounce->stop();
    }
    updateTextFindHighlights();
}

void ViewerWindow::hideFindBar()
{
    clearFindHighlights();
    const bool wasActive = (m_findBarAction != nullptr && m_findBarAction->isVisible())
        || (m_findBar != nullptr && m_findBar->isVisible());
    if (m_findBar != nullptr)
    {
        m_findBar->hideBar();
    }
    if (m_findBarAction != nullptr)
    {
        m_findBarAction->setVisible(false);
    }
    if (!wasActive || m_stack == nullptr)
    {
        return;
    }
    QWidget* current = m_stack->currentWidget();
    if (current == m_text && m_text != nullptr)
    {
        m_text->setFocus(Qt::OtherFocusReason);
    }
    else if (current == m_hexEditor && m_hexEditor != nullptr)
    {
        m_hexEditor->setFocus(Qt::OtherFocusReason);
    }
    else if (current != nullptr)
    {
        current->setFocus(Qt::OtherFocusReason);
    }
}

void ViewerWindow::resetFindState()
{
    if (m_findDebounce != nullptr)
    {
        m_findDebounce->stop();
    }
    if (m_text != nullptr)
    {
        m_text->clearSearchHighlights();
        m_text->clearSymbolHighlights();
    }
    if (m_findBar != nullptr)
    {
        m_findBar->hideBar();
        m_findBar->setStatus(QString());
    }
    if (m_findBarAction != nullptr)
    {
        m_findBarAction->setVisible(false);
    }
}

void ViewerWindow::clearFindHighlights()
{
    if (m_findDebounce != nullptr)
    {
        m_findDebounce->stop();
    }
    if (m_text != nullptr)
    {
        m_text->clearSearchHighlights();
    }
}

void ViewerWindow::updateTextFindHighlights()
{
    if (m_text == nullptr || m_findBar == nullptr)
    {
        return;
    }
    if (!m_findBar->isVisible() || m_findBar->kind() != ViewerFindBar::Kind::Text)
    {
        return;
    }
    const QString query = m_findBar->query();
    if (query.isEmpty())
    {
        m_text->clearSearchHighlights();
        m_findBar->setStatus(QString());
        return;
    }
    bool truncated = false;
    const QList<QTextCursor> matches = collectTextMatches(m_text, query, &truncated);
    const int count = static_cast<int>(matches.size());
    if (count == 0)
    {
        m_text->clearSearchHighlights();
        m_findBar->setStatus(tr("Not found"), true);
        return;
    }
    const QTextCursor cursor = m_text->textCursor();
    QTextCursor currentMatch;
    if (cursor.hasSelection() && cursorRangeVisible(m_text->document(), cursor))
    {
        for (const QTextCursor& match : matches)
        {
            if (match.selectionStart() == cursor.selectionStart()
                && match.selectionEnd() == cursor.selectionEnd())
            {
                currentMatch = match;
                break;
            }
        }
    }
    m_text->setSearchHighlights(matches, currentMatch);
    m_findBar->setStatus(truncated ? tr("%1+ matches").arg(count) : tr("%1 matches").arg(count));
}

void ViewerWindow::findTextNext(bool backwards)
{
    if (m_text == nullptr || m_findBar == nullptr)
    {
        return;
    }
    if (m_findBar->kind() != ViewerFindBar::Kind::Text)
    {
        return;
    }
    const QString query = m_findBar->query();
    if (query.isEmpty())
    {
        m_text->clearSearchHighlights();
        m_findBar->setStatus(QString());
        return;
    }
    bool truncated = false;
    const QList<QTextCursor> matches = collectTextMatches(m_text, query, &truncated);
    const int count = static_cast<int>(matches.size());
    if (count == 0)
    {
        m_text->clearSearchHighlights();
        m_findBar->setStatus(tr("Not found"), true);
        return;
    }
    const QTextCursor cursor = m_text->textCursor();
    int currentIndex = -1;
    if (cursor.hasSelection() && cursorRangeVisible(m_text->document(), cursor))
    {
        for (int i = 0; i < count; ++i)
        {
            const QTextCursor& match = matches.at(i);
            if (match.selectionStart() == cursor.selectionStart()
                && match.selectionEnd() == cursor.selectionEnd())
            {
                currentIndex = i;
                break;
            }
        }
    }
    int target = -1;
    if (currentIndex >= 0)
    {
        target = backwards ? (currentIndex + count - 1) % count : (currentIndex + 1) % count;
    }
    else if (!backwards)
    {
        const int origin = cursor.hasSelection() ? cursor.selectionEnd() : cursor.position();
        for (int i = 0; i < count; ++i)
        {
            if (matches.at(i).selectionStart() >= origin)
            {
                target = i;
                break;
            }
        }
        if (target < 0)
        {
            target = 0;
        }
    }
    else
    {
        const int origin = cursor.hasSelection() ? cursor.selectionStart() : cursor.position();
        for (int i = count - 1; i >= 0; --i)
        {
            if (matches.at(i).selectionEnd() <= origin)
            {
                target = i;
                break;
            }
        }
        if (target < 0)
        {
            target = count - 1;
        }
    }
    const int start = matches.at(target).selectionStart();
    const int length = matches.at(target).selectionEnd() - start;
    m_findNavigation = true;
    m_text->selectAndReveal(start, length);
    m_findNavigation = false;
    m_text->setSearchHighlights(matches, matches.at(target));
    if (truncated)
    {
        m_findBar->setStatus(tr("%1 of %2+ matches").arg(target + 1).arg(count));
    }
    else
    {
        m_findBar->setStatus(tr("%1 of %2").arg(target + 1).arg(count));
    }
}

void ViewerWindow::findHexNext(bool backwards)
{
    if (m_findBar == nullptr || m_hexEditor == nullptr)
    {
        return;
    }
    QByteArray pattern;
    QString error;
    if (!m_findBar->encodeHexPattern(&pattern, &error))
    {
        m_findBar->setStatus(error, true);
        return;
    }
    if (pattern.isEmpty())
    {
        m_findBar->setStatus(tr("Not found"), true);
        return;
    }
    if (!m_hexEditor->findNext(pattern, backwards))
    {
        m_findBar->setStatus(tr("Not found"), true);
        return;
    }
    const qint64 offset = m_hexEditor->hasSelection() ? m_hexEditor->selectionBegin()
                                                       : m_hexEditor->cursorOffset();
    const QString hex = QString::number(static_cast<qulonglong>(offset), 16).toUpper();
    m_findBar->setStatus(tr("Found at 0x%1").arg(hex));
}

bool ViewerWindow::isTextModified() const
{
    return m_text != nullptr && m_textEditable && m_text->toPlainText() != m_savedText;
}

void ViewerWindow::refreshSaveState()
{
    const bool hexModified = m_hexEditor != nullptr && m_hexEditor->isModified() && !m_hexEditor->isReadOnly();
    const bool modified = m_editMode && (hexModified || isTextModified() || m_imageModified);
    if (m_saveButton != nullptr)
    {
        m_saveButton->setEnabled(modified);
    }
    setWindowTitle(modified ? QStringLiteral("*") + QDir::toNativeSeparators(m_path)
                            : QDir::toNativeSeparators(m_path));
}

void ViewerWindow::applyTextWordWrap(bool wrap)
{
    if (m_text == nullptr)
    {
        return;
    }
    m_text->setLineWrapMode(wrap ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
}

void ViewerWindow::applyTextMargins(int pixels)
{
    if (m_text == nullptr || m_text->document() == nullptr)
    {
        return;
    }
    // Document margin is the content margin inside the viewport; the
    // widget's built-in default is kept when the setting is unset or 0.
    const qreal margin = pixels > 0 ? static_cast<qreal>(pixels) : m_defaultTextMargin;
    m_text->document()->setDocumentMargin(margin);
    for (auto* editor : m_peSectionEditors)
    {
        editor->document()->setDocumentMargin(margin);
    }
    m_infoEditor->document()->setDocumentMargin(margin);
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
    if (m_imageView != nullptr)
    {
        m_imageView->setTransformsEnabled(m_editMode);
    }
    for (QAction* action : m_imageTransformActions)
    {
        action->setEnabled(hasImage && m_editMode);
    }
    for (QAction* action : m_imageViewActions)
    {
        action->setEnabled(hasImage);
    }
    if (m_saveImageAction != nullptr)
    {
        m_saveImageAction->setEnabled(hasImage && m_imageModified && m_editMode);
    }
    applyImageActionVisibility();
}

void ViewerWindow::applyImageActionVisibility()
{
    const bool imageMode = m_stack != nullptr
        && static_cast<Mode>(m_stack->currentIndex()) == Mode::Image;
    for (QAction* action : m_imageTransformActions)
    {
        if (action != nullptr)
        {
            action->setVisible(imageMode);
        }
    }
    for (QAction* action : m_imageViewActions)
    {
        if (action != nullptr)
        {
            action->setVisible(imageMode);
        }
    }
    if (m_saveImageAction != nullptr)
    {
        m_saveImageAction->setVisible(imageMode);
    }
}

void ViewerWindow::transformImage(int kind)
{
    if (!m_editMode || m_imageView == nullptr || !m_imageView->hasImage())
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
    if (!m_editMode)
    {
        return tr("Editing is disabled in the viewer. Open the file with F4 to edit.");
    }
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
    if (!m_editMode)
    {
        return true; // view mode never writes (single save funnel)
    }
    const bool hexModified = m_hexEditor != nullptr && m_hexEditor->isModified() && !m_hexEditor->isReadOnly();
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
    if (m_editMode
        && ((m_hexEditor != nullptr && m_hexEditor->isModified() && !m_hexEditor->isReadOnly())
            || isTextModified() || m_imageModified))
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
    if (event->isAccepted())
    {
        emit closedByUser();
    }
}

} // namespace fc
