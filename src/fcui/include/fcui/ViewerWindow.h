#pragma once

#include <QByteArray>
#include <QImage>
#include <QMainWindow>
#include <QString>

class QComboBox;
class QLabel;
class QPlainTextEdit;
class QStackedWidget;

namespace fc {

class HexView;

// Internal viewer for text, hex and images. Files are read asynchronously on
// a worker; nothing blocks the UI thread.
class ViewerWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit ViewerWindow(const QString& path, QWidget* parent = nullptr);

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

    QString m_path;
    QStackedWidget* m_stack = nullptr;
    QPlainTextEdit* m_text = nullptr;
    HexView* m_hex = nullptr;
    QWidget* m_imagePage = nullptr;
    QComboBox* m_modeCombo = nullptr;
    QImage m_imageData;
};

} // namespace fc
