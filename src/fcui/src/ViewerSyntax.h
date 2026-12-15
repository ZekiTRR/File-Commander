#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QTextCursor>
#include <QTimer>

class QPlainTextEdit;

namespace fc {

class ViewerTextEdit;

class ViewerSyntax final : public QObject
{
public:
    explicit ViewerSyntax(QPlainTextEdit* editor);
    void setPath(const QString& path);

private:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showMenu(const QPoint& position);
    void showStatus(const QString& message);
    void invalidate();
    void invalidateHighlight();
    void textChanged();
    void schedule();
    void scheduleFold();
    void startFold();
    void clearFolds();
    void highlight();
    void clearFormats();

    QPlainTextEdit* m_editor;
    ViewerTextEdit* m_view = nullptr;
    QTimer m_delay;
    QTimer m_foldDelay;
    QString m_path;
    QByteArray m_lexer;
    bool m_plain = false;
    bool m_running = false;
    bool m_pending = false;
    quint64 m_generation = 0; // Text or profile changed, independent of scrolling.
    bool m_foldRunning = false;
    bool m_foldPending = false;
    bool m_foldDirty = false;
    quint64 m_foldGeneration = 0; // Text or profile changed, independent of scrolling.
    int m_first = -1;
    int m_last = -1;
    QList<QTextCursor> m_formatted;
};

} // namespace fc
