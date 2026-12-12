#pragma once

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QMainWindow>
#include <QPair>
#include <QString>

class QCloseEvent;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTabWidget;

namespace fc {

class HexEditorView;

// Internal viewer for text, hex, images and PE details (with file info on
// the PE page's final "Info" sub-tab). Files are read (and analysed for the
// PE page) asynchronously on a worker; nothing blocks the UI thread.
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

    QString m_path;
    QStackedWidget* m_stack = nullptr;
    QPlainTextEdit* m_text = nullptr;
    HexEditorView* m_hexEditor = nullptr;
    QWidget* m_imagePage = nullptr;
    QWidget* m_pePage = nullptr;
    QTabWidget* m_peTabs = nullptr;
    QList<QPlainTextEdit*> m_peSectionEditors;
    QPlainTextEdit* m_infoEditor = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QPushButton* m_saveButton = nullptr;
    QImage m_imageData;
    QString m_imageError; // shown on the Image page when decoding failed
};

} // namespace fc
