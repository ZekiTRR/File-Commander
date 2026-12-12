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

// Internal viewer for text, hex and images. Files are read asynchronously on
// a worker; nothing blocks the UI thread.
class ViewerWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit ViewerWindow(const QString& path, QWidget* parent = nullptr);

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    enum class Mode
    {
        Text = 0,
        Hex = 1,
        Image = 2,
    };

    void load();
    void applyContent(const QByteArray& content);
    void setMode(Mode mode);
    // Warns, creates a .bak backup, then asks the editor to save.
    // Returns true when the buffer matches the file afterwards.
    bool saveWithConfirmation();

    QString m_path;
    QStackedWidget* m_stack = nullptr;
    QPlainTextEdit* m_text = nullptr;
    HexEditorView* m_hexEditor = nullptr;
    QWidget* m_imagePage = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QPushButton* m_saveButton = nullptr;
    QImage m_imageData;
    QString m_imageError; // shown on the Image page when decoding failed
};

} // namespace fc
