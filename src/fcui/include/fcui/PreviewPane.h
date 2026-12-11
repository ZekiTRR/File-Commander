#pragma once

#include <QString>
#include <QWidget>

class QLabel;
class QTextBrowser;
class QTimer;

namespace fc {

// Preview pane for the currently selected file: scaled image, plain-text or
// hex content, and metadata lines. setFilePath() is debounced (~100 ms) so
// rapid selection changes do not reload on every step.
class PreviewPane final : public QWidget
{
    Q_OBJECT

public:
    explicit PreviewPane(QWidget* parent = nullptr);

public slots:
    void setFilePath(const QString& path); // debounced; empty/invalid clears
    void clearPreview();

private:
    void showPath(const QString& path); // does the actual load (after debounce)

    QLabel* m_titleLabel;
    QLabel* m_imageLabel;
    QLabel* m_infoLabel;
    QTextBrowser* m_textBrowser;
    QTimer* m_debounceTimer;
    QString m_pendingPath;
};

} // namespace fc
