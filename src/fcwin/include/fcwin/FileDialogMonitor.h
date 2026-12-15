#pragma once

#include <QObject>
#include <QString>
#include <QtGlobal>

#include <memory>

namespace fc::win {

struct FileDialogInfo
{
    quintptr handle = 0; // HWND
    qint32 left = 0;
    qint32 top = 0;
    qint32 right = 0;
    qint32 bottom = 0;

    [[nodiscard]] bool valid() const noexcept
    {
        return handle != 0 && right > left && bottom > top;
    }
};

// Tracks the currently active common file dialog (Open/Save) via WinEvent
// hooks and reports its DWM frame bounds. The monitor also owns helpers to
// style and position an overlay panel directly above the dialog in Z-order.
// start()/stop() must be called on the GUI thread.
class FileDialogMonitor final : public QObject {
    Q_OBJECT
public:
    explicit FileDialogMonitor(QObject* parent = nullptr);
    ~FileDialogMonitor() override;
    bool start(QString* error = nullptr);
    void stop();
    bool isActive() const;
    // Актуальный отслеживаемый файловый диалог; невалидный, если диалог не активен/скрыт/уничтожен.
    FileDialogInfo activeDialog() const;
    static bool isFileDialog(quintptr hwnd);
    static quint32 dpiForWindow(quintptr hwnd);
    static void configureOverlayWindow(quintptr overlayHwnd);
    static void placeOverlayOverDialog(quintptr overlayHwnd, const FileDialogInfo& dialog, int heightPhysicalPx);
signals:
    void changed();
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace fc::win
