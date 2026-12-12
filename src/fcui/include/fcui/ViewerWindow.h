#pragma once

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QMainWindow>
#include <QPair>
#include <QString>

#include <optional>

class QAction;
class QCloseEvent;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTabWidget;

namespace fc {

class HexEditorView;

// Internal viewer for text, hex, images, PE details (with file info on
// the PE page's final "Info" sub-tab) and PDFs (delegated to the external
// previewer, e.g. qlite/QuickLook; the raw bytes stay reachable via the
// Text/Hex pages). Fully loaded text files open editable (encoding and
// CRLF style round-trip on save); truncated views stay read-only. Files
// are read (and analysed for the PE page) asynchronously on a worker;
// nothing blocks the UI thread.
class ViewerWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit ViewerWindow(const QString& path, QWidget* parent = nullptr);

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
    };

    void load();
    void applyContent(const QByteArray& content, const QList<QPair<QString, QString>>& peSections,
                      const QString& infoReport);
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
    // PDF page: explains the external-preview delegation and, when a
    // previewer is configured/available, switches the running external
    // preview to this file (a no-op when nothing is previewing).
    // enterPdfMode() also selects the Pdf page;
    // openPdfInExternalPreviewer() is the page button's show/preview
    // action and updates the page status label.
    void enterPdfMode();
    void openPdfInExternalPreviewer();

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
    QWidget* m_imagePage = nullptr;
    QWidget* m_pdfPage = nullptr;
    QLabel* m_pdfStatusLabel = nullptr;
    QWidget* m_pePage = nullptr;
    QTabWidget* m_peTabs = nullptr;
    QList<QPlainTextEdit*> m_peSectionEditors;
    QPlainTextEdit* m_infoEditor = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QPushButton* m_saveButton = nullptr;
    QImage m_imageData;
    QString m_imageError; // shown on the Image page when decoding failed
    TextEncoding m_textEncoding = TextEncoding::Utf8;
    QString m_savedText; // text buffer as loaded/last saved
    bool m_textEditable = false;
    bool m_textCrLf = false;
    bool m_imageModified = false;
    QAction* m_saveImageAction = nullptr;
    QList<QAction*> m_imageTransformActions;
};

} // namespace fc
