// WIN32_LEAN_AND_MEAN / NOMINMAX must be set before windows.h (included
// below) so its macros cannot clash with the Qt and STL headers.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "fcui/PerfMonitorDialog.h"

#include "fccore/Settings.h"

#include <QCheckBox>
#include <QClipboard>
#include <QCoreApplication>
#include <QDateTime>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSizePolicy>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <windows.h>

#include <Psapi.h>
#include <TlHelp32.h>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "user32.lib")

namespace fc {
namespace {

constexpr char thumbnailsSettingsKey[] = "behavior/thumbnails";
constexpr char previewPaneSettingsKey[] = "behavior/previewPane";
constexpr std::size_t maxHistorySamples = 120;
// Smallest wall-clock interval (100 ns units) over which a CPU delta is
// meaningful; 10 ms. Shorter intervals keep the old baseline.
constexpr std::uint64_t minCpuDeltaTicks = 100000;

std::uint64_t ticksFromFileTime(const FILETIME& fileTime)
{
    return (static_cast<std::uint64_t>(fileTime.dwHighDateTime) << 32) | fileTime.dwLowDateTime;
}

// Thread count of the current process from a Toolhelp thread snapshot, or -1
// when the snapshot could not be taken.
int countCurrentProcessThreads()
{
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        return -1;
    }
    const DWORD processId = GetCurrentProcessId();
    int count = 0;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (Thread32First(snapshot, &entry) != 0)
    {
        do
        {
            if (entry.th32OwnerProcessID == processId)
            {
                ++count;
            }
        } while (Thread32Next(snapshot, &entry) != 0);
    }
    CloseHandle(snapshot);
    return count;
}

QString formatMb(double megabytes)
{
    return PerfMonitorDialog::tr("%1 MB").arg(QString::number(megabytes, 'f', 1));
}

QString formatPercent(double percent)
{
    return PerfMonitorDialog::tr("%1%").arg(QString::number(percent, 'f', 1));
}

QString formatCount(int count)
{
    return count < 0 ? PerfMonitorDialog::tr("-") : QString::number(count);
}

} // namespace

// Two-series history chart: working set (MB, scaled to the window maximum)
// and CPU percent of one core (scaled to 100%, extended when the process uses
// several cores). The newest sample is pinned to the right edge so the chart
// reads as a scrolling scope with a fixed capacity of 120 samples.
class PerfChartWidget final : public QWidget
{
public:
    explicit PerfChartWidget(QWidget* parent = nullptr)
        : QWidget(parent)
    {
        setMinimumHeight(170);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void setSeries(std::vector<double> ramMb, std::vector<double> cpuPercent)
    {
        m_ramMb = std::move(ramMb);
        m_cpuPercent = std::move(cpuPercent);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), palette().color(QPalette::Base));

        const QRectF plot = QRectF(rect()).adjusted(8.0, 8.0, -8.0, -8.0);
        if (plot.width() <= 0.0 || plot.height() <= 0.0)
        {
            return;
        }

        QColor gridColor = palette().color(QPalette::Mid);
        gridColor.setAlpha(70);
        painter.setPen(gridColor);
        for (const double fraction : {0.0, 0.25, 0.5, 0.75, 1.0})
        {
            const double y = plot.bottom() - fraction * plot.height();
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }
        painter.setPen(palette().color(QPalette::Mid));
        painter.drawRect(plot);

        if (m_ramMb.size() < 2 || m_cpuPercent.size() != m_ramMb.size())
        {
            painter.setPen(palette().color(QPalette::PlaceholderText));
            painter.drawText(plot, Qt::AlignCenter, PerfMonitorDialog::tr("Collecting samples..."));
            return;
        }

        const double ramMax = std::max(1.0, *std::max_element(m_ramMb.begin(), m_ramMb.end()));
        const double cpuMax = std::max(100.0, *std::max_element(m_cpuPercent.begin(), m_cpuPercent.end()));
        const double stepX = plot.width() / static_cast<double>(maxHistorySamples - 1);
        const auto pointAt = [&plot, stepX](std::size_t index, std::size_t count, double value, double maximum) {
            const double x = plot.right() - static_cast<double>(count - 1 - index) * stepX;
            const double y = plot.bottom() - value / maximum * plot.height();
            return QPointF(x, y);
        };

        const auto drawSeries = [this, &painter, &pointAt](const std::vector<double>& values,
                                                           double maximum,
                                                           const QColor& color) {
            QPainterPath path;
            path.moveTo(pointAt(0, values.size(), values.front(), maximum));
            for (std::size_t index = 1; index < values.size(); ++index)
            {
                path.lineTo(pointAt(index, values.size(), values[index], maximum));
            }
            painter.setPen(QPen(color, 1.5));
            painter.drawPath(path);
            painter.setBrush(color);
            painter.drawEllipse(pointAt(values.size() - 1, values.size(), values.back(), maximum), 2.5, 2.5);
            painter.setBrush(Qt::NoBrush);
        };
        drawSeries(m_ramMb, ramMax, QColor(30, 110, 200));
        drawSeries(m_cpuPercent, cpuMax, QColor(220, 110, 30));

        painter.setPen(palette().color(QPalette::Text));
        painter.drawText(QRectF(plot.left() + 4.0, plot.top() + 2.0, 140.0, 16.0),
                         Qt::AlignLeft | Qt::AlignTop,
                         formatMb(ramMax));
        painter.drawText(QRectF(plot.right() - 144.0, plot.top() + 2.0, 140.0, 16.0),
                         Qt::AlignRight | Qt::AlignTop,
                         formatPercent(cpuMax));
    }

private:
    std::vector<double> m_ramMb;
    std::vector<double> m_cpuPercent;
};

PerfMonitorDialog::PerfMonitorDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Performance Monitor"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(640, 560);

    const auto processLabel =
        new QLabel(tr("Current process (PID %1)").arg(QCoreApplication::applicationPid()), this);

    const auto makeValueLabel = [this] {
        auto* label = new QLabel(this);
        label->setText(QStringLiteral("-"));
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return label;
    };
    m_workingSetLabel = makeValueLabel();
    m_peakWorkingSetLabel = makeValueLabel();
    m_pageFileLabel = makeValueLabel();
    m_cpuLabel = makeValueLabel();
    m_threadsLabel = makeValueLabel();
    m_gdiLabel = makeValueLabel();
    m_userLabel = makeValueLabel();

    auto* metricsLayout = new QFormLayout;
    metricsLayout->addRow(tr("Working set:"), m_workingSetLabel);
    metricsLayout->addRow(tr("Peak working set:"), m_peakWorkingSetLabel);
    metricsLayout->addRow(tr("Page file usage:"), m_pageFileLabel);
    metricsLayout->addRow(tr("CPU (one core = 100%):"), m_cpuLabel);
    metricsLayout->addRow(tr("Threads:"), m_threadsLabel);
    metricsLayout->addRow(tr("GDI objects:"), m_gdiLabel);
    metricsLayout->addRow(tr("USER objects:"), m_userLabel);

    m_chart = new PerfChartWidget(this);

    const auto legendLabel = new QLabel(
        tr("Blue: working set (MB, scaled to the window maximum). "
           "Orange: CPU percent of one core (100% = one fully busy core)."),
        this);
    legendLabel->setWordWrap(true);

    m_statusLabel = new QLabel(this);

    m_thumbnailsCheck = new QCheckBox(tr("Enable thumbnails"), this);
    m_previewPaneCheck = new QCheckBox(tr("Show preview pane"), this);
    m_thumbnailsCheck->setChecked(
        Settings::instance().value(QLatin1String(thumbnailsSettingsKey), true).toBool());
    m_previewPaneCheck->setChecked(
        Settings::instance().value(QLatin1String(previewPaneSettingsKey), true).toBool());
    connect(m_thumbnailsCheck, &QCheckBox::toggled, this, [](bool checked) {
        Settings& settings = Settings::instance();
        settings.setValue(QLatin1String(thumbnailsSettingsKey), checked);
        settings.sync();
    });
    connect(m_previewPaneCheck, &QCheckBox::toggled, this, [](bool checked) {
        Settings& settings = Settings::instance();
        settings.setValue(QLatin1String(previewPaneSettingsKey), checked);
        settings.sync();
    });

    auto* behaviorGroup = new QGroupBox(tr("Behavior"), this);
    auto* behaviorLayout = new QVBoxLayout(behaviorGroup);
    behaviorLayout->addWidget(m_thumbnailsCheck);
    behaviorLayout->addWidget(m_previewPaneCheck);

    m_refreshButton = new QPushButton(tr("&Refresh now"), this);
    m_copyButton = new QPushButton(tr("&Copy snapshot"), this);
    auto* closeButton = new QPushButton(tr("Close"), this);

    auto* buttonLayout = new QHBoxLayout;
    buttonLayout->addStretch();
    buttonLayout->addWidget(m_refreshButton);
    buttonLayout->addWidget(m_copyButton);
    buttonLayout->addWidget(closeButton);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(processLabel);
    mainLayout->addLayout(metricsLayout);
    mainLayout->addWidget(m_chart, 1);
    mainLayout->addWidget(legendLabel);
    mainLayout->addWidget(m_statusLabel);
    mainLayout->addWidget(behaviorGroup);
    mainLayout->addLayout(buttonLayout);

    connect(m_refreshButton, &QPushButton::clicked, this, &PerfMonitorDialog::sampleNow);
    connect(m_copyButton, &QPushButton::clicked, this, &PerfMonitorDialog::copySnapshot);
    connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);

    m_timer = new QTimer(this);
    m_timer->setInterval(1000);
    connect(m_timer, &QTimer::timeout, this, &PerfMonitorDialog::sampleNow);
    m_timer->start();

    sampleNow();
}

PerfMonitorDialog::~PerfMonitorDialog() = default;

PerfMonitorDialog::Sample PerfMonitorDialog::takeSample()
{
    Sample sample;
    const HANDLE process = GetCurrentProcess();

    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(process, &counters, sizeof(counters)) != 0)
    {
        constexpr double bytesPerMegabyte = 1024.0 * 1024.0;
        sample.workingSetMb = static_cast<double>(counters.WorkingSetSize) / bytesPerMegabyte;
        sample.peakWorkingSetMb = static_cast<double>(counters.PeakWorkingSetSize) / bytesPerMegabyte;
        sample.pageFileMb = static_cast<double>(counters.PagefileUsage) / bytesPerMegabyte;
    }

    FILETIME creationTime{};
    FILETIME exitTime{};
    FILETIME kernelTime{};
    FILETIME userTime{};
    if (GetProcessTimes(process, &creationTime, &exitTime, &kernelTime, &userTime) != 0)
    {
        FILETIME wallNow{};
        GetSystemTimeAsFileTime(&wallNow);
        const std::uint64_t wallTicks = ticksFromFileTime(wallNow);
        const std::uint64_t processTicks = ticksFromFileTime(kernelTime) + ticksFromFileTime(userTime);
        if (m_hasCpuBaseline && wallTicks > m_lastWallTicks && processTicks >= m_lastProcessTicks)
        {
            const std::uint64_t wallDelta = wallTicks - m_lastWallTicks;
            if (wallDelta >= minCpuDeltaTicks)
            {
                const std::uint64_t processDelta = processTicks - m_lastProcessTicks;
                sample.cpuPercent = 100.0 * static_cast<double>(processDelta) / static_cast<double>(wallDelta);
                sample.cpuValid = true;
                m_lastWallTicks = wallTicks;
                m_lastProcessTicks = processTicks;
            }
            // A shorter interval keeps the old baseline (see minCpuDeltaTicks).
        }
        else
        {
            m_lastWallTicks = wallTicks;
            m_lastProcessTicks = processTicks;
            m_hasCpuBaseline = true;
        }
    }

    sample.threadCount = countCurrentProcessThreads();

    const DWORD gdiObjects = GetGuiResources(process, GR_GDIOBJECTS);
    sample.gdiObjects = gdiObjects == 0 ? -1 : static_cast<int>(gdiObjects);
    const DWORD userObjects = GetGuiResources(process, GR_USEROBJECTS);
    sample.userObjects = userObjects == 0 ? -1 : static_cast<int>(userObjects);

    return sample;
}

void PerfMonitorDialog::sampleNow()
{
    const Sample sample = takeSample();
    m_latestSample = sample;
    m_hasLatestSample = true;

    m_history.push_back(sample);
    while (m_history.size() > maxHistorySamples)
    {
        m_history.pop_front();
    }

    updateLabels(sample);

    std::vector<double> ramMb;
    std::vector<double> cpuPercent;
    ramMb.reserve(m_history.size());
    cpuPercent.reserve(m_history.size());
    for (const Sample& entry : m_history)
    {
        ramMb.push_back(entry.workingSetMb);
        cpuPercent.push_back(entry.cpuValid ? entry.cpuPercent : 0.0);
    }
    m_chart->setSeries(std::move(ramMb), std::move(cpuPercent));

    m_statusLabel->setText(tr("Updated %1")
                               .arg(QDateTime::currentDateTime().toString(QStringLiteral("hh:mm:ss"))));
}

void PerfMonitorDialog::updateLabels(const Sample& sample)
{
    m_workingSetLabel->setText(formatMb(sample.workingSetMb));
    m_peakWorkingSetLabel->setText(formatMb(sample.peakWorkingSetMb));
    m_pageFileLabel->setText(formatMb(sample.pageFileMb));
    m_cpuLabel->setText(sample.cpuValid ? formatPercent(sample.cpuPercent) : tr("-"));
    m_threadsLabel->setText(formatCount(sample.threadCount));
    m_gdiLabel->setText(formatCount(sample.gdiObjects));
    m_userLabel->setText(formatCount(sample.userObjects));
}

QString PerfMonitorDialog::snapshotText() const
{
    const Sample& sample = m_latestSample;
    const QStringList lines{
        tr("FileCommander performance snapshot"),
        tr("Captured: %1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss"))),
        tr("Process ID: %1").arg(QCoreApplication::applicationPid()),
        tr("Working set: %1").arg(formatMb(sample.workingSetMb)),
        tr("Peak working set: %1").arg(formatMb(sample.peakWorkingSetMb)),
        tr("Page file usage: %1").arg(formatMb(sample.pageFileMb)),
        sample.cpuValid ? tr("CPU: %1 (of one core)").arg(formatPercent(sample.cpuPercent)) : tr("CPU: -"),
        tr("Threads: %1").arg(formatCount(sample.threadCount)),
        tr("GDI objects: %1").arg(formatCount(sample.gdiObjects)),
        tr("USER objects: %1").arg(formatCount(sample.userObjects)),
        tr("Samples in history: %1 (last %2, 1 s interval)")
            .arg(static_cast<qulonglong>(m_history.size()))
            .arg(static_cast<qulonglong>(maxHistorySamples)),
    };
    return lines.join(QLatin1Char('\n'));
}

void PerfMonitorDialog::copySnapshot()
{
    if (!m_hasLatestSample)
    {
        sampleNow();
    }
    if (QClipboard* clipboard = QGuiApplication::clipboard())
    {
        clipboard->setText(snapshotText());
    }
    m_statusLabel->setText(tr("Snapshot copied to clipboard."));
}

} // namespace fc
