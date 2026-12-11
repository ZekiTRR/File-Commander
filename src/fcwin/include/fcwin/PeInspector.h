#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

#include <expected>

namespace fc::win {

struct PeSectionInfo
{
    QString name;
    quint32 virtualAddress = 0;
    quint32 virtualSize = 0;
    quint32 rawSize = 0;
    quint32 rawPtr = 0;
    quint32 characteristics = 0;
};

struct PeImportFunction
{
    QString name; // Empty for ordinal imports (see byOrdinal/ordinal).
    quint32 hint = 0;
    // Raw thunk (INT) entry value as stored in the file: for named imports
    // this is the hint/name RVA, for ordinal imports the flagged ordinal.
    quint64 address = 0;
    bool byOrdinal = false;
    quint32 ordinal = 0;
};

struct PeImportDll
{
    QString name;
    QList<PeImportFunction> functions;
    bool delayLoaded = false;
};

struct PeExportFunction
{
    QString name; // Empty for unnamed (ordinal-only) exports.
    quint32 ordinal = 0; // Absolute ordinal (export directory Base + index).
    quint32 rva = 0;
    QString forwarder; // Non-empty for forwarded exports.
};

struct PeTlsInfo
{
    bool present = false;
    // AddressOfCallBacks virtual address from the TLS directory.
    quint64 startCallbacks = 0;
    // Virtual address of the null terminator slot of the callback array
    // (one pointer past the last callback); 0 when no terminator was found.
    quint64 endCallbacks = 0;
    // Callback entries as stored in the file (virtual addresses).
    QList<quint64> callbackAddresses;
};

struct PeRelocationSummary
{
    bool present = false;
    // Total relocation WORD entries across all blocks, including type-0
    // (ABSOLUTE) padding entries counted by (BlockSize - 8) / 2.
    quint64 entryCount = 0;
    // Unique block page RVAs in encounter order (capped; see notes).
    QList<quint32> pageRvas;
};

struct PeDebugEntry
{
    quint32 type = 0;
    quint32 sizeOfData = 0;
    QString codeViewPdbPath; // CodeView (type 2, RSDS) entries only.
    QString codeViewGuid;    // "{XXXXXXXX-XXXX-...}" for RSDS entries.
    quint32 codeViewAge = 0;
};

struct PeResourceEntry
{
    QString type;     // Known RT_* name, "#<id>" or the named string.
    QString name;     // Named string or "#<id>".
    QString language; // "0x%04X" LANGID or the named string.
    quint32 size = 0;
    quint32 rva = 0;
};

struct PeCertificateInfo
{
    bool present = false;
    quint64 tableSize = 0;
    QString signerSubject;
    QString signerIssuer;
    QDateTime notBefore;
    QDateTime notAfter;
    QByteArray thumbprintSha1;
};

struct PeFileInfo
{
    bool isPe = false;
    bool is64 = false;
    bool isDotNet = false;
    quint16 machine = 0;
    quint32 timestamp = 0;
    quint16 characteristics = 0;
    quint16 subsystem = 0;
    quint64 imageBase = 0;
    quint32 entryPointRva = 0;
    quint32 sizeOfImage = 0;
    QList<PeSectionInfo> sections;
    QList<PeImportDll> imports;
    QList<PeExportFunction> exports;
    PeTlsInfo tls;
    PeRelocationSummary relocations;
    QList<PeDebugEntry> debugEntries;
    QList<PeResourceEntry> resources;
    PeCertificateInfo certificate;
    // Human-readable problems found while parsing (truncation, malformed
    // RVAs, caps reached, unsupported sub-formats). Parsing never crashes on
    // malformed input; affected sub-results are left empty/partial.
    QStringList notes;
};

// Parses PE headers, sections, imports (incl. delay-load), exports, TLS,
// base relocations, debug/CodeView, resources and the Authenticode
// certificate table of the file at `path`.
//
// Returns std::unexpected only when the file cannot be opened/read at all;
// a readable but non-PE or malformed file yields a PeFileInfo with
// isPe=false (or true with partial data) and entries in `notes`.
// Blocking: callers on the UI thread must run it on a worker pool.
[[nodiscard]] std::expected<PeFileInfo, QString> inspectPeFile(const QString& path);

} // namespace fc::win
