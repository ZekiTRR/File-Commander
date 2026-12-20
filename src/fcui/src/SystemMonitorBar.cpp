#include "fcui/SystemMonitorBar.h"

#include "fccore/Settings.h"
#include "fcui/UiStyle.h"

#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QSizePolicy>
#include <QShowEvent>
#include <QTimer>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <utility>

namespace fc {
namespace {

constexpr char kOrderKey[] = "monitor/order";
constexpr char kPositionKey[] = "monitor/position";
constexpr char kDefaultOrderText[] = "cpu,ram,gpu";
constexpr char kDefaultMode[] = "combo";
constexpr char kDefaultPosition[] = "bottom";
constexpr char kPercentMode[] = "percent";
constexpr char kGraphMode[] = "graph";
constexpr char kComboMode[] = "combo";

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

QString modeKey(const QString& metric)
{
    return QStringLiteral("monitor/%1Mode").arg(metric);
}

QString metricObjectName(const QString& metric)
{
    if (metric == QStringLiteral("cpu"))
        return QStringLiteral("systemMonitorCpu");
    if (metric == QStringLiteral("ram"))
        return QStringLiteral("systemMonitorRam");
    if (metric == QStringLiteral("gpu"))
        return QStringLiteral("systemMonitorGpu");
    return QStringLiteral("systemMonitor") + metric;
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

QString normalizeMetricMode(const QString& raw)
{
    const QString mode = raw.trimmed().toLower();
    if (mode == QLatin1String(kPercentMode) || mode == QLatin1String(kGraphMode)
        || mode == QLatin1String(kComboMode))
    {
        return mode;
    }
    return QString::fromLatin1(kDefaultMode);
}

QString normalizeMonitorPosition(const QString& raw)
{
    const QString position = raw.trimmed().toLower();
    if (position == QStringLiteral("bottom") || position == QStringLiteral("top")
        || position == QStringLiteral("title"))
    {
        return position;
    }
    return QString::fromLatin1(kDefaultPosition);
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

double metricSampleValue(const QString& metric, const win::SystemMetricsSample& sample)
{
    if (metric == QStringLiteral("cpu"))
    {
        return clampPercent(sample.cpuPercent);
    }
    if (metric == QStringLiteral("ram"))
    {
        return win::SystemMetricsSampler::computeMemoryUsedPercent(sample.memoryTotalBytes, sample.memoryFreeBytes);
    }
    if (metric == QStringLiteral("gpu"))
    {
        return sample.gpuAvailable ? clampPercent(sample.gpuPercent) : 0.0;
    }
    return 0.0;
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
    return metricLabel(metric) + u' ' + metricValueText(metric, sample);
}

QColor metricColor(const QString& metric, const uistyle::Tokens& tokens)
{
    if (metric == QStringLiteral("ram"))
    {
        return tokens.ok;
    }
    if (metric == QStringLiteral("gpu"))
    {
        return tokens.warn;
    }
    return tokens.accent;
}

} // namespace

// Painted metric pill: label plus value (percent/combo) and/or an area
// sparkline over the last kHistorySampleCapacity samples (graph/combo).
class MonitorMetricWidget final : public QWidget
{
public:
    MonitorMetricWidget(QString metric, QString mode, QWidget* parent = nullptr)
        : QWidget(parent)
        , m_metric(std::move(metric))
        , m_mode(std::move(mode))
    {
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    }

    void setSample(const win::SystemMetricsSample& sample)
    {
        m_sample = sample;
        updateGeometry();
        update();
    }

    void setHistory(const QList<double>& history)
    {
        m_history = history;
        for (double& value : m_history)
        {
            value = clampPercent(value);
        }
        update();
    }

    void refreshAppearance()
    {
        updateGeometry();
        update();
    }

    [[nodiscard]] QSize sizeHint() const override
    {
        const QFontMetrics fm = fontMetrics();
        const int paddingX = horizontalPadding(fm);
        const int paddingY = verticalPadding(fm);
        int width = paddingX * 2 + fm.horizontalAdvance(metricLabel(m_metric));
        if (m_mode != QLatin1String(kGraphMode))
        {
            width += gap(fm) + fm.horizontalAdvance(metricValueText(m_metric, m_sample));
        }
        if (m_mode != QLatin1String(kPercentMode))
        {
            width += gap(fm) + graphWidth(fm);
        }
        const int height = std::max(fm.height(), graphHeight(fm)) + paddingY * 2;
        return QSize(width, height);
    }

protected:
    void changeEvent(QEvent* event) override
    {
        QWidget::changeEvent(event);
        switch (event->type())
        {
        case QEvent::FontChange:
        case QEvent::PaletteChange:
        case QEvent::ApplicationPaletteChange:
        case QEvent::StyleChange:
            updateGeometry();
            update();
            break;
        default:
            break;
        }
    }

    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        const uistyle::Tokens tokens = uistyle::tokens();
        const QColor accent = metricColor(m_metric, tokens);
        const QFontMetrics fm = fontMetrics();

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::TextAntialiasing, true);
        painter.setFont(font());

        const QRectF bounds = QRectF(rect());
        const qreal radius = std::min<qreal>(bounds.height() / 2.5, 9.0);
        painter.setPen(QPen(tokens.lineSoft, 1.0));
        painter.setBrush(tokens.surface);
        painter.drawRoundedRect(bounds.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);

        const QRectF content = bounds.adjusted(horizontalPadding(fm), verticalPadding(fm),
                                               -horizontalPadding(fm), -verticalPadding(fm));
        const QString label = metricLabel(m_metric);
        const qreal labelWidth = fm.horizontalAdvance(label);
        painter.setPen(tokens.text2);
        painter.drawText(QRectF(content.left(), content.top(), labelWidth, content.height()),
                         Qt::AlignLeft | Qt::AlignVCenter, label);

        qreal cursorX = content.left() + labelWidth;
        if (m_mode != QLatin1String(kGraphMode))
        {
            cursorX += gap(fm);
            const QString value = metricValueText(m_metric, m_sample);
            const qreal valueWidth = fm.horizontalAdvance(value);
            const bool unavailable = (m_metric == QStringLiteral("ram") && m_sample.memoryTotalBytes == 0)
                                     || (m_metric == QStringLiteral("gpu") && !m_sample.gpuAvailable);
            painter.setPen(unavailable ? tokens.text3 : tokens.text);
            painter.drawText(QRectF(cursorX, content.top(), valueWidth, content.height()),
                             Qt::AlignLeft | Qt::AlignVCenter, value);
            cursorX += valueWidth;
        }
        if (m_mode != QLatin1String(kPercentMode))
        {
            cursorX += gap(fm);
            const qreal width = std::min<qreal>(graphWidth(fm), std::max<qreal>(0.0, content.right() - cursorX));
            paintGraph(&painter, QRectF(cursorX, content.top(), width, content.height()), accent, tokens);
        }
    }

private:
    static int horizontalPadding(const QFontMetrics& fm)
    {
        return std::max(8, fm.height() / 2);
    }

    static int verticalPadding(const QFontMetrics& fm)
    {
        return std::max(3, fm.height() / 5);
    }

    static int gap(const QFontMetrics& fm)
    {
        return std::max(6, fm.height() / 3);
    }

    static int graphWidth(const QFontMetrics& fm)
    {
        return std::max(48, fm.height() * 4);
    }

    static int graphHeight(const QFontMetrics& fm)
    {
        return std::max(8, fm.height() - 2);
    }

    [[nodiscard]] bool metricDataUnavailable() const
    {
        if (m_metric == QStringLiteral("gpu") && !m_sample.gpuAvailable)
        {
            return true;
        }
        if (m_metric == QStringLiteral("ram") && m_sample.memoryTotalBytes == 0)
        {
            return true;
        }
        return false;
    }

    void paintGraph(QPainter* painter, const QRectF& rect, const QColor& accent,
                    const uistyle::Tokens& tokens) const
    {
        if (rect.width() <= 1.0 || rect.height() <= 1.0)
        {
            return;
        }
        painter->save();
        painter->setClipRect(rect);

        if (metricDataUnavailable() || m_history.isEmpty())
        {
            // Flat baseline placeholder when the metric has no data yet.
            const qreal y = rect.bottom() - 1.0;
            painter->setPen(QPen(uistyle::withAlpha(tokens.text3, 120), 1.0));
            painter->drawLine(QPointF(rect.left(), y), QPointF(rect.right(), y));
            painter->restore();
            return;
        }

        const qreal bottom = rect.bottom();
        const qreal usableHeight = rect.height();
        const qsizetype count = m_history.size();
        QList<QPointF> points;
        points.reserve(count);
        for (qsizetype index = 0; index < count; ++index)
        {
            const qreal value = static_cast<qreal>(clampPercent(m_history.at(index)));
            const qreal x = count > 1
                                ? rect.left() + rect.width() * static_cast<qreal>(index)
                                                         / static_cast<qreal>(count - 1)
                                : rect.center().x();
            const qreal y = bottom - usableHeight * value / 100.0;
            points.append(QPointF(x, y));
        }
        if (points.size() == 1)
        {
            points.prepend(QPointF(rect.left(), points.first().y()));
            points.append(QPointF(rect.right(), points.first().y()));
        }

        QPainterPath linePath;
        linePath.moveTo(points.first());
        for (qsizetype index = 1; index < points.size(); ++index)
        {
            linePath.lineTo(points.at(index));
        }
        QPainterPath areaPath = linePath;
        areaPath.lineTo(points.last().x(), bottom);
        areaPath.lineTo(points.first().x(), bottom);
        areaPath.closeSubpath();

        QLinearGradient gradient(rect.topLeft(), rect.bottomLeft());
        gradient.setColorAt(0.0, uistyle::withAlpha(accent, 60));
        gradient.setColorAt(1.0, uistyle::withAlpha(accent, 10));
        painter->setPen(Qt::NoPen);
        painter->setBrush(gradient);
        painter->drawPath(areaPath);

        QPen linePen(accent, 1.5);
        linePen.setJoinStyle(Qt::RoundJoin);
        linePen.setCapStyle(Qt::RoundCap);
        painter->setPen(linePen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(linePath);
        painter->restore();
    }

    QString m_metric;
    QString m_mode;
    win::SystemMetricsSample m_sample;
    QList<double> m_history;
};

SystemMonitorBar::SystemMonitorBar(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("systemMonitorBar"));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);

    m_layout = new QHBoxLayout(this);
    m_layout->setContentsMargins(8, 3, 8, 3);
    m_layout->setSpacing(8);

    m_timer = new QTimer(this);
    m_timer->setInterval(1000);
    m_timer->setSingleShot(false);
    connect(m_timer, &QTimer::timeout, this, &SystemMonitorBar::onSampleTimerTimeout);

    connect(&Settings::instance(), &Settings::changed, this, [this](const QString& key) {
        if (key.startsWith(QStringLiteral("monitor/")))
        {
            reloadConfig();
        }
    });

    reloadConfig();

    // Take one baseline sample immediately (not added to the history and not
    // announced with updated()) so rate-based CPU/GPU values are valid on the
    // very first timer tick instead of one interval later. A hidden bar (e.g.
    // placed in the layout but not shown yet) skips the baseline; its first
    // sample happens when it is shown.
    if (samplingActive())
    {
        m_lastSample = m_sampler.sample();
        m_hasSample = true;
        for (auto it = m_widgets.cbegin(); it != m_widgets.cend(); ++it)
        {
            MonitorMetricWidget* widget = it.value();
            if (widget == nullptr)
            {
                continue;
            }
            widget->setSample(m_lastSample);
            widget->setToolTip(metricToolTip(it.key()));
        }
    }
}

SystemMonitorBar::~SystemMonitorBar() = default;

void SystemMonitorBar::setSampleProvider(SampleProvider provider)
{
    // An empty provider falls back to the built-in win::SystemMetricsSampler.
    m_provider = std::move(provider);
}

void SystemMonitorBar::refreshNow()
{
    sampleFromProvider();
}

void SystemMonitorBar::reloadConfig()
{
    auto& settings = Settings::instance();
    m_order = normalizeMetricOrder(
        settings.value(QLatin1String(kOrderKey), QString::fromLatin1(kDefaultOrderText)).toString());
    m_position = normalizeMonitorPosition(
        settings.value(QLatin1String(kPositionKey), QString::fromLatin1(kDefaultPosition)).toString());

    for (const QString& metric : defaultMetricOrder())
    {
        const bool enabled = settings.value(enabledKey(metric), true).toBool();
        m_enabled.insert(metric, enabled);
        m_modes.insert(metric, normalizeMetricMode(
                                   settings.value(modeKey(metric), QString::fromLatin1(kDefaultMode)).toString()));
        if (!enabled)
        {
            m_history.remove(metric);
        }
    }

    rebuildMetricWidgets();
    updateTimerState();

    updateGeometry();
    update();
    emit updated();
}

void SystemMonitorBar::refreshAppearance()
{
    const auto widgets = m_widgets.values();
    for (MonitorMetricWidget* widget : widgets)
    {
        if (widget != nullptr)
        {
            widget->refreshAppearance();
        }
    }
    updateGeometry();
    update();
}

void SystemMonitorBar::rebuildMetricWidgets()
{
    const auto oldWidgets = m_widgets.values();
    m_widgets.clear();
    for (MonitorMetricWidget* widget : oldWidgets)
    {
        if (widget == nullptr)
        {
            continue;
        }
        m_layout->removeWidget(widget);
        delete widget;
    }

    for (const QString& metric : m_order)
    {
        if (!m_enabled.value(metric, false))
        {
            continue;
        }
        const QString mode = m_modes.value(metric, QString::fromLatin1(kDefaultMode));
        auto* widget = new MonitorMetricWidget(metric, mode, this);
        widget->setObjectName(metricObjectName(metric));
        widget->setProperty("monitorMetric", metric);
        widget->setProperty("monitorMode", mode);
        if (metric == QStringLiteral("cpu"))
        {
            widget->setAccessibleName(tr("CPU load"));
        }
        else if (metric == QStringLiteral("ram"))
        {
            widget->setAccessibleName(tr("Memory usage"));
        }
        else
        {
            widget->setAccessibleName(tr("GPU load"));
        }
        widget->setToolTip(metricToolTip(metric));
        widget->setHistory(m_history.value(metric));
        if (m_hasSample)
        {
            widget->setSample(m_lastSample);
        }
        m_layout->addWidget(widget);
        m_widgets.insert(metric, widget);
    }
}

QString SystemMonitorBar::metricToolTip(const QString& metric) const
{
    const win::SystemMetricsSample& sample = m_lastSample;
    if (metric == QStringLiteral("cpu"))
    {
        return tr("CPU load: %1%").arg(roundedPercent(sample.cpuPercent));
    }
    if (metric == QStringLiteral("ram"))
    {
        if (sample.memoryTotalBytes == 0)
        {
            return tr("Memory: not available");
        }
        const int percent = roundedPercent(
            win::SystemMetricsSampler::computeMemoryUsedPercent(sample.memoryTotalBytes, sample.memoryFreeBytes));
        return tr("Memory: %1 GB used, %2 GB free of %3 GB (%4%)")
            .arg(formatGigabytes(sample.memoryUsedBytes), formatGigabytes(sample.memoryFreeBytes),
                 formatGigabytes(sample.memoryTotalBytes))
            .arg(percent);
    }
    if (metric == QStringLiteral("gpu"))
    {
        if (!sample.gpuAvailable)
        {
            return tr("GPU load: not available");
        }
        return tr("GPU load: %1%").arg(roundedPercent(sample.gpuPercent));
    }
    return {};
}

bool SystemMonitorBar::anyMetricEnabled() const
{
    return std::any_of(m_order.cbegin(), m_order.cend(), [this](const QString& metric) {
        return m_enabled.value(metric, false);
    });
}

bool SystemMonitorBar::samplesWhileHidden() const
{
    // "title" placement keeps the bar out of the layout, but its titleText()
    // is shown in the window title, so the hidden bar must stay fresh.
    return m_position == QStringLiteral("title");
}

bool SystemMonitorBar::samplingActive() const
{
    return anyMetricEnabled() && (isVisible() || samplesWhileHidden());
}

void SystemMonitorBar::updateTimerState()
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

void SystemMonitorBar::onSampleTimerTimeout()
{
    if (!isVisible() && !samplesWhileHidden())
    {
        // Visibility was lost without a hideEvent (e.g. a platform window
        // state change): drop the tick and stop until the next show.
        m_timer->stop();
        return;
    }
    sampleFromProvider();
}

void SystemMonitorBar::sampleFromProvider()
{
    const win::SystemMetricsSample sample = m_provider ? m_provider() : m_sampler.sample();
    m_lastSample = sample;
    m_hasSample = true;

    for (const QString& metric : defaultMetricOrder())
    {
        if (!m_enabled.value(metric, false))
        {
            continue;
        }
        QList<double> history = m_history.value(metric);
        history.append(metricSampleValue(metric, sample));
        while (history.size() > kHistorySampleCapacity)
        {
            history.removeFirst();
        }
        m_history.insert(metric, history);
    }

    for (auto it = m_widgets.cbegin(); it != m_widgets.cend(); ++it)
    {
        MonitorMetricWidget* widget = it.value();
        if (widget == nullptr)
        {
            continue;
        }
        widget->setSample(sample);
        widget->setHistory(m_history.value(it.key()));
        widget->setToolTip(metricToolTip(it.key()));
    }

    emit updated();
}

QString SystemMonitorBar::titleText() const
{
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

QStringList SystemMonitorBar::orderedMetrics() const
{
    return m_order;
}

QString SystemMonitorBar::metricMode(const QString& metric) const
{
    if (!isKnownMetric(metric))
    {
        return QString::fromLatin1(kDefaultMode);
    }
    return m_modes.value(metric, QString::fromLatin1(kDefaultMode));
}

bool SystemMonitorBar::isMetricEnabled(const QString& metric) const
{
    return isKnownMetric(metric) && m_enabled.value(metric, false);
}

int SystemMonitorBar::historySampleCount(const QString& metric) const
{
    if (!isMetricEnabled(metric))
    {
        return 0;
    }
    return static_cast<int>(m_history.value(metric).size());
}

QSize SystemMonitorBar::sizeHint() const
{
    const QSize layoutHint = m_layout != nullptr ? m_layout->sizeHint() : QSize();
    const QFontMetrics fm = fontMetrics();
    const int fallbackHeight = fm.height() + 6;
    return QSize(layoutHint.width(), std::max(layoutHint.height(), fallbackHeight));
}

void SystemMonitorBar::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    switch (event->type())
    {
    case QEvent::FontChange:
    case QEvent::PaletteChange:
    case QEvent::ApplicationPaletteChange:
    case QEvent::StyleChange:
        refreshAppearance();
        break;
    default:
        break;
    }
}

void SystemMonitorBar::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    // Hidden bars (including a hidden parent or inactive tab) stop polling.
    // "title" placement stays alive because it displays titleText() there.
    if (!samplesWhileHidden())
    {
        m_timer->stop();
    }
}

void SystemMonitorBar::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // Sample right away so the bar neither waits a full second nor shows a
    // stale reading from before it was hidden.
    if (anyMetricEnabled())
    {
        sampleFromProvider();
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

void SystemMonitorBar::paintEvent(QPaintEvent* event)
{
    Q_UNUSED(event);
    const uistyle::Tokens tokens = uistyle::tokens();
    QPainter painter(this);
    painter.fillRect(rect(), tokens.chrome);
    if (m_position != QStringLiteral("top"))
    {
        // The "top" placement sits right above MainWindow's own top rule, so
        // an extra border here would draw a duplicate line.
        painter.setPen(tokens.lineSoft);
        painter.drawLine(0, 0, width(), 0);
    }
}

} // namespace fc
