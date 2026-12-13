#pragma once

#include <QFutureWatcher>
#include <QImage>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <atomic>
#include <memory>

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
    void applyPreviewResult();
    // Marks the in-flight worker (if any) as stale: the shared flag tells a
    // running task to bail at its next checkpoint, and cancelling the
    // watcher keeps a still-queued task from occupying a pool thread.
    void cancelInFlightPreview();

    struct PreviewResult
    {
        quint64 generation = 0;
        QImage image;
        QSize dimensions;
        bool hasImage = false;
        QString textContent;
        bool hasText = false;
        QStringList shellLines;
    };

    QLabel* m_titleLabel;
    QLabel* m_imageLabel;
    QLabel* m_infoLabel;
    QTextBrowser* m_textBrowser;
    QTimer* m_debounceTimer;
    QFutureWatcher<PreviewResult>* m_watcher = nullptr;
    // Cooperative cancellation for the current worker; shared with the
    // worker lambda so the flag outlives a superseded task.
    std::shared_ptr<std::atomic<bool>> m_previewCancel;
    QString m_pendingPath;
    QStringList m_baseInfoLines;
    quint64 m_generation = 0;
};

} // namespace fc
