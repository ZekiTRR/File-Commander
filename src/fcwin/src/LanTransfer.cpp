#include "fcwin/LanTransfer.h"

#include "fccore/Settings.h"

#include <QByteArray>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSysInfo>
#include <QUuid>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <bcrypt.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace fc::win {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::uintptr_t invalidSocket = static_cast<std::uintptr_t>(INVALID_SOCKET);

Clock::time_point deadlineAfter(int timeoutMs)
{
    return Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
}

bool isSocketValid(std::uintptr_t raw)
{
    return raw != 0 && raw != invalidSocket;
}

QString socketError(const QString& context)
{
    return QStringLiteral("%1 (Winsock error %2)").arg(context).arg(WSAGetLastError());
}

struct WsaGuard
{
    bool started = false;

    WsaGuard()
    {
        WSADATA data{};
        started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    WsaGuard(const WsaGuard&) = delete;
    WsaGuard& operator=(const WsaGuard&) = delete;
    ~WsaGuard()
    {
        if (started) {
            WSACleanup();
        }
    }
};

struct SocketHandle
{
    SOCKET socket = INVALID_SOCKET;

    explicit SocketHandle(SOCKET value = INVALID_SOCKET) : socket(value) {}
    SocketHandle(const SocketHandle&) = delete;
    SocketHandle& operator=(const SocketHandle&) = delete;
    SocketHandle(SocketHandle&& other) noexcept : socket(other.socket) { other.socket = INVALID_SOCKET; }
    ~SocketHandle() { reset(); }
    void reset(SOCKET value = INVALID_SOCKET)
    {
        if (socket != INVALID_SOCKET) {
            closesocket(socket);
        }
        socket = value;
    }
};

void setSocketTimeouts(SOCKET socket, int receiveMs, int sendMs)
{
    const DWORD receive = static_cast<DWORD>(std::max(0, receiveMs));
    const DWORD send = static_cast<DWORD>(std::max(0, sendMs));
    setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&receive), sizeof(receive));
    setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&send), sizeof(send));
}

void setTcpNoDelay(SOCKET socket)
{
    BOOL enabled = TRUE;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&enabled), sizeof(enabled));
}

// Blocking buffered stream over one connected socket. Short socket timeouts
// keep the cancellation flag responsive; every operation also has an
// explicit deadline. One instance per connection, used from one thread.
class SocketStream
{
public:
    SocketStream(SOCKET socket, const std::atomic<bool>* cancelled, const std::atomic<bool>* stopping,
                 int stallTimeoutMs)
        : socket_(socket), cancelled_(cancelled), stopping_(stopping), stallTimeoutMs_(std::max(1, stallTimeoutMs))
    {}

    [[nodiscard]] bool cancelled() const
    {
        return (cancelled_ != nullptr && cancelled_->load()) || (stopping_ != nullptr && stopping_->load());
    }

    [[nodiscard]] bool sendLine(const QByteArray& payloadWithoutNewline, Clock::time_point deadline)
    {
        QByteArray framed = payloadWithoutNewline;
        framed.append('\n');
        return sendAll(framed.constData(), framed.size(), deadline);
    }

    // Raw payload send with an inactivity (stall) deadline instead of an
    // absolute one, so arbitrarily large files are fine on a live link.
    [[nodiscard]] bool sendAllStreaming(const char* data, std::size_t length)
    {
        std::size_t sent = 0;
        Clock::time_point lastProgress = Clock::now();
        while (sent < length) {
            if (cancelled()) {
                return false;
            }
            const int chunk = static_cast<int>(std::min<std::size_t>(length - sent, 1024 * 1024));
            const int result = ::send(socket_, data + sent, chunk, 0);
            if (result > 0) {
                sent += static_cast<std::size_t>(result);
                lastProgress = Clock::now();
                continue;
            }
            if (!isTimeoutOrWouldBlock()) {
                return false;
            }
            if (Clock::now() - lastProgress > std::chrono::milliseconds(stallTimeoutMs_)) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool readLine(std::size_t maxBytes, Clock::time_point deadline, QString& out)
    {
        for (;;) {
            const qsizetype newline = buffer_.indexOf('\n');
            if (newline >= 0) {
                if (static_cast<std::size_t>(newline) > maxBytes) {
                    return false;
                }
                QByteArray line = buffer_.left(newline);
                if (line.endsWith('\r')) {
                    line.chop(1);
                }
                buffer_.remove(0, newline + 1);
                out = QString::fromUtf8(line);
                return true;
            }
            if (buffer_.size() > static_cast<qsizetype>(maxBytes) || cancelled() || Clock::now() >= deadline) {
                return false;
            }
            if (!fillMore(deadline)) {
                return false;
            }
        }
    }

    // Returns >0 bytes copied, or -1 on EOF/error/cancel/deadline. Leftover
    // bytes buffered while reading a line are drained first, so a header
    // line immediately followed by payload bytes loses nothing.
    [[nodiscard]] qsizetype readSome(char* destination, qsizetype maxBytes, Clock::time_point deadline)
    {
        if (!buffer_.isEmpty()) {
            const qsizetype count = std::min<qsizetype>(maxBytes, buffer_.size());
            std::memcpy(destination, buffer_.constData(), static_cast<std::size_t>(count));
            buffer_.remove(0, count);
            return count;
        }
        while (!cancelled() && Clock::now() < deadline) {
            const int wanted = static_cast<int>(std::min<qsizetype>(maxBytes, 1024 * 1024));
            const int received = ::recv(socket_, destination, wanted, 0);
            if (received > 0) {
                return received;
            }
            if (received == 0 || !isTimeoutOrWouldBlock()) {
                return -1;
            }
        }
        return -1;
    }

private:
    [[nodiscard]] bool isTimeoutOrWouldBlock() const
    {
        const int error = WSAGetLastError();
        return error == WSAETIMEDOUT || error == WSAEWOULDBLOCK;
    }

    [[nodiscard]] bool sendAll(const char* data, std::size_t length, Clock::time_point deadline)
    {
        std::size_t sent = 0;
        while (sent < length) {
            if (cancelled() || Clock::now() >= deadline) {
                return false;
            }
            const int chunk = static_cast<int>(std::min<std::size_t>(length - sent, 1024 * 1024));
            const int result = ::send(socket_, data + sent, chunk, 0);
            if (result > 0) {
                sent += static_cast<std::size_t>(result);
                continue;
            }
            if (result == 0 || !isTimeoutOrWouldBlock()) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool fillMore(Clock::time_point deadline)
    {
        (void)deadline;  // the socket timeout bounds each recv; callers re-check
        std::array<char, 16384> chunk{};
        const int received = ::recv(socket_, chunk.data(), static_cast<int>(chunk.size()), 0);
        if (received > 0) {
            buffer_.append(chunk.data(), received);
            return true;
        }
        if (received == 0) {
            return false;
        }
        return isTimeoutOrWouldBlock() && !cancelled();
    }

    SOCKET socket_;
    const std::atomic<bool>* cancelled_;
    const std::atomic<bool>* stopping_;
    int stallTimeoutMs_;
    QByteArray buffer_;
};

// Streaming SHA-256 over Windows CNG (same pattern as Hash.cpp).
class Sha256
{
public:
    Sha256()
    {
        NTSTATUS status = BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
        if (status < 0) {
            return;
        }
        DWORD objectLength = 0;
        DWORD propertyLength = 0;
        status = BCryptGetProperty(algorithm_, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectLength),
                                   sizeof(objectLength), &propertyLength, 0);
        if (status < 0 || objectLength == 0) {
            return;
        }
        object_.resize(objectLength);
        status = BCryptCreateHash(algorithm_, &hash_, object_.data(), objectLength, nullptr, 0, 0);
        ok_ = status >= 0 && hash_ != nullptr;
    }
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    ~Sha256()
    {
        if (hash_ != nullptr) {
            BCryptDestroyHash(hash_);
        }
        if (algorithm_ != nullptr) {
            BCryptCloseAlgorithmProvider(algorithm_, 0);
        }
    }

    [[nodiscard]] bool ok() const { return ok_; }

    [[nodiscard]] bool add(const char* data, std::size_t length)
    {
        if (!ok_ || length == 0) {
            return ok_;
        }
        const NTSTATUS status =
            BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), static_cast<ULONG>(length), 0);
        return status >= 0;
    }

    [[nodiscard]] bool finishHex(QString& out) const
    {
        if (!ok_) {
            return false;
        }
        DWORD hashLength = 0;
        DWORD propertyLength = 0;
        const NTSTATUS propertyStatus =
            BCryptGetProperty(algorithm_, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLength), sizeof(hashLength),
                              &propertyLength, 0);
        if (propertyStatus < 0 || hashLength == 0) {
            return false;
        }
        std::vector<unsigned char> digest(hashLength);
        const NTSTATUS status = BCryptFinishHash(hash_, digest.data(), hashLength, 0);
        if (status < 0) {
            return false;
        }
        out = QString::fromLatin1(
            QByteArray(reinterpret_cast<const char*>(digest.data()), static_cast<qsizetype>(digest.size())).toHex());
        return true;
    }

private:
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
    std::vector<unsigned char> object_;
    bool ok_ = false;
};

[[nodiscard]] bool randomConfirmationCode(QString& out)
{
    // Rejection sampling: no modulo bias in the 6-digit value.
    constexpr std::uint32_t modulus = 1000000;
    constexpr std::uint32_t limit = 0xFFFFFFFFu - (0xFFFFFFFFu % modulus);
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint32_t value = 0;
        const NTSTATUS status =
            BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        if (status < 0) {
            return false;
        }
        if (value < limit) {
            out = QStringLiteral("%1").arg(value % modulus, 6, 10, QLatin1Char('0'));
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool constantTimeEquals(const QString& left, const QString& right)
{
    const QByteArray a = left.toLatin1();
    const QByteArray b = right.toLatin1();
    unsigned char diff = a.size() == b.size() ? 0 : 1;
    const std::size_t count = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < count; ++i) {
        const unsigned char x = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        const unsigned char y = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff = static_cast<unsigned char>(diff | static_cast<unsigned char>(x ^ y));
    }
    return diff == 0;
}

[[nodiscard]] bool isSixDigitCode(const QString& text)
{
    if (text.size() != lanMaxCodeLength) {
        return false;
    }
    for (const QChar ch : text) {
        if (!ch.isDigit()) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool parseJsonObject(const QByteArray& bytes, QJsonObject& out)
{
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return false;
    }
    out = document.object();
    return true;
}

[[nodiscard]] QByteArray jsonLineBytes(const QJsonObject& object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

[[nodiscard]] bool writeAllFile(QFile& file, const char* data, qsizetype length)
{
    qsizetype written = 0;
    while (written < length) {
        const qint64 result = file.write(data + written, length - written);
        if (result <= 0) {
            return false;
        }
        written += result;
    }
    return true;
}

[[nodiscard]] bool connectWithTimeout(SOCKET socket, const sockaddr_in& address, int timeoutMs,
                                      const std::atomic<bool>* cancelled)
{
    DWORD nonBlocking = 1;
    ioctlsocket(socket, FIONBIO, &nonBlocking);
    bool connected = false;
    const int result = ::connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
    if (result == 0) {
        connected = true;
    } else if (WSAGetLastError() == WSAEWOULDBLOCK) {
        const Clock::time_point deadline = deadlineAfter(std::max(1, timeoutMs));
        while (Clock::now() < deadline && (cancelled == nullptr || !cancelled->load())) {
            fd_set writeSet;
            FD_ZERO(&writeSet);
            FD_SET(socket, &writeSet);
            timeval interval{};
            interval.tv_sec = 0;
            interval.tv_usec = 100000;  // 100 ms slices so cancellation stays responsive
            const int selected = ::select(0, nullptr, &writeSet, nullptr, &interval);
            if (selected > 0) {
                int socketError = 0;
                int errorLength = sizeof(socketError);
                const int optionResult =
                    getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&socketError), &errorLength);
                connected = optionResult == 0 && socketError == 0;
                break;
            }
            if (selected == SOCKET_ERROR) {
                break;
            }
        }
    }
    DWORD blocking = 0;
    ioctlsocket(socket, FIONBIO, &blocking);
    return connected;
}

}  // namespace

QString LanTransfer::displayName(const QString& raw, const QString& fallback)
{
    QString cleaned;
    for (const QChar ch : raw) {
        const ushort code = ch.unicode();
        if (code >= 0x20 && code != 0x7F) {
            cleaned += ch;
        }
    }
    cleaned = cleaned.simplified();
    if (cleaned.size() > 128) {
        cleaned = cleaned.left(128).trimmed();
    }
    return cleaned.isEmpty() ? fallback : cleaned;
}

QString LanTransfer::sanitizeFileName(const QString& rawName)
{
    QString name = rawName;
    name.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const int slash = name.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0) {
        name = name.mid(slash + 1);
    }

    QString out;
    out.reserve(name.size());
    for (const QChar ch : name) {
        const ushort code = ch.unicode();
        if (code < 0x20 || code == 0x7F || QStringLiteral("<>:\"|?*").contains(ch)) {
            out += QLatin1Char('_');
        } else {
            out += ch;
        }
    }
    out = out.trimmed();
    while (!out.isEmpty() && (out.endsWith(QLatin1Char('.')) || out.endsWith(QLatin1Char(' ')))) {
        out.chop(1);
    }
    if (out.isEmpty() || out == QStringLiteral(".") || out == QStringLiteral("..")) {
        return QStringLiteral("file");
    }

    // Windows reserved device names (with any extension) must never be used.
    const QString stemUpper =
        out.left(out.indexOf(QLatin1Char('.')) < 0 ? out.size() : out.indexOf(QLatin1Char('.'))).toUpper();
    static constexpr std::array<const char*, 22> reservedNames = {
        "CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
        "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
    for (const char* reserved : reservedNames) {
        if (stemUpper == QLatin1String(reserved)) {
            out.prepend(QLatin1Char('_'));
            break;
        }
    }

    if (out.size() > 255) {
        const int dot = out.lastIndexOf(QLatin1Char('.'));
        QString extension;
        QString stem = out;
        if (dot > 0 && out.size() - dot <= 16) {
            extension = out.mid(dot);
            stem = out.left(dot);
        }
        stem = stem.left(255 - extension.size());
        while (stem.endsWith(QLatin1Char('.')) || stem.endsWith(QLatin1Char(' '))) {
            stem.chop(1);
        }
        out = stem + extension;
        if (out.isEmpty()) {
            return QStringLiteral("file");
        }
    }
    return out;
}

QString LanTransfer::uniqueDestinationPath(const QString& directory, const QString& sanitizedName)
{
    const QString base = sanitizeFileName(sanitizedName);
    const int dot = base.lastIndexOf(QLatin1Char('.'));
    const QString stem = dot > 0 ? base.left(dot) : base;
    const QString extension = dot > 0 ? base.mid(dot) : QString{};
    for (int suffix = 0; suffix < 10000; ++suffix) {
        const QString candidateName =
            suffix == 0 ? base
                        : (extension.isEmpty() ? QStringLiteral("%1 (%2)").arg(stem).arg(suffix)
                                               : QStringLiteral("%1 (%2)%3").arg(stem).arg(suffix).arg(extension));
        const QString path = QDir(directory).filePath(candidateName);
        const QFileInfo info(path);
        if (!info.exists() && !info.isSymLink()) {
            return path;
        }
    }
    // Practically unreachable; still no-overwrite and inside the directory.
    return QDir(directory).filePath(base + QStringLiteral(".fc-lan-") +
                                    QUuid::createUuid().toString(QUuid::WithoutBraces).left(8));
}

std::expected<std::vector<LanTransfer::ResolvedSendFile>, QString>
LanTransfer::collectSendFiles(const QStringList& paths)
{
    std::vector<ResolvedSendFile> files;
    std::uint64_t totalBytes = 0;
    const auto appendFile = [&](const QString& sourcePath, const QFileInfo& info) -> std::expected<void, QString> {
        if (files.size() >= lanMaxFilesPerOffer) {
            return std::unexpected(QStringLiteral("Too many files: at most %1 per transfer.").arg(lanMaxFilesPerOffer));
        }
        const auto size = static_cast<std::uint64_t>(std::max<qint64>(0, info.size()));
        if (size > std::numeric_limits<std::uint64_t>::max() - totalBytes) {
            return std::unexpected(QStringLiteral("Selected files are too large in total."));
        }
        totalBytes += size;
        files.push_back(ResolvedSendFile{sourcePath, sanitizeFileName(info.fileName()), size});
        return {};
    };

    for (const QString& rawPath : paths) {
        const QString path = rawPath.trimmed();
        if (path.isEmpty()) {
            continue;
        }
        const QFileInfo info(path);
        if (info.isSymLink()) {
            return std::unexpected(
                QStringLiteral("Refusing to send a symbolic link: %1. Choose the real file.").arg(path));
        }
        if (!info.exists()) {
            return std::unexpected(QStringLiteral("Path does not exist: %1").arg(path));
        }
        if (info.isFile()) {
            if (const auto appended = appendFile(QDir::cleanPath(path), info); !appended) {
                return std::unexpected(appended.error());
            }
            continue;
        }
        if (!info.isDir()) {
            return std::unexpected(QStringLiteral("Not a regular file or folder: %1").arg(path));
        }
        // Folder: every regular file below it, flattened to basenames.
        // Symlinks inside are skipped, never followed.
        std::vector<ResolvedSendFile> nested;
        QDirIterator iterator(QDir::cleanPath(path), QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot,
                              QDirIterator::Subdirectories); // symlinks are not followed by default
        while (iterator.hasNext()) {
            const QString entryPath = iterator.next();
            const QFileInfo entryInfo(entryPath);
            if (entryInfo.isSymLink() || !entryInfo.isFile()) {
                continue;
            }
            const auto size = static_cast<std::uint64_t>(std::max<qint64>(0, entryInfo.size()));
            nested.push_back(
                ResolvedSendFile{QDir::cleanPath(entryPath), sanitizeFileName(entryInfo.fileName()), size});
        }
        std::sort(nested.begin(), nested.end(),
                  [](const ResolvedSendFile& a, const ResolvedSendFile& b) { return a.sourcePath < b.sourcePath; });
        for (const ResolvedSendFile& entry : nested) {
            const QFileInfo entryInfo(entry.sourcePath);
            if (const auto appended = appendFile(entry.sourcePath, entryInfo); !appended) {
                return std::unexpected(appended.error());
            }
        }
    }

    if (files.empty()) {
        return std::unexpected(QStringLiteral("No regular files to send (empty folders and symlinks are skipped)."));
    }
    return files;
}

std::expected<std::vector<LanFileInfo>, QString> LanTransfer::previewSendFiles(const QStringList& paths)
{
    const auto collected = collectSendFiles(paths);
    if (!collected) {
        return std::unexpected(collected.error());
    }
    std::vector<LanFileInfo> preview;
    preview.reserve(collected->size());
    for (const ResolvedSendFile& file : *collected) {
        preview.push_back(LanFileInfo{file.name, file.size});
    }
    return preview;
}

LanTransfer::LanTransfer() : instanceId_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {}

LanTransfer::~LanTransfer()
{
    stopListening();
}

bool LanTransfer::setConfig(const LanTransferConfig& config)
{
    if (config.discoveryUdpPort == 0 || config.transferTcpPort == 0 ||
        config.discoveryUdpPort == config.transferTcpPort || config.offerDecisionTimeoutMs < 0 ||
        config.confirmationTimeoutMs < 0 || config.stallTimeoutMs < 0 || config.connectTimeoutMs < 0 ||
        config.discoveryAnnounceIntervalMs < 0) {
        return false;
    }
    const std::lock_guard lock(configMutex_);
    const std::lock_guard stateLock(stateMutex_);
    if (listening_) {
        return false;
    }
    config_ = config;
    return true;
}

LanTransferConfig LanTransfer::config() const
{
    const std::lock_guard lock(configMutex_);
    return config_;
}

QString LanTransfer::deviceName() const
{
    const QString configured = Settings::instance().value(QLatin1String(lanDeviceNameSettingsKey)).toString();
    return displayName(configured, displayName(QSysInfo::machineHostName(), QStringLiteral("File Commander")));
}

void LanTransfer::setDeviceName(const QString& name)
{
    const QString cleaned = displayName(name, QString{});
    if (cleaned.isEmpty()) {
        Settings::instance().remove(QLatin1String(lanDeviceNameSettingsKey));
    } else {
        Settings::instance().setValue(QLatin1String(lanDeviceNameSettingsKey), cleaned);
    }
    Settings::instance().sync();
}

void LanTransfer::setCallbacks(LanTransferCallbacks callbacks)
{
    const std::lock_guard lock(callbacksMutex_);
    callbacks_ = std::move(callbacks);
}

LanTransferCallbacks LanTransfer::storedCallbacks() const
{
    const std::lock_guard lock(callbacksMutex_);
    return callbacks_;
}

bool LanTransfer::isListening() const
{
    const std::lock_guard lock(stateMutex_);
    return listening_;
}

bool LanTransfer::isSending() const
{
    return sending_.load();
}

bool LanTransfer::isReceiving() const
{
    return receiving_.load();
}

bool LanTransfer::acceptIncomingOffer(const QString& offerId, const QString& destinationDirectory)
{
    if (offerId.isEmpty() || destinationDirectory.trimmed().isEmpty() || !QFileInfo(destinationDirectory).isDir()) {
        return false;
    }
    {
        const std::lock_guard lock(offerMutex_);
        if (pendingOffer_.offerId != offerId || pendingOffer_.decided) {
            return false;
        }
        pendingOffer_.decided = true;
        pendingOffer_.accepted = true;
        pendingOffer_.destinationDirectory = QDir::cleanPath(destinationDirectory);
    }
    offerCv_.notify_all();
    return true;
}

bool LanTransfer::rejectIncomingOffer(const QString& offerId)
{
    {
        const std::lock_guard lock(offerMutex_);
        if (pendingOffer_.offerId != offerId || pendingOffer_.decided) {
            return false;
        }
        pendingOffer_.decided = true;
        pendingOffer_.accepted = false;
        pendingOffer_.destinationDirectory.clear();
    }
    offerCv_.notify_all();
    return true;
}

void LanTransfer::rejectPendingOfferInternal()
{
    {
        const std::lock_guard lock(offerMutex_);
        if (!pendingOffer_.offerId.isEmpty() && !pendingOffer_.decided) {
            pendingOffer_.decided = true;
            pendingOffer_.accepted = false;
        }
    }
    offerCv_.notify_all();
}

void LanTransfer::cancelTransfers()
{
    sendCancelled_.store(true);
    receiveCancelled_.store(true);
    rejectPendingOfferInternal();
    for (const std::atomic<std::uintptr_t>* slot : {&sendSocket_, &receiveSocket_}) {
        const std::uintptr_t raw = slot->load();
        if (isSocketValid(raw)) {
            shutdown(static_cast<SOCKET>(raw), SD_BOTH);
        }
    }
}

std::expected<void, QString> LanTransfer::startListening()
{
    const LanTransferConfig cfg = config();
    std::unique_lock lock(stateMutex_);
    if (listening_) {
        return {};
    }

    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        return std::unexpected(socketError(QStringLiteral("WSAStartup failed")));
    }
    wsaListenerStarted_ = true;
    const auto failWith = [&](const QString& message) {
        if (isSocketValid(udpSocket_)) {
            closesocket(static_cast<SOCKET>(udpSocket_));
            udpSocket_ = 0;
        }
        if (isSocketValid(tcpListenSocket_)) {
            closesocket(static_cast<SOCKET>(tcpListenSocket_));
            tcpListenSocket_ = 0;
        }
        WSACleanup();
        wsaListenerStarted_ = false;
        return std::unexpected(message);
    };

    SocketHandle udpSocket(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (udpSocket.socket == INVALID_SOCKET) {
        return failWith(socketError(QStringLiteral("Unable to create the UDP discovery socket")));
    }
    BOOL reuse = TRUE;
    setsockopt(udpSocket.socket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
    BOOL broadcast = TRUE;
    setsockopt(udpSocket.socket, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&broadcast),
               sizeof(broadcast));
    sockaddr_in udpAddress{};
    udpAddress.sin_family = AF_INET;
    udpAddress.sin_addr.s_addr = htonl(INADDR_ANY);
    udpAddress.sin_port = htons(cfg.discoveryUdpPort);
    if (::bind(udpSocket.socket, reinterpret_cast<const sockaddr*>(&udpAddress), sizeof(udpAddress)) != 0) {
        return failWith(socketError(QStringLiteral("Unable to listen for LAN discovery on UDP port %1 "
                                                   "(port in use, or blocked by the firewall?)")
                                        .arg(cfg.discoveryUdpPort)));
    }
    setSocketTimeouts(udpSocket.socket, 250, 1000);
    udpSocket_ = static_cast<std::uintptr_t>(udpSocket.socket);
    udpSocket.socket = INVALID_SOCKET;  // ownership moves to udpSocket_

    SocketHandle tcpSocket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (tcpSocket.socket == INVALID_SOCKET) {
        return failWith(socketError(QStringLiteral("Unable to create the TCP transfer socket")));
    }
    sockaddr_in tcpAddress{};
    tcpAddress.sin_family = AF_INET;
    tcpAddress.sin_addr.s_addr = htonl(INADDR_ANY);
    tcpAddress.sin_port = htons(cfg.transferTcpPort);
    if (::bind(tcpSocket.socket, reinterpret_cast<const sockaddr*>(&tcpAddress), sizeof(tcpAddress)) != 0) {
        return failWith(socketError(QStringLiteral("Unable to listen for LAN transfers on TCP port %1 "
                                                   "(another instance may already be listening, or the "
                                                   "firewall blocks it)")
                                        .arg(cfg.transferTcpPort)));
    }
    if (::listen(tcpSocket.socket, 4) != 0) {
        return failWith(socketError(QStringLiteral("Unable to listen on TCP port %1").arg(cfg.transferTcpPort)));
    }
    tcpListenSocket_ = static_cast<std::uintptr_t>(tcpSocket.socket);
    tcpSocket.socket = INVALID_SOCKET;  // ownership moves to tcpListenSocket_

    stopping_.store(false);
    sendCancelled_.store(false);
    receiveCancelled_.store(false);
    listening_ = true;
    try {
        udpThread_ = std::thread(&LanTransfer::udpThreadLoop, this);
        acceptThread_ = std::thread(&LanTransfer::acceptThreadLoop, this);
    } catch (...) {
        listening_ = false;
        stopping_.store(true);
        lock.unlock();  // the UDP thread needs stateMutex_ for its first snapshot
        if (udpThread_.joinable()) {
            udpThread_.join();
        }
        lock.lock();
        if (isSocketValid(udpSocket_)) {
            closesocket(static_cast<SOCKET>(udpSocket_));
        }
        if (isSocketValid(tcpListenSocket_)) {
            closesocket(static_cast<SOCKET>(tcpListenSocket_));
        }
        udpSocket_ = 0;
        tcpListenSocket_ = 0;
        WSACleanup();
        wsaListenerStarted_ = false;
        return std::unexpected(QStringLiteral("Unable to start the LAN listener threads."));
    }
    return {};
}

void LanTransfer::wakeAcceptThread()
{
    const LanTransferConfig cfg = config();
    SocketHandle probe(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (probe.socket == INVALID_SOCKET) {
        return;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = inet_addr("127.0.0.1");
    address.sin_port = htons(cfg.transferTcpPort);
    // Dummy connection: unblocks accept(); the loop notices stopping_ and drops it.
    (void)::connect(probe.socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
}

void LanTransfer::stopListening()
{
    std::uintptr_t udpRaw = 0;
    std::uintptr_t tcpRaw = 0;
    bool wasListening = false;
    {
        const std::lock_guard lock(stateMutex_);
        udpRaw = udpSocket_;
        tcpRaw = tcpListenSocket_;
        udpSocket_ = 0;
        tcpListenSocket_ = 0;
        wasListening = listening_ || udpThread_.joinable() || acceptThread_.joinable();
        listening_ = false;
    }
    if (!wasListening) {
        return;
    }
    stopping_.store(true);
    cancelTransfers();
    if (isSocketValid(tcpRaw)) {
        wakeAcceptThread();
    }
    const auto joinThread = [](std::thread& thread) {
        if (!thread.joinable()) {
            return;
        }
        if (thread.get_id() == std::this_thread::get_id()) {
            thread.detach();  // never join ourselves (stop called from a callback)
        } else {
            thread.join();
        }
    };
    joinThread(udpThread_);
    joinThread(acceptThread_);
    if (isSocketValid(udpRaw) && closesocket(static_cast<SOCKET>(udpRaw)) != 0) {
    }
    if (isSocketValid(tcpRaw) && closesocket(static_cast<SOCKET>(tcpRaw)) != 0) {
    }
    {
        const std::lock_guard lock(stateMutex_);
        if (wsaListenerStarted_) {
            WSACleanup();
            wsaListenerStarted_ = false;
        }
    }
    stopping_.store(false);
}

void LanTransfer::udpThreadLoop()
{
    const LanTransferConfig cfg = config();
    SOCKET udpSocket = INVALID_SOCKET;
    {
        const std::lock_guard lock(stateMutex_);
        udpSocket = static_cast<SOCKET>(udpSocket_);
    }
    if (udpSocket == INVALID_SOCKET) {
        return;
    }
    const auto buildDatagram = [&](const QString& type) {
        QJsonObject object;
        object.insert(QStringLiteral("fc"), QStringLiteral("fc-lan"));
        object.insert(QStringLiteral("v"), 1);
        object.insert(QStringLiteral("type"), type);
        object.insert(QStringLiteral("id"), instanceId_);
        object.insert(QStringLiteral("from"), deviceName());
        object.insert(QStringLiteral("tcp"), static_cast<int>(cfg.transferTcpPort));
        return jsonLineBytes(object);
    };
    const auto broadcastAnnounce = [&] {
        const QByteArray datagram = buildDatagram(QStringLiteral("announce"));
        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        target.sin_port = htons(cfg.discoveryUdpPort);
        (void)::sendto(udpSocket, datagram.constData(), static_cast<int>(datagram.size()), 0,
                       reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    };

    Clock::time_point lastAnnounce =
        Clock::now() - std::chrono::milliseconds(std::max(0, cfg.discoveryAnnounceIntervalMs));
    std::array<char, 4096> buffer{};
    while (!stopping_.load()) {
        if (Clock::now() - lastAnnounce >= std::chrono::milliseconds(std::max(0, cfg.discoveryAnnounceIntervalMs))) {
            broadcastAnnounce();
            lastAnnounce = Clock::now();
        }
        sockaddr_in from{};
        int fromLength = sizeof(from);
        const int received = ::recvfrom(udpSocket, buffer.data(), static_cast<int>(buffer.size()), 0,
                                        reinterpret_cast<sockaddr*>(&from), &fromLength);
        if (received == SOCKET_ERROR) {
            if (stopping_.load()) {
                break;
            }
            // Windows UDP delivers ICMP port-unreachable as WSAECONNRESET on
            // recv after a probe hit a closed port; that must not kill us.
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (received == 0) {
            continue;
        }
        QJsonObject object;
        if (!parseJsonObject(QByteArray(buffer.data(), received), object) ||
            object.value(QStringLiteral("type")).toString() != QStringLiteral("probe") ||
            object.value(QStringLiteral("id")).toString() == instanceId_ ||
            object.value(QStringLiteral("fc")).toString() != QStringLiteral("fc-lan") ||
            object.value(QStringLiteral("v")).toInt() != 1) {
            continue;
        }
        const QByteArray reply = buildDatagram(QStringLiteral("announce"));
        (void)::sendto(udpSocket, reply.constData(), static_cast<int>(reply.size()), 0,
                       reinterpret_cast<const sockaddr*>(&from), fromLength);
    }
}

std::vector<LanDevice> LanTransfer::discoverDevices(int timeoutMs)
{
    const std::lock_guard lock(discoverMutex_);
    const LanTransferConfig cfg = config();
    std::map<QString, LanDevice> byAddress;

    const WsaGuard wsa;
    if (!wsa.started) {
        return {};
    }
    SocketHandle socket(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    if (socket.socket == INVALID_SOCKET) {
        return {};
    }
    BOOL broadcast = TRUE;
    setsockopt(socket.socket, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&broadcast), sizeof(broadcast));
    sockaddr_in bindAddress{};
    bindAddress.sin_family = AF_INET;
    bindAddress.sin_addr.s_addr = htonl(INADDR_ANY);
    bindAddress.sin_port = 0;  // ephemeral: replies come back here, port 47831 stays free
    if (::bind(socket.socket, reinterpret_cast<const sockaddr*>(&bindAddress), sizeof(bindAddress)) != 0) {
        return {};
    }
    setSocketTimeouts(socket.socket, 100, 1000);

    QJsonObject probeObject;
    probeObject.insert(QStringLiteral("fc"), QStringLiteral("fc-lan"));
    probeObject.insert(QStringLiteral("v"), 1);
    probeObject.insert(QStringLiteral("type"), QStringLiteral("probe"));
    probeObject.insert(QStringLiteral("id"), instanceId_);
    probeObject.insert(QStringLiteral("from"), deviceName());
    probeObject.insert(QStringLiteral("tcp"), static_cast<int>(cfg.transferTcpPort));
    const QByteArray probe = jsonLineBytes(probeObject);
    const auto sendProbe = [&](std::uint32_t networkOrderAddress) {
        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_addr.s_addr = networkOrderAddress;
        target.sin_port = htons(cfg.discoveryUdpPort);
        (void)::sendto(socket.socket, probe.constData(), static_cast<int>(probe.size()), 0,
                       reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    };
    const auto sendProbes = [&] {
        sendProbe(htonl(INADDR_BROADCAST));
        sendProbe(inet_addr("127.0.0.1"));  // same-machine peers, where broadcast may not loop back
    };

    const Clock::time_point started = Clock::now();
    const Clock::time_point deadline = started + std::chrono::milliseconds(std::max(0, timeoutMs));
    const std::array<int, 2> repeatAtMs = {400, 1200};
    std::size_t repeatIndex = 0;
    sendProbes();

    std::array<char, 4096> buffer{};
    while (Clock::now() < deadline && !stopping_.load()) {
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
        if (repeatIndex < repeatAtMs.size() && elapsedMs >= repeatAtMs[repeatIndex]) {
            sendProbes();
            ++repeatIndex;
        }
        sockaddr_in from{};
        int fromLength = sizeof(from);
        const int received = ::recvfrom(socket.socket, buffer.data(), static_cast<int>(buffer.size()), 0,
                                        reinterpret_cast<sockaddr*>(&from), &fromLength);
        if (received == SOCKET_ERROR || received == 0) {
            continue;  // includes WSAECONNRESET noise on Windows; deadline still applies
        }
        QJsonObject object;
        if (!parseJsonObject(QByteArray(buffer.data(), received), object) ||
            object.value(QStringLiteral("fc")).toString() != QStringLiteral("fc-lan") ||
            object.value(QStringLiteral("v")).toInt() != 1 ||
            object.value(QStringLiteral("type")).toString() != QStringLiteral("announce")) {
            continue;
        }
        const QString peerId = object.value(QStringLiteral("id")).toString();
        if (peerId == instanceId_) {
            continue;
        }
        char addressText[INET_ADDRSTRLEN]{};
        if (inet_ntop(AF_INET, &from.sin_addr, addressText, sizeof(addressText)) == nullptr) {
            continue;
        }
        const QString address = QString::fromLatin1(addressText);
        const int tcpPort = object.value(QStringLiteral("tcp")).toInt();
        LanDevice device;
        device.name = displayName(object.value(QStringLiteral("from")).toString(), address);
        device.address = address;
        device.tcpPort = tcpPort >= 1 && tcpPort <= 65535 ? static_cast<std::uint16_t>(tcpPort) : cfg.transferTcpPort;
        device.instanceId = peerId;
        byAddress[address] = device;
    }

    std::vector<LanDevice> devices;
    devices.reserve(byAddress.size());
    for (const auto& [address, device] : byAddress) {
        (void)address;
        devices.push_back(device);
    }
    std::sort(devices.begin(), devices.end(), [](const LanDevice& a, const LanDevice& b) {
        const int byName = a.name.compare(b.name, Qt::CaseInsensitive);
        return byName != 0 ? byName < 0 : a.address < b.address;
    });
    return devices;
}

void LanTransfer::acceptThreadLoop()
{
    SOCKET listener = INVALID_SOCKET;
    {
        const std::lock_guard lock(stateMutex_);
        listener = static_cast<SOCKET>(tcpListenSocket_);
    }
    if (listener == INVALID_SOCKET) {
        return;
    }
    while (!stopping_.load()) {
        const SOCKET client = ::accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (stopping_.load()) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        if (stopping_.load()) {
            closesocket(client);  // the dummy wake-up connection from stopListening()
            break;
        }
        handleReceiveSession(static_cast<std::uintptr_t>(client));
    }
}

void LanTransfer::handleReceiveSession(std::uintptr_t rawSocket)
{
    const SOCKET socket = static_cast<SOCKET>(rawSocket);
    SocketHandle handle(socket);
    receiveCancelled_.store(false);
    receiving_.store(true);
    receiveSocket_.store(rawSocket);
    struct SessionGuard
    {
        LanTransfer* owner;
        std::uintptr_t raw;
        ~SessionGuard()
        {
            if (owner->receiveSocket_.load() == raw) {
                owner->receiveSocket_.store(0);
            }
            owner->receiving_.store(false);
        }
    } guard{this, rawSocket};

    const LanTransferConfig cfg = config();
    setSocketTimeouts(socket, 100, 100);
    setTcpNoDelay(socket);
    SocketStream stream(socket, &receiveCancelled_, &stopping_, cfg.stallTimeoutMs);

    const auto finish = [&](LanTransferResult result) {
        const LanTransferCallbacks callbacks = storedCallbacks();
        if (callbacks.onReceiveFinished) {
            try {
                callbacks.onReceiveFinished(result);
            } catch (...) {
            }
        }
    };
    const auto sendObject = [&](const QJsonObject& object, int timeoutMs) {
        return stream.sendLine(jsonLineBytes(object), deadlineAfter(timeoutMs));
    };
    const auto receiverError = [&](bool cancelledFlag, const QString& fallback) {
        return cancelledFlag || stopping_.load() || receiveCancelled_.load() ? QStringLiteral("Cancelled") : fallback;
    };

    // 1. Offer line (nothing is presented to the user before it validates).
    QString offerLine;
    if (!stream.readLine(lanMaxOfferBytes, deadlineAfter(std::max(1000, cfg.stallTimeoutMs)), offerLine)) {
        return;  // garbage, stalled or cancelled connection: drop silently
    }
    QJsonObject offer;
    if (!parseJsonObject(offerLine.toUtf8(), offer) ||
        offer.value(QStringLiteral("type")).toString() != QStringLiteral("offer")) {
        return;
    }
    const QString offerId = offer.value(QStringLiteral("id")).toString().trimmed();
    const QJsonArray filesArray = offer.value(QStringLiteral("files")).toArray();
    if (offerId.isEmpty() || offerId.size() > 64 || filesArray.isEmpty() ||
        filesArray.size() > static_cast<int>(lanMaxFilesPerOffer)) {
        return;
    }
    LanIncomingOffer incoming;
    incoming.id = offerId;
    incoming.fromDevice = displayName(offer.value(QStringLiteral("from")).toString(), QStringLiteral("Unknown device"));
    incoming.fromAddress = QStringLiteral("unknown");
    {
        sockaddr_in peer{};
        int peerLength = sizeof(peer);
        if (getpeername(socket, reinterpret_cast<sockaddr*>(&peer), &peerLength) == 0) {
            char addressText[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, &peer.sin_addr, addressText, sizeof(addressText)) != nullptr) {
                incoming.fromAddress = QString::fromLatin1(addressText);
            }
        }
    }
    for (const QJsonValue& entry : filesArray) {
        const QJsonObject fileObject = entry.toObject();
        const qint64 size = fileObject.value(QStringLiteral("size")).toInteger();
        const QString rawName = fileObject.value(QStringLiteral("name")).toString();
        if (size < 0 || rawName.isEmpty()) {
            return;
        }
        const auto uSize = static_cast<std::uint64_t>(size);
        if (uSize > std::numeric_limits<std::uint64_t>::max() - incoming.totalBytes) {
            return;
        }
        incoming.totalBytes += uSize;
        // Never trust the wire name: sanitize again on this side.
        incoming.files.push_back(LanFileInfo{sanitizeFileName(rawName), uSize});
    }

    QString code;
    if (!randomConfirmationCode(code)) {
        (void)sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("error")},
                                     {QStringLiteral("reason"), QStringLiteral("internal-error")}},
                         2000);
        return;
    }
    incoming.confirmationCode = code;

    {
        const std::lock_guard lock(offerMutex_);
        pendingOffer_ = PendingOffer{offerId, false, false, {}};
    }
    {
        const LanTransferCallbacks callbacks = storedCallbacks();
        if (callbacks.onIncomingOffer) {
            try {
                callbacks.onIncomingOffer(incoming);
            } catch (...) {
                rejectPendingOfferInternal();
            }
        } else {
            rejectPendingOfferInternal();  // safe default: never auto-accept
        }
    }

    bool accepted = false;
    QString destinationDirectory;
    bool decided = false;
    {
        std::unique_lock lock(offerMutex_);
        decided = offerCv_.wait_until(lock, deadlineAfter(std::max(0, cfg.offerDecisionTimeoutMs)), [&] {
            return stopping_.load() || receiveCancelled_.load() || pendingOffer_.decided;
        }) && pendingOffer_.decided;
        accepted = decided && pendingOffer_.accepted;
        destinationDirectory = pendingOffer_.destinationDirectory;
        pendingOffer_ = PendingOffer{};
    }
    if (!accepted) {
        LanTransferResult result;
        result.cancelled = stopping_.load() || receiveCancelled_.load();
        result.error = result.cancelled ? QStringLiteral("Incoming transfer cancelled")
                                        : (decided ? QStringLiteral("Rejected by the receiving user")
                                                   : QStringLiteral("Incoming offer timed out (no answer)"));
        (void)sendObject(
            QJsonObject{{QStringLiteral("type"), QStringLiteral("rejected")},
                        {QStringLiteral("id"), offerId},
                        {QStringLiteral("reason"),
                         result.cancelled ? QStringLiteral("cancelled")
                                          : (decided ? QStringLiteral("rejected") : QStringLiteral("timeout"))}},
            2000);
        finish(result);
        return;
    }
    if (!QFileInfo(destinationDirectory).isDir()) {
        (void)sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("rejected")},
                                     {QStringLiteral("reason"), QStringLiteral("invalid-destination")}},
                         2000);
        LanTransferResult result;
        result.error = QStringLiteral("Destination folder does not exist: %1").arg(destinationDirectory);
        finish(result);
        return;
    }

    // 2. Tell the sender a human accepted; bytes still wait for the code.
    if (!sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("ready")}, {QStringLiteral("id"), offerId}},
                    cfg.stallTimeoutMs)) {
        LanTransferResult result;
        result.cancelled = receiveCancelled_.load();
        result.error = receiverError(result.cancelled, QStringLiteral("Connection lost before confirmation"));
        finish(result);
        return;
    }

    // 3. Confirmation-code attempts.
    const Clock::time_point confirmDeadline = deadlineAfter(std::max(0, cfg.confirmationTimeoutMs));
    int attemptsUsed = 0;
    bool confirmed = false;
    QString failure;
    bool failureCancelled = false;
    while (attemptsUsed < lanMaxConfirmationAttempts && !confirmed) {
        QString line;
        if (!stream.readLine(lanMaxControlLineBytes, confirmDeadline, line)) {
            failureCancelled = receiveCancelled_.load() || stopping_.load();
            failure = QStringLiteral("Timed out waiting for the confirmation code");
            break;
        }
        QJsonObject message;
        if (!parseJsonObject(line.toUtf8(), message)) {
            failure = QStringLiteral("Protocol error while waiting for the confirmation code");
            break;
        }
        const QString type = message.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("cancel")) {
            failureCancelled = true;
            failure = QStringLiteral("Cancelled by the sender");
            break;
        }
        if (type != QStringLiteral("confirm")) {
            failure = QStringLiteral("Unexpected message while waiting for the confirmation code");
            break;
        }
        ++attemptsUsed;
        if (constantTimeEquals(message.value(QStringLiteral("code")).toString(), code)) {
            confirmed = true;
            break;
        }
        const int attemptsLeft = lanMaxConfirmationAttempts - attemptsUsed;
        if (attemptsLeft <= 0) {
            (void)sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("rejected")},
                                         {QStringLiteral("reason"), QStringLiteral("bad-code")}},
                             2000);
            failure = QStringLiteral("Confirmation code mismatch (too many attempts)");
            break;
        }
        if (!sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("bad-code")},
                                    {QStringLiteral("attemptsLeft"), attemptsLeft}},
                        2000)) {
            failureCancelled = receiveCancelled_.load();
            failure = QStringLiteral("Connection lost during confirmation");
            break;
        }
    }
    if (!confirmed) {
        if (failure.isEmpty()) {
            failure = QStringLiteral("Confirmation code mismatch");
        }
        if (!failureCancelled && attemptsUsed == 0) {
            (void)sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("rejected")},
                                         {QStringLiteral("reason"), QStringLiteral("timeout")}},
                             1000);
        }
        LanTransferResult result;
        result.cancelled = failureCancelled;
        result.error = failureCancelled ? QStringLiteral("Cancelled") : failure;
        finish(result);
        return;
    }
    if (!sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("confirmed")}}, cfg.stallTimeoutMs)) {
        LanTransferResult result;
        result.cancelled = receiveCancelled_.load();
        result.error = receiverError(result.cancelled, QStringLiteral("Connection lost after confirmation"));
        finish(result);
        return;
    }

    // 4. Files.
    LanTransferResult result;
    result.bytesTransferred = 0;
    std::uint64_t sessionDone = 0;
    std::vector<char> buffer(static_cast<std::size_t>(lanChunkBytes));

    const auto emitProgress = [&](const QString& fileName, int index, std::uint64_t fileDone, std::uint64_t fileTotal) {
        const LanTransferCallbacks callbacks = storedCallbacks();
        if (!callbacks.onProgress) {
            return;
        }
        LanTransferProgress progress;
        progress.sending = false;
        progress.fileName = fileName;
        progress.fileIndex = index;
        progress.fileCount = static_cast<int>(incoming.files.size());
        progress.fileDoneBytes = fileDone;
        progress.fileTotalBytes = fileTotal;
        progress.sessionDoneBytes = sessionDone;
        progress.sessionTotalBytes = incoming.totalBytes;
        try {
            callbacks.onProgress(progress);
        } catch (...) {
        }
    };

    for (int index = 0; index < static_cast<int>(incoming.files.size()); ++index) {
        const LanFileInfo& expected = incoming.files[static_cast<std::size_t>(index)];
        const QString tempPath = uniqueDestinationPath(destinationDirectory, expected.name + QStringLiteral(".fcpart"));
        QFile out(tempPath);
        const auto abortWith = [&](const QString& error, bool cancelledFlag, const QString& reason) {
            out.close();
            (void)QFile::remove(tempPath);
            (void)sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("error")},
                                         {QStringLiteral("index"), index},
                                         {QStringLiteral("reason"), reason}},
                             1000);
            result.cancelled = cancelledFlag;
            result.error = error;
            result.bytesTransferred = sessionDone;
            finish(result);
        };
        if (!out.open(QIODevice::WriteOnly)) {
            abortWith(QStringLiteral("Cannot create the received file in %1").arg(destinationDirectory), false,
                      QStringLiteral("io-error"));
            return;
        }

        QString headerLine;
        QJsonObject header;
        const bool headerOk =
            stream.readLine(lanMaxControlLineBytes, deadlineAfter(std::max(1000, cfg.stallTimeoutMs)), headerLine) &&
            parseJsonObject(headerLine.toUtf8(), header) &&
            header.value(QStringLiteral("type")).toString() == QStringLiteral("file") &&
            header.value(QStringLiteral("index")).toInt() == index &&
            header.value(QStringLiteral("size")).toInteger() == static_cast<qint64>(expected.size) &&
            sanitizeFileName(header.value(QStringLiteral("name")).toString()) == expected.name;
        if (!headerOk) {
            abortWith(receiverError(receiveCancelled_.load(), QStringLiteral("Protocol error in the file header")),
                      receiveCancelled_.load(), QStringLiteral("protocol-error"));
            return;
        }

        Sha256 hasher;
        if (!hasher.ok()) {
            abortWith(QStringLiteral("SHA-256 is unavailable on this system"), false, QStringLiteral("internal-error"));
            return;
        }
        emitProgress(expected.name, index, 0, expected.size);

        std::uint64_t remaining = expected.size;
        std::uint64_t fileDone = 0;
        bool streamed = true;
        while (remaining > 0) {
            const qsizetype wanted = static_cast<qsizetype>(std::min<std::uint64_t>(remaining, lanChunkBytes));
            const qsizetype received =
                stream.readSome(buffer.data(), wanted, deadlineAfter(std::max(1000, cfg.stallTimeoutMs)));
            if (received <= 0 || !writeAllFile(out, buffer.data(), received) ||
                !hasher.add(buffer.data(), static_cast<std::size_t>(received))) {
                streamed = false;
                break;
            }
            fileDone += static_cast<std::uint64_t>(received);
            remaining -= static_cast<std::uint64_t>(received);
            sessionDone += static_cast<std::uint64_t>(received);
            emitProgress(expected.name, index, fileDone, expected.size);
        }
        if (!streamed) {
            abortWith(receiverError(receiveCancelled_.load(),
                                    QStringLiteral("Connection lost while receiving %1").arg(expected.name)),
                      receiveCancelled_.load(), QStringLiteral("transfer-incomplete"));
            return;
        }

        QString trailerLine;
        QJsonObject trailer;
        QString receivedHash;
        const bool trailerOk =
            stream.readLine(lanMaxControlLineBytes, deadlineAfter(std::max(1000, cfg.stallTimeoutMs)), trailerLine) &&
            parseJsonObject(trailerLine.toUtf8(), trailer) &&
            trailer.value(QStringLiteral("type")).toString() == QStringLiteral("sha256") &&
            trailer.value(QStringLiteral("index")).toInt() == index && hasher.finishHex(receivedHash) &&
            constantTimeEquals(trailer.value(QStringLiteral("value")).toString().toLower(), receivedHash);
        if (!trailerOk) {
            abortWith(QStringLiteral("SHA-256 mismatch for %1 (or broken trailer); file discarded").arg(expected.name),
                      receiveCancelled_.load(), QStringLiteral("hash-mismatch"));
            return;
        }
        if (!out.flush()) {
            abortWith(QStringLiteral("Cannot finish writing %1").arg(expected.name), false, QStringLiteral("io-error"));
            return;
        }
        out.close();

        QString finalPath;
        DWORD moveError = 0;
        for (int attempt = 0; attempt < 10000 && finalPath.isEmpty(); ++attempt) {
            const QString candidate = uniqueDestinationPath(destinationDirectory, expected.name);
            // Rename temp -> candidate without replacing an existing file.
            if (MoveFileExW(reinterpret_cast<LPCWSTR>(tempPath.utf16()), reinterpret_cast<LPCWSTR>(candidate.utf16()),
                            0) != 0) {
                finalPath = candidate;
                break;
            }
            moveError = GetLastError();
            if (moveError != ERROR_FILE_EXISTS && moveError != ERROR_ALREADY_EXISTS) {
                break;
            }
            if (attempt == 9999) {
                break;
            }
            if (!QFileInfo::exists(tempPath)) {
                break;  // temp was consumed by a racing rename; do not loop forever
            }
        }
        if (finalPath.isEmpty()) {
            // Keep the verified temp file rather than destroying received data.
            (void)sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("error")},
                                         {QStringLiteral("index"), index},
                                         {QStringLiteral("reason"), QStringLiteral("io-error")}},
                             1000);
            result.error = QStringLiteral("Received %1 but could not move it into place (Windows error %2); "
                                          "the data is kept as %3")
                               .arg(expected.name)
                               .arg(moveError)
                               .arg(tempPath);
            result.bytesTransferred = sessionDone;
            finish(result);
            return;
        }
        result.receivedPaths.append(finalPath);
        result.filesCompleted = index + 1;
        if (!sendObject(
                QJsonObject{{QStringLiteral("type"), QStringLiteral("file-ok")}, {QStringLiteral("index"), index}},
                std::max(1000, cfg.stallTimeoutMs))) {
            result.error = QStringLiteral("File saved but the acknowledgement was lost: %1").arg(finalPath);
            result.bytesTransferred = sessionDone;
            finish(result);
            return;
        }
    }

    QString doneLine;
    QJsonObject doneMessage;
    const bool doneOk =
        stream.readLine(lanMaxControlLineBytes, deadlineAfter(std::max(1000, cfg.stallTimeoutMs)), doneLine) &&
        parseJsonObject(doneLine.toUtf8(), doneMessage) &&
        doneMessage.value(QStringLiteral("type")).toString() == QStringLiteral("done");
    if (!doneOk) {
        result.error = QStringLiteral("All files were received and verified, but the sender did not finish cleanly");
        result.bytesTransferred = sessionDone;
        finish(result);
        return;
    }
    (void)sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("complete")}}, cfg.stallTimeoutMs);
    result.ok = true;
    result.bytesTransferred = sessionDone;
    finish(result);
}

LanTransferResult LanTransfer::sendFiles(const LanDevice& device, const QStringList& paths)
{
    return sendFiles(device, paths, LanTransferCallbacks{});
}

LanTransferResult LanTransfer::sendFiles(const LanDevice& device, const QStringList& paths,
                                         LanTransferCallbacks callbacks)
{
    LanTransferCallbacks effective = storedCallbacks();
    if (callbacks.onIncomingOffer) {
        effective.onIncomingOffer = callbacks.onIncomingOffer;
    }
    if (callbacks.onConfirmationCodeRequested) {
        effective.onConfirmationCodeRequested = callbacks.onConfirmationCodeRequested;
    }
    if (callbacks.onProgress) {
        effective.onProgress = callbacks.onProgress;
    }
    if (callbacks.onSendFinished) {
        effective.onSendFinished = callbacks.onSendFinished;
    }
    if (callbacks.onReceiveFinished) {
        effective.onReceiveFinished = callbacks.onReceiveFinished;
    }

    LanTransferResult result;
    const auto collected = collectSendFiles(paths);
    if (!collected) {
        result.error = collected.error();
    } else {
        result = sendImpl(device, *collected, effective);
    }
    if (effective.onSendFinished) {
        try {
            effective.onSendFinished(result);
        } catch (...) {
        }
    }
    return result;
}

LanTransferResult LanTransfer::sendImpl(const LanDevice& device, const std::vector<ResolvedSendFile>& files,
                                        const LanTransferCallbacks& callbacks)
{
    LanTransferResult result;
    if (sending_.exchange(true)) {
        result.error = QStringLiteral("Another LAN send is already in progress");
        return result;
    }
    struct SendGuard
    {
        LanTransfer* owner;
        ~SendGuard()
        {
            if (owner->sendSocket_.load() != 0) {
                owner->sendSocket_.store(0);
            }
            owner->sending_.store(false);
        }
    } guard{this};
    sendCancelled_.store(false);

    const LanTransferConfig cfg = config();
    std::uint64_t totalBytes = 0;
    for (const ResolvedSendFile& file : files) {
        totalBytes += file.size;
    }

    const WsaGuard wsa;
    if (!wsa.started) {
        result.error = socketError(QStringLiteral("WSAStartup failed"));
        return result;
    }
    SocketHandle socket(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    if (socket.socket == INVALID_SOCKET) {
        result.error = socketError(QStringLiteral("Unable to create the TCP socket"));
        return result;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(device.tcpPort != 0 ? device.tcpPort : cfg.transferTcpPort);
    if (inet_pton(AF_INET, device.address.toLatin1().constData(), &address.sin_addr) != 1) {
        result.error = QStringLiteral("Invalid device address: %1").arg(device.address);
        return result;
    }
    if (!connectWithTimeout(socket.socket, address, cfg.connectTimeoutMs, &sendCancelled_)) {
        result.cancelled = sendCancelled_.load();
        result.error = result.cancelled ? QStringLiteral("Cancelled")
                                        : QStringLiteral("Cannot connect to %1 at %2:%3 (device offline, or "
                                                         "the firewall blocks TCP port %4)")
                                              .arg(device.name, device.address)
                                              .arg(address.sin_port == 0 ? 0 : ntohs(address.sin_port))
                                              .arg(cfg.transferTcpPort);
        return result;
    }
    sendSocket_.store(static_cast<std::uintptr_t>(socket.socket));
    setSocketTimeouts(socket.socket, 100, 100);
    setTcpNoDelay(socket.socket);
    SocketStream stream(socket.socket, &sendCancelled_, &stopping_, cfg.stallTimeoutMs);

    const auto sendCancel = [&] {
        (void)stream.sendLine(jsonLineBytes(QJsonObject{{QStringLiteral("type"), QStringLiteral("cancel")}}),
                              deadlineAfter(1000));
    };
    const auto sendObject = [&](const QJsonObject& object, Clock::time_point deadline) {
        return stream.sendLine(jsonLineBytes(object), deadline);
    };
    const auto cancelledResult = [&](const QString& error) {
        LanTransferResult cancelled = result;
        cancelled.cancelled = true;
        cancelled.error = error;
        return cancelled;
    };

    // 1. Offer.
    QJsonArray offerFiles;
    for (const ResolvedSendFile& file : files) {
        offerFiles.append(
            QJsonObject{{QStringLiteral("name"), file.name}, {QStringLiteral("size"), static_cast<qint64>(file.size)}});
    }
    const QJsonObject offer{{QStringLiteral("type"), QStringLiteral("offer")},
                            {QStringLiteral("id"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
                            {QStringLiteral("from"), deviceName()},
                            {QStringLiteral("files"), offerFiles}};
    if (!sendObject(offer, deadlineAfter(std::max(1000, cfg.stallTimeoutMs)))) {
        if (sendCancelled_.load()) {
            return cancelledResult(QStringLiteral("Cancelled"));
        }
        result.error = QStringLiteral("Cannot reach %1 (connection lost while offering the files)").arg(device.name);
        return result;
    }

    // 2. Wait for the receiver user to accept.
    QString replyLine;
    const Clock::time_point readyDeadline =
        deadlineAfter(std::max(0, cfg.offerDecisionTimeoutMs) + std::max(1000, cfg.stallTimeoutMs) + 5000);
    if (!stream.readLine(lanMaxControlLineBytes, readyDeadline, replyLine)) {
        if (sendCancelled_.load()) {
            return cancelledResult(QStringLiteral("Cancelled"));
        }
        result.error = QStringLiteral("No answer from %1 (the receiving user did not accept in time)").arg(device.name);
        return result;
    }
    QJsonObject reply;
    if (!parseJsonObject(replyLine.toUtf8(), reply)) {
        result.error = QStringLiteral("Protocol error waiting for %1 to accept").arg(device.name);
        return result;
    }
    if (reply.value(QStringLiteral("type")).toString() != QStringLiteral("ready")) {
        const QString reason = reply.value(QStringLiteral("reason")).toString();
        result.error =
            reason == QStringLiteral("timeout") ? QStringLiteral("%1 did not answer the offer in time").arg(device.name)
            : reason == QStringLiteral("busy")
                ? QStringLiteral("%1 is already receiving another transfer").arg(device.name)
            : reason == QStringLiteral("cancelled") ? QStringLiteral("Offer cancelled").arg(device.name)
                                                    : QStringLiteral("%1 rejected the offer").arg(device.name);
        if (reason == QStringLiteral("cancelled")) {
            result.cancelled = true;
        }
        return result;
    }

    // 3. Confirmation code, typed by the local user (never sent by the peer).
    if (!callbacks.onConfirmationCodeRequested) {
        sendCancel();
        result.error = QStringLiteral("No confirmation-code callback supplied; the transfer was not started");
        return result;
    }
    const Clock::time_point confirmDeadline =
        deadlineAfter(std::max(0, cfg.confirmationTimeoutMs) + std::max(1000, cfg.stallTimeoutMs));
    int attemptsUsed = 0;
    int malformedCodes = 0;
    bool confirmed = false;
    while (attemptsUsed < lanMaxConfirmationAttempts && !confirmed) {
        if (sendCancelled_.load()) {
            sendCancel();
            return cancelledResult(QStringLiteral("Cancelled"));
        }
        LanConfirmationRequest request;
        request.toDevice = device.name;
        request.toAddress = device.address;
        request.attempt = attemptsUsed + 1;
        request.attemptsLeft = lanMaxConfirmationAttempts - attemptsUsed;
        QString entered;
        try {
            entered = callbacks.onConfirmationCodeRequested(request).trimmed();
        } catch (...) {
            entered.clear();
        }
        if (sendCancelled_.load()) {
            sendCancel();
            return cancelledResult(QStringLiteral("Cancelled"));
        }
        if (entered.isEmpty()) {
            sendCancel();
            return cancelledResult(QStringLiteral("Confirmation cancelled; no files were sent"));
        }
        if (!isSixDigitCode(entered)) {
            if (++malformedCodes > 10) {
                sendCancel();
                result.error = QStringLiteral("Confirmation code must be exactly 6 digits");
                return result;
            }
            continue;  // re-ask without burning a network attempt
        }
        malformedCodes = 0;
        if (!sendObject(
                QJsonObject{{QStringLiteral("type"), QStringLiteral("confirm")}, {QStringLiteral("code"), entered}},
                confirmDeadline)) {
            result.error = sendCancelled_.load() ? QStringLiteral("Cancelled")
                                                 : QStringLiteral("Connection lost during confirmation");
            result.cancelled = sendCancelled_.load();
            return result;
        }
        ++attemptsUsed;
        if (!stream.readLine(lanMaxControlLineBytes, confirmDeadline, replyLine)) {
            result.cancelled = sendCancelled_.load();
            result.error = result.cancelled ? QStringLiteral("Cancelled")
                                            : QStringLiteral("Timed out waiting for code confirmation");
            return result;
        }
        QJsonObject confirmation;
        if (!parseJsonObject(replyLine.toUtf8(), confirmation)) {
            result.error = QStringLiteral("Protocol error during confirmation");
            return result;
        }
        const QString type = confirmation.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("confirmed")) {
            confirmed = true;
            break;
        }
        if (type == QStringLiteral("bad-code")) {
            const int attemptsLeft = confirmation.value(QStringLiteral("attemptsLeft")).toInt();
            if (attemptsLeft <= 0) {
                result.error = QStringLiteral("Confirmation code mismatch; transfer aborted");
                return result;
            }
            attemptsUsed = lanMaxConfirmationAttempts - attemptsLeft;
            continue;
        }
        result.error = QStringLiteral("Receiver aborted the confirmation (wrong code or cancelled)");
        return result;
    }
    if (!confirmed) {
        result.error = QStringLiteral("Confirmation code mismatch; transfer aborted");
        return result;
    }

    // 4. Files, one at a time, SHA-256 verified per file.
    std::uint64_t sessionDone = 0;
    std::vector<char> buffer(static_cast<std::size_t>(lanChunkBytes));

    for (int index = 0; index < static_cast<int>(files.size()); ++index) {
        const ResolvedSendFile& expected = files[static_cast<std::size_t>(index)];
        const auto emitProgress = [&](std::uint64_t fileDone) {
            if (!callbacks.onProgress) {
                return;
            }
            LanTransferProgress progress;
            progress.sending = true;
            progress.fileName = expected.name;
            progress.fileIndex = index;
            progress.fileCount = static_cast<int>(files.size());
            progress.fileDoneBytes = fileDone;
            progress.fileTotalBytes = expected.size;
            progress.sessionDoneBytes = sessionDone;
            progress.sessionTotalBytes = totalBytes;
            try {
                callbacks.onProgress(progress);
            } catch (...) {
            }
        };

        QFile in(expected.sourcePath);
        if (!in.open(QIODevice::ReadOnly)) {
            sendCancel();
            result.error = QStringLiteral("Cannot read %1").arg(expected.sourcePath);
            result.bytesTransferred = sessionDone;
            return result;
        }
        if (static_cast<std::uint64_t>(std::max<qint64>(0, in.size())) != expected.size) {
            sendCancel();
            result.error = QStringLiteral("File changed since the offer: %1").arg(expected.sourcePath);
            result.bytesTransferred = sessionDone;
            return result;
        }
        emitProgress(0);
        if (!sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("file")},
                                    {QStringLiteral("index"), index},
                                    {QStringLiteral("name"), expected.name},
                                    {QStringLiteral("size"), static_cast<qint64>(expected.size)}},
                        deadlineAfter(std::max(1000, cfg.stallTimeoutMs)))) {
            result.cancelled = sendCancelled_.load();
            result.error = result.cancelled ? QStringLiteral("Cancelled")
                                            : QStringLiteral("Connection lost before sending %1").arg(expected.name);
            result.bytesTransferred = sessionDone;
            return result;
        }

        Sha256 hasher;
        if (!hasher.ok()) {
            sendCancel();
            result.error = QStringLiteral("SHA-256 is unavailable on this system");
            result.bytesTransferred = sessionDone;
            return result;
        }
        std::uint64_t remaining = expected.size;
        std::uint64_t fileDone = 0;
        bool streamed = true;
        while (remaining > 0) {
            if (sendCancelled_.load()) {
                streamed = false;
                break;
            }
            const qsizetype wanted = static_cast<qsizetype>(std::min<std::uint64_t>(remaining, lanChunkBytes));
            const qint64 read = in.read(buffer.data(), wanted);
            if (read <= 0) {
                streamed = false;
                break;
            }
            if (!stream.sendAllStreaming(buffer.data(), static_cast<std::size_t>(read)) ||
                !hasher.add(buffer.data(), static_cast<std::size_t>(read))) {
                streamed = false;
                break;
            }
            fileDone += static_cast<std::uint64_t>(read);
            remaining -= static_cast<std::uint64_t>(read);
            sessionDone += static_cast<std::uint64_t>(read);
            emitProgress(fileDone);
        }
        if (!streamed) {
            if (sendCancelled_.load()) {
                sendCancel();
                result = cancelledResult(QStringLiteral("Cancelled"));
            } else {
                result.error =
                    QStringLiteral("Sending %1 failed (file changed, unreadable, or stalled)").arg(expected.name);
            }
            result.bytesTransferred = sessionDone;
            return result;
        }

        QString hashHex;
        if (!hasher.finishHex(hashHex) || !sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("sha256")},
                                                                  {QStringLiteral("index"), index},
                                                                  {QStringLiteral("value"), hashHex}},
                                                      deadlineAfter(std::max(1000, cfg.stallTimeoutMs)))) {
            result.error = QStringLiteral("Connection lost after sending %1").arg(expected.name);
            result.bytesTransferred = sessionDone;
            return result;
        }
        if (!stream.readLine(lanMaxControlLineBytes, deadlineAfter(std::max(1000, cfg.stallTimeoutMs)), replyLine) ||
            !parseJsonObject(replyLine.toUtf8(), reply)) {
            result.error = QStringLiteral("No acknowledgement for %1").arg(expected.name);
            result.bytesTransferred = sessionDone;
            return result;
        }
        const QString replyType = reply.value(QStringLiteral("type")).toString();
        if (replyType == QStringLiteral("error")) {
            const QString reason = reply.value(QStringLiteral("reason")).toString();
            result.error = reason == QStringLiteral("hash-mismatch")
                               ? QStringLiteral("Receiver reported a SHA-256 mismatch for %1; file discarded there")
                                     .arg(expected.name)
                               : QStringLiteral("Receiver aborted %1 (%2)").arg(expected.name, reason);
            result.bytesTransferred = sessionDone;
            return result;
        }
        if (replyType != QStringLiteral("file-ok") || reply.value(QStringLiteral("index")).toInt() != index) {
            result.error = QStringLiteral("Protocol error waiting for the acknowledgement of %1").arg(expected.name);
            result.bytesTransferred = sessionDone;
            return result;
        }
        result.filesCompleted = index + 1;
    }

    if (!sendObject(QJsonObject{{QStringLiteral("type"), QStringLiteral("done")}},
                    deadlineAfter(std::max(1000, cfg.stallTimeoutMs)))) {
        result.error = QStringLiteral("Connection lost while finishing the transfer");
        result.bytesTransferred = sessionDone;
        return result;
    }
    if (!stream.readLine(lanMaxControlLineBytes, deadlineAfter(std::max(1000, cfg.stallTimeoutMs)), replyLine) ||
        !parseJsonObject(replyLine.toUtf8(), reply) ||
        reply.value(QStringLiteral("type")).toString() != QStringLiteral("complete")) {
        result.error = sendCancelled_.load() ? QStringLiteral("Cancelled")
                                             : QStringLiteral("The receiver did not confirm completion "
                                                              "(all files were sent and acknowledged)");
        result.cancelled = sendCancelled_.load();
        result.bytesTransferred = sessionDone;
        return result;
    }
    result.ok = true;
    result.bytesTransferred = sessionDone;
    return result;
}

}  // namespace fc::win
