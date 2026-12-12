#pragma once

#include <QString>

namespace fc::win {

// Installs a process-wide unhandled-exception filter that writes a minidump.
//
// Call early in main(), before any worker threads are started, with a writable
// directory such as QDir(QCoreApplication::applicationDirPath()).filePath("dumps").
// The directory is created if needed (an empty path falls back to "."). On an
// unhandled exception a dump is written to
// <dumpDirectory>/crash-<yyyyMMdd-hhmmss>-<pid>.dmp (MiniDumpNormal) and the
// filter returns EXCEPTION_EXECUTE_HANDLER so the process terminates. A static
// guard ensures only the first crash writes a dump; re-entrant crashes return
// immediately without writing another file.
//
// Installing the handler replaces any previously installed filter. Requires
// dbghelp.lib for MiniDumpWriteDump (linked via CMake or the pragma in the .cpp).
void installCrashDumpHandler(const QString& dumpDirectory);

} // namespace fc::win
