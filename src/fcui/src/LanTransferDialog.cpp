#include "fcui/LanTransferDialog.h"

#include "fccore/Settings.h"

#include <QCloseEvent>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFutureWatcher>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QShowEvent>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <utility>

namespace fc {
namespace {

QString formatBytes(std::uint64_t bytes)
{
    constexpr std::uint64_t kibibyte = 1024;
    constexpr std::uint64_t mebibyte = kibibyte * 1024;
    constexpr std::uint64_t gibibyte = mebibyte * 1024;
    if (bytes >= gibibyte) {
        return LanTransferDialog::tr("%1 GiB").arg(QString::number(static_cast<double>(bytes) / gibibyte, 'f', 2));
    }
    if (bytes >= mebibyte) {
        return LanTransferDialog::tr("%1 MiB").arg(QString::number(static_cast<double>(bytes) / mebibyte, 'f', 1));
    }
    if (bytes >= kibibyte) {
        return LanTransferDialog::tr("%1 KiB").arg(QString::number(static_cast<double>(bytes) / kibibyte, 'f', 1));
    }
    return LanTransferDialog::tr("%1 B").arg(bytes);
}

// QListWidget item roles beyond Qt::UserRole for the selected device.
constexpr int deviceTcpPortRole = Qt::UserRole + 1;
constexpr int deviceNameRole = Qt::UserRole + 2;

}  // namespace

LanTransferDialog::LanTransferDialog(const QStringList& initialPaths, QWidget* parent)
    : QDialog(parent), m_transfer(std::make_unique<win::LanTransfer>())
{
    setWindowTitle(tr("Send files over LAN"));
    setAcceptDrops(true);

    auto* rootLayout = new QVBoxLayout(this);

    // --- This device -------------------------------------------------------
    auto* identityLayout = new QHBoxLayout;
    identityLayout->addWidget(new QLabel(tr("This device:"), this));
    m_deviceNameEdit = new QLineEdit(m_transfer->deviceName(), this);
    m_deviceNameEdit->setPlaceholderText(tr("Computer name"));
    identityLayout->addWidget(m_deviceNameEdit, 1);
    m_listenStatusLabel = new QLabel(this);
    m_listenStatusLabel->setWordWrap(true);
    rootLayout->addLayout(identityLayout);
    rootLayout->addWidget(m_listenStatusLabel);
    connect(m_deviceNameEdit, &QLineEdit::editingFinished, this, [this] {
        m_transfer->setDeviceName(m_deviceNameEdit->text());
        m_deviceNameEdit->setText(m_transfer->deviceName());
        setStatus(tr("Device name saved. Other devices will now see \"%1\".").arg(m_transfer->deviceName()));
    });

    // --- Devices -----------------------------------------------------------
    auto* devicesGroup = new QGroupBox(tr("Devices on this network"), this);
    auto* devicesLayout = new QVBoxLayout(devicesGroup);
    m_deviceList = new QListWidget(devicesGroup);
    m_deviceList->setMinimumHeight(90);
    devicesLayout->addWidget(m_deviceList);
    auto* deviceRow = new QHBoxLayout;
    m_discoverButton = new QPushButton(tr("Search for devices"), devicesGroup);
    deviceRow->addWidget(m_discoverButton);
    deviceRow->addWidget(new QLabel(tr("Only File Commander devices on the same local network answer."), devicesGroup));
    deviceRow->addStretch(1);
    devicesLayout->addLayout(deviceRow);
    rootLayout->addWidget(devicesGroup);
    connect(m_discoverButton, &QPushButton::clicked, this, [this] { discoverDevices(); });

    // --- Files to send -----------------------------------------------------
    auto* filesGroup = new QGroupBox(tr("Files to send (folders are sent flattened, by file name)"), this);
    auto* filesLayout = new QVBoxLayout(filesGroup);
    m_fileList = new QListWidget(filesGroup);
    m_fileList->setMinimumHeight(90);
    filesLayout->addWidget(m_fileList);
    auto* fileRow = new QHBoxLayout;
    auto* addFilesButton = new QPushButton(tr("Add files..."), filesGroup);
    auto* addFolderButton = new QPushButton(tr("Add folder..."), filesGroup);
    auto* removeFileButton = new QPushButton(tr("Remove"), filesGroup);
    auto* clearFilesButton = new QPushButton(tr("Clear"), filesGroup);
    fileRow->addWidget(addFilesButton);
    fileRow->addWidget(addFolderButton);
    fileRow->addWidget(removeFileButton);
    fileRow->addWidget(clearFilesButton);
    fileRow->addStretch(1);
    filesLayout->addLayout(fileRow);
    m_filesSummaryLabel = new QLabel(filesGroup);
    m_filesSummaryLabel->setWordWrap(true);
    filesLayout->addWidget(m_filesSummaryLabel);
    rootLayout->addWidget(filesGroup);
    connect(addFilesButton, &QPushButton::clicked, this, [this] {
        appendSendPaths(QFileDialog::getOpenFileNames(this, tr("Choose files to send"), QDir::homePath()));
    });
    connect(addFolderButton, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Choose a folder to send"), QDir::homePath());
        if (!folder.isEmpty()) {
            appendSendPaths({folder});
        }
    });
    connect(removeFileButton, &QPushButton::clicked, this, [this] {
        const int row = m_fileList->currentRow();
        if (row >= 0 && row < static_cast<int>(m_sendPaths.size())) {
            m_sendPaths.removeAt(row);
            delete m_fileList->takeItem(row);
            appendSendPaths({});
        }
    });
    connect(clearFilesButton, &QPushButton::clicked, this, [this] {
        m_sendPaths.clear();
        m_fileList->clear();
        appendSendPaths({});
    });

    // --- Incoming offer ------------------------------------------------------
    m_incomingGroup = new QGroupBox(tr("Incoming transfer"), this);
    auto* incomingLayout = new QVBoxLayout(m_incomingGroup);
    m_incomingFromLabel = new QLabel(tr("No incoming offer."), m_incomingGroup);
    m_incomingFromLabel->setWordWrap(true);
    incomingLayout->addWidget(m_incomingFromLabel);
    m_incomingFileList = new QListWidget(m_incomingGroup);
    m_incomingFileList->setMaximumHeight(80);
    incomingLayout->addWidget(m_incomingFileList);
    auto* codeRow = new QHBoxLayout;
    codeRow->addWidget(new QLabel(tr("Confirmation code (read it to the sender):"), m_incomingGroup));
    m_incomingCodeLabel = new QLabel(QStringLiteral("------"), m_incomingGroup);
    {
        QFont codeFont = m_incomingCodeLabel->font();
        if (codeFont.pointSizeF() > 0.0)
        {
            codeFont.setPointSizeF(codeFont.pointSizeF() * 1.7);
        }
        else if (codeFont.pixelSize() > 0)
        {
            codeFont.setPixelSize(qRound(codeFont.pixelSize() * 1.7));
        }
        codeFont.setBold(true);
        m_incomingCodeLabel->setFont(codeFont);
    }
    codeRow->addWidget(m_incomingCodeLabel);
    codeRow->addStretch(1);
    incomingLayout->addLayout(codeRow);
    auto* receiveDirRow = new QHBoxLayout;
    receiveDirRow->addWidget(new QLabel(tr("Save received files to:"), m_incomingGroup));
    m_receiveDirEdit = new QLineEdit(defaultReceiveDirectory(), m_incomingGroup);
    receiveDirRow->addWidget(m_receiveDirEdit, 1);
    auto* browseReceiveButton = new QPushButton(tr("Browse..."), m_incomingGroup);
    browseReceiveButton->setObjectName(QStringLiteral("browseReceiveButton"));
    receiveDirRow->addWidget(browseReceiveButton);
    incomingLayout->addLayout(receiveDirRow);
    auto* incomingButtons = new QHBoxLayout;
    m_acceptIncomingButton = new QPushButton(tr("Accept"), m_incomingGroup);
    m_rejectIncomingButton = new QPushButton(tr("Reject"), m_incomingGroup);
    incomingButtons->addWidget(m_acceptIncomingButton);
    incomingButtons->addWidget(m_rejectIncomingButton);
    incomingButtons->addStretch(1);
    incomingLayout->addLayout(incomingButtons);
    m_incomingGroup->setEnabled(false);
    rootLayout->addWidget(m_incomingGroup);
    connect(browseReceiveButton, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(
            this, tr("Choose the folder for received files"),
            m_receiveDirEdit->text().isEmpty() ? QDir::homePath() : m_receiveDirEdit->text());
        if (!folder.isEmpty()) {
            m_receiveDirEdit->setText(folder);
        }
    });
    connect(m_acceptIncomingButton, &QPushButton::clicked, this, [this] {
        const QString destination = m_receiveDirEdit->text().trimmed();
        if (destination.isEmpty() || !QFileInfo(destination).isDir()) {
            QMessageBox::warning(this, tr("LAN transfer"),
                                 tr("Choose an existing folder for the received files first."));
            return;
        }
        if (!m_transfer->acceptIncomingOffer(m_pendingOfferId, destination)) {
            setStatus(tr("That offer is no longer pending (it may have timed out)."));
            return;
        }
        Settings::instance().setValue(QLatin1String(win::lanLastReceiveDirectorySettingsKey), destination);
        m_acceptIncomingButton->setEnabled(false);
        m_rejectIncomingButton->setEnabled(false);
        m_receiveDirEdit->setEnabled(false);
        if (auto* browse = findChild<QPushButton*>(QStringLiteral("browseReceiveButton"))) {
            browse->setEnabled(false);
        }
        setStatus(tr("Accepted. Waiting for %1 to enter the confirmation code...").arg(m_pendingOffer.fromDevice));
    });
    connect(m_rejectIncomingButton, &QPushButton::clicked, this, [this] {
        (void)m_transfer->rejectIncomingOffer(m_pendingOfferId);
        setStatus(tr("Rejected the incoming transfer."));
        clearIncomingPrompt();
    });

    // --- Sender-side confirmation code --------------------------------------
    m_codeGroup = new QGroupBox(tr("Confirmation code"), this);
    auto* codeLayout = new QVBoxLayout(m_codeGroup);
    m_codePromptLabel =
        new QLabel(tr("When you send, you will be asked for the code shown on the receiver."), m_codeGroup);
    m_codePromptLabel->setWordWrap(true);
    codeLayout->addWidget(m_codePromptLabel);
    auto* codeEntryRow = new QHBoxLayout;
    m_codeEdit = new QLineEdit(m_codeGroup);
    m_codeEdit->setMaxLength(6);
    m_codeEdit->setPlaceholderText(QStringLiteral("123456"));
    m_codeEdit->setValidator(
        new QRegularExpressionValidator(QRegularExpression(QStringLiteral("^[0-9]{0,6}$")), m_codeEdit));
    m_codeConfirmButton = new QPushButton(tr("Confirm code"), m_codeGroup);
    codeEntryRow->addWidget(new QLabel(tr("Code from the receiver:"), m_codeGroup));
    codeEntryRow->addWidget(m_codeEdit);
    codeEntryRow->addWidget(m_codeConfirmButton);
    codeEntryRow->addStretch(1);
    codeLayout->addLayout(codeEntryRow);
    m_codeGroup->setEnabled(false);
    rootLayout->addWidget(m_codeGroup);
    connect(m_codeConfirmButton, &QPushButton::clicked, this, [this] {
        const QString entered = m_codeEdit->text().trimmed();
        if (entered.size() != 6) {
            setStatus(tr("Enter the full 6-digit code shown on the receiver."));
            return;
        }
        m_enteredCode = entered;
        m_waitingForCode = false;
        m_codeGroup->setEnabled(false);
        setStatus(tr("Code entered; nothing is sent until the receiver confirms it matches."));
        m_codeSemaphore.release();
    });
    connect(m_codeEdit, &QLineEdit::returnPressed, this, [this] { m_codeConfirmButton->click(); });

    // --- Send / cancel / progress -------------------------------------------
    auto* actionsRow = new QHBoxLayout;
    m_sendButton = new QPushButton(tr("Send to selected device"), this);
    m_cancelButton = new QPushButton(tr("Cancel transfer"), this);
    actionsRow->addWidget(m_sendButton);
    actionsRow->addWidget(m_cancelButton);
    actionsRow->addStretch(1);
    auto* closeButton = new QPushButton(tr("Close"), this);
    actionsRow->addWidget(closeButton);
    rootLayout->addLayout(actionsRow);
    connect(closeButton, &QPushButton::clicked, this, [this] { reject(); });
    connect(m_cancelButton, &QPushButton::clicked, this, [this] { cancelActiveWork(); });
    connect(m_sendButton, &QPushButton::clicked, this, [this] {
        const QListWidgetItem* selected = m_deviceList->currentItem();
        if (selected == nullptr) {
            QMessageBox::warning(this, tr("LAN transfer"), tr("Search for devices and select one first."));
            return;
        }
        if (m_sendPaths.isEmpty()) {
            QMessageBox::warning(this, tr("LAN transfer"), tr("Add at least one file or folder to send."));
            return;
        }
        if (const auto preview = win::LanTransfer::previewSendFiles(m_sendPaths); !preview) {
            QMessageBox::warning(this, tr("LAN transfer"), tr("Nothing to send: %1").arg(preview.error()));
            return;
        }
        win::LanDevice device;
        device.name = selected->data(deviceNameRole).toString();
        device.address = selected->data(Qt::UserRole).toString();
        device.tcpPort = static_cast<std::uint16_t>(selected->data(deviceTcpPortRole).toInt());
        if (m_sendWatcher->isRunning()) {
            return;
        }
        m_codeAborted = false;
        m_enteredCode.clear();
        m_sendRunning = true;
        m_progressBar->setValue(0);
        setStatus(tr("Offering the files to %1 (%2)...").arg(device.name, device.address));
        setBusyControls(true);
        const QStringList paths = m_sendPaths;
        win::LanTransfer* sender = m_transfer.get();
        m_sendWatcher->setFuture(
            QtConcurrent::run([sender, device, paths] { return sender->sendFiles(device, paths); }));
    });

    m_progressBar = new QProgressBar(this);
    m_progressBar->setRange(0, 1000);
    m_progressBar->setValue(0);
    rootLayout->addWidget(m_progressBar);
    m_statusLabel = new QLabel(tr("Ready."), this);
    m_statusLabel->setWordWrap(true);
    rootLayout->addWidget(m_statusLabel);
    auto* noteLabel =
        new QLabel(tr("Local network only (UDP %1 / TCP %2). Windows Firewall may ask for permission on private "
                      "networks. No file bytes are sent before the receiver confirms the 6-digit code, and every "
                      "file is SHA-256 checked after transfer.")
                       .arg(win::lanDiscoveryUdpPort)
                       .arg(win::lanTransferTcpPort),
                   this);
    noteLabel->setWordWrap(true);
    rootLayout->addWidget(noteLabel);

    // --- Watchers -------------------------------------------------------------
    m_discoverWatcher = new QFutureWatcher<std::vector<win::LanDevice>>(this);
    connect(m_discoverWatcher, &QFutureWatcher<std::vector<win::LanDevice>>::finished, this, [this] {
        m_devices = m_discoverWatcher->result();
        QString selectedAddress;
        if (const QListWidgetItem* current = m_deviceList->currentItem()) {
            selectedAddress = current->data(Qt::UserRole).toString();
        }
        m_deviceList->clear();
        for (const win::LanDevice& device : m_devices) {
            auto* item = new QListWidgetItem(tr("%1 — %2").arg(device.name, device.address), m_deviceList);
            item->setData(Qt::UserRole, device.address);
            item->setData(deviceTcpPortRole, static_cast<int>(device.tcpPort));
            item->setData(deviceNameRole, device.name);
            if (device.address == selectedAddress) {
                m_deviceList->setCurrentItem(item);
            }
        }
        setBusyControls(m_sendRunning);
        setStatus(m_devices.empty()
                      ? tr("No devices answered. Is File Commander open (and listening) on the other "
                           "machine, on the same network?")
                      : tr("Found %1 device(s). Select one and send.").arg(static_cast<int>(m_devices.size())));
    });
    m_sendWatcher = new QFutureWatcher<win::LanTransferResult>(this);
    connect(m_sendWatcher, &QFutureWatcher<win::LanTransferResult>::finished, this,
            [this] { finishSendUi(m_sendWatcher->result()); });

    // --- Core callbacks (worker threads -> GUI thread) -------------------------
    win::LanTransferCallbacks callbacks;
    callbacks.onIncomingOffer = [this](const win::LanIncomingOffer& offer) {
        QMetaObject::invokeMethod(this, [this, offer] { showIncomingOffer(offer); }, Qt::QueuedConnection);
    };
    callbacks.onConfirmationCodeRequested = [this](const win::LanConfirmationRequest& request) {
        QMetaObject::invokeMethod(this, [this, request] { promptForConfirmationCode(request); }, Qt::QueuedConnection);
        m_codeSemaphore.acquire();  // released by the Confirm button or cancelActiveWork()
        return m_codeAborted ? QString{} : m_enteredCode;
    };
    callbacks.onProgress = [this](const win::LanTransferProgress& progress) {
        QMetaObject::invokeMethod(
            this,
            [this, progress] {
                m_receiveRunning = !progress.sending ? true : m_receiveRunning;
                const int permille =
                    progress.sessionTotalBytes == 0
                        ? 0
                        : std::clamp(static_cast<int>(1000.0 * static_cast<double>(progress.sessionDoneBytes) /
                                                      static_cast<double>(progress.sessionTotalBytes)),
                                     0, 1000);
                m_progressBar->setValue(permille);
                setStatus(tr("%1 %2 (%3 of %4) — %5 / %6")
                              .arg(progress.sending ? tr("Sending") : tr("Receiving"))
                              .arg(progress.fileName)
                              .arg(formatBytes(progress.fileDoneBytes))
                              .arg(formatBytes(progress.fileTotalBytes))
                              .arg(formatBytes(progress.sessionDoneBytes))
                              .arg(formatBytes(progress.sessionTotalBytes)));
            },
            Qt::QueuedConnection);
    };
    callbacks.onReceiveFinished = [this](const win::LanTransferResult& result) {
        QMetaObject::invokeMethod(this, [this, result] { finishReceiveUi(result); }, Qt::QueuedConnection);
    };
    m_transfer->setCallbacks(std::move(callbacks));

    if (const auto started = m_transfer->startListening(); !started) {
        m_listenStatusLabel->setText(tr("Not listening: %1").arg(started.error()));
        setStatus(tr("Listening failed (%1). Discovery and sending still work, but this device cannot receive. "
                     "Windows Firewall may be blocking UDP %2 / TCP %3.")
                      .arg(started.error())
                      .arg(win::lanDiscoveryUdpPort)
                      .arg(win::lanTransferTcpPort));
    } else {
        updateListeningStatus();
    }

    setFilesToSend(initialPaths);
    resize(720, 620);
    discoverDevices();
}

LanTransferDialog::~LanTransferDialog()
{
    // Unblock every worker first (code entry, pending offer, sockets), then
    // wait for the pool jobs so nothing can call back into a dying dialog.
    cancelActiveWork();
    if (m_sendWatcher != nullptr && m_sendWatcher->isRunning()) {
        m_sendWatcher->future().waitForFinished();
    }
    if (m_discoverWatcher != nullptr && m_discoverWatcher->isRunning()) {
        m_discoverWatcher->future().waitForFinished();
    }
    if (m_transfer != nullptr) {
        m_transfer->stopListening();
        m_transfer.reset();
    }
}

void LanTransferDialog::setFilesToSend(const QStringList& paths)
{
    m_sendPaths.clear();
    m_fileList->clear();
    appendSendPaths(paths);
}

QStringList LanTransferDialog::filesToSend() const
{
    return m_sendPaths;
}

void LanTransferDialog::discoverDevices()
{
    if (m_discoverWatcher == nullptr || m_discoverWatcher->isRunning() || m_transfer == nullptr) {
        return;
    }
    setStatus(tr("Searching the local network..."));
    setBusyControls(true);
    win::LanTransfer* transfer = m_transfer.get();
    m_discoverWatcher->setFuture(QtConcurrent::run([transfer] { return transfer->discoverDevices(3000); }));
}

bool LanTransferDialog::isListening() const
{
    return m_transfer != nullptr && m_transfer->isListening();
}

void LanTransferDialog::closeEvent(QCloseEvent* event)
{
    cancelActiveWork();
    if (m_transfer != nullptr) {
        m_transfer->stopListening();
    }
    QDialog::closeEvent(event);
}

void LanTransferDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    if (m_transfer != nullptr && !m_transfer->isListening()) {
        (void)m_transfer->startListening();
        updateListeningStatus();
    }
}

void LanTransferDialog::dragEnterEvent(QDragEnterEvent* event)
{
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void LanTransferDialog::dropEvent(QDropEvent* event)
{
    QStringList paths;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile()) {
            paths.append(url.toLocalFile());
        }
    }
    if (!paths.isEmpty()) {
        appendSendPaths(paths);
        event->acceptProposedAction();
    }
}

void LanTransferDialog::setStatus(const QString& text)
{
    m_statusLabel->setText(text);
}

void LanTransferDialog::setBusyControls(bool busy)
{
    m_sendButton->setEnabled(!busy);
    m_discoverButton->setEnabled(!busy);
    m_cancelButton->setEnabled(busy || m_receiveRunning || m_waitingForCode || !m_pendingOfferId.isEmpty());
}

void LanTransferDialog::appendSendPaths(const QStringList& paths)
{
    for (const QString& path : paths) {
        const QString cleaned = path.trimmed();
        if (cleaned.isEmpty() || m_sendPaths.contains(cleaned)) {
            continue;
        }
        m_sendPaths.append(cleaned);
        m_fileList->addItem(cleaned);
    }
    if (m_sendPaths.isEmpty()) {
        m_filesSummaryLabel->setText(tr("No files selected."));
        return;
    }
    if (const auto preview = win::LanTransfer::previewSendFiles(m_sendPaths); preview) {
        std::uint64_t total = 0;
        for (const win::LanFileInfo& file : *preview) {
            total += file.size;
        }
        m_filesSummaryLabel->setText(
            tr("%1 file(s) to send, %2 total. Duplicate file names arrive with a \"(1)\" suffix.")
                .arg(static_cast<int>(preview->size()))
                .arg(formatBytes(total)));
    } else {
        m_filesSummaryLabel->setText(tr("Selection problem: %1").arg(preview.error()));
    }
}

QString LanTransferDialog::defaultReceiveDirectory() const
{
    const QString stored =
        Settings::instance().value(QLatin1String(win::lanLastReceiveDirectorySettingsKey)).toString().trimmed();
    if (!stored.isEmpty() && QFileInfo(stored).isDir()) {
        return stored;
    }
    const QString downloads = QDir(QDir::homePath()).filePath(QStringLiteral("Downloads"));
    return QFileInfo(downloads).isDir() ? downloads : QDir::homePath();
}

void LanTransferDialog::showIncomingOffer(const win::LanIncomingOffer& offer)
{
    m_pendingOffer = offer;
    m_pendingOfferId = offer.id;
    m_receiveRunning = true;
    m_incomingFromLabel->setText(tr("%1 (%2) offers %3 file(s), %4 total. Tell the sender to enter this code:")
                                     .arg(offer.fromDevice, offer.fromAddress)
                                     .arg(static_cast<int>(offer.files.size()))
                                     .arg(formatBytes(offer.totalBytes)));
    m_incomingCodeLabel->setText(offer.confirmationCode);
    m_incomingFileList->clear();
    for (const win::LanFileInfo& file : offer.files) {
        m_incomingFileList->addItem(tr("%1 (%2)").arg(file.name, formatBytes(file.size)));
    }
    if (m_receiveDirEdit->text().trimmed().isEmpty()) {
        m_receiveDirEdit->setText(defaultReceiveDirectory());
    }
    m_incomingGroup->setEnabled(true);
    m_acceptIncomingButton->setEnabled(true);
    m_rejectIncomingButton->setEnabled(true);
    m_receiveDirEdit->setEnabled(true);
    if (auto* browse = findChild<QPushButton*>(QStringLiteral("browseReceiveButton"))) {
        browse->setEnabled(true);
    }
    m_cancelButton->setEnabled(true);
    m_acceptIncomingButton->setFocus();
    setStatus(tr("Incoming transfer from %1. Accept (and pick the folder) or reject.").arg(offer.fromDevice));
}

void LanTransferDialog::clearIncomingPrompt()
{
    m_pendingOfferId.clear();
    m_pendingOffer = {};
    m_incomingGroup->setEnabled(false);
    m_incomingFromLabel->setText(tr("No incoming offer."));
    m_incomingCodeLabel->setText(QStringLiteral("------"));
    m_incomingFileList->clear();
    // Re-enable the (now disabled) group children for the next offer.
    m_acceptIncomingButton->setEnabled(true);
    m_rejectIncomingButton->setEnabled(true);
    m_receiveDirEdit->setEnabled(true);
    if (auto* browse = findChild<QPushButton*>(QStringLiteral("browseReceiveButton"))) {
        browse->setEnabled(true);
    }
}

void LanTransferDialog::promptForConfirmationCode(const win::LanConfirmationRequest& request)
{
    m_waitingForCode = true;
    m_codeAborted = false;
    m_enteredCode.clear();
    const QString target = request.toDevice.isEmpty() ? request.toAddress : request.toDevice;
    m_codePromptLabel->setText(request.attempt > 1 ? tr("Wrong code (%1 attempt(s) left). Enter the "
                                                        "6-digit code shown on %2 (%3):")
                                                         .arg(request.attemptsLeft)
                                                         .arg(target)
                                                         .arg(request.toAddress)
                                                   : tr("Enter the 6-digit code shown on %1 (%2). "
                                                        "It is shown only there - ask the receiving user for it:")
                                                         .arg(target)
                                                         .arg(request.toAddress));
    m_codeEdit->clear();
    m_codeGroup->setEnabled(true);
    m_cancelButton->setEnabled(true);
    m_codeEdit->setFocus();
    setStatus(tr("Waiting for the confirmation code for %1...").arg(target));
}

void LanTransferDialog::cancelActiveWork()
{
    if (m_transfer != nullptr) {
        if (!m_pendingOfferId.isEmpty()) {
            (void)m_transfer->rejectIncomingOffer(m_pendingOfferId);
        }
        m_transfer->cancelTransfers();
    }
    m_codeAborted = true;
    if (m_waitingForCode) {
        m_waitingForCode = false;
        m_codeSemaphore.release();
    }
}

void LanTransferDialog::updateListeningStatus()
{
    m_listenStatusLabel->setText(m_transfer != nullptr && m_transfer->isListening()
                                     ? tr("Listening for incoming transfers (UDP %1 / TCP %2) as \"%3\".")
                                           .arg(win::lanDiscoveryUdpPort)
                                           .arg(win::lanTransferTcpPort)
                                           .arg(m_transfer->deviceName())
                                     : tr("Not listening."));
}

void LanTransferDialog::finishSendUi(const win::LanTransferResult& result)
{
    m_sendRunning = false;
    m_waitingForCode = false;
    m_codeGroup->setEnabled(false);
    setBusyControls(m_discoverWatcher != nullptr && m_discoverWatcher->isRunning());
    if (result.ok) {
        m_progressBar->setValue(1000);
        setStatus(tr("Sent %1 file(s) (%2). The receiver verified the SHA-256 of every file.")
                      .arg(result.filesCompleted)
                      .arg(formatBytes(result.bytesTransferred)));
        return;
    }
    if (result.cancelled) {
        setStatus(result.filesCompleted > 0
                      ? tr("Send cancelled. %1 file(s) were already verified on the receiver and stay there.")
                            .arg(result.filesCompleted)
                      : tr("Send cancelled. No file bytes were transferred after cancellation."));
        return;
    }
    setStatus(tr("Send failed: %1").arg(result.error));
}

void LanTransferDialog::finishReceiveUi(const win::LanTransferResult& result)
{
    m_receiveRunning = false;
    const bool hadPendingOffer = !m_pendingOfferId.isEmpty();
    clearIncomingPrompt();
    setBusyControls(m_sendRunning || (m_discoverWatcher != nullptr && m_discoverWatcher->isRunning()));
    if (result.ok) {
        m_progressBar->setValue(1000);
        const QString folder =
            result.receivedPaths.isEmpty() ? QString{} : QFileInfo(result.receivedPaths.first()).absolutePath();
        setStatus(tr("Received %1 file(s) (%2) into %3.")
                      .arg(result.filesCompleted)
                      .arg(formatBytes(result.bytesTransferred))
                      .arg(folder));
        emit filesReceived(result.receivedPaths);
        return;
    }
    if (!hadPendingOffer && result.filesCompleted == 0 && result.error.isEmpty()) {
        return;
    }
    setStatus(result.cancelled ? tr("Incoming transfer cancelled or rejected: %1").arg(result.error)
                               : tr("Incoming transfer failed: %1").arg(result.error));
}

}  // namespace fc
