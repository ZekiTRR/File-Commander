#pragma once

#include <QEvent>
#include <QFont>
#include <QString>
#include <QWidget>

#include <memory>

class QWheelEvent;

namespace fc {

class IconService;

// Miller-columns (OneCommander-style) folder navigation strip.
//
// A horizontal row of fixed-width columns: column 0 lists the folders of the
// drive root, every following column lists the subfolders of the folder
// selected in the previous column, and the last column lists the subfolders of
// currentPath(). A single click on a folder opens it: the columns to its right
// are replaced with the folder's subfolders and pathChanged() is emitted.
//
// Directory listings are read on a worker thread (win::readDirectoryWithCancel)
// with a per-request id and cancel token, so rapid clicking or a destroyed
// widget never applies a stale result. Hidden folders follow the
// "behavior/showHidden" setting. Locations that are not drive-letter paths
// (archive://, wfx://, virtual folders, UNC shares, ...) are not navigable
// here: the widget shows a placeholder and currentPath() returns the path
// unchanged.
class ColumnBrowserWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit ColumnBrowserWidget(QWidget* parent = nullptr);
    ~ColumnBrowserWidget() override;

    // Optional shared shell icon cache; nullptr falls back to standard folder
    // icons (QFileIconProvider).
    void setIconService(IconService* icons);

    // Currently selected/opened folder (the end of the column chain).
    [[nodiscard]] QString currentPath() const;

    // Synchronises the columns from outside without emitting pathChanged().
    void setCurrentPath(const QString& path);

    // Reloads the whole column chain for currentPath().
    void refresh();

    // Unscaled base font for the columns. MainWindow pushes the interface
    // theme font here; each column scales it by its own zoomPercent.
    void setBaseFont(const QFont& font);

    // Rebuilds the local column stylesheet from the current theme tokens.
    void refreshStyle();

    // Per-column zoom (Ctrl+wheel / Ctrl+= / Ctrl+- / Ctrl+0): changes only
    // the column under the cursor/focus (or the last column when none was
    // hovered yet).
    void zoomActiveColumn(int steps);
    void resetActiveColumnZoom();

    // Read-only accessors for tests/inspection: number of columns currently
    // shown and the zoom percent (50..250) applied to a specific column.
    [[nodiscard]] int columnCount() const;
    [[nodiscard]] int columnZoomPercent(int index) const;

signals:
    // Emitted when the user opens a folder with a single click.
    void pathChanged(const QString& path);

    // Emitted on double-click / Enter on a folder (for the lower panel).
    void directoryActivated(const QString& path);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    struct Private;
    std::unique_ptr<Private> m_private;
};

} // namespace fc
