#include "fccore/Settings.h"
#include "fcui/SystemMonitor.h"
#include "fcwin/SystemMetrics.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

#include <cmath>
#include <limits>

namespace {

const QStringList& monitorSettingKeys()
{
    static const QStringList keys = {
        QStringLiteral("monitor/order"),
        QStringLiteral("monitor/cpuEnabled"),
        QStringLiteral("monitor/ramEnabled"),
        QStringLiteral("monitor/gpuEnabled"),
        // Legacy monitor-bar keys: must stay inert when present.
        QStringLiteral("monitor/position"),
        QStringLiteral("monitor/cpuMode"),
        QStringLiteral("monitor/ramMode"),
        QStringLiteral("monitor/gpuMode"),
    };
    return keys;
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

    void titleTextDefaultOrderAndFormat();
    void orderAndEnablingChangeTitle();
    void allMetricsDisabledStopsSamplingAndEmptiesTitle();
    void invalidConfigIsNormalized();
    void unavailableRamAndGpuReportNa();
    void reloadConfigOnSettingsChangeUpdatesTitleAndEmitsUpdated();
    void timerSamplesOnlyWhileActive();
    void legacyPositionAndModeKeysAreIgnored();
};

void SystemMonitorTest::initTestCase()
{
    // Settings is exe-local; the test target outputs into its own disposable
    // profile directory so the real application profile is never touched.
    QCOMPARE(QDir(QCoreApplication::applicationDirPath()).dirName(),
             QStringLiteral("systemmonitor-test-profile"));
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

void SystemMonitorTest::titleTextDefaultOrderAndFormat()
{
    fc::SystemMonitor monitor;
    QCOMPARE(monitor.orderedMetrics(),
             (QStringList{QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")}));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("cpu")));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("ram")));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("gpu")));
    QVERIFY(!monitor.isMetricEnabled(QStringLiteral("unknown")));

    auto* timer = monitor.findChild<QTimer*>();
    QVERIFY(timer != nullptr);
    QCOMPARE(timer->interval(), 1000);
    // Inactive by default (never-shown window): no polling.
    QVERIFY(!timer->isActive());
    // No sample has been taken yet.
    QCOMPARE(monitor.titleText(), QString());

    int providerCalls = 0;
    const fc::win::SystemMetricsSample sample = makeSample(25.0, 10.0);
    monitor.setSampleProvider([&providerCalls, sample] {
        ++providerCalls;
        return sample;
    });
    QSignalSpy updatedSpy(&monitor, &fc::SystemMonitor::updated);
    monitor.refreshNow();
    QCOMPARE(providerCalls, 1);
    QCOMPARE(updatedSpy.count(), 1);
    QCOMPARE(monitor.titleText(),
             QStringLiteral("CPU 25% · RAM 4.0 used / 12.0 free GB (25%) · GPU 10%"));
    // Still inactive: an explicit refresh does not start polling.
    QVERIFY(!timer->isActive());
}

void SystemMonitorTest::orderAndEnablingChangeTitle()
{
    auto& settings = fc::Settings::instance();
    fc::SystemMonitor monitor;
    const fc::win::SystemMetricsSample sample = makeSample(25.0, 10.0);
    monitor.setSampleProvider([sample] { return sample; });
    monitor.refreshNow();

    QSignalSpy updatedSpy(&monitor, &fc::SystemMonitor::updated);

    // Settings::changed("monitor/*") reloads the configuration automatically.
    settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("gpu,cpu,ram"));
    QCOMPARE(monitor.orderedMetrics(),
             (QStringList{QStringLiteral("gpu"), QStringLiteral("cpu"), QStringLiteral("ram")}));
    QVERIFY(updatedSpy.count() >= 1);
    QCOMPARE(monitor.titleText(),
             QStringLiteral("GPU 10% · CPU 25% · RAM 4.0 used / 12.0 free GB (25%)"));

    settings.setValue(QStringLiteral("monitor/ramEnabled"), false);
    QVERIFY(!monitor.isMetricEnabled(QStringLiteral("ram")));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("cpu")));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("gpu")));
    QCOMPARE(monitor.titleText(), QStringLiteral("GPU 10% · CPU 25%"));
    QVERIFY(!monitor.titleText().contains(QStringLiteral("RAM")));
}

void SystemMonitorTest::allMetricsDisabledStopsSamplingAndEmptiesTitle()
{
    auto& settings = fc::Settings::instance();
    settings.setValue(QStringLiteral("monitor/cpuEnabled"), false);
    settings.setValue(QStringLiteral("monitor/ramEnabled"), false);
    settings.setValue(QStringLiteral("monitor/gpuEnabled"), false);

    fc::SystemMonitor monitor;
    QCOMPARE(monitor.titleText(), QString());
    auto* timer = monitor.findChild<QTimer*>();
    QVERIFY(timer != nullptr);
    QVERIFY(!timer->isActive());

    int providerCalls = 0;
    monitor.setSampleProvider([&providerCalls] {
        ++providerCalls;
        return makeSample(12.0, 4.0);
    });
    QSignalSpy updatedSpy(&monitor, &fc::SystemMonitor::updated);

    // Activating with every metric disabled neither samples nor polls.
    monitor.setActive(true);
    QCOMPARE(providerCalls, 0);
    QVERIFY(!timer->isActive());
    QCOMPARE(monitor.titleText(), QString());

    // refreshNow() is an explicit sample and announces it, but the title
    // stays empty while every metric is disabled.
    monitor.refreshNow();
    QCOMPARE(providerCalls, 1);
    QCOMPARE(updatedSpy.count(), 1);
    QCOMPARE(monitor.titleText(), QString());

    // Re-enabling a metric while active starts polling; the title uses the
    // last sample immediately.
    settings.setValue(QStringLiteral("monitor/cpuEnabled"), true);
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("cpu")));
    QVERIFY(timer->isActive());
    QCOMPARE(monitor.titleText(), QStringLiteral("CPU 12%"));

    // Disabling every metric again stops the timer and empties the title.
    settings.setValue(QStringLiteral("monitor/cpuEnabled"), false);
    QVERIFY(!timer->isActive());
    QCOMPARE(monitor.titleText(), QString());

    // Deactivating stops polling as well.
    settings.setValue(QStringLiteral("monitor/cpuEnabled"), true);
    QVERIFY(timer->isActive());
    monitor.setActive(false);
    QVERIFY(!timer->isActive());
    const int callsAfterDeactivate = providerCalls;
    QTest::qWait(30);
    QCOMPARE(providerCalls, callsAfterDeactivate);
}

void SystemMonitorTest::invalidConfigIsNormalized()
{
    auto& settings = fc::Settings::instance();
    settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("foo, bar"));
    settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("sideways"));

    fc::SystemMonitor monitor;
    QCOMPARE(monitor.orderedMetrics(),
             (QStringList{QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")}));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("cpu")));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("ram")));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("gpu")));
    QVERIFY(!monitor.isMetricEnabled(QStringLiteral("unknown")));

    // Duplicates and unknown ids are dropped; missing ids are appended.
    settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("gpu, gpu, unknown, cpu"));
    QCOMPARE(monitor.orderedMetrics(),
             (QStringList{QStringLiteral("gpu"), QStringLiteral("cpu"), QStringLiteral("ram")}));

    // An empty order falls back to the default order.
    settings.setValue(QStringLiteral("monitor/order"), QString());
    QCOMPARE(monitor.orderedMetrics(),
             (QStringList{QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")}));

    // Invalid/legacy mode and position values do not change the title format.
    settings.setValue(QStringLiteral("monitor/cpuMode"), QStringLiteral("bogus"));
    settings.setValue(QStringLiteral("monitor/ramMode"), QStringLiteral(" GRAPH "));
    settings.setValue(QStringLiteral("monitor/gpuMode"), QString());
    settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("top"));
    const fc::win::SystemMetricsSample sample = makeSample(55.0, 30.0);
    monitor.setSampleProvider([sample] { return sample; });
    monitor.refreshNow();
    QCOMPARE(monitor.titleText(),
             QStringLiteral("CPU 55% · RAM 4.0 used / 12.0 free GB (25%) · GPU 30%"));
}

void SystemMonitorTest::unavailableRamAndGpuReportNa()
{
    fc::SystemMonitor monitor;

    const fc::win::SystemMetricsSample noGpu = makeSample(25.0, 0.0, false);
    monitor.setSampleProvider([noGpu] { return noGpu; });
    monitor.refreshNow();
    QString title = monitor.titleText();
    QCOMPARE(title, QStringLiteral("CPU 25% · RAM 4.0 used / 12.0 free GB (25%) · GPU N/A"));
    QVERIFY(!title.contains(QStringLiteral("GPU 0%")));

    fc::win::SystemMetricsSample zeroMemory;
    zeroMemory.cpuPercent = 10.0;
    zeroMemory.gpuAvailable = false;
    const fc::win::SystemMetricsSample zeroMemorySample = zeroMemory;
    monitor.setSampleProvider([zeroMemorySample] { return zeroMemorySample; });
    monitor.refreshNow();
    title = monitor.titleText();
    QCOMPARE(title, QStringLiteral("CPU 10% · RAM N/A · GPU N/A"));
}

void SystemMonitorTest::reloadConfigOnSettingsChangeUpdatesTitleAndEmitsUpdated()
{
    auto& settings = fc::Settings::instance();
    fc::SystemMonitor monitor;
    const fc::win::SystemMetricsSample sample = makeSample(25.0, 10.0);
    monitor.setSampleProvider([sample] { return sample; });
    monitor.refreshNow();

    QSignalSpy updatedSpy(&monitor, &fc::SystemMonitor::updated);
    settings.setValue(QStringLiteral("monitor/order"), QStringLiteral("ram,cpu,gpu"));
    QVERIFY(updatedSpy.count() >= 1);
    QCOMPARE(monitor.titleText(),
             QStringLiteral("RAM 4.0 used / 12.0 free GB (25%) · CPU 25% · GPU 10%"));

    const int afterAutoReload = updatedSpy.count();
    monitor.reloadConfig();
    QCOMPARE(updatedSpy.count(), afterAutoReload + 1);

    settings.setValue(QStringLiteral("monitor/gpuEnabled"), false);
    QVERIFY(!monitor.titleText().contains(QStringLiteral("GPU")));
    QCOMPARE(monitor.titleText(),
             QStringLiteral("RAM 4.0 used / 12.0 free GB (25%) · CPU 25%"));
}

void SystemMonitorTest::timerSamplesOnlyWhileActive()
{
    fc::SystemMonitor monitor;
    auto* timer = monitor.findChild<QTimer*>();
    QVERIFY(timer != nullptr);
    QCOMPARE(timer->interval(), 1000);

    int providerCalls = 0;
    const fc::win::SystemMetricsSample sample = makeSample(31.0, 9.0);
    monitor.setSampleProvider([&providerCalls, sample] {
        ++providerCalls;
        return sample;
    });
    QSignalSpy updatedSpy(&monitor, &fc::SystemMonitor::updated);

    // Inactive by default: no sample and no polling.
    QCOMPARE(providerCalls, 0);
    QVERIFY(!timer->isActive());

    // Activating takes one immediate sample and starts the timer.
    monitor.setActive(true);
    QCOMPARE(providerCalls, 1);
    QCOMPARE(updatedSpy.count(), 1);
    QVERIFY(timer->isActive());
    QCOMPARE(monitor.titleText(),
             QStringLiteral("CPU 31% · RAM 4.0 used / 12.0 free GB (25%) · GPU 9%"));

    // Timer ticks go through the sample provider and emit updated(). The
    // interval is shortened here to keep the test fast while exercising the
    // real timer->timeout connection.
    timer->setInterval(10);
    QTRY_VERIFY_WITH_TIMEOUT(providerCalls >= 2, 1000);
    QVERIFY(updatedSpy.count() >= 2);

    // Deactivating stops the timer; no stray sample arrives afterwards.
    monitor.setActive(false);
    QVERIFY(!timer->isActive());
    const int callsAfterDeactivate = providerCalls;
    QTest::qWait(50);
    QCOMPARE(providerCalls, callsAfterDeactivate);

    // A stray tick while inactive is dropped and stops the timer again.
    timer->start(0);
    QTRY_VERIFY_WITH_TIMEOUT(!timer->isActive(), 1000);
    QCOMPARE(providerCalls, callsAfterDeactivate);

    // Reactivating samples immediately and restarts polling.
    timer->setInterval(1000);
    monitor.setActive(true);
    QCOMPARE(providerCalls, callsAfterDeactivate + 1);
    QVERIFY(timer->isActive());
    monitor.setActive(false);
    QVERIFY(!timer->isActive());
}

void SystemMonitorTest::legacyPositionAndModeKeysAreIgnored()
{
    auto& settings = fc::Settings::instance();
    settings.setValue(QStringLiteral("monitor/position"), QStringLiteral("title"));
    settings.setValue(QStringLiteral("monitor/cpuMode"), QStringLiteral("graph"));
    settings.setValue(QStringLiteral("monitor/ramMode"), QStringLiteral("percent"));
    settings.setValue(QStringLiteral("monitor/gpuMode"), QStringLiteral("combo"));

    fc::SystemMonitor monitor;
    QCOMPARE(monitor.orderedMetrics(),
             (QStringList{QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")}));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("cpu")));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("ram")));
    QVERIFY(monitor.isMetricEnabled(QStringLiteral("gpu")));

    auto* timer = monitor.findChild<QTimer*>();
    QVERIFY(timer != nullptr);
    // Legacy position="title" does not keep polling an inactive monitor.
    QVERIFY(!timer->isActive());

    int providerCalls = 0;
    const fc::win::SystemMetricsSample sample = makeSample(25.0, 10.0);
    monitor.setSampleProvider([&providerCalls, sample] {
        ++providerCalls;
        return sample;
    });
    monitor.setActive(true);
    QCOMPARE(providerCalls, 1);
    QVERIFY(timer->isActive());
    const QString title = monitor.titleText();
    QCOMPARE(title, QStringLiteral("CPU 25% · RAM 4.0 used / 12.0 free GB (25%) · GPU 10%"));
    QVERIFY(!title.contains(QStringLiteral("Graph")));
    QVERIFY(!title.contains(QStringLiteral("graph")));

    // Hidden window with legacy position="title" must stop polling.
    monitor.setActive(false);
    QVERIFY(!timer->isActive());

    // Disabling every metric still wins over legacy position="title".
    settings.setValue(QStringLiteral("monitor/cpuEnabled"), false);
    settings.setValue(QStringLiteral("monitor/ramEnabled"), false);
    settings.setValue(QStringLiteral("monitor/gpuEnabled"), false);
    monitor.setActive(true);
    QVERIFY(!timer->isActive());
    QCOMPARE(providerCalls, 1);
    QCOMPARE(monitor.titleText(), QString());

    // The monitor never writes the legacy keys.
    QCOMPARE(settings.value(QStringLiteral("monitor/position")).toString(), QStringLiteral("title"));
    QCOMPARE(settings.value(QStringLiteral("monitor/cpuMode")).toString(), QStringLiteral("graph"));
    QCOMPARE(settings.value(QStringLiteral("monitor/ramMode")).toString(), QStringLiteral("percent"));
    QCOMPARE(settings.value(QStringLiteral("monitor/gpuMode")).toString(), QStringLiteral("combo"));
}

QTEST_GUILESS_MAIN(SystemMonitorTest)
#include "tst_systemmonitor.moc"
