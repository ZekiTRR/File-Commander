#pragma once

#include <QString>
#include <QStringList>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <expected>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace fc::win {

// ---------------------------------------------------------------------------
// LAN file transfer (Ferry/AirDrop-style, deliberately simple and honest).
//
// No cloud, no account, no internet: discovery and transfer only ever happen
// on the local network the user is attached to. No transfer data or logs are
// written to disk anywhere: the sender only reads the files it was given and
// the receiver only writes inside the destination folder picked at accept
// time (plus the two small app settings below, in the existing Settings
// store: the device name and the last chosen receive folder).
//
// Wire protocol (v1). All control messages are single-line UTF-8 JSON
// terminated by '\n' and size-capped; file payloads are raw byte streams.
//
//   Discovery (UDP, port 47831):
//     probe    {"fc":"fc-lan","v":1,"type":"probe",    "id":..,"from":..,"tcp":47832}
//     announce {"fc":"fc-lan","v":1,"type":"announce", "id":..,"from":..,"tcp":47832}
//     The discoverer broadcasts a probe and collects unicast announce
//     replies until its timeout; a listener also broadcasts an announce
//     periodically. Announced device names are display-only and sanitized.
//
//   Transfer (TCP, fixed port 47832):
//     1. Sender connects and sends one offer line listing every file:
//          {"type":"offer","id":..,"from":..,"files":[{"name":..,"size":..},..]}
//     2. Receiver generates a random 6-digit confirmation code and shows it
//        only on its own screen - it is never transmitted to the sender as a
//        hint. It waits for the receiving user to Accept (picking a
//        destination folder) or Reject, then replies {"type":"ready"} or
//        {"type":"rejected"}.
//     3. Sender user obtains the code out-of-band from the receiver user
//        (reads it off the receiver's screen / hears it) and types it in.
//        Sender replies {"type":"confirm","code":"123456"}. The receiver
//        compares in constant time; up to 3 attempts are allowed, then the
//        session is aborted. Only now may any file bytes flow; either side
//        may abort earlier with {"type":"cancel"} - no bytes are sent before
//        a correct code, ever.
//     4. Per file: header line {"type":"file","index":i,"name":..,"size":n},
//        then exactly n raw bytes streamed in <=256 KiB chunks, then trailer
//        line {"type":"sha256","index":i,"value":<hex>}. Both sides compute
//        SHA-256 over the stream; the receiver compares and replies
//        {"type":"file-ok","index":i} or {"type":"error","reason":"hash-mismatch"}.
//     5. After the last file the sender sends {"type":"done"} and the
//        receiver answers {"type":"complete"}.
//
// Security properties and honest limits:
//   * The confirmation code is human confirmation, not cryptographic
//     authentication: it proves the sender user could see/hear the receiver's
//     screen. The stream is cleartext and unauthenticated - a passive
//     observer sees the files, the offer and the code the sender submits
//     (single-use, useless after the session), and an active on-path attacker
//     on a hostile LAN could inject a confirmation or tamper with bytes and
//     recompute the unkeyed SHA-256. SHA-256 here detects corruption only.
//     Use only on networks you trust.
//   * Received names are reduced to a sanitized basename (path separators,
//     "..", Windows-reserved names and illegal characters removed) and files
//     are written only inside the user-chosen destination folder, never
//     overwriting: collisions get a " (n)" suffix. Received files are first
//     written to a "<name>.fcpart" temp file in that same folder and renamed
//     into place only after the SHA-256 check passes; the temp file is
//     deleted on any failure (a hard process kill can leave it behind).
//   * Folder structure is NOT preserved: every file lands flat in the chosen
//     folder under its basename. Empty folders and symlinks are skipped.
//   * One incoming session at a time; extra connections wait in the listen
//     backlog (4) and normally die on the sender's handshake timeout.
//   * Windows Firewall may prompt the user to allow the app on private
//     networks for ports 47831/47832. This module never touches firewall
//     rules; if blocks are in place, discovery/transfer simply fail or time
//     out. Fixed ports also mean two instances on one machine cannot both
//     listen - the second startListening() reports the conflict.
//   * Discovery is limited-broadcast based; routed/multi-subnet discovery
//     and NAT traversal are out of scope by design.

// Fixed ports (documented contract; Config may override before listening).
inline constexpr std::uint16_t lanDiscoveryUdpPort = 47831;
inline constexpr std::uint16_t lanTransferTcpPort = 47832;
// Streaming chunk for file payloads, in bytes (256 KiB).
inline constexpr std::uint64_t lanChunkBytes = 256ull * 1024ull;
// Hard caps against hostile/buggy peers.
inline constexpr std::size_t lanMaxFilesPerOffer = 4096;
inline constexpr std::size_t lanMaxOfferBytes = 1024 * 1024;      // offer JSON line
inline constexpr std::size_t lanMaxControlLineBytes = 64 * 1024;  // any other JSON line
inline constexpr int lanMaxCodeLength = 6;
inline constexpr int lanMaxConfirmationAttempts = 3;
// Settings key holding the user-visible device name (see deviceName()).
inline constexpr char lanDeviceNameSettingsKey[] = "lan/deviceName";
inline constexpr char lanLastReceiveDirectorySettingsKey[] = "lan/receiveDirectory";

// One file in a transfer offer / collected for sending. `name` is always a
// sanitized basename (see LanTransfer::sanitizeFileName).
struct LanFileInfo
{
    QString name;
    std::uint64_t size = 0;
};

// One discovered peer. `address` is the IPv4 sender address of the announce
// (never a value claimed inside the packet), `tcpPort` the announced port.
struct LanDevice
{
    QString name;
    QString address;
    std::uint16_t tcpPort = lanTransferTcpPort;
    QString instanceId;
};

// An incoming offer as presented to the receiving user. `confirmationCode`
// exists only locally on the receiving machine: show it to the receiver user
// and never log or transmit it.
struct LanIncomingOffer
{
    QString id;
    QString fromDevice;
    QString fromAddress;
    std::vector<LanFileInfo> files;
    std::uint64_t totalBytes = 0;
    QString confirmationCode;
};

// Progress event for one streaming direction, emitted after every chunk.
struct LanTransferProgress
{
    bool sending = true;  // false = receiving
    QString fileName;
    int fileIndex = 0;
    int fileCount = 0;
    std::uint64_t fileDoneBytes = 0;
    std::uint64_t fileTotalBytes = 0;
    std::uint64_t sessionDoneBytes = 0;
    std::uint64_t sessionTotalBytes = 0;
};

// Context handed to the sender-side confirmation-code callback.
struct LanConfirmationRequest
{
    QString toDevice;
    QString toAddress;
    int attempt = 1;  // 1-based
    int attemptsLeft = lanMaxConfirmationAttempts;
};

// Terminal result of a send or receive session.
struct LanTransferResult
{
    bool ok = false;
    bool cancelled = false;
    QString error;
    int filesCompleted = 0;
    std::uint64_t bytesTransferred = 0;
    // Receives only: final paths of fully verified files, inside the chosen
    // destination folder. Empty for sends.
    QStringList receivedPaths;
};

// All events are delivered through this structure so fcwin stays free of any
// fcui dependency. Callbacks run on internal worker threads (never the GUI
// thread), are invoked without internal locks held, and are protected
// against integrator exceptions. A blocking callback (confirmation code)
// must return promptly after the user decides; cancelTransfers() aborts the
// underlying socket but cannot force a stuck callback to return.
struct LanTransferCallbacks
{
    // Receiver worker thread. Must be answered asynchronously from the UI
    // via acceptIncomingOffer()/rejectIncomingOffer(); the session waits up
    // to the configured offer timeout and then auto-rejects. If this
    // callback is unset, every offer is rejected (safe default).
    std::function<void(const LanIncomingOffer&)> onIncomingOffer;
    // Sender worker thread. Ask the local user to type the 6-digit code
    // shown on the receiver's screen and return it; return an empty string
    // to abort the transfer. Re-invoked after a wrong code (attempts left).
    std::function<QString(const LanConfirmationRequest&)> onConfirmationCodeRequested;
    std::function<void(const LanTransferProgress&)> onProgress;
    std::function<void(const LanTransferResult&)> onSendFinished;
    std::function<void(const LanTransferResult&)> onReceiveFinished;
};

struct LanTransferConfig
{
    std::uint16_t discoveryUdpPort = lanDiscoveryUdpPort;
    std::uint16_t transferTcpPort = lanTransferTcpPort;
    int offerDecisionTimeoutMs = 60000;       // receiver user to Accept/Reject
    int confirmationTimeoutMs = 180000;       // sender user to enter the code (3 tries)
    int stallTimeoutMs = 30000;               // no bytes flowing during a phase
    int connectTimeoutMs = 10000;             // sender TCP connect deadline
    int discoveryAnnounceIntervalMs = 15000;  // listener periodic announce period
};

class LanTransfer final
{
public:
    LanTransfer();
    ~LanTransfer();

    LanTransfer(const LanTransfer&) = delete;
    LanTransfer& operator=(const LanTransfer&) = delete;

    // Applies `config`; returns false (no change) while listening.
    bool setConfig(const LanTransferConfig& config);
    [[nodiscard]] LanTransferConfig config() const;

    // User-visible device name: Settings key "lan/deviceName", falling back
    // to the computer name (QSysInfo::machineHostName()). Passing an empty
    // (after trimming) name clears the setting and restores the fallback.
    [[nodiscard]] QString deviceName() const;
    void setDeviceName(const QString& name);

    void setCallbacks(LanTransferCallbacks callbacks);

    // Starts the UDP discovery responder and the TCP listener. Returns an
    // error string (port in use, firewall, ...) instead of starting
    // partially. Idempotent while already listening.
    [[nodiscard]] std::expected<void, QString> startListening();
    // Stops both listeners, rejects any pending offer, cancels any active
    // session and joins the worker threads. Safe to call repeatedly and
    // from the destructor. Must not be called from inside a callback.
    void stopListening();
    [[nodiscard]] bool isListening() const;
    [[nodiscard]] bool isSending() const;
    [[nodiscard]] bool isReceiving() const;

    // Answers a pending incoming offer. `destinationDirectory` must be an
    // existing folder; received files are written only inside it. Returns
    // false when no offer with that id is pending (already answered/timed
    // out). Transfer still does not start until the sender confirms the
    // displayed code.
    bool acceptIncomingOffer(const QString& offerId, const QString& destinationDirectory);
    bool rejectIncomingOffer(const QString& offerId);

    // Broadcasts discovery probes and collects announce replies for up to
    // `timeoutMs`, de-duplicated by address, self filtered out. Blocking:
    // never call on the GUI thread (run it on a worker pool). Excludes this
    // instance; peers on the same machine are discovered over loopback.
    [[nodiscard]] std::vector<LanDevice> discoverDevices(int timeoutMs = 3000);

    // Expands files/folders into the flat send list (files only, symlinks
    // skipped, folder structure flattened to basenames). Fails when nothing
    // sendable remains or any top-level path is unusable.
    [[nodiscard]] static std::expected<std::vector<LanFileInfo>, QString> previewSendFiles(const QStringList& paths);
    // Same as previewSendFiles but keeps the source paths needed for sending.
    struct ResolvedSendFile
    {
        QString sourcePath;
        QString name;  // sanitized basename
        std::uint64_t size = 0;
    };
    [[nodiscard]] static std::expected<std::vector<ResolvedSendFile>, QString>
    collectSendFiles(const QStringList& paths);

    // Reduces an untrusted name to a safe Windows basename: strips every
    // directory component, replaces control/illegal characters with '_',
    // trims trailing dots/spaces, defuses reserved device names
    // (CON, NUL, COM1, ...) and caps the length at 255 characters.
    [[nodiscard]] static QString sanitizeFileName(const QString& rawName);
    // First free path for `sanitizedName` inside `directory`, preferring the
    // bare name and then "name (1).ext", "name (2).ext", ...
    [[nodiscard]] static QString uniqueDestinationPath(const QString& directory, const QString& sanitizedName);

    // Blocking send of every file under `paths` (folders expanded flat) to
    // `device`. Runs the full handshake, asks for the confirmation code via
    // callbacks, streams in 256 KiB chunks and verifies SHA-256 per file.
    // Never call on the GUI thread. Only one send at a time per instance;
    // a concurrent call returns a "busy" result immediately. The overload
    // taking callbacks merges them over the stored set for this send
    // (unset fields fall back to the stored callbacks).
    [[nodiscard]] LanTransferResult sendFiles(const LanDevice& device, const QStringList& paths);
    [[nodiscard]] LanTransferResult sendFiles(const LanDevice& device, const QStringList& paths,
                                              LanTransferCallbacks callbacks);

    // Aborts the active send and/or receive session: shuts the session
    // sockets down and rejects a pending offer. Safe from any thread.
    void cancelTransfers();

private:
    struct PendingOffer
    {
        QString offerId;
        bool decided = false;
        bool accepted = false;
        QString destinationDirectory;
    };

    void udpThreadLoop();
    void acceptThreadLoop();
    void handleReceiveSession(std::uintptr_t rawSocket);
    [[nodiscard]] LanTransferResult sendImpl(const LanDevice& device, const std::vector<ResolvedSendFile>& files,
                                             const LanTransferCallbacks& callbacks);
    void wakeAcceptThread();
    void rejectPendingOfferInternal();
    [[nodiscard]] LanTransferCallbacks storedCallbacks() const;
    [[nodiscard]] static QString displayName(const QString& raw, const QString& fallback);

    LanTransferConfig config_;
    mutable std::mutex configMutex_;

    mutable std::mutex callbacksMutex_;
    LanTransferCallbacks callbacks_;

    mutable std::mutex stateMutex_;
    bool listening_ = false;
    bool wsaListenerStarted_ = false;
    std::uintptr_t udpSocket_ = 0;
    std::uintptr_t tcpListenSocket_ = 0;
    std::thread udpThread_;
    std::thread acceptThread_;

    std::atomic<bool> stopping_{false};
    std::atomic<bool> sendCancelled_{false};
    std::atomic<bool> receiveCancelled_{false};
    std::atomic<bool> sending_{false};
    std::atomic<bool> receiving_{false};
    std::atomic<std::uintptr_t> sendSocket_{0};
    std::atomic<std::uintptr_t> receiveSocket_{0};

    std::mutex sendMutex_;
    std::mutex discoverMutex_;

    std::mutex offerMutex_;
    std::condition_variable offerCv_;
    PendingOffer pendingOffer_;

    QString instanceId_;
};

}  // namespace fc::win
