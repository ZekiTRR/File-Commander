#pragma once

#include <QDialog>
#include <QString>

class QLabel;
class QLineEdit;
class QListWidget;
class QSpinBox;

namespace fc {

// Visual picker for a toolbar button icon: a file or icon-pack path
// (.icl/.dll/.exe/.ico libraries and .png/.jpg/.jpeg/.bmp/.svg own
// images), a zero-based index spin for libraries, a preview and a
// gallery grid of every icon in the pack. "Use Default" clears the
// custom icon (empty path). Defaults to browsing the portable "icons"
// folder next to the executable when it exists.
class IconPickerDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit IconPickerDialog(QWidget* parent = nullptr);

    void setSelection(const QString& path, int index);
    [[nodiscard]] QString iconPath() const;
    [[nodiscard]] int iconIndex() const;

private:
    void buildUi();
    void refreshPreview();
    void refreshGallery();
    [[nodiscard]] QString startDirectory() const;

    QLineEdit* m_pathEdit = nullptr;      // NOLINT: Qt-parented widget
    QSpinBox* m_indexSpin = nullptr;      // NOLINT: Qt-parented widget
    QLabel* m_previewLabel = nullptr;     // NOLINT: Qt-parented widget
    QLabel* m_countLabel = nullptr;       // NOLINT: Qt-parented widget
    QListWidget* m_gallery = nullptr;     // NOLINT: Qt-parented widget
    bool m_updating = false;
};

} // namespace fc
