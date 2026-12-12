#include "fcui/DeveloperToolsDialog.h"

#include "fcwin/FileSecurityInfo.h"
#include "fcwin/PeInspector.h"
#include "fcwin/SignatureVerifier.h"

#include <QAbstractTableModel>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMimeDatabase>
#include <QMimeType>
#include <QPlainTextEdit>
#include <QStandardItemModel>
#include <QTableView>
#include <QTabWidget>
#include <QTimeZone>
#include <QVBoxLayout>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace fc {

namespace {

constexpr qint64 maxFileBytes = 64LL * 1024 * 1024;
constexpr qint64 readChunkBytes = 1LL << 20;
constexpr std::size_t maxStringEntries = 200'000;
constexpr qsizetype maxStringLength = 4096;
constexpr qsizetype maxTotalStringChars = 32LL * 1024 * 1024;
constexpr qsizetype minStringLength = 4;

QString hex(quint64 value, int width)
{
    return QStringLiteral("0x") + QString::number(value, 16).toUpper().rightJustified(width, u'0');
}

QString formatSize(qint64 bytes)
{
    constexpr qint64 kilobyte = 1024;
    constexpr qint64 megabyte = kilobyte * 1024;
    constexpr qint64 gigabyte = megabyte * 1024;

    if (bytes >= gigabyte)
    {
        return QStringLiteral("%1 GB").arg(QString::number(static_cast<double>(bytes) / gigabyte, 'f', 2));
    }
    if (bytes >= megabyte)
    {
        return QStringLiteral("%1 MB").arg(QString::number(static_cast<double>(bytes) / megabyte, 'f', 1));
    }
    if (bytes >= kilobyte)
    {
        return QStringLiteral("%1 KB").arg(QString::number(static_cast<double>(bytes) / kilobyte, 'f', 1));
    }
    return QStringLiteral("%1 B").arg(bytes);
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

QString hexDump(const QByteArray& data)
{
    QStringList lines;
    for (qsizetype offset = 0; offset < data.size(); offset += 16)
    {
        const qsizetype count = std::min<qsizetype>(16, data.size() - offset);
        QString hexPart;
        QString asciiPart;
        for (qsizetype index = 0; index < 16; ++index)
        {
            if (index == 8)
            {
                hexPart += u' ';
            }
            if (index < count)
            {
                const auto value = static_cast<quint8>(data[offset + index]);
                hexPart += QString::number(value, 16).toUpper().rightJustified(2, u'0') + u' ';
                asciiPart += (value >= 0x20 && value <= 0x7E) ? QChar(static_cast<char16_t>(value)) : u'.';
            }
            else
            {
                hexPart += QStringLiteral("   ");
            }
        }
        lines << QStringLiteral("%1  %2 |%3|")
                     .arg(static_cast<qulonglong>(offset), 8, 16, u'0')
                     .arg(hexPart, asciiPart);
    }
    return lines.join(u'\n');
}

double shannonEntropy(const QByteArray& data)
{
    if (data.isEmpty())
    {
        return 0.0;
    }
    std::array<quint64, 256> counts{};
    for (const char value : data)
    {
        ++counts[static_cast<quint8>(value)];
    }
    const double total = static_cast<double>(data.size());
    double entropy = 0.0;
    for (const quint64 count : counts)
    {
        if (count == 0)
        {
            continue;
        }
        const double probability = static_cast<double>(count) / total;
        entropy -= probability * std::log2(probability);
    }
    return entropy;
}

struct StringEntry
{
    quint64 offset = 0;
    bool utf16 = false;
    QString text;
};

struct SectionInfo
{
    QString name;
    quint32 virtualAddress = 0;
    quint32 virtualSize = 0;
    quint32 rawOffset = 0;
    quint32 rawSize = 0;
    quint32 characteristics = 0;
};

struct ImportDll
{
    QString name;
    QStringList functions;
};

struct SignatureMatch
{
    QString format;
    QString magic;
    bool matched = false;
    quint64 offset = 0;
};

struct PeInfo
{
    bool hasMz = false;
    bool isPe = false;
    bool is64 = false;
    QStringList headerLines;
    std::vector<SectionInfo> sections;
    std::vector<ImportDll> imports;
    QStringList importNotes;
};

// Bounds-checked little-endian view over the bytes that were read from the
// file. Every accessor validates offset and length against the file size, so a
// truncated or patched file can never cause an out-of-bounds read.
class ByteView
{
public:
    explicit ByteView(const QByteArray& data)
        : m_data(data)
    {
    }

    [[nodiscard]] qint64 size() const
    {
        return m_data.size();
    }

    [[nodiscard]] bool contains(qint64 offset, qint64 length) const
    {
        return offset >= 0 && length >= 0 && offset <= size() && length <= size() - offset;
    }

    [[nodiscard]] std::optional<quint8> u8(qint64 offset) const
    {
        if (!contains(offset, 1))
        {
            return std::nullopt;
        }
        return static_cast<quint8>(m_data[static_cast<qsizetype>(offset)]);
    }

    [[nodiscard]] std::optional<quint16> u16(qint64 offset) const
    {
        if (!contains(offset, 2))
        {
            return std::nullopt;
        }
        const auto* bytes = reinterpret_cast<const unsigned char*>(m_data.constData() + offset);
        return static_cast<quint16>(static_cast<quint16>(bytes[0]) | static_cast<quint16>(bytes[1] << 8));
    }

    [[nodiscard]] std::optional<quint32> u32(qint64 offset) const
    {
        if (!contains(offset, 4))
        {
            return std::nullopt;
        }
        const auto* bytes = reinterpret_cast<const unsigned char*>(m_data.constData() + offset);
        return static_cast<quint32>(bytes[0]) | (static_cast<quint32>(bytes[1]) << 8)
            | (static_cast<quint32>(bytes[2]) << 16) | (static_cast<quint32>(bytes[3]) << 24);
    }

    [[nodiscard]] std::optional<quint64> u64(qint64 offset) const
    {
        const std::optional<quint32> low = u32(offset);
        const std::optional<quint32> high = u32(offset + 4);
        if (!low || !high)
        {
            return std::nullopt;
        }
        return static_cast<quint64>(*low) | (static_cast<quint64>(*high) << 32);
    }

    [[nodiscard]] QByteArray bytes(qint64 offset, qint64 length) const
    {
        if (!contains(offset, length))
        {
            return {};
        }
        return m_data.mid(static_cast<qsizetype>(offset), static_cast<qsizetype>(length));
    }

    // Bounded ASCII C string; stops at a NUL, at maxLength or at non-ASCII.
    [[nodiscard]] QString asciiZ(qint64 offset, qint64 maxLength) const
    {
        QString text;
        for (qint64 index = 0; index < maxLength; ++index)
        {
            const std::optional<quint8> value = u8(offset + index);
            if (!value || *value == 0)
            {
                break;
            }
            if (*value < 0x20 || *value > 0x7E)
            {
                text += u'?';
                continue;
            }
            text += QChar(static_cast<char16_t>(*value));
        }
        return text;
    }

private:
    const QByteArray& m_data;
};

QString fixedName(const ByteView& view, qint64 offset, qint64 length)
{
    QString name;
    for (qint64 index = 0; index < length; ++index)
    {
        const std::optional<quint8> value = view.u8(offset + index);
        if (!value || *value == 0)
        {
            break;
        }
        name += QChar(static_cast<char16_t>(*value));
    }
    return name;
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

PeInfo parsePe(const ByteView& view, const std::atomic_bool& cancelled)
{
    PeInfo info;
    const std::optional<quint16> dosMagic = view.u16(0);
    if (!dosMagic || *dosMagic != 0x5A4D)
    {
        return info;
    }
    info.hasMz = true;

    const std::optional<quint32> peOffset = view.u32(0x3C);
    if (!peOffset)
    {
        return info;
    }
    const qint64 ntOffset = static_cast<qint64>(*peOffset);
    const std::optional<quint32> signature = view.u32(ntOffset);
    if (!signature || *signature != 0x00004550u)
    {
        return info;
    }

    const std::optional<quint16> machine = view.u16(ntOffset + 4);
    const std::optional<quint16> sectionCount = view.u16(ntOffset + 6);
    const std::optional<quint32> timeStamp = view.u32(ntOffset + 8);
    const std::optional<quint16> optionalSize = view.u16(ntOffset + 20);
    const std::optional<quint16> characteristics = view.u16(ntOffset + 22);
    if (!machine || !sectionCount || !timeStamp || !optionalSize || !characteristics)
    {
        info.headerLines << DeveloperToolsDialog::tr("NT headers are truncated.");
        return info;
    }
    info.isPe = true;

    const QString machineText =
        machineName(*machine).isEmpty() ? DeveloperToolsDialog::tr("Unknown") : machineName(*machine);

    info.headerLines << DeveloperToolsDialog::tr("DOS Header");
    info.headerLines << DeveloperToolsDialog::tr("  e_magic              %1  (MZ)").arg(hex(*dosMagic, 4));
    info.headerLines << DeveloperToolsDialog::tr("  e_lfanew             %1").arg(hex(*peOffset, 8));
    info.headerLines << QString();
    info.headerLines << DeveloperToolsDialog::tr("NT Headers at %1").arg(hex(*peOffset, 8));
    info.headerLines << DeveloperToolsDialog::tr("  Signature            %1  (PE\\0\\0)").arg(hex(*signature, 8));
    info.headerLines << DeveloperToolsDialog::tr("File Header");
    info.headerLines << DeveloperToolsDialog::tr("  Machine              %1  %2").arg(hex(*machine, 4), machineText);
    info.headerLines << DeveloperToolsDialog::tr("  NumberOfSections     %1").arg(*sectionCount);
    info.headerLines << DeveloperToolsDialog::tr("  TimeDateStamp        %1  %2")
                            .arg(hex(*timeStamp, 8), timestampText(*timeStamp));
    info.headerLines << DeveloperToolsDialog::tr("  Characteristics      %1  %2")
                            .arg(hex(*characteristics, 4), decodeFlags(*characteristics, fileCharacteristicFlags));

    const qint64 optionalOffset = ntOffset + 24;
    const std::optional<quint16> optionalMagic = view.u16(optionalOffset);
    std::optional<quint32> sizeOfHeaders;
    std::optional<quint32> directoryCount;
    qint64 directoriesOffset = -1;
    bool is64 = false;

    if (optionalMagic && (*optionalMagic == 0x10B || *optionalMagic == 0x20B))
    {
        is64 = *optionalMagic == 0x20B;
        info.is64 = is64;
        const QString magicText = is64 ? QStringLiteral("PE32+") : QStringLiteral("PE32");

        std::optional<quint64> imageBase;
        if (is64)
        {
            imageBase = view.u64(optionalOffset + 24);
        }
        else
        {
            const std::optional<quint32> base32 = view.u32(optionalOffset + 28);
            if (base32)
            {
                imageBase = static_cast<quint64>(*base32);
            }
        }
        const std::optional<quint32> entryPoint = view.u32(optionalOffset + 16);
        const std::optional<quint32> sectionAlignment = view.u32(optionalOffset + 32);
        const std::optional<quint32> fileAlignment = view.u32(optionalOffset + 36);
        sizeOfHeaders = view.u32(optionalOffset + 60);
        const std::optional<quint16> subsystem = view.u16(optionalOffset + 68);
        const std::optional<quint16> dllCharacteristics = view.u16(optionalOffset + 70);
        directoryCount = view.u32(optionalOffset + (is64 ? 108 : 92));
        directoriesOffset = optionalOffset + (is64 ? 112 : 96);

        info.headerLines << QString();
        info.headerLines << DeveloperToolsDialog::tr("Optional Header (%1)").arg(magicText);
        info.headerLines << DeveloperToolsDialog::tr("  Magic                %1  %2")
                                .arg(hex(*optionalMagic, 4), magicText);
        if (imageBase)
        {
            info.headerLines << DeveloperToolsDialog::tr("  ImageBase            %1")
                                    .arg(hex(*imageBase, is64 ? 16 : 8));
        }
        if (entryPoint)
        {
            info.headerLines << DeveloperToolsDialog::tr("  AddressOfEntryPoint  %1").arg(hex(*entryPoint, 8));
        }
        if (sectionAlignment)
        {
            info.headerLines << DeveloperToolsDialog::tr("  SectionAlignment     %1").arg(hex(*sectionAlignment, 8));
        }
        if (fileAlignment)
        {
            info.headerLines << DeveloperToolsDialog::tr("  FileAlignment        %1").arg(hex(*fileAlignment, 8));
        }
        if (subsystem)
        {
            const QString name =
                subsystemName(*subsystem).isEmpty() ? DeveloperToolsDialog::tr("Unknown") : subsystemName(*subsystem);
            info.headerLines << DeveloperToolsDialog::tr("  Subsystem            %1  %2").arg(*subsystem).arg(name);
        }
        if (dllCharacteristics)
        {
            info.headerLines << DeveloperToolsDialog::tr("  DllCharacteristics   %1  %2")
                                    .arg(hex(*dllCharacteristics, 4),
                                         decodeFlags(*dllCharacteristics, dllCharacteristicFlags));
        }
    }
    else
    {
        info.headerLines << QString();
        info.headerLines << DeveloperToolsDialog::tr("Optional header is missing or has an unknown magic.");
    }

    const qint64 sectionTableOffset = optionalOffset + static_cast<qint64>(*optionalSize);
    for (quint16 index = 0; index < *sectionCount; ++index)
    {
        if (cancelled.load(std::memory_order_relaxed))
        {
            return info;
        }
        const qint64 base = sectionTableOffset + static_cast<qint64>(index) * 40;
        const std::optional<quint32> virtualSize = view.u32(base + 8);
        const std::optional<quint32> virtualAddress = view.u32(base + 12);
        const std::optional<quint32> rawSize = view.u32(base + 16);
        const std::optional<quint32> rawOffset = view.u32(base + 20);
        const std::optional<quint32> characteristicsValue = view.u32(base + 36);
        if (!virtualSize || !virtualAddress || !rawSize || !rawOffset || !characteristicsValue)
        {
            info.headerLines << QString();
            info.headerLines << DeveloperToolsDialog::tr("Section table truncated after %1 section(s).").arg(index);
            break;
        }
        SectionInfo section;
        section.name = fixedName(view, base, 8);
        section.virtualAddress = *virtualAddress;
        section.virtualSize = *virtualSize;
        section.rawOffset = *rawOffset;
        section.rawSize = *rawSize;
        section.characteristics = *characteristicsValue;
        info.sections.push_back(std::move(section));
    }

    const quint32 headerSize = sizeOfHeaders.value_or(0);
    const auto rvaToOffset = [&view, &info, headerSize](quint32 rva) -> std::optional<qint64> {
        if (headerSize != 0 && rva < headerSize)
        {
            if (view.contains(rva, 1))
            {
                return static_cast<qint64>(rva);
            }
            return std::nullopt;
        }
        for (const SectionInfo& section : info.sections)
        {
            if (rva < section.virtualAddress)
            {
                continue;
            }
            const quint64 delta = static_cast<quint64>(rva) - section.virtualAddress;
            const quint64 span = std::max(section.virtualSize, section.rawSize);
            if (delta >= span)
            {
                continue;
            }
            const quint64 offset = static_cast<quint64>(section.rawOffset) + delta;
            if (offset < static_cast<quint64>(view.size()))
            {
                return static_cast<qint64>(offset);
            }
            return std::nullopt;
        }
        return std::nullopt;
    };

    if (!directoryCount || *directoryCount <= 1 || directoriesOffset < 0)
    {
        info.importNotes << DeveloperToolsDialog::tr("No import directory.");
        return info;
    }

    const std::optional<quint32> importRva = view.u32(directoriesOffset + 8);
    if (!importRva || *importRva == 0)
    {
        info.importNotes << DeveloperToolsDialog::tr("No import directory.");
        return info;
    }

    const std::optional<qint64> importOffset = rvaToOffset(*importRva);
    if (!importOffset)
    {
        info.importNotes << DeveloperToolsDialog::tr("Import directory RVA %1 lies outside the file.")
                                .arg(hex(*importRva, 8));
        return info;
    }

    constexpr int maxDlls = 1024;
    constexpr int maxFunctionsPerDll = 8192;
    bool terminated = false;
    for (int dllIndex = 0; dllIndex < maxDlls; ++dllIndex)
    {
        if (cancelled.load(std::memory_order_relaxed))
        {
            return info;
        }
        const qint64 descriptor = *importOffset + static_cast<qint64>(dllIndex) * 20;
        const std::optional<quint32> originalThunk = view.u32(descriptor);
        const std::optional<quint32> nameRva = view.u32(descriptor + 12);
        const std::optional<quint32> firstThunk = view.u32(descriptor + 16);
        if (!originalThunk || !nameRva || !firstThunk)
        {
            info.importNotes << DeveloperToolsDialog::tr("Import descriptor table is truncated.");
            break;
        }
        if (*nameRva == 0)
        {
            terminated = true;
            break;
        }

        ImportDll dll;
        const std::optional<qint64> nameOffset = rvaToOffset(*nameRva);
        dll.name = nameOffset ? view.asciiZ(*nameOffset, 512) : QString();
        if (dll.name.isEmpty())
        {
            dll.name = DeveloperToolsDialog::tr("DLL #%1").arg(dllIndex + 1);
            info.importNotes << DeveloperToolsDialog::tr("DLL name RVA %1 is unreadable.").arg(hex(*nameRva, 8));
        }

        const quint32 thunkRva = *originalThunk != 0 ? *originalThunk : *firstThunk;
        const std::optional<qint64> thunkOffset = rvaToOffset(thunkRva);
        if (!thunkOffset)
        {
            info.importNotes << DeveloperToolsDialog::tr("Thunk table of %1 is unreadable.").arg(dll.name);
        }
        else
        {
            constexpr quint64 ordinalFlag32 = 0x80000000ULL;
            constexpr quint64 ordinalFlag64 = 0x8000000000000000ULL;
            const quint64 ordinalFlag = is64 ? ordinalFlag64 : ordinalFlag32;
            for (int slot = 0; slot < maxFunctionsPerDll; ++slot)
            {
                const qint64 entryOffset = *thunkOffset + static_cast<qint64>(slot) * (is64 ? 8 : 4);
                quint64 entry = 0;
                if (is64)
                {
                    const std::optional<quint64> value = view.u64(entryOffset);
                    if (!value)
                    {
                        break;
                    }
                    entry = *value;
                }
                else
                {
                    const std::optional<quint32> value = view.u32(entryOffset);
                    if (!value)
                    {
                        break;
                    }
                    entry = *value;
                }
                if (entry == 0)
                {
                    break;
                }
                if ((entry & ordinalFlag) != 0)
                {
                    dll.functions << QStringLiteral("#%1").arg(static_cast<qulonglong>(entry & 0xFFFFULL));
                    continue;
                }
                const auto hintRva = static_cast<quint32>(entry & 0x7FFFFFFFULL);
                const std::optional<qint64> hintOffset = rvaToOffset(hintRva);
                if (!hintOffset)
                {
                    dll.functions << DeveloperToolsDialog::tr("<bad RVA %1>").arg(hex(hintRva, 8));
                    continue;
                }
                const QString functionName = view.asciiZ(*hintOffset + 2, 512);
                dll.functions << (functionName.isEmpty() ? DeveloperToolsDialog::tr("<unnamed>") : functionName);
            }
        }
        info.imports.push_back(std::move(dll));
    }
    if (!terminated)
    {
        info.importNotes << DeveloperToolsDialog::tr(
            "Import table ended without a null descriptor (file may be truncated or patched).");
    }
    return info;
}

bool isAsciiPrintable(quint8 value)
{
    return (value >= 0x20 && value <= 0x7E) || value == 0x09;
}

bool isPrintableUnit(quint16 unit)
{
    if (unit == 0x09)
    {
        return true;
    }
    const QChar character(static_cast<char16_t>(unit));
    return !character.isSurrogate() && character.isPrint();
}

quint16 unitAt(const QByteArray& data, qsizetype index)
{
    const auto low = static_cast<quint8>(data[index]);
    const auto high = static_cast<quint8>(data[index + 1]);
    return static_cast<quint16>(low | (static_cast<quint16>(high) << 8));
}

QString displayText(const QString& text)
{
    if (text.size() <= maxStringLength)
    {
        return text;
    }
    return text.left(maxStringLength) + u'\u2026';
}

void extractStrings(const QByteArray& data,
                    std::vector<StringEntry>& strings,
                    bool& truncated,
                    const std::atomic_bool& cancelled)
{
    const qsizetype size = data.size();
    qsizetype budget = maxTotalStringChars;

    qsizetype index = 0;
    while (index < size && strings.size() < maxStringEntries && budget > 0)
    {
        if ((index & 0xFFFF) == 0 && cancelled.load(std::memory_order_relaxed))
        {
            return;
        }
        if (!isAsciiPrintable(static_cast<quint8>(data[index])))
        {
            ++index;
            continue;
        }
        const qsizetype start = index;
        while (index < size && isAsciiPrintable(static_cast<quint8>(data[index])))
        {
            ++index;
        }
        if (index - start >= minStringLength)
        {
            const QString text = displayText(QString::fromLatin1(data.constData() + start, index - start));
            budget -= text.size();
            strings.push_back(StringEntry{static_cast<quint64>(start), false, text});
        }
    }
    if (strings.size() >= maxStringEntries || budget <= 0)
    {
        truncated = true;
        return;
    }

    index = 0;
    while (index + 1 < size && strings.size() < maxStringEntries && budget > 0)
    {
        if ((index & 0xFFFF) == 0 && cancelled.load(std::memory_order_relaxed))
        {
            return;
        }
        if (!isPrintableUnit(unitAt(data, index)))
        {
            ++index;
            continue;
        }
        const qsizetype start = index;
        QString text;
        while (index + 1 < size)
        {
            const quint16 unit = unitAt(data, index);
            if (!isPrintableUnit(unit))
            {
                break;
            }
            text += QChar(static_cast<char16_t>(unit));
            index += 2;
        }
        if (text.size() >= minStringLength)
        {
            const QString shown = displayText(text);
            budget -= shown.size();
            strings.push_back(StringEntry{static_cast<quint64>(start), true, shown});
        }
    }
    if (strings.size() >= maxStringEntries || budget <= 0)
    {
        truncated = true;
    }
}

std::vector<SignatureMatch> detectSignatures(const QByteArray& data)
{
    struct Rule
    {
        const char* format = "";
        const char* magicText = "";
        std::vector<QByteArray> magics;
        qint64 offset = 0;
        qint64 extraOffset = -1;
        QByteArray extra;
    };

    const std::vector<Rule> rules{
        Rule{"PE (MZ)", "4D 5A", {QByteArrayLiteral("MZ")}, 0, -1, {}},
        Rule{"ELF", "7F 45 4C 46", {QByteArray("\x7F" "ELF", 4)}, 0, -1, {}},
        Rule{"PNG", "89 50 4E 47 0D 0A 1A 0A", {QByteArray("\x89" "PNG\r\n\x1A\n", 8)}, 0, -1, {}},
        Rule{"JPEG", "FF D8 FF", {QByteArray("\xFF\xD8\xFF", 3)}, 0, -1, {}},
        Rule{"GIF", "GIF87a / GIF89a", {QByteArrayLiteral("GIF87a"), QByteArrayLiteral("GIF89a")}, 0, -1, {}},
        Rule{"BMP", "42 4D", {QByteArrayLiteral("BM")}, 0, -1, {}},
        Rule{"ICO", "00 00 01 00", {QByteArray("\x00\x00\x01\x00", 4)}, 0, -1, {}},
        Rule{"PDF", "%PDF-", {QByteArrayLiteral("%PDF-")}, 0, -1, {}},
        Rule{"ZIP", "50 4B 03 04 / 05 06 / 07 08",
             {QByteArray("PK\x03\x04", 4), QByteArray("PK\x05\x06", 4), QByteArray("PK\x07\x08", 4)}, 0, -1, {}},
        Rule{"RAR", "52 61 72 21 1A 07", {QByteArray("Rar!\x1A\x07", 5)}, 0, -1, {}},
        Rule{"7z", "37 7A BC AF 27 1C", {QByteArray("7z\xBC\xAF\x27\x1C", 6)}, 0, -1, {}},
        Rule{"GZIP", "1F 8B", {QByteArray("\x1F\x8B", 2)}, 0, -1, {}},
        Rule{"BZIP2", "BZh", {QByteArrayLiteral("BZh")}, 0, -1, {}},
        Rule{"XZ", "FD 37 7A 58 5A 00", {QByteArray("\xFD" "7zXZ\0", 6)}, 0, -1, {}},
        Rule{"TAR", "ustar at 257", {QByteArrayLiteral("ustar")}, 257, -1, {}},
        Rule{"MP3 (ID3)", "ID3", {QByteArrayLiteral("ID3")}, 0, -1, {}},
        Rule{"MP4", "ftyp at 4", {QByteArrayLiteral("ftyp")}, 4, -1, {}},
        Rule{"OGG", "OggS", {QByteArrayLiteral("OggS")}, 0, -1, {}},
        Rule{"WAV", "RIFF....WAVE", {QByteArrayLiteral("RIFF")}, 0, 8, QByteArrayLiteral("WAVE")},
        Rule{"SQLite", "SQLite format 3\\0", {QByteArray("SQLite format 3\0", 16)}, 0, -1, {}},
        Rule{"OLE / CFB", "D0 CF 11 E0 A1 B1 1A E1", {QByteArray("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8)}, 0, -1, {}},
        Rule{"LNK", "4C 00 00 00 01 14 02 00", {QByteArray("\x4C\x00\x00\x00\x01\x14\x02\x00", 8)}, 0, -1, {}},
        Rule{"ISO9660", "CD001 at 32769", {QByteArrayLiteral("CD001")}, 0x8001, -1, {}},
        Rule{"UTF-8 BOM", "EF BB BF", {QByteArray("\xEF\xBB\xBF", 3)}, 0, -1, {}},
        Rule{"UTF-16 LE BOM", "FF FE", {QByteArray("\xFF\xFE", 2)}, 0, -1, {}},
        Rule{"UTF-16 BE BOM", "FE FF", {QByteArray("\xFE\xFF", 2)}, 0, -1, {}},
    };

    std::vector<SignatureMatch> matches;
    matches.reserve(rules.size());
    for (const Rule& rule : rules)
    {
        bool matched = false;
        for (const QByteArray& magic : rule.magics)
        {
            const qint64 end = rule.offset + static_cast<qint64>(magic.size());
            if (rule.offset >= 0 && end <= static_cast<qint64>(data.size())
                && data.mid(static_cast<qsizetype>(rule.offset), magic.size()) == magic)
            {
                matched = true;
                break;
            }
        }
        if (matched && !rule.extra.isEmpty())
        {
            const qint64 end = rule.extraOffset + static_cast<qint64>(rule.extra.size());
            matched = rule.extraOffset >= 0 && end <= static_cast<qint64>(data.size())
                && data.mid(static_cast<qsizetype>(rule.extraOffset), rule.extra.size()) == rule.extra;
        }
        matches.push_back(
            SignatureMatch{QString::fromLatin1(rule.format), QString::fromLatin1(rule.magicText), matched,
                           static_cast<quint64>(rule.offset)});
    }
    return matches;
}

QString peStatusText(const PeInfo& pe)
{
    if (!pe.hasMz)
    {
        return DeveloperToolsDialog::tr("Not a PE file.");
    }
    if (!pe.isPe)
    {
        return DeveloperToolsDialog::tr("MZ header found, but no valid PE signature.");
    }
    const QString kind = pe.is64 ? QStringLiteral("PE32+") : QStringLiteral("PE32");
    return DeveloperToolsDialog::tr("%1 image, %2 section(s)").arg(kind).arg(pe.sections.size());
}

QString peHeaderText(const PeInfo& pe)
{
    if (!pe.hasMz)
    {
        return DeveloperToolsDialog::tr("Not a PE file.");
    }
    return pe.headerLines.join(u'\n');
}

QString peImportsText(const PeInfo& pe)
{
    if (!pe.isPe)
    {
        return pe.hasMz ? DeveloperToolsDialog::tr("No PE header to read imports from.")
                        : DeveloperToolsDialog::tr("Not a PE file.");
    }
    QStringList lines;
    for (const ImportDll& dll : pe.imports)
    {
        lines << dll.name;
        for (const QString& function : dll.functions)
        {
            lines << QStringLiteral("    ") + function;
        }
    }
    if (pe.imports.empty())
    {
        lines << DeveloperToolsDialog::tr("No imports.");
    }
    if (!pe.importNotes.isEmpty())
    {
        lines << QString();
        lines << DeveloperToolsDialog::tr("Notes");
        for (const QString& note : pe.importNotes)
        {
            lines << QStringLiteral("- ") + note;
        }
    }
    return lines.join(u'\n');
}

// Richer PE details from the structured PeInspector result: exports, TLS,
// relocations, debug directory, resources and the embedded certificate.
QString peDetailsText(const win::PeFileInfo& pe)
{
    if (!pe.isPe)
    {
        return DeveloperToolsDialog::tr("Not a PE file.");
    }
    QStringList lines;
    lines << DeveloperToolsDialog::tr("Managed (.NET) assembly: %1")
                 .arg(pe.isDotNet ? DeveloperToolsDialog::tr("yes") : DeveloperToolsDialog::tr("no"));

    lines << QString();
    lines << DeveloperToolsDialog::tr("Exports (%1)").arg(pe.exports.size());
    int shown = 0;
    for (const win::PeExportFunction& fn : pe.exports)
    {
        if (shown++ >= 500)
        {
            lines << DeveloperToolsDialog::tr("... (%1 more)").arg(pe.exports.size() - shown + 1);
            break;
        }
        QString line = QStringLiteral("    %1").arg(fn.ordinal);
        line += QStringLiteral(": ") + (fn.name.isEmpty() ? DeveloperToolsDialog::tr("(unnamed)") : fn.name);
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
    if (pe.exports.isEmpty())
    {
        lines << DeveloperToolsDialog::tr("    (none)");
    }

    lines << QString();
    lines << DeveloperToolsDialog::tr("TLS callbacks: %1")
                 .arg(pe.tls.present ? QString::number(pe.tls.callbackAddresses.size())
                                     : DeveloperToolsDialog::tr("none"));
    for (const quint64 callback : pe.tls.callbackAddresses)
    {
        lines << QStringLiteral("    ") + hex(callback, 16);
    }

    lines << QString();
    lines << DeveloperToolsDialog::tr("Relocations: %1 entries on %2 pages")
                 .arg(QLocale().toString(static_cast<qlonglong>(pe.relocations.entryCount)))
                 .arg(pe.relocations.pageRvas.size());

    lines << QString();
    lines << DeveloperToolsDialog::tr("Debug entries (%1)").arg(pe.debugEntries.size());
    for (const win::PeDebugEntry& entry : pe.debugEntries)
    {
        QString line = QStringLiteral("    %1: %2 bytes").arg(entry.type).arg(entry.sizeOfData);
        if (!entry.codeViewPdbPath.isEmpty())
        {
            line += QStringLiteral("  PDB: ") + entry.codeViewPdbPath;
            if (!entry.codeViewGuid.isEmpty())
            {
                line += QStringLiteral("  GUID: ") + entry.codeViewGuid;
            }
            line += QStringLiteral("  Age: %1").arg(entry.codeViewAge);
        }
        lines << line;
    }

    lines << QString();
    lines << DeveloperToolsDialog::tr("Resources (%1)").arg(pe.resources.size());
    shown = 0;
    for (const win::PeResourceEntry& resource : pe.resources)
    {
        if (shown++ >= 500)
        {
            lines << DeveloperToolsDialog::tr("... (%1 more)").arg(pe.resources.size() - shown + 1);
            break;
        }
        lines << QStringLiteral("    %1/%2 lang=%3: %4 bytes @ %5")
                     .arg(resource.type, resource.name, resource.language)
                     .arg(QLocale().toString(static_cast<qlonglong>(resource.size)), hex(resource.rva, 8));
    }

    lines << QString();
    if (pe.certificate.present)
    {
        lines << DeveloperToolsDialog::tr("Embedded certificate (%1 bytes)").arg(pe.certificate.tableSize);
        if (!pe.certificate.signerSubject.isEmpty())
        {
            lines << DeveloperToolsDialog::tr("  Signer: %1").arg(pe.certificate.signerSubject);
            lines << DeveloperToolsDialog::tr("  Issuer: %1").arg(pe.certificate.signerIssuer);
        }
    }
    else
    {
        lines << DeveloperToolsDialog::tr("Embedded certificate: none");
    }

    if (!pe.notes.isEmpty())
    {
        lines << QString();
        lines << DeveloperToolsDialog::tr("Notes");
        for (const QString& note : pe.notes)
        {
            lines << QStringLiteral("- ") + note;
        }
    }
    return lines.join(u'\n');
}

QString securityText(const win::FileSecurityInfo& security, bool available)
{
    if (!available)
    {
        return DeveloperToolsDialog::tr("Security information is unavailable for this file.");
    }
    QStringList lines;
    lines << DeveloperToolsDialog::tr("Owner:  %1")
                 .arg(security.owner.isEmpty() ? DeveloperToolsDialog::tr("(unknown)") : security.owner);
    lines << DeveloperToolsDialog::tr("Group:  %1")
                 .arg(security.group.isEmpty() ? DeveloperToolsDialog::tr("(unknown)") : security.group);
    lines << DeveloperToolsDialog::tr("DACL:   %1%2")
                 .arg(security.daclPresent ? DeveloperToolsDialog::tr("present") : DeveloperToolsDialog::tr("none"),
                      security.daclProtected ? DeveloperToolsDialog::tr(" (protected, inheritance blocked)") : QString{});
    lines << DeveloperToolsDialog::tr("Hard links: %1").arg(security.hardLinkCount);
    if (!security.hardLinkPaths.isEmpty())
    {
        lines << DeveloperToolsDialog::tr("Other hard link paths (%1):")
                     .arg(security.hardLinkPaths.size());
        for (const QString& hardLinkPath : security.hardLinkPaths)
        {
            lines << QStringLiteral("    %1").arg(hardLinkPath);
        }
    }
    else if (security.hardLinkCount > 1)
    {
        lines << DeveloperToolsDialog::tr("Other hard link paths: (unavailable, %1 links total)")
                     .arg(security.hardLinkCount);
    }
    if (!security.fileIdHex.isEmpty())
    {
        lines << DeveloperToolsDialog::tr("File ID:    %1").arg(security.fileIdHex);
    }
    if (!security.finalPath.isEmpty())
    {
        lines << DeveloperToolsDialog::tr("Final path: %1").arg(security.finalPath);
    }
    if (security.isReparsePoint)
    {
        lines << DeveloperToolsDialog::tr("Reparse point (tag %1)%2")
                     .arg(hex(security.reparseTag, 8),
                          security.linkTarget.isEmpty()
                              ? QString{}
                              : DeveloperToolsDialog::tr(" -> %1").arg(security.linkTarget));
    }
    lines << QString();
    lines << DeveloperToolsDialog::tr("Access control entries (%1)").arg(security.dacl.size());
    for (const win::AceInfo& ace : security.dacl)
    {
        lines << QStringLiteral("    %1 %2: %3%4")
                     .arg(ace.type, ace.principal, ace.rights,
                          ace.inherited ? DeveloperToolsDialog::tr(" (inherited)") : QString{});
    }
    lines << QString();
    lines << DeveloperToolsDialog::tr("SACL:   %1%2")
                 .arg(security.saclPresent ? DeveloperToolsDialog::tr("present")
                                           : DeveloperToolsDialog::tr("none"),
                      security.saclProtected
                          ? DeveloperToolsDialog::tr(" (protected, inheritance blocked)")
                          : QString{});
    lines << DeveloperToolsDialog::tr("System audit control entries (%1)").arg(security.sacl.size());
    for (const win::AceInfo& ace : security.sacl)
    {
        lines << QStringLiteral("    %1 %2: %3%4")
                     .arg(ace.type, ace.principal, ace.rights,
                          ace.inherited ? DeveloperToolsDialog::tr(" (inherited)") : QString{});
    }
    return lines.join(u'\n');
}

QString signatureVerificationText(const win::SignatureInfo& signature)
{
    QString status;
    switch (signature.status)
    {
    case win::SignatureStatus::Valid:
        status = DeveloperToolsDialog::tr("Valid");
        break;
    case win::SignatureStatus::InvalidSignature:
        status = DeveloperToolsDialog::tr("Invalid signature");
        break;
    case win::SignatureStatus::UntrustedRoot:
        status = DeveloperToolsDialog::tr("Untrusted root certificate");
        break;
    case win::SignatureStatus::Expired:
        status = DeveloperToolsDialog::tr("Signing certificate expired");
        break;
    case win::SignatureStatus::Revoked:
        status = DeveloperToolsDialog::tr("Certificate revoked");
        break;
    case win::SignatureStatus::NoSignature:
        status = DeveloperToolsDialog::tr("No signature");
        break;
    case win::SignatureStatus::UnknownError:
        status = DeveloperToolsDialog::tr("Verification failed");
        break;
    }
    QStringList lines;
    lines << DeveloperToolsDialog::tr("Authenticode status: %1").arg(status);
    if (!signature.statusText.isEmpty())
    {
        lines << DeveloperToolsDialog::tr("Detail: %1").arg(signature.statusText);
    }
    if (signature.hasSignature)
    {
        if (!signature.signerSubject.isEmpty())
        {
            lines << DeveloperToolsDialog::tr("Signer:  %1").arg(signature.signerSubject);
            lines << DeveloperToolsDialog::tr("Issuer:  %1").arg(signature.signerIssuer);
        }
        if (signature.notBefore.isValid())
        {
            lines << DeveloperToolsDialog::tr("Valid:   %1 .. %2")
                         .arg(signature.notBefore.toString(Qt::ISODate), signature.notAfter.toString(Qt::ISODate));
        }
        if (!signature.thumbprintSha1.isEmpty())
        {
            lines << DeveloperToolsDialog::tr("SHA-1 thumbprint: %1")
                         .arg(QString::fromLatin1(signature.thumbprintSha1.toHex(' ').toUpper()));
        }
    }
    return lines.join(u'\n');
}

void fillSectionModel(QStandardItemModel& model, const std::vector<SectionInfo>& sections)
{
    model.removeRows(0, model.rowCount());
    for (const SectionInfo& section : sections)
    {
        const QStringList values{section.name,
                                 hex(section.virtualAddress, 8),
                                 hex(section.virtualSize, 8),
                                 hex(section.rawOffset, 8),
                                 hex(section.rawSize, 8),
                                 hex(section.characteristics, 8),
                                 sectionFlags(section.characteristics)};
        QList<QStandardItem*> items;
        items.reserve(values.size());
        for (const QString& value : values)
        {
            auto* item = new QStandardItem(value);
            item->setEditable(false);
            items << item;
        }
        model.appendRow(items);
    }
}

QFont monospaceFont()
{
    return QFontDatabase::systemFont(QFontDatabase::FixedFont);
}

QPlainTextEdit* makeTextView(QWidget* parent)
{
    auto* view = new QPlainTextEdit(parent);
    view->setReadOnly(true);
    view->setFont(monospaceFont());
    view->setLineWrapMode(QPlainTextEdit::NoWrap);
    view->setUndoRedoEnabled(false);
    return view;
}

void setupTable(QTableView* view, QAbstractItemModel* model)
{
    view->setModel(model);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setAlternatingRowColors(true);
    view->setWordWrap(false);
    view->verticalHeader()->setVisible(false);
    view->horizontalHeader()->setStretchLastSection(true);
}

} // namespace

// Everything the worker produces; the UI thread only renders a finished value.
// The file bytes themselves are dropped before this leaves the worker.
struct DeveloperToolsDialog::LoadResult
{
    QString path;
    qint64 fileSize = 0;
    qint64 analysedBytes = 0;
    QDateTime modified;
    bool truncated = false;
    QString error;
    QString typeBySignature;
    QString mimeType;
    double entropy = 0.0;
    QByteArray firstBytes;
    std::vector<StringEntry> strings;
    bool stringsTruncated = false;
    std::vector<SignatureMatch> signatures;
    PeInfo pe;
    win::PeFileInfo peFull;
    bool peFullOk = false;
    win::SignatureInfo signature;
    win::FileSecurityInfo security;
    bool securityOk = false;
};

// Table of the extracted strings with an incremental substring filter. The
// filter is applied by rebuilding the visible-index list, never by a
// QSortFilterProxyModel.
class StringsTableModel final : public QAbstractTableModel
{
public:
    enum Column : int
    {
        OffsetColumn = 0,
        EncodingColumn,
        LengthColumn,
        TextColumn,
        ColumnCount
    };

    explicit StringsTableModel(QObject* parent = nullptr)
        : QAbstractTableModel(parent)
    {
    }

    void setEntries(std::vector<StringEntry> entries)
    {
        beginResetModel();
        m_entries = std::move(entries);
        rebuildVisible(QString());
        endResetModel();
    }

    void setFilter(const QString& filter)
    {
        beginResetModel();
        rebuildVisible(filter);
        endResetModel();
    }

    [[nodiscard]] int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : static_cast<int>(m_visible.size());
    }

    [[nodiscard]] int columnCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : ColumnCount;
    }

    [[nodiscard]] QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_visible.size()))
        {
            return {};
        }
        const StringEntry& entry = m_entries[m_visible[static_cast<std::size_t>(index.row())]];
        if (role == Qt::DisplayRole)
        {
            switch (index.column())
            {
            case OffsetColumn:
                return hex(entry.offset, 8);
            case EncodingColumn:
                return entry.utf16 ? DeveloperToolsDialog::tr("UTF-16LE") : DeveloperToolsDialog::tr("ASCII");
            case LengthColumn:
                return static_cast<qlonglong>(entry.text.size());
            case TextColumn:
                return entry.text;
            default:
                return {};
            }
        }
        if (role == Qt::ToolTipRole && index.column() == TextColumn)
        {
            return entry.text;
        }
        if (role == Qt::TextAlignmentRole && (index.column() == OffsetColumn || index.column() == LengthColumn))
        {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return {};
    }

    [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        {
            return QAbstractTableModel::headerData(section, orientation, role);
        }
        switch (section)
        {
        case OffsetColumn:
            return DeveloperToolsDialog::tr("Offset");
        case EncodingColumn:
            return DeveloperToolsDialog::tr("Encoding");
        case LengthColumn:
            return DeveloperToolsDialog::tr("Length");
        case TextColumn:
            return DeveloperToolsDialog::tr("Text");
        default:
            return {};
        }
    }

private:
    void rebuildVisible(const QString& filter)
    {
        m_visible.clear();
        const QString needle = filter.trimmed();
        for (std::size_t index = 0; index < m_entries.size(); ++index)
        {
            if (needle.isEmpty() || m_entries[index].text.contains(needle, Qt::CaseInsensitive))
            {
                m_visible.push_back(index);
            }
        }
    }

    std::vector<StringEntry> m_entries;
    std::vector<std::size_t> m_visible;
};

std::shared_ptr<DeveloperToolsDialog::LoadResult>
DeveloperToolsDialog::loadFile(const QString& path, const std::shared_ptr<std::atomic_bool>& cancelled)
{
    auto result = std::make_shared<LoadResult>();
    result->path = path;

    const QFileInfo info(path);
    result->fileSize = info.size();
    result->modified = info.lastModified();

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        result->error = file.errorString();
        return result;
    }

    QByteArray data;
    data.reserve(static_cast<qsizetype>(std::min<qint64>(result->fileSize, maxFileBytes)));
    std::vector<char> buffer(static_cast<std::size_t>(readChunkBytes));
    while (static_cast<qint64>(data.size()) < maxFileBytes)
    {
        if (cancelled->load(std::memory_order_relaxed))
        {
            return result;
        }
        const qint64 remaining = maxFileBytes - static_cast<qint64>(data.size());
        const qint64 read =
            file.read(buffer.data(), std::min<qint64>(static_cast<qint64>(buffer.size()), remaining));
        if (read < 0)
        {
            result->error = file.errorString();
            return result;
        }
        if (read == 0)
        {
            break;
        }
        data.append(buffer.data(), static_cast<qsizetype>(read));
    }
    result->analysedBytes = static_cast<qint64>(data.size());
    result->truncated = result->fileSize > result->analysedBytes;

    if (cancelled->load(std::memory_order_relaxed))
    {
        return result;
    }

    result->firstBytes = data.left(64);
    result->entropy = shannonEntropy(data);
    result->signatures = detectSignatures(data);
    for (const SignatureMatch& match : result->signatures)
    {
        if (match.matched)
        {
            result->typeBySignature = match.format;
            break;
        }
    }
    if (result->typeBySignature.isEmpty())
    {
        result->typeBySignature = tr("Unknown (no known signature)");
    }

    QMimeDatabase mimeDatabase;
    const QMimeType mime = mimeDatabase.mimeTypeForFileNameAndData(path, data.left(16384));
    result->mimeType = mime.name().isEmpty() ? QStringLiteral("application/octet-stream") : mime.name();

    result->pe = parsePe(ByteView(data), *cancelled);

    if (!cancelled->load(std::memory_order_relaxed))
    {
        if (auto inspected = win::inspectPeFile(path))
        {
            result->peFull = *inspected;
            result->peFullOk = true;
        }
        result->signature = win::verifyFileSignature(path);
        if (auto security = win::fileSecurityInfo(path))
        {
            result->security = *security;
            result->securityOk = true;
        }
    }

    if (!cancelled->load(std::memory_order_relaxed))
    {
        extractStrings(data, result->strings, result->stringsTruncated, *cancelled);
        std::sort(result->strings.begin(), result->strings.end(),
                  [](const StringEntry& left, const StringEntry& right) { return left.offset < right.offset; });
    }
    return result;
}

DeveloperToolsDialog::DeveloperToolsDialog(const QString& path, QWidget* parent)
    : QDialog(parent)
    , m_path(path)
{
    QString fileName = path;
    const qsizetype slash = std::max(fileName.lastIndexOf(u'/'), fileName.lastIndexOf(u'\\'));
    if (slash >= 0)
    {
        fileName = fileName.mid(slash + 1);
    }
    setWindowTitle(tr("Developer Tools - %1").arg(fileName));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(980, 720);

    m_tabs = new QTabWidget(this);

    m_overviewView = makeTextView(m_tabs);
    m_tabs->addTab(m_overviewView, tr("&Overview"));

    auto* peTab = new QWidget(m_tabs);
    m_peStatusLabel = new QLabel(tr("Loading..."), peTab);
    m_peHeaderView = makeTextView(peTab);
    m_peSectionsModel = new QStandardItemModel(this);
    m_peSectionsModel->setHorizontalHeaderLabels({tr("Name"), tr("VirtualAddress"), tr("VirtualSize"),
                                                 tr("RawOffset"), tr("RawSize"), tr("Characteristics"),
                                                 tr("Flags")});
    m_peSectionsView = new QTableView(peTab);
    setupTable(m_peSectionsView, m_peSectionsModel);
    m_peImportsView = makeTextView(peTab);
    m_peDetailsView = makeTextView(peTab);
    auto* peLayout = new QVBoxLayout(peTab);
    peLayout->addWidget(m_peStatusLabel);
    peLayout->addWidget(m_peHeaderView, 3);
    peLayout->addWidget(m_peSectionsView, 2);
    peLayout->addWidget(m_peImportsView, 3);
    peLayout->addWidget(m_peDetailsView, 2);
    m_tabs->addTab(peTab, tr("&PE"));

    auto* stringsTab = new QWidget(m_tabs);
    m_stringsFilter = new QLineEdit(stringsTab);
    m_stringsFilter->setPlaceholderText(tr("Filter strings"));
    m_stringsFilter->setClearButtonEnabled(true);
    m_stringsModel = new StringsTableModel(this);
    m_stringsView = new QTableView(stringsTab);
    setupTable(m_stringsView, m_stringsModel);
    m_stringsView->horizontalHeader()->setSectionResizeMode(StringsTableModel::OffsetColumn,
                                                            QHeaderView::ResizeToContents);
    m_stringsView->horizontalHeader()->setSectionResizeMode(StringsTableModel::EncodingColumn,
                                                            QHeaderView::ResizeToContents);
    m_stringsView->horizontalHeader()->setSectionResizeMode(StringsTableModel::LengthColumn,
                                                            QHeaderView::ResizeToContents);
    m_stringsView->horizontalHeader()->setSectionResizeMode(StringsTableModel::TextColumn, QHeaderView::Stretch);
    auto* stringsLayout = new QVBoxLayout(stringsTab);
    stringsLayout->addWidget(m_stringsFilter);
    stringsLayout->addWidget(m_stringsView, 1);
    m_tabs->addTab(stringsTab, tr("&Strings"));

    m_signatureModel = new QStandardItemModel(this);
    m_signatureModel->setHorizontalHeaderLabels({tr("Format"), tr("Magic"), tr("Result"), tr("Offset")});
    auto* signatureTab = new QWidget(m_tabs);
    m_signatureView = new QTableView(signatureTab);
    setupTable(m_signatureView, m_signatureModel);
    m_signatureView->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_signatureView->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_signatureView->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_signatureView->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_signatureInfoView = makeTextView(signatureTab);
    auto* signatureLayout = new QVBoxLayout(signatureTab);
    signatureLayout->addWidget(m_signatureView, 2);
    signatureLayout->addWidget(m_signatureInfoView, 1);
    m_tabs->addTab(signatureTab, tr("Si&gnature"));

    m_securityView = makeTextView(m_tabs);
    m_tabs->addTab(m_securityView, tr("Se&curity"));

    m_statusLabel = new QLabel(this);
    m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_statusLabel->setWordWrap(true);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->addWidget(m_tabs, 1);
    mainLayout->addWidget(m_statusLabel);
    mainLayout->addWidget(buttons);

    connect(m_stringsFilter, &QLineEdit::textChanged, this,
            [this](const QString& text) { m_stringsModel->setFilter(text); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    startLoading();
}

DeveloperToolsDialog::~DeveloperToolsDialog()
{
    cancelLoading();
}

void DeveloperToolsDialog::done(int result)
{
    cancelLoading();
    QDialog::done(result);
}

void DeveloperToolsDialog::startLoading()
{
    ++m_generation;
    const quint64 generation = m_generation;
    m_cancelled = std::make_shared<std::atomic_bool>(false);
    const std::shared_ptr<std::atomic_bool> cancelled = m_cancelled;

    m_statusLabel->setText(tr("Loading %1 ...").arg(QDir::toNativeSeparators(m_path)));
    m_tabs->setEnabled(false);

    auto* watcher = new QFutureWatcher<std::shared_ptr<LoadResult>>(this); // NOLINT: Qt-parented object
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, generation] {
        const std::shared_ptr<LoadResult> result = watcher->result();
        watcher->deleteLater();
        if (generation != m_generation)
        {
            return; // Late result of a closed or superseded dialog.
        }
        applyResult(result);
    });
    watcher->setFuture(QtConcurrent::run([path = m_path, cancelled] { return loadFile(path, cancelled); }));
}

void DeveloperToolsDialog::cancelLoading()
{
    ++m_generation;
    if (m_cancelled)
    {
        m_cancelled->store(true, std::memory_order_relaxed);
        m_cancelled.reset();
    }
}

void DeveloperToolsDialog::showLoadError(const QString& message)
{
    m_tabs->setEnabled(true);
    m_statusLabel->setText(tr("Error: %1").arg(message));
    m_overviewView->setPlainText(
        tr("Could not read %1:\n%2").arg(QDir::toNativeSeparators(m_path), message));
    m_peStatusLabel->setText(tr("Not a PE file."));
    m_peHeaderView->clear();
    m_peSectionsModel->removeRows(0, m_peSectionsModel->rowCount());
    m_peImportsView->clear();
    m_peDetailsView->clear();
    m_securityView->clear();
    m_signatureInfoView->clear();
    m_stringsModel->setEntries({});
    m_signatureModel->removeRows(0, m_signatureModel->rowCount());
}

void DeveloperToolsDialog::applyResult(const std::shared_ptr<LoadResult>& result)
{
    if (!result)
    {
        showLoadError(tr("The analysis returned no data."));
        return;
    }
    if (!result->error.isEmpty())
    {
        showLoadError(result->error);
        return;
    }
    m_tabs->setEnabled(true);

    // Overview.
    QStringList overview;
    overview << tr("File:       %1").arg(QDir::toNativeSeparators(result->path));
    overview << tr("Size:       %1 bytes (%2)").arg(QLocale().toString(static_cast<qlonglong>(result->fileSize)),
                                                   formatSize(result->fileSize));
    overview << tr("Modified:   %1")
                    .arg(result->modified.isValid() ? result->modified.toString(Qt::ISODate) : tr("unknown"));
    overview << tr("Type:       %1").arg(result->typeBySignature);
    overview << tr("MIME guess: %1").arg(result->mimeType);
    overview << tr("Entropy:    %1 bits/byte").arg(QString::number(result->entropy, 'f', 4));
    if (result->truncated)
    {
        overview << tr("Note:       only the first %1 bytes were analysed.").arg(formatSize(maxFileBytes));
    }
    overview << QString();
    overview << tr("First %1 bytes:").arg(result->firstBytes.size());
    overview << hexDump(result->firstBytes);
    m_overviewView->setPlainText(overview.join(u'\n'));

    // PE.
    m_peStatusLabel->setText(peStatusText(result->pe));
    m_peHeaderView->setPlainText(peHeaderText(result->pe));
    fillSectionModel(*m_peSectionsModel, result->pe.sections);
    m_peImportsView->setPlainText(peImportsText(result->pe));
    m_peDetailsView->setPlainText(result->peFullOk ? peDetailsText(result->peFull)
                                                   : tr("Detailed PE analysis is unavailable."));

    // Security (owner/ACL/links) and Authenticode signature.
    m_securityView->setPlainText(securityText(result->security, result->securityOk));
    m_signatureInfoView->setPlainText(signatureVerificationText(result->signature));

    // Strings.
    m_stringsModel->setEntries(result->strings);
    m_stringsModel->setFilter(m_stringsFilter->text());

    // Signatures.
    m_signatureModel->removeRows(0, m_signatureModel->rowCount());
    for (const SignatureMatch& match : result->signatures)
    {
        const QStringList values{match.format,
                                 match.magic,
                                 match.matched ? tr("Match") : tr("No match"),
                                 match.matched ? hex(match.offset, 8) : QStringLiteral("-")};
        QList<QStandardItem*> items;
        items.reserve(values.size());
        for (const QString& value : values)
        {
            auto* item = new QStandardItem(value);
            item->setEditable(false);
            items << item;
        }
        m_signatureModel->appendRow(items);
    }

    QString status = tr("Analysed %1 of %2.").arg(formatSize(result->analysedBytes), formatSize(result->fileSize));
    if (result->truncated)
    {
        status += u' ' + tr("(limited to the first 64 MB)");
    }
    if (result->stringsTruncated)
    {
        status += u' ' + tr("(string list truncated)");
    }
    m_statusLabel->setText(status);
}

} // namespace fc
