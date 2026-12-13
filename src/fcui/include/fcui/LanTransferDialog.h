#pragma once

#include "fcwin/LanTransfer.h"

#include <QDialog>
#include <QString>
#include <QStringList>

#include <QSemaphore>

#include <cstdint>
#include <memory>
#include <vector>

class QCloseEvent;
class QDragEnterEvent;
class QDropEvent;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QProgressBar;
class QPushButton;
class QShowEvent;

template <typename T> class QFutureWatcher;

namespace fc {

// LAN file transfer dialog (Ferry/AirDrop-style in honest, local-network-only
// form). The dialog owns a fcwin::LanTransfer, starts listening on open and
// handles discovery, sending picked files/folders, the sender-side
// confirmation-code entry, and incoming offers (accept with a destination
// folder picked by the user, or reject). No bytes flow before the receiver's
// 6-digit code is confirmed by the sender; see fcwin/LanTransfer.h for the
// full wire protocol and its security limits.
//
// Closing the dialog cancels any active transfer (and rejects any pending
// incoming offer) before the listener stops, so no worker thread is left
// talking to a dead dialog. The global thread pool is used for the blocking
// discovery/send calls; every core callback is marshalled back to the GUI
// thread before touching a widget.
class LanTransferDialog final : public QDialog
{
    Q_OBJECT

public:
    // `initialPaths` (files and/or folders) pre-fill the send list, e.g. the
    // current panel selection handed over by the integrator.
    explicit LanTransferDialog(const QStringList& initialPaths = {}, QWidget* parent = nullptr);
    ~LanTransferDialog() override;

    LanTransferDialog(const LanTransferDialog&) = delete;
    LanTransferDialog& operator=(const LanTransferDialog&) = delete;

    void setFilesToSend(const QStringList& paths);
    [[nodiscard]] QStringList filesToSend() const;
    // Starts a discovery round (also run automatically once on open).
    void discoverDevices();
    [[nodiscard]] bool isListening() const;

signals:
    // Emitted on the GUI thread when an incoming transfer finished
    // successfully; `paths` are the verified files in the folder the user
    // picked, so the integrator can refresh that panel.
    void filesReceived(const QStringList& paths);

protected:
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void setStatus(const QString& text);
    void setBusyControls(bool busy);
    void appendSendPaths(const QStringList& paths);
    [[nodiscard]] QString defaultReceiveDirectory() const;
    void showIncomingOffer(const win::LanIncomingOffer& offer);
    void clearIncomingPrompt();
    void promptForConfirmationCode(const win::LanConfirmationRequest& request);
    void cancelActiveWork();
    void updateListeningStatus();
    void finishSendUi(const win::LanTransferResult& result);
    void finishReceiveUi(const win::LanTransferResult& result);

    std::unique_ptr<win::LanTransfer> m_transfer;

    QLineEdit* m_deviceNameEdit = nullptr;    // NOLINT: Qt-parented widget
    QLabel* m_listenStatusLabel = nullptr;    // NOLINT: Qt-parented widget
    QListWidget* m_deviceList = nullptr;      // NOLINT: Qt-parented widget
    QListWidget* m_fileList = nullptr;        // NOLINT: Qt-parented widget
    QLabel* m_filesSummaryLabel = nullptr;    // NOLINT: Qt-parented widget
    QPushButton* m_discoverButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_sendButton = nullptr;      // NOLINT: Qt-parented widget
    QPushButton* m_cancelButton = nullptr;    // NOLINT: Qt-parented widget

    // Incoming-offer prompt.
    QGroupBox* m_incomingGroup = nullptr;           // NOLINT: Qt-parented widget
    QListWidget* m_incomingFileList = nullptr;      // NOLINT: Qt-parented widget
    QLabel* m_incomingFromLabel = nullptr;          // NOLINT: Qt-parented widget
    QLabel* m_incomingCodeLabel = nullptr;          // NOLINT: Qt-parented widget
    QLineEdit* m_receiveDirEdit = nullptr;          // NOLINT: Qt-parented widget
    QPushButton* m_acceptIncomingButton = nullptr;  // NOLINT: Qt-parented widget
    QPushButton* m_rejectIncomingButton = nullptr;  // NOLINT: Qt-parented widget

    // Sender-side confirmation-code entry.
    QGroupBox* m_codeGroup = nullptr;            // NOLINT: Qt-parented widget
    QLabel* m_codePromptLabel = nullptr;         // NOLINT: Qt-parented widget
    QLineEdit* m_codeEdit = nullptr;             // NOLINT: Qt-parented widget
    QPushButton* m_codeConfirmButton = nullptr;  // NOLINT: Qt-parented widget

    QProgressBar* m_progressBar = nullptr;  // NOLINT: Qt-parented widget
    QLabel* m_statusLabel = nullptr;        // NOLINT: Qt-parented widget

    QFutureWatcher<std::vector<win::LanDevice>>* m_discoverWatcher = nullptr;  // NOLINT: Qt-parented object
    QFutureWatcher<win::LanTransferResult>* m_sendWatcher = nullptr;           // NOLINT: Qt-parented object

    QStringList m_sendPaths;
    std::vector<win::LanDevice> m_devices;
    QString m_pendingOfferId;
    win::LanIncomingOffer m_pendingOffer;

    // Handshake between the send worker thread (blocked inside the core
    // confirmation callback) and the GUI thread code entry above.
    QSemaphore m_codeSemaphore{0};
    QString m_enteredCode;
    bool m_waitingForCode = false;
    bool m_codeAborted = false;
    bool m_sendRunning = false;
    bool m_receiveRunning = false;
};

}  // namespace fc
