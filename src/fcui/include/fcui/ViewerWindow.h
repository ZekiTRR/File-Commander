#pragma once

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QMainWindow>
#include <QMap>
#include <QPair>
#include <QString>

#include <optional>

class QAction;
class QCloseEvent;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QShortcut;
class QStackedWidget;
class QTabWidget;
class QTimer;
class QVBoxLayout;

namespace fc {

class HexEditorView;
class ImageDecodeService;
class ImageViewerWidget;
class ViewerFindBar;
class ViewerSyntax;
class ViewerTextEdit;
struct ImageDecodeResult;

// Internal viewer for text, hex, images and PE details (with file info
// on the PE page's final "Info" sub-tab). PDFs and audio/video files
// are not rendered/played by the built-in viewer: no C++/WinRT, Qt
// Multimedia or IPreviewHandler hosting exists in this build. A WLX
// plugin whose detect string matches is preferred (Plugin page) for any
// file; PDFs/media/binary files also fall back to any matching WLX
// plugin, and directories are offered to folder-capable WLX plugins.
// Failing that they land on an honest metadata stub page with an
// "Open externally" button, raw bytes still available on Text/Hex.
// Fully loaded text files open editable (encoding and CRLF style
// round-trip on save); truncated views stay read-only. Files are read
// (and analysed for the PE page) asynchronously on a worker; nothing
// blocks the UI thread.
class ViewerWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit ViewerWindow(const QString& path, QWidget* parent = nullptr);
    // Closes any WLX plugin viewer (ListCloseWindow) while the plugin
    // container and its parent still exist; see closePluginViewer().
    ~ViewerWindow() override;

    // Extension-based image classification (also used by MainWindow to
    // build folder navigation lists). Content-sniffed images are
    // attempted too, but only these extensions open straight in Image
    // mode on failure.
    [[nodiscard]] static bool isImagePath(const QString& path);

    // Extension-based classification for the Media stub page (also used
    // by PreviewPane, which does not sniff content). There is
    // deliberately no dedicated PDF viewer: PDFs open as raw bytes on
    // the Text/Hex pages (read-only), or in a WLX plugin when one is
    // configured.
    [[nodiscard]] static bool isVideoPath(const QString& path);
    [[nodiscard]] static bool isAudioPath(const QString& path);

    // Folder navigation context for image files (panel display order).
    // index is the position of the currently shown file (-1 = none).
    void setNavigationContext(const QStringList& imagePaths, int index);
    // Switches the viewer to another file (quick-view follow). Ignored
    // while the image has unsaved preview transforms.
    void setPath(const QString& path);
    // F4 Edit entry point: switch to the text page and focus the editor
    // (text files are loaded editable; other content stays read-only and
    // the mode chosen by content classification wins after load).
    void openForEditing();

public slots:
    void navigateNext();
    void navigatePrevious();

signals:
    // Emitted after closeEvent accepted the close (the embedded quick view
    // uses it to restore the panes it replaced).
    void closedByUser();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    // Enum values double as QStackedWidget indexes; keep them in sync with
    // the order pages are added to m_stack in the constructor.
    enum class Mode
    {
        Text = 0,
        Hex = 1,
        Image = 2,
        Pe = 3,
        Media = 4,
        Plugin = 5,
    };

    void load();
    // Reads and populates the built-in pages without touching an embedded
    // WLX viewer (used after ListLoadNext() reused the plugin window).
    void loadContent();
    // Switches to another file while a WLX viewer is embedded: reuses the
    // plugin window through ListLoadNext() when the plugin's detect string
    // accepts the file, otherwise closes it and falls back to load().
    void switchToPath(const QString& path, int navigationIndex);
    void applyContent(const QByteArray& content, const QList<QPair<QString, QString>>& peSections,
                      const QString& infoReport, bool analysisSkipped);
    // Image pipeline: async decode via ImageDecodeService (off the UI
    // thread), then display + info update in onImageDecoded().
    void startImageDecode(bool keepViewState);
    void onImageDecoded(const ImageDecodeResult& result, const QByteArray& fallbackContent, bool fallbackIsPdf,
                        bool fallbackTruncated);
    void updateImageInfo(const ImageDecodeResult& result);
    // Populates the Text/Hex pages; with switchToMode=false it leaves
    // the current stacked page alone (the Media stub page populates the
    // raw views this way so they stay one combo-click away).
    void applyTextOrHex(const QByteArray& content, bool isPdf, bool truncated, bool switchToMode = true);
    // Media stub page: immediate QFileInfo lines, then an async
    // shell-metadata refresh (startExternalInfoLoad) fills in the rest.
    // switchToMode=false refreshes the page without changing the stacked
    // page (used while an embedded plugin viewer stays visible).
    void showMediaPage(bool switchToMode = true);
    void startExternalInfoLoad();
    void openExternally();
    // WLX (Total Commander lister plugins): offered a shared, lazily
    // loaded fc::win::PluginManager. A plugin whose detect string claims
    // the file gets priority over Text/Hex/Image/Media; PDFs, media, and
    // binary/image files no decoder accepted keep the plugin as a
    // fallback. Directories are offered to detect-matching hosts and to
    // catch-all hosts (e.g. VisualSpace). Returns false when no WLX
    // plugin is loaded or every host declines the file. With
    // keepPluginPageOnFailure=true (manual Mode::Plugin selection) a
    // failed attempt leaves the Plugin page with its placeholder instead
    // of restoring the previous page.
    bool tryShowPluginViewer(bool keepPluginPageOnFailure = false);
    // Closes the open plugin viewer (PluginManager::closeViewer), removes
    // the native key filter and only then deletes its window container.
    // Drops stale manager tracking when the plugin already destroyed its
    // own window. Idempotent; safe before the first load.
    void closePluginViewer();
    // True when an embedded WLX viewer is alive and still tracked by the
    // shared manager. Forgets dead HWNDs from the manager tracking map.
    [[nodiscard]] bool pluginViewerActive() const;
    // Asks the active plugin host to show `path` in the existing child
    // window via ListLoadNext(W). Returns false when the plugin's detect
    // string does not match or the plugin declined/failed.
    [[nodiscard]] bool switchPluginViewerToFile(const QString& path);
    // WLX commands: search dialog / text search, ListSendCommand (copy,
    // select all, new params), ListPrint and ListNotificationReceived.
    void pluginFind(bool findNext);
    void pluginSendCommand(int command, int parameter = 0);
    void pluginPrint();
    void notifyPluginViewer(int message, int wParam, int lParam = 0);
    void updatePluginActions();
    // Shared line layout for the Media stub page: shellLoaded=false
    // shows the immediate QFileInfo lines plus a loading note; true
    // adds the shell media properties.
    [[nodiscard]] QStringList externalInfoLines(const QMap<QString, QString>& properties,
                                                  bool shellLoaded) const;
    void saveImageAs();
    void setSlideshow(bool enabled);
    void toggleFullscreen(bool enabled);
    void prefetchNeighbors();
    void navigateToIndex(int index);
    [[nodiscard]] bool confirmDiscardChanges();
    // Fills the PE tabs lazily (skipped at load time for images/PDFs so
    // hashing never gates the first paint).
    void ensurePeAnalysis();
    // Fills the PE sub-tab editors from titled sections (in the order
    // returned by peReportSections(), matched by title; missing sections
    // stay empty) and the final Info sub-tab from infoReport.
    void applyPeSections(const QList<QPair<QString, QString>>& peSections, const QString& infoReport);
    void setMode(Mode mode);
    // Warns, creates a .bak backup, then asks the editor to save.
    // Returns true when the buffer matches the file afterwards.
    bool saveWithConfirmation();
    [[nodiscard]] bool isTextModified() const;
    // Encodes the text buffer with the detected source encoding; writes
    // the file. Returns an error string on failure.
    [[nodiscard]] std::optional<QString> saveTextBuffer();
    void refreshSaveState();
    // Total Commander [Lister] ports for the Text page: Wrap and the
    // Left/Right/Top/BottomMargin block (one shared pixel value).
    void applyTextWordWrap(bool wrap);
    void applyTextMargins(int pixels);
    // Image editing: kind 0=rotate CW, 1=rotate CCW, 2=flip horizontal,
    // 3=flip vertical. saveImageBuffer returns an error string on failure.
    void transformImage(int kind);
    [[nodiscard]] std::optional<QString> saveImageBuffer();
    void refreshImageEditState();
    // Shows/hides the image-only toolbar actions according to the current
    // stacked page (Image mode only). Enabled state stays in refreshImageEditState().
    void applyImageActionVisibility();
    // Find bar integration (Text and Hex pages). The bar lives in the
    // viewer toolbar and is shown only on demand (Ctrl+F in the active editor).
    void showFindBar(bool hex);
    void hideFindBar();
    void resetFindState();
    void clearFindHighlights();
    void findTextNext(bool backwards);
    void findHexNext(bool backwards);
    void updateTextFindHighlights();
    enum class TextEncoding
    {
        Utf8,
        Utf8Bom,
        Utf16LeBom,
        Utf16BeBom,
        Local8Bit,
    };

    QString m_path;
    QStackedWidget* m_stack = nullptr;
    ViewerTextEdit* m_text = nullptr;
    ViewerSyntax* m_syntax = nullptr;
    HexEditorView* m_hexEditor = nullptr;
    ViewerFindBar* m_findBar = nullptr;
    QAction* m_findBarAction = nullptr;
    QAction* m_lineNumbersAction = nullptr;
    QTimer* m_findDebounce = nullptr;
    bool m_findNavigation = false;
    QWidget* m_imagePage = nullptr; // container holding m_imageView + info label
    ImageViewerWidget* m_imageView = nullptr;
    ImageDecodeService* m_imageService = nullptr;
    QLabel* m_imageInfoLabel = nullptr;
    QWidget* m_pePage = nullptr;
    QWidget* m_mediaPage = nullptr; // metadata stub: info label + Open externally
    QLabel* m_mediaInfoLabel = nullptr;
    QPushButton* m_mediaOpenButton = nullptr;
    QWidget* m_pluginPage = nullptr; // WLX plugin child window container host
    QVBoxLayout* m_pluginPageLayout = nullptr;
    QWidget* m_pluginContainer = nullptr; // createWindowContainer() around m_pluginChildHwnd
    QLabel* m_pluginPlaceholderLabel = nullptr; // shown while no plugin viewer is embedded
    void* m_pluginChildHwnd = nullptr;    // HWND from PluginManager::loadViewerWithPlugins()
    QTabWidget* m_peTabs = nullptr;
    QList<QPlainTextEdit*> m_peSectionEditors;
    QPlainTextEdit* m_infoEditor = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QPushButton* m_saveButton = nullptr;
    QString m_imageError; // shown on the Image page when decoding failed
    QStringList m_navigationPaths;
    int m_navigationIndex = -1;
    int m_currentFrame = 0;
    int m_frameCount = 1;
    quint64 m_loadGeneration = 0;
    bool m_peAnalysisDone = false;
    QTimer* m_slideshowTimer = nullptr;
    QAction* m_slideshowAction = nullptr;
    QAction* m_saveAsImageAction = nullptr;
    QList<QAction*> m_imageViewActions;
    QList<QShortcut*> m_navigationShortcuts;
    bool m_fullscreen = false;
    // Content fallback for a deferred image-decode failure (the
    // Text/Hex decision needs the bytes applyContent was called with).
    QByteArray m_pendingContent;
    bool m_pendingIsPdf = false;
    bool m_pendingTruncated = false;
    bool m_imageKeepViewState = false;
    TextEncoding m_textEncoding = TextEncoding::Utf8;
    QString m_savedText; // text buffer as loaded/last saved
    // Edit mode (F4) vs view mode (F3/Ctrl+Q): only edit mode may modify
    // the file (text buffer editable, hex writable, image transforms
    // enabled). Set once by openForEditing() before the async load lands.
    bool m_editMode = false;
    bool m_textEditable = false;
    // Last load's classification, remembered so openForEditing() called
    // after the async load landed can re-apply editability correctly.
    bool m_textLoaded = false;
    bool m_loadTruncated = false;
    bool m_loadIsPdf = false;
    qsizetype m_loadContentSize = 0;
    bool m_textCrLf = false;
    bool m_imageModified = false;
    QAction* m_saveImageAction = nullptr;
    QList<QAction*> m_imageTransformActions;
    // Document margin the text view had before any viewer/marginsPx
    // override (restored when the setting is unset or 0).
    qreal m_defaultTextMargin = 0.0;
};

} // namespace fc
