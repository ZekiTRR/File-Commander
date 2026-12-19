#include "ArchiveBackend.h"
#include "ArchiveUtils.h"

#include "fpfs/PackerPluginBridge.h"

#include <QByteArray>
#include <QString>

#include <algorithm>
#include <cstdint>
#include <exception>
#include <expected>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace fc::detail {

namespace {

// Reads entries of an archive handled by a packer plugin (Total Commander
// WCX through the fcui bridge). Each entry's payload is fetched through the
// streamEntry hook, which delivers the whole entry sequentially; readChunked
// slices that stream to the requested window/chunk size.
class WcxBackend final : public ArchiveBackend
{
public:
    WcxBackend(QString archivePath, QString password, std::shared_ptr<const PackerPluginHooks> hooks,
               std::vector<QString> entryPaths)
        : m_archivePath(std::move(archivePath)),
          m_password(std::move(password)),
          m_hooks(std::move(hooks)),
          m_entryPaths(std::move(entryPaths))
    {
    }

    [[nodiscard]] std::expected<QByteArray, QString> read(const EntryLocation& location) const override
    {
        if (m_hooks == nullptr || !m_hooks->streamEntry) {
            return std::unexpected(QStringLiteral("Packer plugin bridge is not available"));
        }
        const std::optional<QString> innerPath = pathFor(location);
        if (!innerPath) {
            return std::unexpected(QStringLiteral("Packer plugin entry index out of range"));
        }
        QByteArray data;
        const ArchiveChunkCallback sink = [&data](const QByteArray& chunk) -> std::expected<void, QString> {
            data.append(chunk);
            return std::expected<void, QString>{};
        };
        try {
            std::expected<void, QString> streamed =
                m_hooks->streamEntry(m_archivePath, *innerPath, m_password, sink, CancelToken{});
            if (!streamed) {
                return std::unexpected(streamed.error());
            }
        } catch (const std::exception& error) {
            return std::unexpected(QStringLiteral("Packer plugin failed to read %1: %2")
                                       .arg(*innerPath, QString::fromUtf8(error.what())));
        } catch (...) {
            return std::unexpected(QStringLiteral("Packer plugin failed to read %1").arg(*innerPath));
        }
        return data;
    }

    [[nodiscard]] std::expected<void, QString> readChunked(const EntryLocation& location, std::uint64_t offset,
                                                           std::int64_t length, std::size_t chunkSize,
                                                           const ChunkSink& sink,
                                                           const CancelToken& cancel) const override
    {
        if (!sink) {
            return std::unexpected(QStringLiteral("Chunk sink is required"));
        }
        if (m_hooks == nullptr || !m_hooks->streamEntry) {
            return std::unexpected(QStringLiteral("Packer plugin bridge is not available"));
        }
        const std::optional<QString> innerPath = pathFor(location);
        if (!innerPath) {
            return std::unexpected(QStringLiteral("Packer plugin entry index out of range"));
        }
        if (cancel.isCancelled()) {
            return std::unexpected(QStringLiteral("Reading cancelled"));
        }

        ChunkRangeFilter filter;
        filter.offset = offset;
        filter.length = length;
        const std::size_t step = sanitizeChunkSize(chunkSize);
        // The hook streams the whole entry sequentially; slice it into
        // chunkSize pieces and forward only the [offset, offset+length)
        // window to the caller's sink.
        const ArchiveChunkCallback rawSink =
            [&filter, &sink, &cancel, step](const QByteArray& raw) -> std::expected<void, QString> {
            for (qsizetype pos = 0; pos < raw.size(); pos += static_cast<qsizetype>(step)) {
                if (filter.satisfied()) {
                    return std::expected<void, QString>{};
                }
                if (cancel.isCancelled()) {
                    return std::unexpected(QStringLiteral("Reading cancelled"));
                }
                const qsizetype pieceSize = std::min<qsizetype>(raw.size() - pos, static_cast<qsizetype>(step));
                if (auto pushed = filter.push(raw.mid(pos, pieceSize), sink, cancel); !pushed) {
                    return pushed;
                }
            }
            return std::expected<void, QString>{};
        };

        try {
            std::expected<void, QString> streamed =
                m_hooks->streamEntry(m_archivePath, *innerPath, m_password, rawSink, cancel);
            if (!streamed) {
                return std::unexpected(streamed.error());
            }
        } catch (const std::exception& error) {
            return std::unexpected(QStringLiteral("Packer plugin failed to read %1: %2")
                                       .arg(*innerPath, QString::fromUtf8(error.what())));
        } catch (...) {
            return std::unexpected(QStringLiteral("Packer plugin failed to read %1").arg(*innerPath));
        }
        return {};
    }

private:
    [[nodiscard]] std::optional<QString> pathFor(const EntryLocation& location) const
    {
        if (location.entryIndex >= m_entryPaths.size()) {
            return std::nullopt;
        }
        return m_entryPaths[location.entryIndex];
    }

    QString m_archivePath;
    QString m_password;
    std::shared_ptr<const PackerPluginHooks> m_hooks;
    // entryIndex -> archive-relative path passed back to the plugin hook.
    std::vector<QString> m_entryPaths;
};

}  // namespace

std::expected<OpenedArchive, QString> openPackerPluginArchive(const QString& archivePath, const QString& password)
{
    const std::shared_ptr<const PackerPluginHooks> hooks = packerPluginHooksSnapshot();
    if (hooks == nullptr || !hooks->listEntries) {
        return std::unexpected(QStringLiteral("No packer plugin bridge is installed for %1").arg(archivePath));
    }

    std::expected<std::vector<ArchiveEntry>, QString> listed =
        std::unexpected(QStringLiteral("Packer plugin failed to list %1").arg(archivePath));
    try {
        listed = hooks->listEntries(archivePath, password);
    } catch (const std::exception& error) {
        return std::unexpected(QStringLiteral("Packer plugin failed to list %1: %2")
                                   .arg(archivePath, QString::fromUtf8(error.what())));
    } catch (...) {
        return std::unexpected(QStringLiteral("Packer plugin failed to list %1").arg(archivePath));
    }
    if (!listed) {
        return std::unexpected(listed.error());
    }

    OpenedArchive opened;
    std::vector<QString> entryPaths;
    entryPaths.reserve(listed->size());
    opened.entries.reserve(listed->size());
    for (ArchiveEntry& raw : *listed) {
        const bool isDirectory = raw.isDirectory || raw.path.endsWith(u'/') || raw.path.endsWith(u'\\');
        const std::optional<QString> normalized = normalizeArchivePath(raw.path);
        if (!normalized || normalized->isEmpty()) {
            opened.warnings.push_back({raw.path, QStringLiteral("Unsafe or empty WCX entry name skipped")});
            continue;
        }
        BackendEntry item;
        item.entry = std::move(raw);
        item.entry.path = *normalized;
        item.entry.isDirectory = isDirectory;
        item.location.entryIndex = static_cast<std::uint32_t>(entryPaths.size());
        entryPaths.push_back(item.entry.path);
        opened.entries.push_back(std::move(item));
    }
    opened.backend = std::make_unique<WcxBackend>(archivePath, password, hooks, std::move(entryPaths));
    return opened;
}

}  // namespace fc::detail
