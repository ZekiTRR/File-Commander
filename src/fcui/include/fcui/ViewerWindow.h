#pragma once

#include <QByteArray>
#include <QImage>
#include <QMainWindow>
#include <QString>

class QCloseEvent;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;

namespace fc {

class HexEditorView;

// Internal viewer for text, hex, images, PE details and file info. Files are
// read (and analysed for the PE/Info pages) asynchronously on a worker;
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
        Info = 4,
    };

    void load();
    void applyContent(const QByteArray& content, const QString& peReport, const QString& infoReport);
    void setMode(Mode mode);
    // Warns, creates a .bak backup, then asks the editor to save.
    // Returns true when the buffer matches the file afterwards.
    bool saveWithConfirmation();

    QString m_path;
    QStackedWidget* m_stack = nullptr;
    QPlainTextEdit* m_text = nullptr;
    HexEditorView* m_hexEditor = nullptr;
    QWidget* m_imagePage = nullptr;
    QPlainTextEdit* m_peView = nullptr;
    QPlainTextEdit* m_infoView = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QPushButton* m_saveButton = nullptr;
    QImage m_imageData;
    QString m_imageError; // shown on the Image page when decoding failed
};

} // namespace fc
