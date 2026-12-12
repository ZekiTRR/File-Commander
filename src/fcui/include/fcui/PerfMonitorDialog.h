#pragma once

#include <QDialog>

#include <cstdint>
#include <deque>

class QCheckBox;
class QLabel;
class QPushButton;
class QTimer;

namespace fc {

class PerfChartWidget;

// Live performance monitor for the current process.
//
// Samples working set / peak working set / page-file usage
// (GetProcessMemoryInfo), CPU percent from the delta of GetProcessTimes
// (kernel + user) over wall-clock time (100% = one fully busy core), thread
// count (Toolhelp thread snapshot), and GDI/USER object counts
// (GetGuiResources) every second on the UI thread - all cheap calls. The last
// 120 samples are kept and drawn as a two-series line chart (working set in
// MB, CPU %). The behavior checkboxes persist immediately to the
// "behavior/thumbnails" and "behavior/previewPane" settings keys (default
// true); consumers read those keys from Settings.
class PerfMonitorDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit PerfMonitorDialog(QWidget* parent = nullptr);
    ~PerfMonitorDialog() override;

private:
    struct Sample
    {
        double workingSetMb = 0.0;
        double peakWorkingSetMb = 0.0;
        double pageFileMb = 0.0;
        double cpuPercent = 0.0;
        bool cpuValid = false; // False until a second sample provides a delta.
        int threadCount = -1;  // -1 when the snapshot failed.
        int gdiObjects = -1;   // -1 when GetGuiResources failed.
        int userObjects = -1;
    };

    [[nodiscard]] Sample takeSample();
    void sampleNow();
    void updateLabels(const Sample& sample);
    [[nodiscard]] QString snapshotText() const;
    void copySnapshot();

    std::deque<Sample> m_history;
    Sample m_latestSample;
    bool m_hasLatestSample = false;

    // CPU sampling baseline: process kernel+user time and wall-clock time,
    // both in 100 ns units, so no unit conversion is needed for the ratio.
    std::uint64_t m_lastProcessTicks = 0;
    std::uint64_t m_lastWallTicks = 0;
    bool m_hasCpuBaseline = false;

    QLabel* m_workingSetLabel = nullptr;     // NOLINT: Qt-parented widget
    QLabel* m_peakWorkingSetLabel = nullptr; // NOLINT: Qt-parented widget
    QLabel* m_pageFileLabel = nullptr;       // NOLINT: Qt-parented widget
    QLabel* m_cpuLabel = nullptr;            // NOLINT: Qt-parented widget
    QLabel* m_threadsLabel = nullptr;        // NOLINT: Qt-parented widget
    QLabel* m_gdiLabel = nullptr;            // NOLINT: Qt-parented widget
    QLabel* m_userLabel = nullptr;           // NOLINT: Qt-parented widget
    QLabel* m_statusLabel = nullptr;         // NOLINT: Qt-parented widget
    QCheckBox* m_thumbnailsCheck = nullptr;  // NOLINT: Qt-parented widget
    QCheckBox* m_previewPaneCheck = nullptr; // NOLINT: Qt-parented widget
    QPushButton* m_refreshButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_copyButton = nullptr;     // NOLINT: Qt-parented widget
    PerfChartWidget* m_chart = nullptr;      // NOLINT: Qt-parented widget
    QTimer* m_timer = nullptr;               // NOLINT: Qt-parented object
};

} // namespace fc
