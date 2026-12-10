#include "fccore/DirectorySnapshot.h"
#include "fccore/NaturalCompare.h"
#include "fcui/FileTableModel.h"
#include "fcwin/DirectoryReader.h"

#include <QCoreApplication>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <execution>
#include <format>
#include <iostream>
#include <numeric>
#include <random>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

std::shared_ptr<const fc::DirectorySnapshot> makeSnapshot(std::size_t count)
{
    std::mt19937 rng(42);
    std::vector<fc::Entry> entries(count);
    std::vector<char16_t> names;
    names.reserve(count * 16);

    for (std::size_t i = 0; i < count; ++i)
    {
        const QString name = QStringLiteral("file_%1_%2.txt").arg(rng() % 100000).arg(i);
        fc::Entry entry;
        entry.nameOffset = static_cast<std::uint32_t>(names.size());
        entry.nameLength = static_cast<std::uint16_t>(name.size());
        entry.size = rng() % 1000000;
        entry.times.modified = static_cast<std::int64_t>(i);
        names.insert(names.end(), name.utf16(), name.utf16() + name.size());
        entries[i] = entry;
    }
    return std::make_shared<const fc::DirectorySnapshot>(std::move(entries), std::move(names));
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);

    constexpr std::size_t count = 100000;
    const auto snapshot = makeSnapshot(count);
    std::cout << std::format("snapshot: {} entries, {} UTF-16 code units\n",
                            snapshot->size(),
                            snapshot->entries().size());

    {
        std::vector<std::uint32_t> order(count);
        std::iota(order.begin(), order.end(), 0U);
        const auto start = Clock::now();
        std::ranges::sort(order, [&snapshot](std::uint32_t lhs, std::uint32_t rhs) {
            return fc::naturalCompare(snapshot->nameAt(lhs), snapshot->nameAt(rhs)) < 0;
        });
        std::cout << std::format("natural sort 100k (lazy):     {:8.1f} ms\n", msSince(start));
    }

    {
        const auto buildStart = Clock::now();
        std::vector<std::string> keys(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            fc::appendNaturalKey(snapshot->nameAt(i), keys[i]);
        }
        const double buildMs = msSince(buildStart);

        std::vector<std::uint32_t> order(count);
        std::iota(order.begin(), order.end(), 0U);
        const auto start = Clock::now();
        std::ranges::sort(order, [&keys](std::uint32_t lhs, std::uint32_t rhs) {
            return fc::compareNaturalKeys(keys[lhs], keys[rhs]) < 0;
        });
        std::cout << std::format("natural sort 100k (keys):     {:8.1f} ms (key build {:.1f} ms, KPI <= 15)\n",
                                msSince(start),
                                buildMs);

        // Parallel variant (MSVC STL parallel algorithms).
        const auto comparator = [&keys](std::uint32_t lhs, std::uint32_t rhs) {
            return fc::compareNaturalKeys(keys[lhs], keys[rhs]) < 0;
        };
        std::iota(order.begin(), order.end(), 0U);
        std::sort(std::execution::par_unseq, order.begin(), order.end(), comparator); // warm-up
        std::iota(order.begin(), order.end(), 0U);
        const auto parallelStart = Clock::now();
        std::sort(std::execution::par_unseq, order.begin(), order.end(), comparator);
        std::cout << std::format("natural sort 100k (par):      {:8.1f} ms\n", msSince(parallelStart));
    }

    {
        fc::FileTableModel model;
        const auto start = Clock::now();
        model.setSnapshot(snapshot);
        std::cout << std::format("model setSnapshot 100k:       {:8.1f} ms\n", msSince(start));

        const auto sortStart = Clock::now();
        model.sort(fc::FileTableModel::SizeColumn, Qt::DescendingOrder);
        std::cout << std::format("model sort by size 100k:      {:8.1f} ms\n", msSince(sortStart));

        const auto nameStart = Clock::now();
        model.sort(fc::FileTableModel::NameColumn, Qt::AscendingOrder);
        std::cout << std::format("model sort by name 100k:      {:8.1f} ms\n", msSince(nameStart));
    }

    if (argc > 1)
    {
        const QString path = QString::fromLocal8Bit(argv[1]);
        const auto start = Clock::now();
        const auto result = fc::win::readDirectory(path);
        const double elapsed = msSince(start);
        if (result)
        {
            std::cout << std::format("readDirectory {:<6} entries: {:8.1f} ms ({})\n",
                                    (*result)->size(),
                                    elapsed,
                                    path.toStdString());
        }
        else
        {
            std::cout << "readDirectory failed: " << result.error().message.toStdString() << '\n';
        }
    }
    return 0;
}
