#include "fcwin/SystemMetrics.h"

#include <QHash>

#include <algorithm>
#include <cmath>
#include <vector>

#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>

namespace fc::win {
namespace {

constexpr wchar_t gpuEngineCounterPath[] = L"\\GPU Engine(*)\\Utilization Percentage";

quint64 fileTimeToUint64(const FILETIME& fileTime)
{
    return (static_cast<quint64>(fileTime.dwHighDateTime) << 32) | static_cast<quint64>(fileTime.dwLowDateTime);
}

QString engineTypeFromInstanceName(const QString& instanceName)
{
    const QString marker = QStringLiteral("engtype_");
    const qsizetype index = instanceName.indexOf(marker, 0, Qt::CaseInsensitive);
    QString engine = index >= 0 ? instanceName.mid(index + marker.size()).trimmed() : instanceName.trimmed();
    if (engine.isEmpty())
    {
        engine = QStringLiteral("other");
    }
    return engine;
}

} // namespace

struct SystemMetricsSampler::Impl
{
    // CPU baselines from the previous GetSystemTimes() call.
    bool hasCpuBaseline = false;
    quint64 previousIdle = 0;
    quint64 previousKernel = 0;
    quint64 previousUser = 0;

    // PDH GPU query state. The query stays open between samples; it is
    // created lazily on the first sample() and closed in the destructor.
    bool gpuInitAttempted = false;
    bool gpuPermanentlyUnavailable = false;
    PDH_HQUERY gpuQuery = nullptr;
    PDH_HCOUNTER gpuCounter = nullptr;

    ~Impl()
    {
        if (gpuQuery != nullptr)
        {
            PdhCloseQuery(gpuQuery);
            gpuQuery = nullptr;
            gpuCounter = nullptr;
        }
    }

    void sampleGpu(double& percent, bool& available)
    {
        percent = 0.0;
        available = false;
        if (gpuPermanentlyUnavailable)
        {
            return;
        }

        if (!gpuInitAttempted)
        {
            gpuInitAttempted = true;
            PDH_HQUERY query = nullptr;
            if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS)
            {
                gpuPermanentlyUnavailable = true;
                return;
            }
            PDH_HCOUNTER counter = nullptr;
            if (PdhAddEnglishCounterW(query, gpuEngineCounterPath, 0, &counter) != ERROR_SUCCESS)
            {
                PdhCloseQuery(query);
                gpuPermanentlyUnavailable = true;
                return;
            }
            gpuQuery = query;
            gpuCounter = counter;
            // The first collection only establishes the rate baseline: rate
            // counters have no value until a second collection happens. A
            // PDH_NO_DATA failure here is not latched: the query stays open
            // and later ticks retry once a GPU engine reports data.
            PdhCollectQueryData(gpuQuery);
            return;
        }

        if (gpuQuery == nullptr || gpuCounter == nullptr)
        {
            return;
        }
        // A missing GPU (or no process currently using one) can make a
        // collection fail temporarily; retry on the next tick instead of
        // latching the failure forever.
        if (PdhCollectQueryData(gpuQuery) != ERROR_SUCCESS)
        {
            return;
        }

        DWORD bufferSize = 0;
        DWORD itemCount = 0;
        PDH_STATUS status =
            PdhGetFormattedCounterArrayW(gpuCounter, PDH_FMT_DOUBLE, &bufferSize, &itemCount, nullptr);
        if (status != PDH_MORE_DATA && status != PDH_INSUFFICIENT_BUFFER)
        {
            return;
        }
        if (bufferSize == 0)
        {
            available = true;
            percent = 0.0;
            return;
        }

        constexpr int kMaxBufferAttempts = 4;
        std::vector<BYTE> buffer;
        for (int attempt = 0; attempt < kMaxBufferAttempts; ++attempt)
        {
            buffer.resize(bufferSize);
            status = PdhGetFormattedCounterArrayW(
                gpuCounter, PDH_FMT_DOUBLE, &bufferSize, &itemCount,
                reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data()));
            if (status == ERROR_SUCCESS)
            {
                break;
            }
            if (status != PDH_MORE_DATA && status != PDH_INSUFFICIENT_BUFFER)
            {
                return;
            }
            if (bufferSize == 0)
            {
                return;
            }
            // The GPU engine instance list grew between the size query and the
            // read; bufferSize now holds the updated required size. Retry with
            // a freshly sized buffer (old storage is released by resize()).
        }
        if (status != ERROR_SUCCESS)
        {
            return;
        }
        if (buffer.empty())
        {
            available = true;
            percent = 0.0;
            return;
        }

        QList<QPair<QString, double>> engineValues;
        const auto* items = reinterpret_cast<const PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
        engineValues.reserve(static_cast<qsizetype>(itemCount));
        for (DWORD index = 0; index < itemCount; ++index)
        {
            const PDH_FMT_COUNTERVALUE& value = items[index].FmtValue;
            if (value.CStatus != PDH_CSTATUS_VALID_DATA && value.CStatus != PDH_CSTATUS_NEW_DATA)
            {
                continue;
            }
            // szName points into buffer; convert before buffer goes away.
            const QString name = items[index].szName != nullptr
                                     ? QString::fromWCharArray(items[index].szName)
                                     : QString();
            engineValues.append(qMakePair(name, static_cast<double>(value.doubleValue)));
        }

        available = true;
        percent = SystemMetricsSampler::computeGpuPercentFromEngineValues(engineValues);
    }
};

SystemMetricsSampler::SystemMetricsSampler()
    : m_impl(std::make_unique<Impl>())
{
}

SystemMetricsSampler::~SystemMetricsSampler() = default;

SystemMetricsSample SystemMetricsSampler::sample()
{
    SystemMetricsSample result;

    FILETIME idleTime{};
    FILETIME kernelTime{};
    FILETIME userTime{};
    if (GetSystemTimes(&idleTime, &kernelTime, &userTime) != 0)
    {
        const quint64 idle = fileTimeToUint64(idleTime);
        const quint64 kernel = fileTimeToUint64(kernelTime);
        const quint64 user = fileTimeToUint64(userTime);
        if (m_impl->hasCpuBaseline)
        {
            const quint64 idleDelta = idle >= m_impl->previousIdle ? idle - m_impl->previousIdle : 0;
            const quint64 kernelDelta = kernel >= m_impl->previousKernel ? kernel - m_impl->previousKernel : 0;
            const quint64 userDelta = user >= m_impl->previousUser ? user - m_impl->previousUser : 0;
            result.cpuPercent = computeCpuPercent(idleDelta, kernelDelta, userDelta);
        }
        // The first call only records the baseline, so CPU stays 0.0.
        m_impl->hasCpuBaseline = true;
        m_impl->previousIdle = idle;
        m_impl->previousKernel = kernel;
        m_impl->previousUser = user;
    }

    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory) != 0)
    {
        result.memoryTotalBytes = static_cast<quint64>(memory.ullTotalPhys);
        result.memoryFreeBytes = static_cast<quint64>(memory.ullAvailPhys);
        if (result.memoryFreeBytes > result.memoryTotalBytes)
        {
            result.memoryFreeBytes = result.memoryTotalBytes;
        }
        result.memoryUsedBytes = result.memoryTotalBytes - result.memoryFreeBytes;
    }

    m_impl->sampleGpu(result.gpuPercent, result.gpuAvailable);
    return result;
}

double SystemMetricsSampler::computeCpuPercent(quint64 idleDelta, quint64 kernelDelta, quint64 userDelta)
{
    // Convert before adding so huge near-limit deltas cannot overflow.
    const double total = static_cast<double>(kernelDelta) + static_cast<double>(userDelta);
    const double idle = static_cast<double>(idleDelta);
    if (!(total > 0.0) || !std::isfinite(total))
    {
        return 0.0;
    }
    if (!(idle < total))
    {
        // idle is part of kernel; idle >= total means no busy time (or bad input).
        return 0.0;
    }
    const double percent = 100.0 * (total - idle) / total;
    if (!std::isfinite(percent))
    {
        return 0.0;
    }
    return std::clamp(percent, 0.0, 100.0);
}

double SystemMetricsSampler::computeMemoryUsedPercent(quint64 totalBytes, quint64 freeBytes)
{
    if (totalBytes == 0 || freeBytes >= totalBytes)
    {
        return 0.0;
    }
    const double used = static_cast<double>(totalBytes) - static_cast<double>(freeBytes);
    const double percent = 100.0 * used / static_cast<double>(totalBytes);
    if (!std::isfinite(percent))
    {
        return 0.0;
    }
    return std::clamp(percent, 0.0, 100.0);
}

double SystemMetricsSampler::computeGpuPercentFromEngineValues(
    const QList<QPair<QString, double>>& engineValues)
{
    QHash<QString, double> engineSums;
    for (const auto& entry : engineValues)
    {
        const double value = entry.second;
        if (!std::isfinite(value) || value <= 0.0)
        {
            continue;
        }
        engineSums[engineTypeFromInstanceName(entry.first)] += value;
    }

    double busiest = 0.0;
    for (auto it = engineSums.cbegin(); it != engineSums.cend(); ++it)
    {
        busiest = std::max(busiest, it.value());
    }
    if (!std::isfinite(busiest))
    {
        return 0.0;
    }
    return std::clamp(busiest, 0.0, 100.0);
}

} // namespace fc::win
