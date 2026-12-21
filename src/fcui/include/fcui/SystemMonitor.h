#pragma once

#include "fcwin/SystemMetrics.h"

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

class QTimer;

namespace fc {

// System monitor summarised as a suffix of the main window title. CPU load,
// physical memory usage (used/free) and GPU load are shown as plain text;
// nothing is drawn inside the window itself. Options live in Settings under
// "monitor/":
//   monitor/order         comma-separated metric ids, default "cpu,ram,gpu"
//                         (unknown ids dropped, duplicates removed, missing
//                         ids appended in default order)
//   monitor/<id>Enabled   bool, default true
// where <id> is cpu, ram or gpu. Legacy keys from the removed monitor bar
// (monitor/position, monitor/<id>Mode) are ignored.
//
// The monitor watches Settings::changed for "monitor/*" and reloads its
// configuration itself, so the caller only connects updated() to the window
// title update and drives setActive() from window visibility. The 1 s timer
// samples only while active and at least one metric is enabled; setActive(true)
// takes an immediate sample, setActive(false) stops the timer. m_active starts
// false so a never-shown window does not poll. A custom sample provider can be
// injected for tests.
class SystemMonitor final : public QObject
{
    Q_OBJECT

public:
    using SampleProvider = std::function<win::SystemMetricsSample()>;

    explicit SystemMonitor(QObject* parent = nullptr);
    ~SystemMonitor() override;

    // Empty provider restores the built-in win::SystemMetricsSampler.
    void setSampleProvider(SampleProvider provider);
    // Immediate explicit sample + updated() (even while inactive/disabled).
    void refreshNow();
    // Re-read monitor/* settings, update the timer and emit updated().
    void reloadConfig();
    // Active means the owning window is visible and not minimized.
    void setActive(bool active);

    // Window-title summary of the enabled metrics in order, e.g.
    // "CPU 23% · RAM 4.0 used / 12.0 free GB (25%) · GPU 7%". Always plain
    // text; empty when no metric is enabled or before the first sample.
    [[nodiscard]] QString titleText() const;
    // Normalized order of all three metric ids.
    [[nodiscard]] QStringList orderedMetrics() const;
    [[nodiscard]] bool isMetricEnabled(const QString& metric) const;

signals:
    void updated();

private:
    [[nodiscard]] bool anyMetricEnabled() const;
    [[nodiscard]] bool samplingActive() const;
    void updateTimerState();
    void onSampleTimerTimeout();
    void sampleFromProvider();

    QTimer* m_timer = nullptr;
    win::SystemMetricsSampler m_sampler;
    SampleProvider m_provider;
    win::SystemMetricsSample m_lastSample;
    bool m_hasSample = false;
    bool m_active = false;
    QStringList m_order;
    QHash<QString, bool> m_enabled;
};

} // namespace fc
