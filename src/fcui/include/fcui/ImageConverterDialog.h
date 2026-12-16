#pragma once

#include <QDialog>
#include <QStringList>

#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTimer;
template <typename T>
class QFutureWatcher;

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
// Conversion runs on a worker thread with a progress bar and cancellation;
// convertedCount() reports how many files were written when the dialog is
// accepted or cancelled.
class ImageConverterDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit ImageConverterDialog(const QStringList& files, QWidget* parent = nullptr);
    ~ImageConverterDialog() override;

    // Shows the dialog modally and converts in the background. Returns true
    // when at least one file was converted.
    static bool convertImages(const QStringList& files, QWidget* parent = nullptr);

    [[nodiscard]] int convertedCount() const
    {
        return m_convertedCount;
    }

protected:
    void done(int result) override;

private:
    struct ConversionJob;
    struct ConversionOutcome;
    struct ConversionState;

    void buildUi();
    void browseOutputFolder();
    void refreshQualityState();
    void runConversion();
    void requestCancel();
    void setBusy(bool busy);
    void pollProgress();
    void handleConversionFinished();
    void cancelAndWait();
    [[nodiscard]] QString outputPathFor(const QString& sourcePath, const QString& extension) const;

    QStringList m_files;
    QListWidget* m_fileList = nullptr;          // NOLINT: Qt-parented widget
    QComboBox* m_formatCombo = nullptr;         // NOLINT: Qt-parented widget
    QSpinBox* m_qualitySpin = nullptr;          // NOLINT: Qt-parented widget
    QCheckBox* m_resizeCheck = nullptr;         // NOLINT: Qt-parented widget
    QSpinBox* m_maxDimensionSpin = nullptr;     // NOLINT: Qt-parented widget
    QLineEdit* m_outputFolderEdit = nullptr;    // NOLINT: Qt-parented widget
    QLineEdit* m_suffixEdit = nullptr;          // NOLINT: Qt-parented widget
    QPushButton* m_browseButton = nullptr;      // NOLINT: Qt-parented widget
    QPushButton* m_convertButton = nullptr;     // NOLINT: Qt-parented widget
    QPushButton* m_cancelButton = nullptr;      // NOLINT: Qt-parented widget
    QLabel* m_statusLabel = nullptr;            // NOLINT: Qt-parented widget
    QProgressBar* m_progressBar = nullptr;      // NOLINT: Qt-parented widget
    QTimer* m_progressTimer = nullptr;          // NOLINT: Qt-parented object
    QFutureWatcher<ConversionOutcome>* m_watcher = nullptr; // NOLINT: Qt-parented object
    std::shared_ptr<ConversionState> m_state;
    QString m_activeOutputFolder;
    int m_activeTotal = 0;
    int m_convertedCount = 0;
    bool m_running = false;
};

} // namespace fc
