#include "fcui/SystemMonitor.h"

#include "fccore/Settings.h"

#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <utility>

namespace fc {
namespace {

constexpr char kOrderKey[] = "monitor/order";
constexpr char kDefaultOrderText[] = "cpu,ram,gpu";

const QStringList& defaultMetricOrder()
{
    static const QStringList order = {QStringLiteral("cpu"), QStringLiteral("ram"), QStringLiteral("gpu")};
    return order;
}

bool isKnownMetric(const QString& metric)
{
    return defaultMetricOrder().contains(metric);
}

QString enabledKey(const QString& metric)
{
    return QStringLiteral("monitor/%1Enabled").arg(metric);
}

QStringList normalizeMetricOrder(const QString& raw)
{
    QStringList result;
    const QStringList parts = raw.split(u',', Qt::SkipEmptyParts);
    for (const QString& part : parts)
    {
        const QString id = part.trimmed().toLower();
        if (isKnownMetric(id) && !result.contains(id))
        {
            result.append(id);
        }
    }
    for (const QString& id : defaultMetricOrder())
    {
        if (!result.contains(id))
        {
            result.append(id);
        }
    }
    return result;
}

double clampPercent(double value)
{
    if (!std::isfinite(value))
    {
        return 0.0;
    }
    return std::clamp(value, 0.0, 100.0);
}

int roundedPercent(double value)
{
    return static_cast<int>(std::lround(clampPercent(value)));
}

QString metricLabel(const QString& metric)
{
    if (metric == QStringLiteral("cpu"))
        return QStringLiteral("CPU");
    if (metric == QStringLiteral("ram"))
        return QStringLiteral("RAM");
    if (metric == QStringLiteral("gpu"))
        return QStringLiteral("GPU");
    return metric.toUpper();
}

QString formatGigabytes(quint64 bytes)
{
    constexpr double bytesPerGiB = 1024.0 * 1024.0 * 1024.0;
    return QString::number(static_cast<double>(bytes) / bytesPerGiB, 'f', 1);
}

QString metricValueText(const QString& metric, const win::SystemMetricsSample& sample)
{
    if (metric == QStringLiteral("cpu"))
    {
        return QStringLiteral("%1%").arg(roundedPercent(sample.cpuPercent));
    }
    if (metric == QStringLiteral("ram"))
    {
        if (sample.memoryTotalBytes == 0)
        {
            return QStringLiteral("N/A");
        }
        const int percent = roundedPercent(
            win::SystemMetricsSampler::computeMemoryUsedPercent(sample.memoryTotalBytes, sample.memoryFreeBytes));
        return QStringLiteral("%1 used / %2 free GB (%3%)")
            .arg(formatGigabytes(sample.memoryUsedBytes), formatGigabytes(sample.memoryFreeBytes))
            .arg(percent);
    }
    if (metric == QStringLiteral("gpu"))
    {
        if (!sample.gpuAvailable)
        {
            return QStringLiteral("N/A");
        }
        return QStringLiteral("%1%").arg(roundedPercent(sample.gpuPercent));
    }
    return QStringLiteral("N/A");
}

QString metricFullText(const QString& metric, const win::SystemMetricsSample& sample)
{
    return metricLabel(metric) + QLatin1Char(' ') + metricValueText(metric, sample);
}

} // namespace

SystemMonitor::SystemMonitor(QObject* parent)
    : QObject(parent)
{
    m_timer = new QTimer(this);
    m_timer->setInterval(1000);
    m_timer->setSingleShot(false);
    connect(m_timer, &QTimer::timeout, this, &SystemMonitor::onSampleTimerTimeout);

    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key.startsWith(QStringLiteral("monitor/")))
        {
            reloadConfig();
        }
    });

    reloadConfig();
}

SystemMonitor::~SystemMonitor() = default;

void SystemMonitor::setSampleProvider(SampleProvider provider)
{
    // An empty provider falls back to the built-in win::SystemMetricsSampler.
    m_provider = std::move(provider);
}

void SystemMonitor::refreshNow()
{
    sampleFromProvider();
}

void SystemMonitor::setActive(bool active)
{
    if (m_active == active)
    {
        return;
    }
    m_active = active;
    if (!m_active)
    {
        m_timer->stop();
        return;
    }
    updateTimerState();
    if (anyMetricEnabled())
    {
        // Sample right away so the title neither waits a full second nor
        // shows a stale reading from before the window was hidden/minimized.
        sampleFromProvider();
    }
}

void SystemMonitor::reloadConfig()
{
    auto& settings = Settings::instance();
    m_order = normalizeMetricOrder(
        settings.value(QLatin1String(kOrderKey), QString::fromLatin1(kDefaultOrderText)).toString());
    for (const QString& metric : defaultMetricOrder())
    {
        m_enabled.insert(metric, settings.value(enabledKey(metric), true).toBool());
    }

    updateTimerState();
    if (samplingActive() && !m_hasSample)
    {
        // Sampling just became active (e.g. a metric was re-enabled while the
        // window is visible): take the baseline sample right away. sampleFromProvider()
        // emits updated().
        sampleFromProvider();
        return;
    }
    emit updated();
}

bool SystemMonitor::anyMetricEnabled() const
{
    return std::any_of(m_order.cbegin(), m_order.cend(), [this](const QString& metric) {
        return m_enabled.value(metric, false);
    });
}

bool SystemMonitor::samplingActive() const
{
    return m_active && anyMetricEnabled();
}

void SystemMonitor::updateTimerState()
{
    if (samplingActive())
    {
        if (!m_timer->isActive())
        {
            m_timer->start();
        }
    }
    else
    {
        m_timer->stop();
    }
}

void SystemMonitor::onSampleTimerTimeout()
{
    if (!samplingActive())
    {
        // Activity or configuration was lost without stopping the timer:
        // drop the tick and stop until the next activation/settings change.
        m_timer->stop();
        return;
    }
    sampleFromProvider();
}

void SystemMonitor::sampleFromProvider()
{
    m_lastSample = m_provider ? m_provider() : m_sampler.sample();
    m_hasSample = true;
    emit updated();
}

QString SystemMonitor::titleText() const
{
    if (!m_hasSample)
    {
        return {};
    }
    QStringList parts;
    for (const QString& metric : m_order)
    {
        if (!m_enabled.value(metric, false))
        {
            continue;
        }
        parts.append(metricFullText(metric, m_lastSample));
    }
    return parts.join(QStringLiteral(" · "));
}

QStringList SystemMonitor::orderedMetrics() const
{
    return m_order;
}

bool SystemMonitor::isMetricEnabled(const QString& metric) const
{
    return isKnownMetric(metric) && m_enabled.value(metric, false);
}

} // namespace fc
