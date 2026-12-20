#include "fccore/Settings.h"
#include "fcui/SystemMonitorBar.h"
#include "fcwin/SystemMetrics.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLayout>
#include <QPixmap>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QWidget>

#include <cmath>
#include <limits>

namespace {

const QStringList monitorSettingKeys()
{
    return {
        QStringLiteral("monitor/order"),
        QStringLiteral("monitor/cpuEnabled"),
        QStringLiteral("monitor/ramEnabled"),
        QStringLiteral("monitor/gpuEnabled"),
        QStringLiteral("monitor/cpuMode"),
        QStringLiteral("monitor/ramMode"),
        QStringLiteral("monitor/gpuMode"),
        QStringLiteral("monitor/position"),
    };
}

void clearMonitorSettings()
{
    auto& settings = fc::Settings::instance();
    for (const QString& key : monitorSettingKeys())
    {
        settings.remove(key);
    }
}

// 16 GB total, 4 GB used, 12 GB free -> 25% used.
fc::win::SystemMetricsSample makeSample(double cpuPercent, double gpuPercent, bool gpuAvailable = true)
{
    fc::win::SystemMetricsSample sample;
    sample.cpuPercent = cpuPercent;
    sample.memoryTotalBytes = 16ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.memoryUsedBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.memoryFreeBytes = 12ULL * 1024ULL * 1024ULL * 1024ULL;
    sample.gpuPercent = gpuPercent;
    sample.gpuAvailable = gpuAvailable;
    return sample;
}

bool nearDouble(double actual, double expected, double epsilon = 1e-9)
{
    return std::abs(actual - expected) <= epsilon;
}

} // namespace

class SystemMonitorTest final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();

    void cpuPercentPureFunction();
    void memoryUsedPercentPureFunction();
    void gpuPercentAggregationPureFunction();

    void barShowsDefaultMetricsFromProvider();
    void barAppliesOrderEnablingAndModes();
    void barNormalizesInvalidConfigAndPaintsAllModes();
    void barReportsUnavailableGpu();
    void barUpdatesTitleHistoryAndRingCapacity();
    void barHandlesAllMetricsDisabledAndHidden();
    void barSamplesOnlyWhileVisible();
};

void SystemMonitorTest::initTestCase()
{
    // Settings is exe-local; the test target outputs into its own disposable
    // profile directory so the real application profile is never touched.
    QCOMPARE(QDir(QApplication::applicationDirPath()).dirName(), QStringLiteral("systemmonitor-test-profile"));
    QVERIFY(!QFile::exists(fc::Settings::profileBootstrapPath()));
    fc::Settings::instance().initialize();
}

void SystemMonitorTest::init()
{
    clearMonitorSettings();
}

void SystemMonitorTest::cleanup()
{
    clearMonitorSettings();
}

void SystemMonitorTest::cpuPercentPureFunction()
{
    using fc::win::SystemMetricsSampler;

    // idle=80 of 100 total -> 20% busy.
    QCOMPARE(SystemMetricsSampler::computeCpuPercent(80, 50, 50), 20.0);
    // No idle time -> fully busy.
    QCOMPARE(SystemMetricsSampler::computeCpuPercent(0, 50, 50), 100.0);
    // All idle -> 0%.
    QCOMPARE(SystemMetricsSampler::computeCpuPercent(100, 50, 50), 0.0);
    // Zero deltas -> 0%.
    QCOMPARE(SystemMetricsSampler::computeCpuPercent(0, 0, 0), 0.0);
    // Idle larger than total is invalid input -> no busy time.
    QCOMPARE(SystemMetricsSampler::computeCpuPercent(200, 50, 50), 0.0);
    // Huge near-limit deltas must not overflow or produce NaN.
    const quint64 maxValue = std::numeric_limits<quint64>::max();
    QVERIFY(nearDouble(SystemMetricsSampler::computeCpuPercent(0, maxValue, maxValue), 100.0));
    const double halfBusy = SystemMetricsSampler::computeCpuPercent(maxValue / 2, maxValue, 0);
    QVERIFY(halfBusy >= 0.0);
    QVERIFY(halfBusy <= 100.0);
    QVERIFY(nearDouble(halfBusy, 50.0, 1e-6));
}

void SystemMonitorTest::memoryUsedPercentPureFunction()
{
    using fc::win::SystemMetricsSampler;

    QCOMPARE(SystemMetricsSampler::computeMemoryUsedPercent(100, 40), 60.0);
    QCOMPARE(SystemMetricsSampler::computeMemoryUsedPercent(100, 0), 100.0);
    QCOMPARE(SystemMetricsSampler::computeMemoryUsedPercent(100, 100), 0.0);
    // Invalid or missing totals.
    QCOMPARE(SystemMetricsSampler::computeMemoryUsedPercent(0, 0), 0.0);
    QCOMPARE(SystemMetricsSampler::computeMemoryUsedPercent(0, 40), 0.0);
    // Free memory larger than total clamps into 0..100.
    QCOMPARE(SystemMetricsSampler::computeMemoryUsedPercent(100, 150), 0.0);
    QCOMPARE(SystemMetricsSampler::computeMemoryUsedPercent(std::numeric_limits<quint64>::max(), 0), 100.0);
}

void SystemMonitorTest::gpuPercentAggregationPureFunction()
{
    using EngineValues = QList<QPair<QString, double>>;
    using fc::win::SystemMetricsSampler;

    QCOMPARE(SystemMetricsSampler::computeGpuPercentFromEngineValues(EngineValues{}), 0.0);

    // Two 3D processes sum to 60; the busiest engine type wins over Copy (20).
    const EngineValues twoEngines = {
        {QStringLiteral("pid_100_engtype_3D"), 20.0},
        {QStringLiteral("pid_200_engtype_3D"), 40.0},
        {QStringLiteral("pid_300_engtype_Copy"), 20.0},
        {QStringLiteral("pid_400_engtype_VideoDecode"), 5.0},
    };
    QCOMPARE(SystemMetricsSampler::computeGpuPercentFromEngineValues(twoEngines), 60.0);

    const EngineValues copyBusy = {
        {QStringLiteral("pid_1_engtype_3D"), 12.0},
        {QStringLiteral("pid_2_engtype_Copy"), 35.0},
        {QStringLiteral("pid_3_engtype_Copy"), 15.0},
    };
    QCOMPARE(SystemMetricsSampler::computeGpuPercentFromEngineValues(copyBusy), 50.0);

    // Negative, NaN and infinite values are ignored.
    const EngineValues invalidValues = {
        {QStringLiteral("pid_1_engtype_3D"), -5.0},
        {QStringLiteral("pid_2_engtype_3D"), std::numeric_limits<double>::quiet_NaN()},
        {QStringLiteral("pid_3_engtype_3D"), std::numeric_limits<double>::infinity()},
        {QStringLiteral("pid_4_engtype_3D"), 12.0},
    };
    QCOMPARE(SystemMetricsSampler::computeGpuPercentFromEngineValues(invalidValues), 12.0);

    const EngineValues onlyInvalid = {
        {QStringLiteral("pid_1_engtype_3D"), -1.0},
        {QStringLiteral("pid_2_engtype_3D"), std::numeric_limits<double>::quiet_NaN()},
    };
    QCOMPARE(SystemMetricsSampler::computeGpuPercentFromEngineValues(onlyInvalid), 0.0);

    // Over-100 sums clamp to 100.
    const EngineValues overLimit = {
        {QStringLiteral("pid_1_engtype_3D"), 70.0},
        {QStringLiteral("pid_2_engtype_3D"), 70.0},
    };
    QCOMPARE(SystemMetricsSampler::computeGpuPercentFromEngineValues(overLimit), 100.0);

    // Instance names without "engtype_" use the full name as engine key.
    const EngineValues noSuffix = {
        {QStringLiteral("LegacyEngine"), 15.0},
        {QStringLiteral("OtherEngine"), 22.0},
    };
    QCOMPARE(SystemMetricsSampler::computeGpuPercentFromEngineValues(noSuffix), 22.0);

    // Empty instance names still aggregate without crashing.
    const EngineValues emptyNames = {
        {QString(), 18.0},
    };
    QCOMPARE(SystemMetricsSampler::computeGpuPercentFromEngineValues(emptyNames), 18.0);
}

void SystemMonitorTest::barShowsDefaultMetricsFromProvider()
{
    fc::SystemMonitorBar bar;
    QCOMPARE(bar.objectName(), QStringLiteral("systemMonitorBar"));
    QCOMPARE(bar.orderedMetrics(),
             (QStringList{QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")}));
    QVERIFY(bar.isMetricEnabled(QStringLiteral("cpu")));
    QVERIFY(bar.isMetricEnabled(QStringLiteral("ram")));
    QVERIFY(bar.isMetricEnabled(QStringLiteral("gpu")));
    QCOMPARE(bar.metricMode(QStringLiteral("cpu")), QStringLiteral("combo"));
    QCOMPARE(bar.metricMode(QStringLiteral("ram")), QStringLiteral("combo"));
    QCOMPARE(bar.metricMode(QStringLiteral("gpu")), QStringLiteral("combo"));
    QCOMPARE(bar.historySampleCount(QStringLiteral("cpu")), 0);

    auto* timer = bar.findChild<QTimer*>();
    QVERIFY(timer != nullptr);
    // A bar that was never shown is hidden and must not poll.
    QVERIFY(!timer->isActive());
    QCOMPARE(timer->interval(), 1000);

    int providerCalls = 0;
    const fc::win::SystemMetricsSample sample = makeSample(25.0, 10.0);
    bar.setSampleProvider([&providerCalls, sample] {
        ++providerCalls;
        return sample;
    });

    QSignalSpy updatedSpy(&bar, &fc::SystemMonitorBar::updated);
    bar.refreshNow();
    QCOMPARE(providerCalls, 1);
    QCOMPARE(updatedSpy.count(), 1);

    const QString title = bar.titleText();
    QVERIFY2(title.contains(QStringLiteral("CPU 25%")), qPrintable(title));
    QVERIFY2(title.contains(QStringLiteral("RAM 4.0 used / 12.0 free GB (25%)")), qPrintable(title));
    QVERIFY2(title.contains(QStringLiteral("GPU 10%")), qPrintable(title));
    const int cpuPos = title.indexOf(QStringLiteral("CPU 25%"));
    const int ramPos = title.indexOf(QStringLiteral("RAM 4.0"));
    const int gpuPos = title.indexOf(QStringLiteral("GPU 10%"));
    QVERIFY(cpuPos >= 0);
    QVERIFY(ramPos > cpuPos);
    QVERIFY(gpuPos > ramPos);
    QVERIFY(title.contains(QStringLiteral(" · ")));

    QCOMPARE(bar.historySampleCount(QStringLiteral("cpu")), 1);
    QCOMPARE(bar.historySampleCount(QStringLiteral("ram")), 1);
    QCOMPARE(bar.historySampleCount(QStringLiteral("gpu")), 1);

    QCOMPARE(bar.layout()->count(), 3);
    const QStringList objectNames = {QStringLiteral("systemMonitorCpu"), QStringLiteral("systemMonitorRam"),
                                     QStringLiteral("systemMonitorGpu")};
    const QStringList metrics = {QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")};
    const QStringList accessibleNames = {QStringLiteral("CPU load"), QStringLiteral("Memory usage"),
                                         QStringLiteral("GPU load")};
    for (int index = 0; index < 3; ++index)
    {
        QWidget* metricWidget = bar.layout()->itemAt(index)->widget();
        QVERIFY(metricWidget != nullptr);
        QCOMPARE(metricWidget->objectName(), objectNames.at(index));
        QCOMPARE(metricWidget->property("monitorMetric").toString(), metrics.at(index));
        QCOMPARE(metricWidget->property("monitorMode").toString(), QStringLiteral("combo"));
        QCOMPARE(metricWidget->accessibleName(), accessibleNames.at(index));
        QVERIFY(!metricWidget->toolTip().isEmpty());
    }
    QVERIFY(bar.findChild<QWidget*>(QStringLiteral("systemMonitorCpu")) != nullptr);
    QVERIFY(bar.findChild<QWidget*>(QStringLiteral("systemMonitorRam")) != nullptr);
    QVERIFY(bar.findChild<QWidget*>(QStringLiteral("systemMonitorGpu")) != nullptr);

    bar.resize(bar.sizeHint());
    QVERIFY(bar.sizeHint().isValid());
    QVERIFY(bar.sizeHint().width() > 0);
    QVERIFY(!bar.grab().isNull());
}

void SystemMonitorTest::barAppliesOrderEnablingAndModes()
{
    fc::SystemMonitorBar bar;
    const fc::win::SystemMetricsSample sample = makeSample(25.0, 10.0);
    bar.setSampleProvider([sample] { return sample; });
    bar.refreshNow();

    auto& settings = fc::Settings::instance();
    settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("gpu,cpu,ram"));
    // Settings::changed("monitor/*") reloads the bar automatically.
    QCOMPARE(bar.orderedMetrics(),
             (QStringList{QStringLiteral("gpu"), QStringLiteral("cpu"), QStringLiteral("ram")}));
    QVERIFY(bar.layout()->itemAt(0) != nullptr);
    QCOMPARE(bar.layout()->itemAt(0)->widget()->objectName(), QStringLiteral("systemMonitorGpu"));

    QSignalSpy updatedSpy(&bar, &fc::SystemMonitorBar::updated);
    settings.setValue(QStringLiteral("monitor/ramEnabled"), false);
    settings.setValue(QStringLiteral("monitor/cpuMode"), QStringLiteral("percent"));
    settings.setValue(QStringLiteral("monitor/gpuMode"), QStringLiteral("graph"));
    settings.setValue(QStringLiteral("monitor/ramMode"), QStringLiteral("combo"));
    bar.reloadConfig();
    QVERIFY(updatedSpy.count() >= 4);

    QCOMPARE(bar.orderedMetrics(),
             (QStringList{QStringLiteral("gpu"), QStringLiteral("cpu"), QStringLiteral("ram")}));
    QVERIFY(!bar.isMetricEnabled(QStringLiteral("ram")));
    QVERIFY(bar.isMetricEnabled(QStringLiteral("cpu")));
    QVERIFY(bar.isMetricEnabled(QStringLiteral("gpu")));
    QCOMPARE(bar.metricMode(QStringLiteral("cpu")), QStringLiteral("percent"));
    QCOMPARE(bar.metricMode(QStringLiteral("gpu")), QStringLiteral("graph"));
    QCOMPARE(bar.metricMode(QStringLiteral("ram")), QStringLiteral("combo"));
    QCOMPARE(bar.historySampleCount(QStringLiteral("ram")), 0);

    QVERIFY(bar.findChild<QWidget*>(QStringLiteral("systemMonitorRam")) == nullptr);
    QCOMPARE(bar.layout()->count(), 2);
    QWidget* gpuWidget = bar.layout()->itemAt(0)->widget();
    QWidget* cpuWidget = bar.layout()->itemAt(1)->widget();
    QVERIFY(gpuWidget != nullptr);
    QVERIFY(cpuWidget != nullptr);
    QCOMPARE(gpuWidget->objectName(), QStringLiteral("systemMonitorGpu"));
    QCOMPARE(gpuWidget->property("monitorMode").toString(), QStringLiteral("graph"));
    QCOMPARE(cpuWidget->objectName(), QStringLiteral("systemMonitorCpu"));
    QCOMPARE(cpuWidget->property("monitorMode").toString(), QStringLiteral("percent"));

    const QString title = bar.titleText();
    QVERIFY2(!title.contains(QStringLiteral("RAM")), qPrintable(title));
    QVERIFY2(title.contains(QStringLiteral("GPU 10%")), qPrintable(title));
    QVERIFY2(title.contains(QStringLiteral("CPU 25%")), qPrintable(title));
    QVERIFY(title.indexOf(QStringLiteral("GPU 10%")) < title.indexOf(QStringLiteral("CPU 25%")));
    QVERIFY(bar.historySampleCount(QStringLiteral("cpu")) >= 1);
    QVERIFY(bar.historySampleCount(QStringLiteral("gpu")) >= 1);

    bar.resize(bar.sizeHint());
    QVERIFY(!bar.grab().isNull());
}

void SystemMonitorTest::barNormalizesInvalidConfigAndPaintsAllModes()
{
    auto& settings = fc::Settings::instance();
    settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("foo, bar"));
    settings.setValue(QStringLiteral("monitor/cpuMode"), QStringLiteral("bogus"));
    settings.setValue(QStringLiteral("monitor/ramMode"), QStringLiteral(" GRAPH "));
    settings.setValue(QStringLiteral("monitor/gpuMode"), QString());
    settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("sideways"));

    fc::SystemMonitorBar bar;
    QCOMPARE(bar.orderedMetrics(),
             (QStringList{QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")}));
    QCOMPARE(bar.metricMode(QStringLiteral("cpu")), QStringLiteral("combo"));
    QCOMPARE(bar.metricMode(QStringLiteral("ram")), QStringLiteral("graph"));
    QCOMPARE(bar.metricMode(QStringLiteral("gpu")), QStringLiteral("combo"));
    QCOMPARE(bar.metricMode(QStringLiteral("unknown")), QStringLiteral("combo"));
    QVERIFY(bar.isMetricEnabled(QStringLiteral("cpu")));
    QVERIFY(bar.isMetricEnabled(QStringLiteral("ram")));
    QVERIFY(bar.isMetricEnabled(QStringLiteral("gpu")));
    QVERIFY(!bar.isMetricEnabled(QStringLiteral("unknown")));
    QCOMPARE(bar.historySampleCount(QStringLiteral("unknown")), 0);

    // Duplicates and unknown ids are dropped; missing ids are appended.
    settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("gpu, gpu, unknown, cpu"));
    bar.reloadConfig();
    QCOMPARE(bar.orderedMetrics(),
             (QStringList{QStringLiteral("gpu"), QStringLiteral("cpu"), QStringLiteral("ram")}));
    QCOMPARE(bar.layout()->count(), 3);

    const fc::win::SystemMetricsSample sample = makeSample(55.0, 30.0);
    bar.setSampleProvider([sample] { return sample; });
    bar.refreshNow();

    // Position changes (valid and invalid) must not break painting.
    settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("top"));
    bar.reloadConfig();
    settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("sideways"));
    bar.reloadConfig();
    bar.resize(bar.sizeHint());
    QVERIFY(!bar.grab().isNull());

    // Exercise percent, graph and combo paint paths with populated history.
    settings.setValue(QStringLiteral("monitor/cpuMode"), QStringLiteral("percent"));
    settings.setValue(QStringLiteral("monitor/ramMode"), QStringLiteral("graph"));
    settings.setValue(QStringLiteral("monitor/gpuMode"), QStringLiteral("combo"));
    bar.reloadConfig();
    for (int index = 0; index < 5; ++index)
    {
        bar.refreshNow();
    }
    bar.resize(bar.sizeHint());
    QVERIFY(!bar.grab().isNull());
}

void SystemMonitorTest::barReportsUnavailableGpu()
{
    fc::SystemMonitorBar bar;
    const fc::win::SystemMetricsSample sample = makeSample(25.0, 0.0, false);
    bar.setSampleProvider([sample] { return sample; });
    bar.refreshNow();

    const QString title = bar.titleText();
    QVERIFY2(title.contains(QStringLiteral("CPU 25%")), qPrintable(title));
    QVERIFY2(title.contains(QStringLiteral("RAM 4.0 used / 12.0 free GB (25%)")), qPrintable(title));
    QVERIFY2(title.contains(QStringLiteral("GPU N/A")), qPrintable(title));
    QVERIFY2(!title.contains(QStringLiteral("GPU 0%")), qPrintable(title));
    QCOMPARE(bar.historySampleCount(QStringLiteral("gpu")), 1);

    auto& settings = fc::Settings::instance();
    settings.setValue(QStringLiteral("monitor/cpuMode"), QStringLiteral("graph"));
    settings.setValue(QStringLiteral("monitor/ramMode"), QStringLiteral("percent"));
    settings.setValue(QStringLiteral("monitor/gpuMode"), QStringLiteral("combo"));

    fc::win::SystemMetricsSample zeroMemory;
    zeroMemory.cpuPercent = 10.0;
    zeroMemory.gpuAvailable = false;
    bar.setSampleProvider([zeroMemory] { return zeroMemory; });
    bar.refreshNow();

    const QString zeroTitle = bar.titleText();
    QVERIFY2(zeroTitle.contains(QStringLiteral("CPU 10%")), qPrintable(zeroTitle));
    QVERIFY2(zeroTitle.contains(QStringLiteral("RAM N/A")), qPrintable(zeroTitle));
    QVERIFY2(zeroTitle.contains(QStringLiteral("GPU N/A")), qPrintable(zeroTitle));

    bar.resize(bar.sizeHint());
    QVERIFY(!bar.grab().isNull());
}

void SystemMonitorTest::barUpdatesTitleHistoryAndRingCapacity()
{
    fc::SystemMonitorBar bar;
    int callIndex = 0;
    const fc::win::SystemMetricsSample first = makeSample(25.0, 10.0);
    const fc::win::SystemMetricsSample second = makeSample(73.0, 55.0);
    bar.setSampleProvider([&callIndex, first, second] { return callIndex++ == 0 ? first : second; });

    QSignalSpy updatedSpy(&bar, &fc::SystemMonitorBar::updated);
    bar.refreshNow();
    QVERIFY2(bar.titleText().contains(QStringLiteral("CPU 25%")), qPrintable(bar.titleText()));
    QVERIFY2(bar.titleText().contains(QStringLiteral("GPU 10%")), qPrintable(bar.titleText()));

    bar.refreshNow();
    QVERIFY2(bar.titleText().contains(QStringLiteral("CPU 73%")), qPrintable(bar.titleText()));
    QVERIFY2(bar.titleText().contains(QStringLiteral("GPU 55%")), qPrintable(bar.titleText()));
    QCOMPARE(bar.historySampleCount(QStringLiteral("cpu")), 2);
    QCOMPARE(bar.historySampleCount(QStringLiteral("ram")), 2);
    QCOMPARE(bar.historySampleCount(QStringLiteral("gpu")), 2);
    QVERIFY(updatedSpy.count() >= 2);

    for (int index = 0; index < 80; ++index)
    {
        bar.refreshNow();
    }
    QCOMPARE(fc::SystemMonitorBar::kHistorySampleCapacity, 60);
    QCOMPARE(bar.historySampleCount(QStringLiteral("cpu")), fc::SystemMonitorBar::kHistorySampleCapacity);
    QCOMPARE(bar.historySampleCount(QStringLiteral("ram")), fc::SystemMonitorBar::kHistorySampleCapacity);
    QCOMPARE(bar.historySampleCount(QStringLiteral("gpu")), fc::SystemMonitorBar::kHistorySampleCapacity);
}

void SystemMonitorTest::barHandlesAllMetricsDisabledAndHidden()
{
    auto& settings = fc::Settings::instance();
    settings.setValue(QStringLiteral("monitor/cpuEnabled"), false);
    settings.setValue(QStringLiteral("monitor/ramEnabled"), false);
    settings.setValue(QStringLiteral("monitor/gpuEnabled"), false);

    fc::SystemMonitorBar bar;
    QCOMPARE(bar.layout()->count(), 0);
    QCOMPARE(bar.titleText(), QString());
    auto* timer = bar.findChild<QTimer*>();
    QVERIFY(timer != nullptr);
    QVERIFY(!timer->isActive());

    int providerCalls = 0;
    bar.setSampleProvider([&providerCalls] {
        ++providerCalls;
        return makeSample(12.0, 4.0);
    });
    bar.refreshNow();
    QCOMPARE(providerCalls, 1);
    QCOMPARE(bar.titleText(), QString());
    QCOMPARE(bar.historySampleCount(QStringLiteral("cpu")), 0);
    QVERIFY(!bar.grab().isNull());

    // Re-enabling a metric rebuilds the bar; the hidden bar still does not
    // poll, and showing it samples immediately and starts the timer.
    settings.setValue(QStringLiteral("monitor/cpuEnabled"), true);
    QVERIFY(bar.isMetricEnabled(QStringLiteral("cpu")));
    QCOMPARE(bar.layout()->count(), 1);
    QVERIFY(!timer->isActive());
    QVERIFY2(bar.titleText().contains(QStringLiteral("CPU 12%")), qPrintable(bar.titleText()));
    QVERIFY(!bar.titleText().contains(QStringLiteral(" · ")));

    bar.show();
    QVERIFY(bar.isVisible());
    QCOMPARE(providerCalls, 2); // show takes an immediate sample
    QVERIFY(timer->isActive());
    bar.hide();
    QVERIFY(!timer->isActive());
    QCOMPARE(providerCalls, 2);

    // The "title" placement keeps the bar hidden but shows titleText() in the
    // window title, so that mode still polls while hidden.
    settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("title"));
    QVERIFY(timer->isActive());
    settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("bottom"));
    QVERIFY(!timer->isActive());
}

void SystemMonitorTest::barSamplesOnlyWhileVisible()
{
    fc::SystemMonitorBar bar;
    auto* timer = bar.findChild<QTimer*>();
    QVERIFY(timer != nullptr);
    QVERIFY(!timer->isActive());

    int providerCalls = 0;
    const fc::win::SystemMetricsSample sample = makeSample(31.0, 9.0);
    bar.setSampleProvider([&providerCalls, sample] {
        ++providerCalls;
        return sample;
    });

    // A never-shown bar must not sample or poll.
    QVERIFY(!bar.isVisible());
    QCOMPARE(providerCalls, 0);
    QVERIFY(!timer->isActive());

    // Showing takes one immediate sample and starts the 1 s poll.
    bar.show();
    QVERIFY(bar.isVisible());
    QCOMPARE(providerCalls, 1);
    QVERIFY(timer->isActive());
    QVERIFY2(bar.titleText().contains(QStringLiteral("CPU 31%")), qPrintable(bar.titleText()));

    // Hiding stops the timer.
    bar.hide();
    QVERIFY(!bar.isVisible());
    QVERIFY(!timer->isActive());

    // A stray tick while hidden is ignored: no sample, timer stopped again.
    timer->start(0);
    QTRY_VERIFY(!timer->isActive());
    QCOMPARE(providerCalls, 1);
    timer->setInterval(1000);

    // Showing again updates immediately and resumes polling.
    bar.show();
    QCOMPARE(providerCalls, 2);
    QVERIFY(timer->isActive());
    bar.hide();
    QVERIFY(!timer->isActive());

    // A hidden parent hides the child bar too and stops its timer.
    QWidget container;
    auto* child = new fc::SystemMonitorBar(&container);
    auto* childTimer = child->findChild<QTimer*>();
    QVERIFY(childTimer != nullptr);
    int childCalls = 0;
    child->setSampleProvider([&childCalls, sample] {
        ++childCalls;
        return sample;
    });
    QVERIFY(!childTimer->isActive());
    container.show();
    QVERIFY(child->isVisible());
    QCOMPARE(childCalls, 1);
    QVERIFY(childTimer->isActive());
    container.hide();
    QVERIFY(!child->isVisible());
    QVERIFY(!childTimer->isActive());
    QCOMPARE(childCalls, 1);
    container.show();
    QCOMPARE(childCalls, 2);
    QVERIFY(childTimer->isActive());
    container.hide();
    QVERIFY(!childTimer->isActive());
}

QTEST_MAIN(SystemMonitorTest)
#include "tst_systemmonitor.moc"
