#pragma once

#include <QDialog>
#include <QStringList>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;

namespace fc {

// Batch image-conversion dialog (context-menu entry point for the
// integrator: ImageConverterDialog::convertImages(files, this)).
//
// Output formats are the intersection of a shortlist (PNG, JPEG, BMP,
// WebP, TIFF) with what the Qt image plugins in this build can actually
// write (QImageWriter::supportedImageFormats()), so WebP only appears
// when its plugin is present. Decoding uses QImageReader with a WIC
// fallback (mirroring ImageDecodeService) for formats Qt cannot read
// but a Windows codec can; metadata such as EXIF is not carried over.
//
// The destination is explicit and overwriting is never silent: the user
// picks an output folder and a name suffix (default "_converted"), and
// any file whose output path would equal its source path or already
// exists on disk is skipped and reported instead of being overwritten.
// Conversion runs synchronously on accept (batch sizes from a context
// menu are expected to be small); convertedCount() reports how many
// files were written when the dialog is accepted.
class ImageConverterDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit ImageConverterDialog(const QStringList& files, QWidget* parent = nullptr);

    // Shows the dialog modally and converts on accept. Returns true when
    // at least one file was converted.
    static bool convertImages(const QStringList& files, QWidget* parent = nullptr);

    [[nodiscard]] int convertedCount() const
    {
        return m_convertedCount;
    }

private:
    void buildUi();
    void browseOutputFolder();
    void refreshQualityState();
    void runConversion();
    [[nodiscard]] QString outputPathFor(const QString& sourcePath, const QString& extension) const;

    QStringList m_files;
    QListWidget* m_fileList = nullptr;          // NOLINT: Qt-parented widget
    QComboBox* m_formatCombo = nullptr;         // NOLINT: Qt-parented widget
    QSpinBox* m_qualitySpin = nullptr;          // NOLINT: Qt-parented widget
    QCheckBox* m_resizeCheck = nullptr;         // NOLINT: Qt-parented widget
    QSpinBox* m_maxDimensionSpin = nullptr;     // NOLINT: Qt-parented widget
    QLineEdit* m_outputFolderEdit = nullptr;    // NOLINT: Qt-parented widget
    QLineEdit* m_suffixEdit = nullptr;          // NOLINT: Qt-parented widget
    QPushButton* m_convertButton = nullptr;     // NOLINT: Qt-parented widget
    int m_convertedCount = 0;
};

} // namespace fc
