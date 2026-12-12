#include "fcwin/CrashDump.h"

#include <QDir>

#include <atomic>
#include <cstdlib>
#include <exception>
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

void writeCurrentDump(EXCEPTION_POINTERS* exceptionPointers)
{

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
        return;
    }

    wchar_t fullPath[1024]{};
    const wchar_t* directory = g_dumpDirectory.empty() ? L"." : g_dumpDirectory.c_str();
    if (FAILED(StringCchCopyW(fullPath, std::size(fullPath), directory))
        || FAILED(StringCchCatW(fullPath, std::size(fullPath), L"\\"))
        || FAILED(StringCchCatW(fullPath, std::size(fullPath), fileName)))
    {
        return;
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
        constexpr MINIDUMP_TYPE dumpType = static_cast<MINIDUMP_TYPE>(
            MiniDumpWithFullMemory | MiniDumpWithHandleData | MiniDumpWithThreadInfo | MiniDumpWithProcessThreadData);
        // SEH crashes pass their EXCEPTION_POINTERS; std::terminate has
        // none, in which case a null exception-info pointer is correct.
        MINIDUMP_EXCEPTION_INFORMATION* infoPtr = exceptionPointers != nullptr ? &exceptionInfo : nullptr;
        if (!MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, dumpType, infoPtr, nullptr,
                               nullptr))
        {
            // Full-memory dumps can fail on huge processes; keep the crash
            // evidence rather than losing it entirely.
            (void)MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, infoPtr,
                                    nullptr, nullptr);
        }
        CloseHandle(file);
    }
}

bool tryBeginDump()
{
    bool expected = false;
    return g_dumpInProgress.compare_exchange_strong(expected, true);
}

LONG WINAPI crashDumpFilter(EXCEPTION_POINTERS* exceptionPointers)
{
    if (exceptionPointers == nullptr)
    {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (!tryBeginDump())
    {
        return EXCEPTION_EXECUTE_HANDLER; // Re-entrant crash: do not dump twice.
    }
    writeCurrentDump(exceptionPointers);
    return EXCEPTION_EXECUTE_HANDLER;
}

// std::terminate (unhandled C++ exception) normally aborts without a dump;
// write one first so bad_alloc/STL failures are diagnosable, then exit.
void terminateDumpHandler()
{
    if (tryBeginDump())
    {
        writeCurrentDump(nullptr);
    }
    std::_Exit(3);
}

} // namespace

void installCrashDumpHandler(const QString& dumpDirectory)
{
    const QDir directory(dumpDirectory.isEmpty() ? QStringLiteral(".") : dumpDirectory);
    QDir().mkpath(directory.absolutePath());
    g_dumpDirectory = directory.absolutePath().toStdWString();
    SetUnhandledExceptionFilter(&crashDumpFilter);
    std::set_terminate(&terminateDumpHandler);
}

} // namespace fc::win
