#include "fcwin/CrashDump.h"

#include <QDir>

#include <atomic>
#include <iterator>
#include <string>

#include <windows.h>

#include <DbgHelp.h>
#include <strsafe.h>

#pragma comment(lib, "dbghelp.lib")

namespace fc::win {
namespace {

// Dump directory captured at install time. The exception filter reads it on a
// crashed thread, so it is stored as a plain std::wstring (set once, before
// SetUnhandledExceptionFilter) and the filter itself uses only Win32 calls
// with a fixed stack buffer - no Qt objects and no heap-heavy CRT formatting.
std::wstring g_dumpDirectory;
std::atomic_bool g_dumpInProgress{false};

LONG WINAPI crashDumpFilter(EXCEPTION_POINTERS* exceptionPointers)
{
    if (exceptionPointers == nullptr)
    {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    bool expected = false;
    if (!g_dumpInProgress.compare_exchange_strong(expected, true))
    {
        return EXCEPTION_EXECUTE_HANDLER; // Re-entrant crash: do not dump twice.
    }

    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t fileName[64]{};
    if (FAILED(StringCchPrintfW(fileName,
                                std::size(fileName),
                                L"crash-%04u%02u%02u-%02u%02u%02u-%lu.dmp",
                                static_cast<unsigned>(now.wYear),
                                static_cast<unsigned>(now.wMonth),
                                static_cast<unsigned>(now.wDay),
                                static_cast<unsigned>(now.wHour),
                                static_cast<unsigned>(now.wMinute),
                                static_cast<unsigned>(now.wSecond),
                                static_cast<unsigned long>(GetCurrentProcessId()))))
    {
        return EXCEPTION_EXECUTE_HANDLER;
    }

    wchar_t fullPath[1024]{};
    const wchar_t* directory = g_dumpDirectory.empty() ? L"." : g_dumpDirectory.c_str();
    if (FAILED(StringCchCopyW(fullPath, std::size(fullPath), directory))
        || FAILED(StringCchCatW(fullPath, std::size(fullPath), L"\\"))
        || FAILED(StringCchCatW(fullPath, std::size(fullPath), fileName)))
    {
        return EXCEPTION_EXECUTE_HANDLER;
    }

    const HANDLE file = CreateFileW(fullPath,
                                    GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr,
                                    CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL,
                                    nullptr);
    if (file != INVALID_HANDLE_VALUE)
    {
        MINIDUMP_EXCEPTION_INFORMATION exceptionInfo{};
        exceptionInfo.ThreadId = GetCurrentThreadId();
        exceptionInfo.ExceptionPointers = exceptionPointers;
        exceptionInfo.ClientPointers = FALSE;
        (void)MiniDumpWriteDump(GetCurrentProcess(),
                                GetCurrentProcessId(),
                                file,
                                MiniDumpNormal, // 0; older SDKs call this MiniDumpNormalType.
                                &exceptionInfo,
                                nullptr,
                                nullptr);
        CloseHandle(file);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

void installCrashDumpHandler(const QString& dumpDirectory)
{
    const QDir directory(dumpDirectory.isEmpty() ? QStringLiteral(".") : dumpDirectory);
    QDir().mkpath(directory.absolutePath());
    g_dumpDirectory = directory.absolutePath().toStdWString();
    SetUnhandledExceptionFilter(&crashDumpFilter);
}

} // namespace fc::win
