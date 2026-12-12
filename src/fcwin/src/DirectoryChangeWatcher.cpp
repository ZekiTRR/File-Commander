#include "fcwin/DirectoryChangeWatcher.h"

#include "fccore/PathUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QThread>

#include <atomic>
#include <vector>

#include <windows.h>

namespace fc::win {
namespace {

constexpr DWORD notifyFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME
                               | FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE
                               | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SECURITY;

void closeHandle(HANDLE& handle)
{
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(handle);
    }
    handle = nullptr;
}

} // namespace

struct DirectoryChangeWatcher::Impl
{
    QString path;
    HANDLE directory = nullptr;
    HANDLE stopEvent = nullptr;
    HANDLE dataEvent = nullptr;
    QThread* thread = nullptr;
    std::atomic_bool watching{false};

    void runLoop(DirectoryChangeWatcher* self)
    {
        std::vector<char> buffer(64 * 1024);
        const HANDLE waits[2] = {stopEvent, dataEvent};
        while (!stopEvent || WaitForSingleObject(stopEvent, 0) == WAIT_TIMEOUT)
        {
            ResetEvent(dataEvent);
            OVERLAPPED overlapped{};
            overlapped.hEvent = dataEvent;
            DWORD returned = 0;
            const BOOL started = ReadDirectoryChangesW(directory, buffer.data(),
                                                       static_cast<DWORD>(buffer.size()), TRUE, notifyFilter,
                                                       &returned, &overlapped, nullptr);
            if (!started)
            {
                break;
            }
            const DWORD waitResult = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (waitResult == WAIT_OBJECT_0)
            {
                // Stop requested: cancel the pending read and reap it.
                CancelIoEx(directory, &overlapped);
                DWORD ignored = 0;
                GetOverlappedResult(directory, &overlapped, &ignored, TRUE);
                break;
            }
            if (waitResult != WAIT_OBJECT_0 + 1)
            {
                break;
            }
            DWORD bytesReturned = 0;
            if (!GetOverlappedResult(directory, &overlapped, &bytesReturned, TRUE) && GetLastError() == ERROR_INVALID_HANDLE)
            {
                break;
            }
            // Coalesce bursts: brief settle window before reporting.
            if (WaitForSingleObject(stopEvent, 250) == WAIT_OBJECT_0)
            {
                break;
            }
            emit self->changesDetected(path);
        }
        watching.store(false, std::memory_order_relaxed);
    }
};

DirectoryChangeWatcher::DirectoryChangeWatcher(QObject* parent)
    : QObject(parent)
    , m_impl(std::make_unique<Impl>())
{
}

DirectoryChangeWatcher::~DirectoryChangeWatcher()
{
    stopWatching();
}

bool DirectoryChangeWatcher::startWatching(const QString& path)
{
    stopWatching();
    const QString cleaned = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    if (!QFileInfo(cleaned).isDir())
    {
        return false;
    }
    const QString win32Path = toWin32Path(cleaned);
    HANDLE directory = CreateFileW(reinterpret_cast<LPCWSTR>(win32Path.utf16()), FILE_LIST_DIRECTORY,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (directory == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE dataEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEvent == nullptr || dataEvent == nullptr)
    {
        closeHandle(directory);
        closeHandle(stopEvent);
        closeHandle(dataEvent);
        return false;
    }

    m_impl->path = cleaned;
    m_impl->directory = directory;
    m_impl->stopEvent = stopEvent;
    m_impl->dataEvent = dataEvent;
    m_impl->watching.store(true, std::memory_order_relaxed);
    m_impl->thread = QThread::create([this] { m_impl->runLoop(this); });
    m_impl->thread->start();
    return true;
}

void DirectoryChangeWatcher::stopWatching()
{
    if (m_impl->thread != nullptr)
    {
        SetEvent(m_impl->stopEvent);
        m_impl->thread->wait();
        delete m_impl->thread;
        m_impl->thread = nullptr;
    }
    closeHandle(m_impl->directory);
    closeHandle(m_impl->stopEvent);
    closeHandle(m_impl->dataEvent);
    m_impl->path.clear();
    m_impl->watching.store(false, std::memory_order_relaxed);
}

bool DirectoryChangeWatcher::isWatching() const
{
    return m_impl->watching.load(std::memory_order_relaxed);
}

QString DirectoryChangeWatcher::watchedPath() const
{
    return m_impl->path;
}

} // namespace fc::win
