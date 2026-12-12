#include "fcui/PeReport.h"

#include <QDateTime>
#include <QDir>
#include <QLocale>
#include <QTimeZone>

#include <array>
#include <span>

namespace fc {
namespace {

constexpr int maxListEntriesShown = 5000;
constexpr int maxRelocationPagesShown = 100;

QString hex(quint64 value, int width)
{
    return QStringLiteral("0x") + QString::number(value, 16).toUpper().rightJustified(width, u'0');
}

QString yesNo(bool value)
{
    return value ? QStringLiteral("yes") : QStringLiteral("no");
}

QString timestampText(quint32 stamp)
{
    if (stamp == 0)
    {
        return QStringLiteral("0 (not set)");
    }
    const QDateTime date = QDateTime::fromSecsSinceEpoch(static_cast<qint64>(stamp), QTimeZone::UTC);
    return date.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) + QStringLiteral(" UTC");
}

QString thumbprintText(const QByteArray& thumbprint)
{
    return QString::fromLatin1(thumbprint.toHex(' ').toUpper());
}

void appendNotes(QStringList& lines, const QStringList& notes)
{
    if (notes.isEmpty())
    {
        return;
    }
    lines << QString();
    lines << QStringLiteral("Notes");
    for (const QString& note : notes)
    {
        lines << QStringLiteral("- ") + note;
    }
}

struct FlagName
{
    quint32 bit = 0;
    const char* name = "";
};

QString decodeFlags(quint32 value, std::span<const FlagName> names)
{
    QStringList parts;
    quint32 known = 0;
    for (const FlagName& flag : names)
    {
        known |= flag.bit;
        if ((value & flag.bit) != 0)
        {
            parts << QLatin1String(flag.name);
        }
    }
    const quint32 rest = value & ~known;
    if (rest != 0)
    {
        parts << QStringLiteral("0x") + QString::number(rest, 16).toUpper();
    }
    return parts.isEmpty() ? QStringLiteral("0") : parts.join(QStringLiteral(" | "));
}

constexpr std::array fileCharacteristicFlags{
    FlagName{0x0001, "RELOCS_STRIPPED"},
    FlagName{0x0002, "EXECUTABLE_IMAGE"},
    FlagName{0x0004, "LINE_NUMS_STRIPPED"},
    FlagName{0x0008, "LOCAL_SYMS_STRIPPED"},
    FlagName{0x0010, "AGGRESSIVE_WS_TRIM"},
    FlagName{0x0020, "LARGE_ADDRESS_AWARE"},
    FlagName{0x0080, "BYTES_REVERSED_HI"},
    FlagName{0x0100, "BYTES_REVERSED_LO"},
    FlagName{0x0200, "32BIT_MACHINE"},
    FlagName{0x0400, "DEBUG_STRIPPED"},
    FlagName{0x0800, "REMOVABLE_RUN_FROM_SWAP"},
    FlagName{0x1000, "NET_RUN_FROM_SWAP"},
    FlagName{0x2000, "SYSTEM"},
    FlagName{0x4000, "DLL"},
    FlagName{0x8000, "UP_SYSTEM_ONLY"},
};

constexpr std::array dllCharacteristicFlags{
    FlagName{0x0020, "HIGH_ENTROPY_VA"},
    FlagName{0x0040, "DYNAMIC_BASE"},
    FlagName{0x0080, "FORCE_INTEGRITY"},
    FlagName{0x0100, "NX_COMPAT"},
    FlagName{0x0200, "NO_ISOLATION"},
    FlagName{0x0400, "NO_SEH"},
    FlagName{0x0800, "NO_BIND"},
    FlagName{0x1000, "APPCONTAINER"},
    FlagName{0x2000, "WDM_DRIVER"},
    FlagName{0x4000, "GUARD_CF"},
    FlagName{0x8000, "TERMINAL_SERVER_AWARE"},
};

constexpr std::array versionFileFlags{
    FlagName{0x0001, "DEBUG"},
    FlagName{0x0002, "PRERELEASE"},
    FlagName{0x0004, "PATCHED"},
    FlagName{0x0008, "PRIVATEBUILD"},
    FlagName{0x0010, "INFOBUILD"},
    FlagName{0x0020, "SPECIALBUILD"},
};

QString machineName(quint16 machine)
{
    switch (machine)
    {
    case 0x014C:
        return QStringLiteral("x86 (i386)");
    case 0x0162:
        return QStringLiteral("MIPS R3000");
    case 0x0166:
        return QStringLiteral("MIPS R4000");
    case 0x0169:
        return QStringLiteral("MIPS WCE v2");
    case 0x01C0:
        return QStringLiteral("ARM");
    case 0x01C4:
        return QStringLiteral("ARMv7 (Thumb-2)");
    case 0x0200:
        return QStringLiteral("Itanium");
    case 0x0EBC:
        return QStringLiteral("EFI byte code");
    case 0x5032:
        return QStringLiteral("RISC-V 32");
    case 0x5064:
        return QStringLiteral("RISC-V 64");
    case 0x8664:
        return QStringLiteral("x64 (AMD64)");
    case 0xAA64:
        return QStringLiteral("ARM64");
    default:
        return {};
    }
}

QString subsystemName(quint16 subsystem)
{
    switch (subsystem)
    {
    case 1:
        return QStringLiteral("Native");
    case 2:
        return QStringLiteral("Windows GUI");
    case 3:
        return QStringLiteral("Windows console");
    case 5:
        return QStringLiteral("OS/2 console");
    case 7:
        return QStringLiteral("POSIX console");
    case 9:
        return QStringLiteral("Windows CE GUI");
    case 10:
        return QStringLiteral("EFI application");
    case 11:
        return QStringLiteral("EFI boot driver");
    case 12:
        return QStringLiteral("EFI runtime driver");
    case 13:
        return QStringLiteral("EFI ROM");
    case 14:
        return QStringLiteral("Xbox");
    case 16:
        return QStringLiteral("Windows boot application");
    default:
        return {};
    }
}

QString sectionFlags(quint32 characteristics)
{
    QString flags;
    flags += (characteristics & 0x40000000u) != 0 ? u'R' : u'-';
    flags += (characteristics & 0x80000000u) != 0 ? u'W' : u'-';
    flags += (characteristics & 0x20000000u) != 0 ? u'X' : u'-';
    return flags;
}

QString versionQuad(quint32 ms, quint32 ls)
{
    return QStringLiteral("%1.%2.%3.%4")
        .arg(static_cast<qulonglong>(ms >> 16))
        .arg(static_cast<qulonglong>(ms & 0xFFFFu))
        .arg(static_cast<qulonglong>(ls >> 16))
        .arg(static_cast<qulonglong>(ls & 0xFFFFu));
}

QString versionFileTypeName(quint32 fileType)
{
    switch (fileType)
    {
    case 0:
        return QStringLiteral("unknown");
    case 1:
        return QStringLiteral("application");
    case 2:
        return QStringLiteral("DLL");
    case 3:
        return QStringLiteral("driver");
    case 4:
        return QStringLiteral("font");
    case 5:
        return QStringLiteral("VxD");
    case 6:
        return QStringLiteral("static library");
    default:
        return {};
    }
}

QString versionFileOsName(quint32 fileOs)
{
    switch (fileOs)
    {
    case 0:
        return QStringLiteral("unknown");
    case 1:
        return QStringLiteral("DOS");
    case 2:
        return QStringLiteral("OS/2 (16-bit)");
    case 3:
        return QStringLiteral("Windows NT");
    case 4:
        return QStringLiteral("OS/2 LE");
    case 5:
        return QStringLiteral("Windows CE");
    default:
        return {};
    }
}

QString importFunctionText(const win::PeImportFunction& function)
{
    if (function.byOrdinal)
    {
        return QStringLiteral("ordinal %1").arg(function.ordinal);
    }
    if (function.name.isEmpty())
    {
        return QStringLiteral("(unnamed)");
    }
    if (function.hint != 0)
    {
        return QStringLiteral("%1 (hint %2)").arg(function.name, hex(function.hint, 4));
    }
    return function.name;
}

void appendImportFunctions(QStringList& lines, const QList<win::PeImportFunction>& functions)
{
    int shown = 0;
    for (const win::PeImportFunction& function : functions)
    {
        if (shown++ >= maxListEntriesShown)
        {
            lines << QStringLiteral("        ... (%1 more)").arg(functions.size() - shown + 1);
            break;
        }
        lines << QStringLiteral("        ") + importFunctionText(function);
    }
    if (functions.isEmpty())
    {
        lines << QStringLiteral("        (none)");
    }
}

QString signatureStatusText(win::SignatureStatus status)
{
    switch (status)
    {
    case win::SignatureStatus::Valid:
        return QStringLiteral("Valid");
    case win::SignatureStatus::InvalidSignature:
        return QStringLiteral("Invalid signature");
    case win::SignatureStatus::UntrustedRoot:
        return QStringLiteral("Untrusted root certificate");
    case win::SignatureStatus::Expired:
        return QStringLiteral("Signing certificate expired");
    case win::SignatureStatus::Revoked:
        return QStringLiteral("Certificate revoked");
    case win::SignatureStatus::NoSignature:
        return QStringLiteral("No signature");
    case win::SignatureStatus::UnknownError:
        return QStringLiteral("Verification failed");
    }
    return QStringLiteral("Verification failed");
}

} // namespace

QList<QPair<QString, QString>> peReportSections(const win::PeFileInfo& pe)
{
    if (!pe.isPe)
    {
        QStringList lines{QStringLiteral("Not a PE file.")};
        appendNotes(lines, pe.notes);
        return {{QStringLiteral("Headers"), lines.join(u'\n')}};
    }

    QStringList lines;

    // DOS Header
    lines << QStringLiteral("DOS Header");
    if (pe.dosHeader.present)
    {
        const win::PeDosHeaderInfo& dos = pe.dosHeader;
        lines << QStringLiteral("  e_magic              %1  (MZ)").arg(hex(0x5A4D, 4));
        lines << QStringLiteral("  e_cblp               %1").arg(hex(dos.lastPageBytes, 4));
        lines << QStringLiteral("  e_cp                 %1").arg(hex(dos.pagesInFile, 4));
        lines << QStringLiteral("  e_crlc               %1").arg(hex(dos.relocations, 4));
        lines << QStringLiteral("  e_cparhdr            %1").arg(hex(dos.headerParagraphs, 4));
        lines << QStringLiteral("  e_minalloc           %1").arg(hex(dos.minAlloc, 4));
        lines << QStringLiteral("  e_maxalloc           %1").arg(hex(dos.maxAlloc, 4));
        lines << QStringLiteral("  e_ss                 %1").arg(hex(dos.initialSS, 4));
        lines << QStringLiteral("  e_sp                 %1").arg(hex(dos.initialSP, 4));
        lines << QStringLiteral("  e_csum               %1").arg(hex(dos.checksum, 4));
        lines << QStringLiteral("  e_ip                 %1").arg(hex(dos.initialIP, 4));
        lines << QStringLiteral("  e_cs                 %1").arg(hex(dos.initialCS, 4));
        lines << QStringLiteral("  e_lfarlc             %1").arg(hex(dos.relocTableOffset, 4));
        lines << QStringLiteral("  e_ovno               %1").arg(hex(dos.overlayNumber, 4));
        lines << QStringLiteral("  e_lfanew             %1").arg(hex(dos.peOffset, 8));
    }
    else
    {
        lines << QStringLiteral("  (none)");
    }

    // File Header (COFF). Prefer the dedicated struct; fall back to the
    // duplicated top-level fields when it was not filled in.
    lines << QString();
    lines << QStringLiteral("File Header (COFF)");
    {
        const quint16 machine = pe.fileHeader.present ? pe.fileHeader.machine : pe.machine;
        const quint32 timestamp = pe.fileHeader.present ? pe.fileHeader.timeDateStamp : pe.timestamp;
        const quint16 characteristics = pe.fileHeader.present ? pe.fileHeader.characteristics : pe.characteristics;
        const QString machineText =
            machineName(machine).isEmpty() ? QStringLiteral("Unknown") : machineName(machine);
        lines << QStringLiteral("  Machine              %1  %2").arg(hex(machine, 4), machineText);
        lines << QStringLiteral("  64-bit               %1").arg(yesNo(pe.is64));
        lines << QStringLiteral("  Managed (.NET)       %1").arg(yesNo(pe.isDotNet));
        if (pe.fileHeader.present)
        {
            lines << QStringLiteral("  NumberOfSections     %1").arg(pe.fileHeader.numberOfSections);
            lines << QStringLiteral("  PointerToSymbolTable %1").arg(hex(pe.fileHeader.pointerToSymbolTable, 8));
            lines << QStringLiteral("  NumberOfSymbols      %1").arg(pe.fileHeader.numberOfSymbols);
            lines << QStringLiteral("  SizeOfOptionalHeader %1").arg(hex(pe.fileHeader.sizeOfOptionalHeader, 4));
        }
        else
        {
            lines << QStringLiteral("  NumberOfSections     %1").arg(pe.sections.size());
        }
        lines << QStringLiteral("  TimeDateStamp        %1  %2").arg(hex(timestamp, 8), timestampText(timestamp));
        lines << QStringLiteral("  Characteristics      %1  %2")
                     .arg(hex(characteristics, 4), decodeFlags(characteristics, fileCharacteristicFlags));
    }

    // Optional Header
    lines << QString();
    if (pe.optionalHeader.present)
    {
        const win::PeOptionalHeaderInfo& opt = pe.optionalHeader;
        const bool is64 = opt.magic == 0x20B;
        const QString magicText = opt.magic == 0x10B ? QStringLiteral("PE32")
                                : opt.magic == 0x20B
                                    ? QStringLiteral("PE32+")
                                    : QStringLiteral("Unknown");
        lines << QStringLiteral("Optional Header (%1)").arg(magicText);
        lines << QStringLiteral("  Magic                        %1  %2").arg(hex(opt.magic, 4), magicText);
        lines << QStringLiteral("  LinkerVersion                %1.%2")
                     .arg(static_cast<qulonglong>(opt.majorLinkerVersion))
                     .arg(static_cast<qulonglong>(opt.minorLinkerVersion));
        lines << QStringLiteral("  SizeOfCode                   %1").arg(hex(opt.sizeOfCode, 8));
        lines << QStringLiteral("  SizeOfInitializedData        %1").arg(hex(opt.sizeOfInitializedData, 8));
        lines << QStringLiteral("  SizeOfUninitializedData      %1").arg(hex(opt.sizeOfUninitializedData, 8));
        lines << QStringLiteral("  AddressOfEntryPoint          %1").arg(hex(opt.entryPointRva, 8));
        lines << QStringLiteral("  BaseOfCode                   %1").arg(hex(opt.baseOfCode, 8));
        if (!is64)
        {
            lines << QStringLiteral("  BaseOfData                   %1").arg(hex(opt.baseOfData, 8));
        }
        lines << QStringLiteral("  ImageBase                    %1")
                     .arg(hex(opt.imageBase, is64 ? 16 : 8));
        lines << QStringLiteral("  SectionAlignment             %1").arg(hex(opt.sectionAlignment, 8));
        lines << QStringLiteral("  FileAlignment                %1").arg(hex(opt.fileAlignment, 8));
        lines << QStringLiteral("  OperatingSystemVersion       %1.%2")
                     .arg(static_cast<qulonglong>(opt.majorOperatingSystemVersion))
                     .arg(static_cast<qulonglong>(opt.minorOperatingSystemVersion));
        lines << QStringLiteral("  ImageVersion                 %1.%2")
                     .arg(static_cast<qulonglong>(opt.majorImageVersion))
                     .arg(static_cast<qulonglong>(opt.minorImageVersion));
        lines << QStringLiteral("  SubsystemVersion             %1.%2")
                     .arg(static_cast<qulonglong>(opt.majorSubsystemVersion))
                     .arg(static_cast<qulonglong>(opt.minorSubsystemVersion));
        lines << QStringLiteral("  Win32VersionValue            %1").arg(hex(opt.win32VersionValue, 8));
        lines << QStringLiteral("  SizeOfImage                  %1").arg(hex(opt.sizeOfImage, 8));
        lines << QStringLiteral("  SizeOfHeaders                %1").arg(hex(opt.sizeOfHeaders, 8));
        lines << QStringLiteral("  CheckSum                     %1").arg(hex(opt.checksum, 8));
        {
            const QString subsystemText =
                subsystemName(opt.subsystem).isEmpty() ? QStringLiteral("Unknown") : subsystemName(opt.subsystem);
            lines << QStringLiteral("  Subsystem                    %1  %2")
                         .arg(static_cast<qulonglong>(opt.subsystem))
                         .arg(subsystemText);
        }
        lines << QStringLiteral("  DllCharacteristics           %1  %2")
                     .arg(hex(opt.dllCharacteristics, 4), decodeFlags(opt.dllCharacteristics, dllCharacteristicFlags));
        lines << QStringLiteral("  SizeOfStackReserve           %1").arg(hex(opt.sizeOfStackReserve, 16));
        lines << QStringLiteral("  SizeOfStackCommit            %1").arg(hex(opt.sizeOfStackCommit, 16));
        lines << QStringLiteral("  SizeOfHeapReserve            %1").arg(hex(opt.sizeOfHeapReserve, 16));
        lines << QStringLiteral("  SizeOfHeapCommit             %1").arg(hex(opt.sizeOfHeapCommit, 16));
        lines << QStringLiteral("  LoaderFlags                  %1").arg(hex(opt.loaderFlags, 8));
        lines << QStringLiteral("  NumberOfRvaAndSizes          %1").arg(opt.numberOfRvaAndSizes);
    }
    else if (pe.imageBase != 0 || pe.entryPointRva != 0 || pe.sizeOfImage != 0 || pe.subsystem != 0)
    {
        lines << QStringLiteral("Optional Header");
        lines << QStringLiteral("  ImageBase                    %1").arg(hex(pe.imageBase, pe.is64 ? 16 : 8));
        lines << QStringLiteral("  AddressOfEntryPoint          %1").arg(hex(pe.entryPointRva, 8));
        lines << QStringLiteral("  SizeOfImage                  %1").arg(hex(pe.sizeOfImage, 8));
        const QString subsystemText =
            subsystemName(pe.subsystem).isEmpty() ? QStringLiteral("Unknown") : subsystemName(pe.subsystem);
        lines << QStringLiteral("  Subsystem                    %1  %2")
                     .arg(static_cast<qulonglong>(pe.subsystem))
                     .arg(subsystemText);
    }
    else
    {
        lines << QStringLiteral("Optional Header");
        lines << QStringLiteral("  (none)");
    }

    // Data Directories
    lines << QString();
    lines << QStringLiteral("Data Directories");
    {
        const QList<win::PeDataDirectory>& directories =
            !pe.optionalHeader.dataDirectories.isEmpty() ? pe.optionalHeader.dataDirectories : pe.dataDirectories;
        bool anyShown = false;
        for (const win::PeDataDirectory& directory : directories)
        {
            if (directory.rva == 0 && directory.size == 0)
            {
                continue;
            }
            anyShown = true;
            lines << QStringLiteral("    %1 RVA %2 Size %3 (%4)")
                         .arg(directory.name == QString() ? QStringLiteral("(unnamed)") : directory.name,
                              hex(directory.rva, 8), hex(directory.size, 8),
                              QLocale().toString(static_cast<qlonglong>(directory.size)));
        }
        if (!anyShown)
        {
            lines << QStringLiteral("    (none)");
        }
    }

    // Sections
    const qsizetype sectionsStart = lines.size();
    lines << QString();
    lines << QStringLiteral("Sections (%1)").arg(pe.sections.size());
    if (pe.sections.isEmpty())
    {
        lines << QStringLiteral("    (none)");
    }
    for (const win::PeSectionInfo& section : pe.sections)
    {
        lines << QStringLiteral("    %1").arg(section.name.isEmpty() ? QStringLiteral("(unnamed)") : section.name);
        lines << QStringLiteral("      VirtualAddress %1  VirtualSize %2")
                     .arg(hex(section.virtualAddress, 8), hex(section.virtualSize, 8));
        lines << QStringLiteral("      SizeOfRawData %1  PointerToRawData %2")
                     .arg(hex(section.rawSize, 8), hex(section.rawPtr, 8));
        lines << QStringLiteral("      Characteristics %1 (%2)  PointerToRelocations %3  NumberOfRelocations %4")
                     .arg(hex(section.characteristics, 8))
                     .arg(sectionFlags(section.characteristics))
                     .arg(hex(section.pointerToRelocations, 8))
                     .arg(static_cast<qulonglong>(section.numberOfRelocations));
        lines << QStringLiteral("      PointerToLineNumbers %1  NumberOfLineNumbers %2")
                     .arg(hex(section.pointerToLineNumbers, 8))
                     .arg(static_cast<qulonglong>(section.numberOfLineNumbers));
    }

    // Imports
    const qsizetype importsStart = lines.size();
    lines << QString();
    lines << QStringLiteral("Imports (%1)").arg(pe.imports.size());
    if (pe.imports.isEmpty())
    {
        lines << QStringLiteral("    (none)");
    }
    for (const win::PeImportDll& dll : pe.imports)
    {
        lines << QStringLiteral("    %1 (%2 functions)")
                     .arg(dll.name.isEmpty() ? QStringLiteral("(unnamed)") : dll.name,
                          QString::number(dll.functions.size()));
        appendImportFunctions(lines, dll.functions);
    }

    // Delay-Load Imports
    lines << QString();
    lines << QStringLiteral("Delay-Load Imports (%1)").arg(pe.delayLoadImports.size());
    if (pe.delayLoadImports.isEmpty())
    {
        lines << QStringLiteral("    (none)");
    }
    for (const win::PeDelayLoadDll& dll : pe.delayLoadImports)
    {
        lines << QStringLiteral("    %1 (%2 functions)")
                     .arg(dll.name.isEmpty() ? QStringLiteral("(unnamed)") : dll.name,
                          QString::number(dll.functions.size()));
        lines << QStringLiteral("      Attributes %1  HandleRVA %2  ImportAddressTableRVA %3")
                     .arg(hex(dll.attributes, 8), hex(dll.handleRva, 8), hex(dll.importAddressTableRva, 8));
        lines << QStringLiteral("      ImportNameTableRVA %1  BoundImportAddressTableRVA %2  UnloadInformationTableRVA %3")
                     .arg(hex(dll.importNameTableRva, 8), hex(dll.boundImportAddressTableRva, 8),
                          hex(dll.unloadInformationTableRva, 8));
        appendImportFunctions(lines, dll.functions);
    }

    // Bound Imports
    lines << QString();
    lines << QStringLiteral("Bound Imports (%1)").arg(pe.boundImports.size());
    if (pe.boundImports.isEmpty())
    {
        lines << QStringLiteral("    (none)");
    }
    for (const win::PeBoundImportDll& dll : pe.boundImports)
    {
        lines << QStringLiteral("    %1  TimeDateStamp %2  %3")
                     .arg(dll.name.isEmpty() ? QStringLiteral("(unnamed)") : dll.name, hex(dll.timeDateStamp, 8),
                          timestampText(dll.timeDateStamp));
        int shown = 0;
        for (const win::PeBoundSymbol& symbol : dll.symbols)
        {
            if (shown++ >= maxListEntriesShown)
            {
                lines << QStringLiteral("        ... (%1 more)").arg(dll.symbols.size() - shown + 1);
                break;
            }
            lines << QStringLiteral("        %1 @ %2")
                         .arg(symbol.name.isEmpty() ? QStringLiteral("(unnamed)") : symbol.name,
                              hex(symbol.thunkRva, 8));
        }
        if (dll.symbols.isEmpty())
        {
            lines << QStringLiteral("        (none)");
        }
    }

    // Exports
    const qsizetype exportsStart = lines.size();
    lines << QString();
    lines << QStringLiteral("Exports (%1)").arg(pe.exports.size());
    lines << QStringLiteral("  DLL name: %1").arg(pe.exportName.isEmpty() ? QStringLiteral("(none)") : pe.exportName);
    lines << QStringLiteral("  Ordinal base: %1").arg(pe.exportOrdinalBase);
    if (pe.exports.isEmpty())
    {
        lines << QStringLiteral("    (none)");
    }
    {
        int shown = 0;
        for (const win::PeExportFunction& fn : pe.exports)
        {
            if (shown++ >= maxListEntriesShown)
            {
                lines << QStringLiteral("    ... (%1 more)").arg(pe.exports.size() - shown + 1);
                break;
            }
            QString line = QStringLiteral("    %1").arg(fn.ordinal);
            line += QStringLiteral(": ");
            line += fn.name.isEmpty() ? QStringLiteral("(unnamed)") : fn.name;
            if (!fn.forwarder.isEmpty())
            {
                line += QStringLiteral(" -> ") + fn.forwarder;
            }
            else
            {
                line += QStringLiteral(" @ ") + hex(fn.rva, 8);
            }
            lines << line;
        }
    }

    // TLS
    const qsizetype tlsRelocationsStart = lines.size();
    lines << QString();
    if (pe.tls.present)
    {
        lines << QStringLiteral("TLS");
        lines << QStringLiteral("  AddressOfCallBacks %1").arg(hex(pe.tls.startCallbacks, 16));
        lines << QStringLiteral("  EndOfCallBacks     %1").arg(hex(pe.tls.endCallbacks, 16));
        lines << QStringLiteral("  Callbacks (%1)").arg(pe.tls.callbackAddresses.size());
        if (pe.tls.callbackAddresses.isEmpty())
        {
            lines << QStringLiteral("    (none)");
        }
        for (const quint64 callback : pe.tls.callbackAddresses)
        {
            lines << QStringLiteral("    ") + hex(callback, 16);
        }
    }
    else
    {
        lines << QStringLiteral("TLS: none");
    }

    // Relocations
    lines << QString();
    if (pe.relocations.present)
    {
        lines << QStringLiteral("Relocations");
        lines << QStringLiteral("  Entries: %1").arg(QLocale().toString(static_cast<qlonglong>(pe.relocations.entryCount)));
        lines << QStringLiteral("  Pages:   %1").arg(pe.relocations.pageRvas.size());
        lines << QStringLiteral("  First pages:");
        if (pe.relocations.pageRvas.isEmpty())
        {
            lines << QStringLiteral("    (none)");
        }
        int shown = 0;
        for (const quint32 pageRva : pe.relocations.pageRvas)
        {
            if (shown++ >= maxRelocationPagesShown)
            {
                lines << QStringLiteral("    ... (%1 more)").arg(pe.relocations.pageRvas.size() - shown + 1);
                break;
            }
            lines << QStringLiteral("    ") + hex(pageRva, 8);
        }
    }
    else
    {
        lines << QStringLiteral("Relocations: none");
    }

    // Debug Directory
    const qsizetype debugStart = lines.size();
    lines << QString();
    lines << QStringLiteral("Debug Directory (%1)").arg(pe.debugEntries.size());
    if (pe.debugEntries.isEmpty())
    {
        lines << QStringLiteral("    (none)");
    }
    for (const win::PeDebugEntry& entry : pe.debugEntries)
    {
        const QString typeText =
            entry.typeName.isEmpty() ? QStringLiteral("(unknown)") : entry.typeName;
        lines << QStringLiteral("    %1 (%2): %3 bytes")
                     .arg(typeText, QString::number(entry.type), QLocale().toString(static_cast<qlonglong>(entry.sizeOfData)));
        lines << QStringLiteral("      AddressOfRawData %1  PointerToRawData %2")
                     .arg(hex(entry.addressOfRawData, 8), hex(entry.pointerToRawData, 8));
        if (!entry.codeViewPdbPath.isEmpty())
        {
            lines << QStringLiteral("      PDB: %1").arg(entry.codeViewPdbPath);
        }
        if (!entry.codeViewGuid.isEmpty())
        {
            lines << QStringLiteral("      GUID: %1").arg(entry.codeViewGuid);
        }
        if (entry.codeViewAge != 0 || !entry.codeViewPdbPath.isEmpty())
        {
            lines << QStringLiteral("      Age: %1").arg(entry.codeViewAge);
        }
    }

    // Resources
    const qsizetype resourcesStart = lines.size();
    lines << QString();
    lines << QStringLiteral("Resources (%1)").arg(pe.resources.size());
    if (pe.resources.isEmpty())
    {
        lines << QStringLiteral("    (none)");
    }
    {
        int shown = 0;
        for (const win::PeResourceEntry& resource : pe.resources)
        {
            if (shown++ >= maxListEntriesShown)
            {
                lines << QStringLiteral("    ... (%1 more)").arg(pe.resources.size() - shown + 1);
                break;
            }
            lines << QStringLiteral("    %1/%2 lang=%3: %4 bytes @ RVA %5, codepage %6, offset %7")
                         .arg(resource.type.isEmpty() ? QStringLiteral("(unknown)") : resource.type,
                              resource.name.isEmpty() ? QStringLiteral("(unnamed)") : resource.name,
                              resource.language.isEmpty() ? QStringLiteral("(none)") : resource.language,
                              QLocale().toString(static_cast<qlonglong>(resource.size)), hex(resource.rva, 8),
                              hex(resource.codePage, 8), hex(resource.offsetToData, 8));
        }
    }

    // Version Info
    const qsizetype versionInfoStart = lines.size();
    lines << QString();
    if (pe.versionInfo.present)
    {
        const win::PeVersionInfo& version = pe.versionInfo;
        lines << QStringLiteral("Version Info");
        lines << QStringLiteral("  FileVersion    %1  (MS %2, LS %3)")
                     .arg(versionQuad(version.fileVersionMS, version.fileVersionLS),
                          hex(version.fileVersionMS, 8), hex(version.fileVersionLS, 8));
        lines << QStringLiteral("  ProductVersion %1  (MS %2, LS %3)")
                     .arg(versionQuad(version.productVersionMS, version.productVersionLS),
                          hex(version.productVersionMS, 8), hex(version.productVersionLS, 8));
        lines << QStringLiteral("  FileFlags      %1  %2")
                     .arg(hex(version.fileFlags, 8), decodeFlags(version.fileFlags, versionFileFlags));
        {
            const QString fileOsText = versionFileOsName(version.fileOS);
            const QString fileTypeText = versionFileTypeName(version.fileType);
            lines << QStringLiteral("  FileOS         %1%2")
                         .arg(hex(version.fileOS, 8),
                              fileOsText.isEmpty() ? QString{} : QStringLiteral("  ") + fileOsText);
            lines << QStringLiteral("  FileType       %1%2")
                         .arg(hex(version.fileType, 8),
                              fileTypeText.isEmpty() ? QString{} : QStringLiteral("  ") + fileTypeText);
        }
        lines << QStringLiteral("  FileSubtype    %1").arg(hex(version.fileSubtype, 8));
        lines << QStringLiteral("  FileDate       MS %1  LS %2")
                     .arg(hex(version.fileDateMS, 8), hex(version.fileDateLS, 8));
        if (!version.translation.isEmpty())
        {
            lines << QStringLiteral("  Translation    %1").arg(version.translation);
        }
        lines << QStringLiteral("  Strings:");
        if (version.strings.isEmpty())
        {
            lines << QStringLiteral("    (none)");
        }
        for (auto it = version.strings.constBegin(); it != version.strings.constEnd(); ++it)
        {
            lines << QStringLiteral("    [%1]").arg(it.key());
            if (it.value().isEmpty())
            {
                lines << QStringLiteral("      (none)");
            }
            for (auto entry = it.value().constBegin(); entry != it.value().constEnd(); ++entry)
            {
                lines << QStringLiteral("      %1: %2").arg(entry.key(), entry.value());
            }
        }
    }
    else
    {
        lines << QStringLiteral("Version Info");
        lines << QStringLiteral("  (none)");
    }

    // Certificate
    const qsizetype certificateStart = lines.size();
    lines << QString();
    lines << QStringLiteral("Certificate");
    if (pe.certificate.present)
    {
        lines << QStringLiteral("  Present: yes (%1 bytes)")
                     .arg(QLocale().toString(static_cast<qlonglong>(pe.certificate.tableSize)));
        if (!pe.certificate.signerSubject.isEmpty())
        {
            lines << QStringLiteral("  Signer: %1").arg(pe.certificate.signerSubject);
            lines << QStringLiteral("  Issuer: %1").arg(pe.certificate.signerIssuer);
        }
        if (pe.certificate.notBefore.isValid())
        {
            lines << QStringLiteral("  Valid:  %1 .. %2")
                         .arg(pe.certificate.notBefore.toString(Qt::ISODate),
                              pe.certificate.notAfter.toString(Qt::ISODate));
        }
        if (!pe.certificate.thumbprintSha1.isEmpty())
        {
            lines << QStringLiteral("  SHA-1 thumbprint: %1").arg(thumbprintText(pe.certificate.thumbprintSha1));
        }
    }
    else
    {
        lines << QStringLiteral("  Present: no");
    }

    appendNotes(lines, pe.notes);

    // The *Start indexes above point at the blank separator line preceding
    // each section group; sectionText() trims those edge blanks so joining
    // the sections with a blank line reproduces the previous single-text
    // output exactly.
    const auto sectionText = [&lines](qsizetype start, qsizetype end) {
        qsizetype first = start;
        qsizetype last = end;
        while (first < last && lines.at(first).isEmpty())
        {
            ++first;
        }
        while (last > first && lines.at(last - 1).isEmpty())
        {
            --last;
        }
        return lines.mid(first, last - first).join(u'\n');
    };

    return {
        {QStringLiteral("Headers"), sectionText(0, sectionsStart)},
        {QStringLiteral("Sections"), sectionText(sectionsStart, importsStart)},
        {QStringLiteral("Imports"), sectionText(importsStart, exportsStart)},
        {QStringLiteral("Exports"), sectionText(exportsStart, tlsRelocationsStart)},
        {QStringLiteral("TLS & Relocations"), sectionText(tlsRelocationsStart, debugStart)},
        {QStringLiteral("Debug"), sectionText(debugStart, resourcesStart)},
        {QStringLiteral("Resources"), sectionText(resourcesStart, versionInfoStart)},
        {QStringLiteral("Version Info"), sectionText(versionInfoStart, certificateStart)},
        {QStringLiteral("Certificate & Signature"), sectionText(certificateStart, lines.size())},
    };
}

QString buildPeReport(const win::PeFileInfo& pe)
{
    QStringList sectionTexts;
    for (const auto& section : peReportSections(pe))
    {
        sectionTexts << section.second;
    }
    return sectionTexts.join(QStringLiteral("\n\n"));
}

QString buildInfoReport(const QString& path, const win::FileSecurityInfo* security,
                        const win::SignatureInfo& signature, const QMap<QString, QString>& hashes)
{
    QStringList lines;
    lines << QStringLiteral("File: %1").arg(QDir::toNativeSeparators(path));

    // Hashes
    lines << QString();
    lines << QStringLiteral("Hashes");
    if (hashes.isEmpty())
    {
        lines << QStringLiteral("  (unavailable)");
    }
    for (auto it = hashes.constBegin(); it != hashes.constEnd(); ++it)
    {
        lines << QStringLiteral("  %1: %2").arg(it.key(), it.value().isEmpty() ? QStringLiteral("(unavailable)") : it.value());
    }

    // Security
    lines << QString();
    lines << QStringLiteral("Security");
    if (security == nullptr)
    {
        lines << QStringLiteral("  Security information is unavailable for this file.");
    }
    else
    {
        lines << QStringLiteral("  Owner:  %1")
                     .arg(security->owner.isEmpty() ? QStringLiteral("(unknown)") : security->owner);
        lines << QStringLiteral("  Group:  %1")
                     .arg(security->group.isEmpty() ? QStringLiteral("(unknown)") : security->group);
        lines << QStringLiteral("  DACL:   %1%2")
                     .arg(security->daclPresent ? QStringLiteral("present") : QStringLiteral("none"),
                          security->daclProtected ? QStringLiteral(" (protected, inheritance blocked)") : QString{});
        lines << QStringLiteral("  Hard links: %1").arg(security->hardLinkCount);
        if (!security->hardLinkPaths.isEmpty())
        {
            lines << QStringLiteral("  Other hard link paths (%1):").arg(security->hardLinkPaths.size());
            for (const QString& hardLinkPath : security->hardLinkPaths)
            {
                lines << QStringLiteral("    %1").arg(hardLinkPath);
            }
        }
        else if (security->hardLinkCount > 1)
        {
            lines << QStringLiteral("  Other hard link paths: (unavailable, %1 links total)")
                         .arg(security->hardLinkCount);
        }
        lines << QStringLiteral("  File ID:    %1")
                     .arg(security->fileIdHex.isEmpty() ? QStringLiteral("(unavailable)") : security->fileIdHex);
        lines << QStringLiteral("  Final path: %1")
                     .arg(security->finalPath.isEmpty() ? QStringLiteral("(unavailable)") : security->finalPath);
        if (security->isReparsePoint)
        {
            lines << QStringLiteral("  Reparse point: yes (tag %1)%2")
                         .arg(hex(security->reparseTag, 8),
                              security->linkTarget.isEmpty()
                                  ? QString{}
                                  : QStringLiteral(" -> ") + security->linkTarget);
        }
        else
        {
            lines << QStringLiteral("  Reparse point: no");
        }
        lines << QString();
        lines << QStringLiteral("  Access control entries (%1)").arg(security->dacl.size());
        if (security->dacl.isEmpty())
        {
            lines << QStringLiteral("    (none)");
        }
        for (const win::AceInfo& ace : security->dacl)
        {
            lines << QStringLiteral("    %1 %2: %3%4")
                         .arg(ace.type.isEmpty() ? QStringLiteral("(unknown)") : ace.type,
                              ace.principal.isEmpty() ? QStringLiteral("(unknown)") : ace.principal, ace.rights,
                              ace.inherited ? QStringLiteral(" (inherited)") : QString{});
        }
        lines << QString();
        lines << QStringLiteral("  SACL:   %1%2")
                     .arg(security->saclPresent ? QStringLiteral("present") : QStringLiteral("none"),
                          security->saclProtected ? QStringLiteral(" (protected, inheritance blocked)")
                                                  : QString{});
        lines << QStringLiteral("  System audit control entries (%1)").arg(security->sacl.size());
        if (security->sacl.isEmpty())
        {
            lines << QStringLiteral("    (none)");
        }
        for (const win::AceInfo& ace : security->sacl)
        {
            lines << QStringLiteral("    %1 %2: %3%4")
                         .arg(ace.type.isEmpty() ? QStringLiteral("(unknown)") : ace.type,
                              ace.principal.isEmpty() ? QStringLiteral("(unknown)") : ace.principal, ace.rights,
                              ace.inherited ? QStringLiteral(" (inherited)") : QString{});
        }
    }

    // Signature
    lines << QString();
    lines << QStringLiteral("Signature");
    lines << QStringLiteral("  Authenticode status: %1").arg(signatureStatusText(signature.status));
    if (!signature.statusText.isEmpty())
    {
        lines << QStringLiteral("  Detail: %1").arg(signature.statusText);
    }
    if (signature.hasSignature)
    {
        if (!signature.signerSubject.isEmpty())
        {
            lines << QStringLiteral("  Signer:  %1").arg(signature.signerSubject);
            lines << QStringLiteral("  Issuer:  %1").arg(signature.signerIssuer);
        }
        if (signature.notBefore.isValid())
        {
            lines << QStringLiteral("  Valid:   %1 .. %2")
                         .arg(signature.notBefore.toString(Qt::ISODate), signature.notAfter.toString(Qt::ISODate));
        }
        if (!signature.thumbprintSha1.isEmpty())
        {
            lines << QStringLiteral("  SHA-1 thumbprint: %1").arg(thumbprintText(signature.thumbprintSha1));
        }
    }

    return lines.join(u'\n');
}

} // namespace fc
