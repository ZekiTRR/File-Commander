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
struct ImageDecodeResult;

// Internal viewer for text, hex, images and PE details (with file info
// on the PE page's final "Info" sub-tab). PDFs and audio/video files
// are not rendered/played by the built-in viewer: no C++/WinRT, Qt
// Multimedia or IPreviewHandler hosting exists in this build. A
// configured WLX plugin is tried first for those files (Plugin page);
// failing that they land on an honest metadata stub page with an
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

    // Extension-based classification for the PDF/Media stub pages (also
    // used by PreviewPane, which does not sniff content). Internal PDF
    // detection additionally accepts the "%PDF-" magic, so misnamed
    // PDFs still land on the PDF page in the viewer itself.
    [[nodiscard]] static bool isPdfPath(const QString& path);
    [[nodiscard]] static bool isVideoPath(const QString& path);
    [[nodiscard]] static bool isAudioPath(const QString& path);

    // Page count from the shell property System.Document.PageCount --
    // fcwin::shellFileProperties() has no page-count key, and this
    // change does not touch fcwin, so the (small) COM read lives here:
    // MTA-initialised per call, safe from worker threads. Returns
    // nullopt when the shell does not report a count (common for PDFs
    // without an installed property handler).
    [[nodiscard]] static std::optional<int> documentPageCountFromShell(const QString& path);

    // Folder navigation context for image files (panel display order).
    // index is the position of the currently shown file (-1 = none).
    void setNavigationContext(const QStringList& imagePaths, int index);
    // Switches the viewer to another file (quick-view follow). Ignored
    // while the image has unsaved preview transforms.
    void setPath(const QString& path);

public slots:
    void navigateNext();
    void navigatePrevious();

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
        Pdf = 4,
        Media = 5,
        Plugin = 6,
    };

    void load();
    void applyContent(const QByteArray& content, const QList<QPair<QString, QString>>& peSections,
                      const QString& infoReport, bool analysisSkipped);
    // Image pipeline: async decode via ImageDecodeService (off the UI
    // thread), then display + info update in onImageDecoded().
    void startImageDecode(bool keepViewState);
    void onImageDecoded(const ImageDecodeResult& result, const QByteArray& fallbackContent, bool fallbackIsPdf,
                        bool fallbackTruncated);
    void updateImageInfo(const ImageDecodeResult& result);
    // Populates the Text/Hex pages; with switchToMode=false it leaves
    // the current stacked page alone (PDF/Media stub pages populate the
    // raw views this way so they stay one combo-click away).
    void applyTextOrHex(const QByteArray& content, bool isPdf, bool truncated, bool switchToMode = true);
    // PDF/Media stub pages: immediate QFileInfo lines, then an async
    // shell-metadata refresh (startExternalInfoLoad) fills in the rest.
    void showPdfPage();
    void showMediaPage();
    void startExternalInfoLoad(bool isPdf);
    void openExternally();
    // WLX (Total Commander lister plugins): offered a shared, lazily
    // loaded fc::win::PluginManager only as a fallback for files the
    // built-in viewer handles poorly (PDF/media stub pages, and binary
    // files no image decoder accepted) -- plain text (editable!) and
    // successfully decoded images always stay built-in, so a plugin
    // cannot hijack them. Returns false (previous behaviour unchanged)
    // when no WLX plugin is loaded or every host declines the file.
    bool tryShowPluginViewer();
    // Closes the open plugin viewer (PluginManager::closeViewer) and
    // only then deletes its window container. Idempotent; safe before
    // the first load (touches the shared manager only when a viewer
    // is actually open).
    void closePluginViewer();
    // Shared line layout for the stub pages: shellLoaded=false shows
    // the immediate QFileInfo lines plus a loading note; true adds the
    // shell properties (and, for PDFs, the page count when reported).
    [[nodiscard]] QStringList externalInfoLines(bool isPdf, const QMap<QString, QString>& properties,
                                                  const std::optional<int>& pageCount, bool shellLoaded) const;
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
    // Image editing: kind 0=rotate CW, 1=rotate CCW, 2=flip horizontal,
    // 3=flip vertical. saveImageBuffer returns an error string on failure.
    void transformImage(int kind);
    [[nodiscard]] std::optional<QString> saveImageBuffer();
    void refreshImageEditState();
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
    QPlainTextEdit* m_text = nullptr;
    HexEditorView* m_hexEditor = nullptr;
    QWidget* m_imagePage = nullptr; // container holding m_imageView + info label
    ImageViewerWidget* m_imageView = nullptr;
    ImageDecodeService* m_imageService = nullptr;
    QLabel* m_imageInfoLabel = nullptr;
    QWidget* m_pePage = nullptr;
    QWidget* m_pdfPage = nullptr;   // metadata stub: info label + Open externally
    QLabel* m_pdfInfoLabel = nullptr;
    QPushButton* m_pdfOpenButton = nullptr;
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
    bool m_textEditable = false;
    bool m_textCrLf = false;
    bool m_imageModified = false;
    QAction* m_saveImageAction = nullptr;
    QList<QAction*> m_imageTransformActions;
};

} // namespace fc
