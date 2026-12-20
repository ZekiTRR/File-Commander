#pragma once

#include <QList>
#include <QPair>
#include <QString>
#include <QtGlobal>

#include <memory>

namespace fc::win {

// One system monitor sample: CPU load in percent, physical memory usage and
// GPU load in percent. GPU counters may be missing on some systems; callers
// must check gpuAvailable before showing gpuPercent as a real value.
struct SystemMetricsSample
{
    double cpuPercent = 0.0; // 0..100
    quint64 memoryTotalBytes = 0;
    quint64 memoryUsedBytes = 0;
    quint64 memoryFreeBytes = 0; // total - used
    double gpuPercent = 0.0;     // 0..100
    bool gpuAvailable = false;   // false if GPU counters are missing or failed
};

// Samples CPU load (GetSystemTimes deltas), physical memory usage
// (GlobalMemoryStatusEx) and GPU utilization (PDH "GPU Engine" counters).
// The sampler keeps the previous CPU counters and the PDH query between
// calls, so create one instance and keep calling sample(). The very first
// CPU and GPU samples are always 0 / unavailable because both require two
// readings; subsequent samples report real values. If GPU performance
// counters cannot be opened at all, the sampler records that once and does
// not retry on every tick (gpuAvailable stays false).
class SystemMetricsSampler
{
public:
    SystemMetricsSampler();
    ~SystemMetricsSampler();
    SystemMetricsSampler(const SystemMetricsSampler&) = delete;
    SystemMetricsSampler& operator=(const SystemMetricsSampler&) = delete;

    [[nodiscard]] SystemMetricsSample sample();

    // Pure helpers, exposed for tests and reuse.
    //
    // idleDelta is part of kernelDelta (as reported by GetSystemTimes), so
    // the busy share is (kernelDelta + userDelta - idleDelta) / (kernelDelta +
    // userDelta). Non-positive totals, idle >= total and non-finite results
    // yield 0; the result is clamped to 0..100.
    [[nodiscard]] static double computeCpuPercent(quint64 idleDelta, quint64 kernelDelta, quint64 userDelta);
    // Used physical memory share in percent; 0 when total is 0 or free
    // covers the whole amount, clamped to 0..100.
    [[nodiscard]] static double computeMemoryUsedPercent(quint64 totalBytes, quint64 freeBytes);
    // Aggregates PDH GPU Engine instance values ("pid_1234_engtype_3D",
    // "pid_5678_engtype_Copy", ...): values are summed per engine type (the
    // suffix after "engtype_", or the full instance name when absent) and the
    // busiest engine type is returned, matching Task Manager. Negative and
    // non-finite values are ignored; the result is clamped to 0..100. An
    // empty list yields 0.
    [[nodiscard]] static double computeGpuPercentFromEngineValues(const QList<QPair<QString, double>>& engineValues);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace fc::win
