#pragma once

#include "fcwin/SystemMetrics.h"

#include <QHash>
#include <QList>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <functional>

class QEvent;
class QHBoxLayout;
class QHideEvent;
class QPaintEvent;
class QShowEvent;
class QTimer;

namespace fc {

class MonitorMetricWidget;

// Horizontal system monitor strip showing CPU load, physical memory usage
// (used/free) and GPU load as percent text, sparkline or both. All options
// live in Settings under "monitor/":
//   monitor/order         comma-separated metric ids, default "cpu,ram,gpu"
//                         (unknown ids dropped, duplicates removed, missing
//                         ids appended in default order)
//   monitor/<id>Enabled   bool, default true
//   monitor/<id>Mode      "percent" | "graph" | "combo", default "combo"
//   monitor/position      "bottom" | "top" | "title", default "bottom"
// where <id> is cpu, ram or gpu. The widget watches Settings::changed for
// "monitor/*" and re-reads the configuration itself, so no external
// wiring is needed besides placing it and connecting updated() to update
// the window title. The 1 s timer samples only while the bar is visible (or
// while it is hidden in "title" position, where titleText() is shown in the
// window title); hidden bars do not poll, and showing the bar takes an
// immediate sample. A custom sample provider can be injected for tests.
class SystemMonitorBar final : public QWidget
{
    Q_OBJECT

public:
    using SampleProvider = std::function<win::SystemMetricsSample()>;

    static constexpr int kHistorySampleCapacity = 60;

    explicit SystemMonitorBar(QWidget* parent = nullptr);
    ~SystemMonitorBar() override;

    // Empty provider restores the built-in win::SystemMetricsSampler.
    void setSampleProvider(SampleProvider provider);
    // Immediate sample + UI/history update (also used for the first paint).
    void refreshNow();
    // Re-read the monitor/* settings and rebuild layout/timer.
    void reloadConfig();
    // Repaint after font/theme changes.
    void refreshAppearance();

    // Window-title summary of the enabled metrics in order, e.g.
    // "CPU 23% · RAM 4.0 used / 12.0 free GB (25%) · GPU 7%". Always plain
    // text; empty when no metric is enabled.
    [[nodiscard]] QString titleText() const;
    // Normalized order of all three metric ids.
    [[nodiscard]] QStringList orderedMetrics() const;
    [[nodiscard]] QString metricMode(const QString& metric) const;
    [[nodiscard]] bool isMetricEnabled(const QString& metric) const;
    // Number of stored history samples (0 for disabled/unknown metrics).
    [[nodiscard]] int historySampleCount(const QString& metric) const;

    [[nodiscard]] QSize sizeHint() const override;

signals:
    void updated();

protected:
    void changeEvent(QEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    [[nodiscard]] bool anyMetricEnabled() const;
    [[nodiscard]] bool samplesWhileHidden() const;
    [[nodiscard]] bool samplingActive() const;
    void updateTimerState();
    void onSampleTimerTimeout();
    void sampleFromProvider();
    void rebuildMetricWidgets();
    QString metricToolTip(const QString& metric) const;

    QTimer* m_timer = nullptr;
    QHBoxLayout* m_layout = nullptr;
    win::SystemMetricsSampler m_sampler;
    SampleProvider m_provider;
    win::SystemMetricsSample m_lastSample;
    bool m_hasSample = false;
    QStringList m_order;
    QString m_position;
    QHash<QString, bool> m_enabled;
    QHash<QString, QString> m_modes;
    QHash<QString, QList<double>> m_history;
    QHash<QString, MonitorMetricWidget*> m_widgets;
};

} // namespace fc
