#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include <expected>

namespace fc::win {

struct PeDosHeaderInfo
{
    bool present = false; // MZ signature found
    quint16 lastPageBytes = 0;
    quint16 pagesInFile = 0;
    quint16 relocations = 0;
    quint16 headerParagraphs = 0;
    quint16 minAlloc = 0;
    quint16 maxAlloc = 0;
    quint16 initialSS = 0;
    quint16 initialSP = 0;
    quint16 checksum = 0;
    quint16 initialIP = 0;
    quint16 initialCS = 0;
    quint16 relocTableOffset = 0;
    quint16 overlayNumber = 0;
    quint32 peOffset = 0; // e_lfanew
};

struct PeFileHeaderInfo
{
    bool present = false;
    quint16 machine = 0;
    quint16 numberOfSections = 0;
    quint32 timeDateStamp = 0;
    quint32 pointerToSymbolTable = 0;
    quint32 numberOfSymbols = 0;
    quint16 sizeOfOptionalHeader = 0;
    quint16 characteristics = 0;
};

struct PeDataDirectory
{
    QString name; // standard name in index order (Export, Import, ...)
    quint32 rva = 0;
    quint32 size = 0;
};

struct PeOptionalHeaderInfo
{
    bool present = false;
    quint16 magic = 0; // 0x10B PE32, 0x20B PE32+
    quint8 majorLinkerVersion = 0;
    quint8 minorLinkerVersion = 0;
    quint32 sizeOfCode = 0;
    quint32 sizeOfInitializedData = 0;
    quint32 sizeOfUninitializedData = 0;
    quint32 entryPointRva = 0;
    quint32 baseOfCode = 0;
    quint32 baseOfData = 0; // PE32 only; 0 for PE32+
    quint64 imageBase = 0;
    quint32 sectionAlignment = 0;
    quint32 fileAlignment = 0;
    quint16 majorOperatingSystemVersion = 0;
    quint16 minorOperatingSystemVersion = 0;
    quint16 majorImageVersion = 0;
    quint16 minorImageVersion = 0;
    quint16 majorSubsystemVersion = 0;
    quint16 minorSubsystemVersion = 0;
    quint32 win32VersionValue = 0;
    quint32 sizeOfImage = 0;
    quint32 sizeOfHeaders = 0;
    quint32 checksum = 0;
    quint16 subsystem = 0;
    quint16 dllCharacteristics = 0;
    quint64 sizeOfStackReserve = 0;
    quint64 sizeOfStackCommit = 0;
    quint64 sizeOfHeapReserve = 0;
    quint64 sizeOfHeapCommit = 0;
    quint32 loaderFlags = 0;
    quint32 numberOfRvaAndSizes = 0;
    QList<PeDataDirectory> dataDirectories; // up to 16, standard order
};

struct PeSectionInfo
{
    QString name;
    quint32 virtualAddress = 0;
    quint32 virtualSize = 0;
    quint32 rawSize = 0;
    quint32 rawPtr = 0;
    quint32 characteristics = 0;
    quint32 pointerToRelocations = 0;
    quint32 pointerToLineNumbers = 0;
    quint16 numberOfRelocations = 0;
    quint16 numberOfLineNumbers = 0;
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
    QString typeName; // known IMAGE_DEBUG_TYPE_* name, empty when unknown
    quint32 sizeOfData = 0;
    quint32 addressOfRawData = 0;
    quint32 pointerToRawData = 0;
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
    quint32 codePage = 0;
    quint32 offsetToData = 0; // file offset of the resource data
};

struct PeBoundSymbol
{
    QString name;
    quint32 thunkRva = 0;
};

struct PeBoundImportDll
{
    QString name;
    quint32 timeDateStamp = 0;
    QList<PeBoundSymbol> symbols;
};

struct PeVersionInfo
{
    bool present = false;
    // VS_FIXEDFILEINFO fields.
    quint32 fileVersionMS = 0;
    quint32 fileVersionLS = 0;
    quint32 productVersionMS = 0;
    quint32 productVersionLS = 0;
    quint32 fileFlags = 0;
    quint32 fileOS = 0;
    quint32 fileType = 0;
    quint32 fileSubtype = 0;
    quint32 fileDateMS = 0;
    quint32 fileDateLS = 0;
    // StringFileInfo: language code (e.g. "040904B0") -> name -> value.
    QMap<QString, QMap<QString, QString>> strings;
    QString translation; // first VarFileInfo translation, e.g. "040904B0"
};

struct PeDelayLoadDll
{
    QString name;
    quint32 attributes = 0;
    quint32 handleRva = 0; // dlIAT / address of the handle
    quint32 importAddressTableRva = 0;
    quint32 importNameTableRva = 0;
    quint32 boundImportAddressTableRva = 0;
    quint32 unloadInformationTableRva = 0;
    QList<PeImportFunction> functions;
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
    QList<PeDelayLoadDll> delayLoadImports;
    QList<PeBoundImportDll> boundImports;
    QList<PeExportFunction> exports;
    QString exportName; // DLL name from the export directory
    quint32 exportOrdinalBase = 0;
    PeTlsInfo tls;
    PeRelocationSummary relocations;
    QList<PeDebugEntry> debugEntries;
    QList<PeResourceEntry> resources;
    PeCertificateInfo certificate;
    PeDosHeaderInfo dosHeader;
    PeFileHeaderInfo fileHeader;
    PeOptionalHeaderInfo optionalHeader;
    QList<PeDataDirectory> dataDirectories; // mirrors optionalHeader.dataDirectories
    PeVersionInfo versionInfo;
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
