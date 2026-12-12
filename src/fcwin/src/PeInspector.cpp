#include "fcwin/PeInspector.h"

#include <QFile>
#include <QSet>
#include <QTimeZone>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include <windows.h>
#include <wincrypt.h>

#pragma comment(lib, "crypt32.lib")

namespace fc::win {
namespace {

constexpr qint64 kMaxWholeFileBytes = 512LL * 1024 * 1024;
constexpr qint64 kHeadBytes = 64LL * 1024 * 1024;
constexpr qsizetype kMaxNotes = 256;
constexpr int kMaxImportDlls = 4096;
constexpr int kMaxImportFunctionsPerDll = 65536;
constexpr quint32 kMaxExportFunctions = 1u << 20;
constexpr quint32 kMaxExportNames = 1u << 20;
constexpr quint32 kMaxDebugEntries = 4096;
constexpr qsizetype kMaxResourceEntries = 10000;
constexpr qsizetype kMaxResourceDirectories = 100000;
constexpr qsizetype kMaxRelocationPagesStored = 4096;
constexpr int kMaxTlsCallbacks = 256;
constexpr qint64 kMaxAsciiLength = 4096;
constexpr qint64 kMaxCodeViewBytes = 1LL * 1024 * 1024;
constexpr qint64 kMaxCertificateReadBytes = 16LL * 1024 * 1024;
constexpr qint64 kMaxSeekReadBytes = 64LL * 1024 * 1024;
constexpr int kMaxBoundImportDlls = 4096;
constexpr quint32 kMaxBoundForwardersPerDll = 4096;
constexpr qint64 kMaxVersionInfoBytes = 16LL * 1024 * 1024;
constexpr qsizetype kMaxVersionStrings = 10000;
constexpr qsizetype kMaxVersionKeyChars = 4096;

QString hexText(quint64 value, int width)
{
    return QStringLiteral("0x") + QString::number(value, 16).toUpper().rightJustified(width, u'0');
}

struct DataDirectory
{
    quint32 rva = 0;
    quint32 size = 0;
};

// Bounds-checked little-endian view over the bytes read from the file.
// Every accessor validates offset and length against the buffer size, so a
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

    // Bounded ASCII C string; stops at a NUL or at maxLength. Non-printable
    // bytes are shown as '?' rather than aborting the string.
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

[[nodiscard]] std::optional<quint32> le32At(const QByteArray& data, qint64 offset)
{
    return ByteView(data).u32(offset);
}

QString formatGuid(const QByteArray& data, qint64 offset)
{
    const ByteView view(data);
    const std::optional<quint32> data1 = view.u32(offset);
    const std::optional<quint16> data2 = view.u16(offset + 4);
    const std::optional<quint16> data3 = view.u16(offset + 6);
    if (!data1 || !data2 || !data3 || !view.contains(offset + 8, 8))
    {
        return {};
    }
    QString tail4;
    for (int index = 0; index < 2; ++index)
    {
        tail4 += QString::number(*view.u8(offset + 8 + index), 16).toUpper().rightJustified(2, u'0');
    }
    QString tail5;
    for (int index = 2; index < 8; ++index)
    {
        tail5 += QString::number(*view.u8(offset + 8 + index), 16).toUpper().rightJustified(2, u'0');
    }
    return QStringLiteral("{%1-%2-%3-%4-%5}")
        .arg(QString::number(*data1, 16).toUpper().rightJustified(8, u'0'),
             QString::number(*data2, 16).toUpper().rightJustified(4, u'0'),
             QString::number(*data3, 16).toUpper().rightJustified(4, u'0'),
             tail4,
             tail5);
}

QString resourceTypeName(quint32 id)
{
    switch (id)
    {
    case 1:
        return QStringLiteral("RT_CURSOR");
    case 2:
        return QStringLiteral("RT_BITMAP");
    case 3:
        return QStringLiteral("RT_ICON");
    case 4:
        return QStringLiteral("RT_MENU");
    case 5:
        return QStringLiteral("RT_DIALOG");
    case 6:
        return QStringLiteral("RT_STRING");
    case 7:
        return QStringLiteral("RT_FONTDIR");
    case 8:
        return QStringLiteral("RT_FONT");
    case 9:
        return QStringLiteral("RT_ACCELERATOR");
    case 10:
        return QStringLiteral("RT_RCDATA");
    case 11:
        return QStringLiteral("RT_MESSAGETABLE");
    case 12:
        return QStringLiteral("RT_GROUP_CURSOR");
    case 14:
        return QStringLiteral("RT_GROUP_ICON");
    case 16:
        return QStringLiteral("RT_VERSION");
    case 17:
        return QStringLiteral("RT_DLGINCLUDE");
    case 19:
        return QStringLiteral("RT_PLUGPLAY");
    case 20:
        return QStringLiteral("RT_VXD");
    case 21:
        return QStringLiteral("RT_ANICURSOR");
    case 22:
        return QStringLiteral("RT_ANIICON");
    case 23:
        return QStringLiteral("RT_HTML");
    case 24:
        return QStringLiteral("RT_MANIFEST");
    default:
        return QStringLiteral("#%1").arg(id);
    }
}

QString formatLangId(quint32 id)
{
    return QStringLiteral("0x") + QString::number(id, 16).toUpper().rightJustified(4, u'0');
}

QString debugTypeName(quint32 type)
{
    switch (type)
    {
    case 0:
        return QStringLiteral("Unknown");
    case 1:
        return QStringLiteral("Coff");
    case 2:
        return QStringLiteral("CodeView");
    case 3:
        return QStringLiteral("Fpo");
    case 4:
        return QStringLiteral("Misc");
    case 5:
        return QStringLiteral("Exception");
    case 6:
        return QStringLiteral("Fixup");
    case 7:
        return QStringLiteral("OmapToSrc");
    case 8:
        return QStringLiteral("OmapFromSrc");
    case 9:
        return QStringLiteral("Borland");
    case 10:
        return QStringLiteral("Reserved10");
    case 11:
        return QStringLiteral("CLSID");
    case 12:
        return QStringLiteral("VCFeature");
    case 13:
        return QStringLiteral("Pogo");
    case 14:
        return QStringLiteral("ILTCG");
    case 15:
        return QStringLiteral("MPX");
    case 16:
        return QStringLiteral("Repro");
    default:
        return {};
    }
}

QString dataDirectoryName(quint32 index)
{
    static constexpr std::array<const char*, 16> kNames{
        "Export",       "Import",    "Resource",        "Exception",   "Security",       "Base Relocation",
        "Debug",        "Architecture", "Global Ptr",   "TLS",         "Load Config",    "Bound Import",
        "IAT",          "Delay Import", "CLR Runtime Header", "Reserved"};
    if (index >= kNames.size())
    {
        return QStringLiteral("#%1").arg(index);
    }
    return QString::fromLatin1(kNames[index]);
}

QByteArray readUpTo(QFile& file, qint64 amount)
{
    QByteArray result;
    while (result.size() < amount)
    {
        const qint64 chunk = std::min<qint64>(amount - result.size(), 16LL * 1024 * 1024);
        const QByteArray part = file.read(chunk);
        if (part.isEmpty())
        {
            break;
        }
        result += part;
    }
    return result;
}

struct CertStoreHolder
{
    HCERTSTORE handle = nullptr;
    CertStoreHolder() = default;
    CertStoreHolder(const CertStoreHolder&) = delete;
    CertStoreHolder& operator=(const CertStoreHolder&) = delete;
    ~CertStoreHolder()
    {
        if (handle != nullptr)
        {
            CertCloseStore(handle, 0);
        }
    }
};

struct CryptMsgHolder
{
    HCRYPTMSG handle = nullptr;
    CryptMsgHolder() = default;
    CryptMsgHolder(const CryptMsgHolder&) = delete;
    CryptMsgHolder& operator=(const CryptMsgHolder&) = delete;
    ~CryptMsgHolder()
    {
        if (handle != nullptr)
        {
            CryptMsgClose(handle);
        }
    }
};

struct CertContextHolder
{
    PCCERT_CONTEXT handle = nullptr;
    CertContextHolder() = default;
    CertContextHolder(const CertContextHolder&) = delete;
    CertContextHolder& operator=(const CertContextHolder&) = delete;
    ~CertContextHolder()
    {
        if (handle != nullptr)
        {
            CertFreeCertificateContext(handle);
        }
    }
};

QString certNameToString(CERT_NAME_BLOB blob)
{
    // CertNameToStrW(encoding, name, strType, buffer, chars): the second
    // call passes the buffer size (chars, including the NUL) by value and
    // returns the character count including that NUL.
    const DWORD encoding = X509_ASN_ENCODING | PKCS_7_ASN_ENCODING;
    const DWORD chars = CertNameToStrW(encoding, &blob, CERT_X500_NAME_STR, nullptr, 0);
    if (chars == 0)
    {
        return {};
    }
    std::vector<wchar_t> buffer(chars);
    const DWORD written = CertNameToStrW(encoding, &blob, CERT_X500_NAME_STR, buffer.data(), chars);
    if (written == 0)
    {
        return {};
    }
    const qsizetype length = static_cast<qsizetype>(written > 0 ? written - 1 : 0);
    return QString::fromWCharArray(buffer.data(), length);
}

QDateTime systemTimeToDateTime(const SYSTEMTIME& value)
{
    const QDateTime dateTime(QDate(value.wYear, value.wMonth, value.wDay),
                             QTime(value.wHour, value.wMinute, value.wSecond, value.wMilliseconds),
                             QTimeZone::UTC);
    return dateTime.isValid() ? dateTime : QDateTime();
}

// CERT_INFO validity fields are FILETIME values.
QDateTime fileTimeToDateTime(const FILETIME& value)
{
    SYSTEMTIME systemTime{};
    if (FileTimeToSystemTime(&value, &systemTime) == FALSE)
    {
        return {};
    }
    return systemTimeToDateTime(systemTime);
}

class PeContext
{
public:
    explicit PeContext(PeFileInfo& infoRef)
        : info(infoRef)
    {
    }

    PeContext(const PeContext&) = delete;
    PeContext& operator=(const PeContext&) = delete;

    PeFileInfo& info;
    QByteArray data; // First min(fileSize, cap) bytes of the file.
    QFile file;
    qint64 fileSize = 0;
    quint32 sizeOfHeaders = 0;
    std::array<DataDirectory, 16> directories{};

    void note(const QString& text)
    {
        if (info.notes.size() >= kMaxNotes || m_seenNotes.contains(text))
        {
            return;
        }
        m_seenNotes.insert(text);
        info.notes.append(text);
    }

    [[nodiscard]] bool contains(qint64 offset, qint64 length) const
    {
        return ByteView(data).contains(offset, length);
    }

    [[nodiscard]] std::optional<quint16> u16(qint64 offset) const
    {
        return ByteView(data).u16(offset);
    }

    [[nodiscard]] std::optional<quint32> u32(qint64 offset) const
    {
        return ByteView(data).u32(offset);
    }

    [[nodiscard]] std::optional<quint64> u64(qint64 offset) const
    {
        return ByteView(data).u64(offset);
    }

    // Bytes at a file offset: served from the in-memory buffer when present,
    // otherwise seek-read from disk (used for the certificate table and
    // CodeView data of files larger than the in-memory head).
    [[nodiscard]] QByteArray readRange(qint64 offset, qint64 length) const
    {
        if (offset < 0 || length <= 0)
        {
            return {};
        }
        const ByteView view(data);
        if (view.contains(offset, length))
        {
            return view.bytes(offset, length);
        }
        if (offset >= fileSize)
        {
            return {};
        }
        const qint64 wanted = std::min<qint64>(std::min(length, fileSize - offset), kMaxSeekReadBytes);
        if (!file.isOpen())
        {
            return {};
        }
        // QFile is mutable state here; seeking does not affect the buffer.
        auto& mutableFile = const_cast<QFile&>(file);
        if (!mutableFile.seek(offset))
        {
            return {};
        }
        return readUpTo(mutableFile, wanted);
    }

    [[nodiscard]] std::optional<qint64> rvaToOffset(quint32 rva) const
    {
        const ByteView view(data);
        if (sizeOfHeaders != 0 && rva < sizeOfHeaders)
        {
            if (view.contains(rva, 1))
            {
                return static_cast<qint64>(rva);
            }
            return std::nullopt;
        }
        for (const PeSectionInfo& section : info.sections)
        {
            if (rva < section.virtualAddress)
            {
                continue;
            }
            const quint64 delta = static_cast<quint64>(rva) - section.virtualAddress;
            const quint64 span = std::max<quint64>(section.virtualSize, section.rawSize);
            if (delta >= span)
            {
                continue;
            }
            const quint64 offset = static_cast<quint64>(section.rawPtr) + delta;
            if (offset < static_cast<quint64>(view.size()))
            {
                return static_cast<qint64>(offset);
            }
            return std::nullopt;
        }
        // Header fallback: an RVA below the first section maps 1:1 to a
        // file offset (covers a missing/zero SizeOfHeaders).
        quint64 firstSectionVa = 0xFFFFFFFFULL;
        for (const PeSectionInfo& section : info.sections)
        {
            firstSectionVa = std::min<quint64>(firstSectionVa, section.virtualAddress);
        }
        if (info.sections.isEmpty())
        {
            firstSectionVa = info.sizeOfImage != 0 ? info.sizeOfImage : static_cast<quint64>(view.size());
        }
        if (static_cast<quint64>(rva) < firstSectionVa && view.contains(rva, 1))
        {
            return static_cast<qint64>(rva);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<quint32> vaToRva(quint64 va) const
    {
        if (info.imageBase != 0 && va >= info.imageBase)
        {
            const quint64 rva = va - info.imageBase;
            if (rva <= 0xFFFFFFFFULL)
            {
                return static_cast<quint32>(rva);
            }
            return std::nullopt;
        }
        if (va <= 0xFFFFFFFFULL)
        {
            return static_cast<quint32>(va);
        }
        return std::nullopt;
    }

    [[nodiscard]] std::optional<qint64> vaToOffset(quint64 va) const
    {
        const std::optional<quint32> rva = vaToRva(va);
        if (!rva)
        {
            return std::nullopt;
        }
        return rvaToOffset(*rva);
    }

private:
    QSet<QString> m_seenNotes;
};

void parseImportThunks(PeContext& ctx, PeImportDll& dll, quint32 thunkRva, const QString& label)
{
    const ByteView view(ctx.data);
    const std::optional<qint64> thunkOffset = ctx.rvaToOffset(thunkRva);
    if (!thunkOffset)
    {
        ctx.note(QStringLiteral("%1 thunk table of %2 is unreadable (RVA %3).")
                     .arg(label, dll.name, hexText(thunkRva, 8)));
        return;
    }
    const bool is64 = ctx.info.is64;
    const quint64 ordinalFlag = is64 ? (1ULL << 63) : (1ULL << 31);
    for (int slot = 0; slot < kMaxImportFunctionsPerDll; ++slot)
    {
        const qint64 entryOffset = *thunkOffset + static_cast<qint64>(slot) * (is64 ? 8 : 4);
        quint64 entry = 0;
        if (is64)
        {
            const std::optional<quint64> value = ctx.u64(entryOffset);
            if (!value)
            {
                ctx.note(QStringLiteral("%1 thunk table of %2 is truncated.").arg(label, dll.name));
                return;
            }
            entry = *value;
        }
        else
        {
            const std::optional<quint32> value = ctx.u32(entryOffset);
            if (!value)
            {
                ctx.note(QStringLiteral("%1 thunk table of %2 is truncated.").arg(label, dll.name));
                return;
            }
            entry = *value;
        }
        if (entry == 0)
        {
            return;
        }
        PeImportFunction function;
        function.address = entry;
        if ((entry & ordinalFlag) != 0)
        {
            function.byOrdinal = true;
            function.ordinal = static_cast<quint32>(entry & 0xFFFFULL);
        }
        else
        {
            const auto hintRva = static_cast<quint32>(entry & 0x7FFFFFFFULL);
            const std::optional<qint64> hintOffset = ctx.rvaToOffset(hintRva);
            if (!hintOffset)
            {
                ctx.note(QStringLiteral("%1 hint/name RVA %2 of %3 is unreadable.")
                             .arg(label, hexText(hintRva, 8), dll.name));
            }
            else
            {
                function.hint = ctx.u16(*hintOffset).value_or(0);
                function.name = view.asciiZ(*hintOffset + 2, kMaxAsciiLength);
            }
        }
        dll.functions.append(std::move(function));
    }
    ctx.note(QStringLiteral("%1 function list of %2 exceeds %3 entries and was truncated.")
                 .arg(label, dll.name)
                 .arg(kMaxImportFunctionsPerDll));
}

void parseNormalImports(PeContext& ctx, const DataDirectory& dir)
{
    const ByteView view(ctx.data);
    const QString label = QStringLiteral("Import");
    const std::optional<qint64> base = ctx.rvaToOffset(dir.rva);
    if (!base)
    {
        ctx.note(QStringLiteral("Import directory RVA %1 lies outside the file.").arg(hexText(dir.rva, 8)));
        return;
    }
    bool terminated = false;
    for (int index = 0; index < kMaxImportDlls; ++index)
    {
        const qint64 descriptor = *base + static_cast<qint64>(index) * 20;
        const std::optional<quint32> originalThunk = ctx.u32(descriptor);
        const std::optional<quint32> nameRva = ctx.u32(descriptor + 12);
        const std::optional<quint32> firstThunk = ctx.u32(descriptor + 16);
        if (!originalThunk || !nameRva || !firstThunk)
        {
            ctx.note(QStringLiteral("Import descriptor table is truncated."));
            break;
        }
        if (*nameRva == 0)
        {
            terminated = true;
            break;
        }
        PeImportDll dll;
        const std::optional<qint64> nameOffset = ctx.rvaToOffset(*nameRva);
        dll.name = nameOffset ? view.asciiZ(*nameOffset, kMaxAsciiLength) : QString();
        if (dll.name.isEmpty())
        {
            dll.name = QStringLiteral("DLL #%1").arg(index + 1);
            ctx.note(QStringLiteral("Import DLL name RVA %1 is unreadable.").arg(hexText(*nameRva, 8)));
        }
        const quint32 thunkRva = *originalThunk != 0 ? *originalThunk : *firstThunk;
        parseImportThunks(ctx, dll, thunkRva, label);
        ctx.info.imports.append(std::move(dll));
    }
    if (!terminated)
    {
        ctx.note(QStringLiteral(
            "Import table ended without a null descriptor (file may be truncated or patched)."));
    }
}

void parseDelayImports(PeContext& ctx, const DataDirectory& dir)
{
    const ByteView view(ctx.data);
    const QString label = QStringLiteral("Delay-load import");
    const std::optional<qint64> base = ctx.rvaToOffset(dir.rva);
    if (!base)
    {
        ctx.note(QStringLiteral("Delay-load import directory RVA %1 lies outside the file.")
                     .arg(hexText(dir.rva, 8)));
        return;
    }
    const auto asRva = [&ctx](quint32 attributes, quint32 raw) -> quint32 {
        // Attribute bit 0 (RVA valid): values are RVAs; otherwise VAs.
        if ((attributes & 1u) == 0)
        {
            if (const std::optional<quint32> converted = ctx.vaToRva(raw))
            {
                return *converted;
            }
        }
        return raw;
    };
    bool terminated = false;
    for (int index = 0; index < kMaxImportDlls; ++index)
    {
        const qint64 descriptor = *base + static_cast<qint64>(index) * 32;
        std::array<std::optional<quint32>, 8> fields;
        bool complete = true;
        for (int field = 0; field < 8; ++field)
        {
            fields[static_cast<std::size_t>(field)] = ctx.u32(descriptor + field * 4);
            if (!fields[static_cast<std::size_t>(field)])
            {
                complete = false;
            }
        }
        if (!complete)
        {
            ctx.note(QStringLiteral("Delay-load import descriptor table is truncated."));
            break;
        }
        const quint32 attributes = *fields[0];
        if (*fields[1] == 0)
        {
            terminated = true;
            break;
        }
        const quint32 nameRva = asRva(attributes, *fields[1]);
        const quint32 handleRva = asRva(attributes, *fields[2]);
        const quint32 iatRva = asRva(attributes, *fields[3]);
        const quint32 intRva = asRva(attributes, *fields[4]);
        const quint32 boundIatRva = asRva(attributes, *fields[5]);
        const quint32 unloadIatRva = asRva(attributes, *fields[6]);
        PeImportDll dll;
        dll.delayLoaded = true;
        const std::optional<qint64> nameOffset = ctx.rvaToOffset(nameRva);
        dll.name = nameOffset ? view.asciiZ(*nameOffset, kMaxAsciiLength) : QString();
        if (dll.name.isEmpty())
        {
            dll.name = QStringLiteral("DLL #%1").arg(index + 1);
            ctx.note(QStringLiteral("Delay-load import DLL name RVA %1 is unreadable.")
                         .arg(hexText(nameRva, 8)));
        }
        const quint32 thunkRva = intRva != 0 ? intRva : iatRva;
        parseImportThunks(ctx, dll, thunkRva, label);
        PeDelayLoadDll delay;
        delay.name = dll.name;
        delay.attributes = attributes;
        delay.handleRva = handleRva;
        delay.importAddressTableRva = iatRva;
        delay.importNameTableRva = intRva;
        delay.boundImportAddressTableRva = boundIatRva;
        delay.unloadInformationTableRva = unloadIatRva;
        delay.functions = dll.functions;
        ctx.info.delayLoadImports.append(std::move(delay));
        ctx.info.imports.append(std::move(dll));
    }
    if (!terminated)
    {
        ctx.note(QStringLiteral(
            "Delay-load import table ended without a null descriptor (file may be truncated or patched)."));
    }
}

void parseExports(PeContext& ctx, const DataDirectory& dir)
{
    const ByteView view(ctx.data);
    const std::optional<qint64> base = ctx.rvaToOffset(dir.rva);
    if (!base)
    {
        ctx.note(QStringLiteral("Export directory RVA %1 lies outside the file.").arg(hexText(dir.rva, 8)));
        return;
    }
    if (!ctx.contains(*base, 40))
    {
        ctx.note(QStringLiteral("Export directory is truncated."));
        return;
    }
    const quint32 ordinalBase = ctx.u32(*base + 16).value_or(0);
    quint32 functionCount = ctx.u32(*base + 20).value_or(0);
    quint32 nameCount = ctx.u32(*base + 24).value_or(0);
    const quint32 addressOfFunctions = ctx.u32(*base + 28).value_or(0);
    const quint32 addressOfNames = ctx.u32(*base + 32).value_or(0);
    const quint32 addressOfOrdinals = ctx.u32(*base + 36).value_or(0);

    if (functionCount > kMaxExportFunctions)
    {
        ctx.note(QStringLiteral("Export function count %1 exceeds the %2 entry cap and was truncated.")
                     .arg(functionCount)
                     .arg(kMaxExportFunctions));
        functionCount = kMaxExportFunctions;
    }
    if (nameCount > kMaxExportNames)
    {
        ctx.note(QStringLiteral("Export name count %1 exceeds the %2 entry cap and was truncated.")
                     .arg(nameCount)
                     .arg(kMaxExportNames));
        nameCount = kMaxExportNames;
    }
    ctx.info.exportOrdinalBase = ordinalBase;
    const quint32 exportNameRva = ctx.u32(*base + 12).value_or(0);
    if (exportNameRva != 0)
    {
        const std::optional<qint64> exportNameOffset = ctx.rvaToOffset(exportNameRva);
        if (exportNameOffset)
        {
            ctx.info.exportName = view.asciiZ(*exportNameOffset, kMaxAsciiLength);
        }
        else
        {
            ctx.note(QStringLiteral("Export directory name RVA %1 is unreadable.").arg(hexText(exportNameRva, 8)));
        }
    }
    if (functionCount == 0)
    {
        return;
    }

    const std::optional<qint64> functionsOffset = ctx.rvaToOffset(addressOfFunctions);
    if (!functionsOffset)
    {
        ctx.note(QStringLiteral("Export address table RVA %1 lies outside the file.")
                     .arg(hexText(addressOfFunctions, 8)));
        return;
    }

    QList<PeExportFunction> exports;
    const quint64 exportEnd = static_cast<quint64>(dir.rva) + dir.size;
    for (quint32 index = 0; index < functionCount; ++index)
    {
        const std::optional<quint32> rva = ctx.u32(*functionsOffset + static_cast<qint64>(index) * 4);
        if (!rva)
        {
            ctx.note(QStringLiteral("Export address table is truncated after %1 function(s).").arg(index));
            break;
        }
        PeExportFunction function;
        function.ordinal = ordinalBase + index;
        function.rva = *rva;
        if (dir.size != 0 && *rva >= dir.rva && static_cast<quint64>(*rva) < exportEnd)
        {
            const std::optional<qint64> forwarderOffset = ctx.rvaToOffset(*rva);
            if (forwarderOffset)
            {
                function.forwarder = view.asciiZ(*forwarderOffset, kMaxAsciiLength);
            }
            else
            {
                ctx.note(QStringLiteral("Export forwarder string RVA %1 is unreadable.").arg(hexText(*rva, 8)));
            }
        }
        exports.append(std::move(function));
    }

    if (nameCount != 0 && !exports.isEmpty())
    {
        const std::optional<qint64> namesOffset = ctx.rvaToOffset(addressOfNames);
        const std::optional<qint64> ordinalsOffset = ctx.rvaToOffset(addressOfOrdinals);
        if (!namesOffset || !ordinalsOffset)
        {
            ctx.note(QStringLiteral("Export name/ordinal tables lie outside the file; names are unavailable."));
        }
        else
        {
            for (quint32 index = 0; index < nameCount; ++index)
            {
                const std::optional<quint32> nameRva = ctx.u32(*namesOffset + static_cast<qint64>(index) * 4);
                const std::optional<quint16> ordinalIndex =
                    ctx.u16(*ordinalsOffset + static_cast<qint64>(index) * 2);
                if (!nameRva || !ordinalIndex)
                {
                    ctx.note(QStringLiteral("Export name table is truncated after %1 name(s).").arg(index));
                    break;
                }
                const std::optional<qint64> nameOffset = ctx.rvaToOffset(*nameRva);
                if (!nameOffset)
                {
                    ctx.note(QStringLiteral("Export name RVA %1 is unreadable.").arg(hexText(*nameRva, 8)));
                    continue;
                }
                if (static_cast<qsizetype>(*ordinalIndex) < exports.size()
                    && exports[static_cast<qsizetype>(*ordinalIndex)].name.isEmpty())
                {
                    exports[static_cast<qsizetype>(*ordinalIndex)].name =
                        view.asciiZ(*nameOffset, kMaxAsciiLength);
                }
            }
        }
    }

    for (PeExportFunction& function : exports)
    {
        ctx.info.exports.append(std::move(function));
    }
}

void parseTls(PeContext& ctx, const DataDirectory& dir)
{
    ctx.info.tls.present = true;
    const std::optional<qint64> base = ctx.rvaToOffset(dir.rva);
    if (!base)
    {
        ctx.note(QStringLiteral("TLS directory RVA %1 lies outside the file.").arg(hexText(dir.rva, 8)));
        return;
    }
    const qint64 headerSize = ctx.info.is64 ? 40 : 24;
    if (!ctx.contains(*base, headerSize))
    {
        ctx.note(QStringLiteral("TLS directory is truncated."));
        return;
    }
    quint64 callbacksVa = 0;
    if (ctx.info.is64)
    {
        // StartAddressOfRawData, EndAddressOfRawData, AddressOfIndex,
        // AddressOfCallBacks (QWORDs), then two DWORDs.
        callbacksVa = ctx.u64(*base + 24).value_or(0);
    }
    else
    {
        // Six DWORDs: StartAddressOfRawData, EndAddressOfRawData,
        // AddressOfIndex, AddressOfCallBacks, SizeOfZeroFill, Characteristics.
        callbacksVa = ctx.u32(*base + 12).value_or(0);
    }
    ctx.info.tls.startCallbacks = callbacksVa;
    if (callbacksVa == 0)
    {
        return;
    }
    const qint64 pointerSize = ctx.info.is64 ? 8 : 4;
    const std::optional<qint64> arrayOffset = ctx.vaToOffset(callbacksVa);
    if (!arrayOffset)
    {
        ctx.note(QStringLiteral("TLS callback array VA %1 cannot be mapped to a file offset.")
                     .arg(hexText(callbacksVa, 16)));
        return;
    }
    for (int index = 0; index < kMaxTlsCallbacks; ++index)
    {
        const qint64 entryOffset = *arrayOffset + static_cast<qint64>(index) * pointerSize;
        quint64 value = 0;
        bool readable = false;
        if (ctx.info.is64)
        {
            if (const std::optional<quint64> entry = ctx.u64(entryOffset))
            {
                value = *entry;
                readable = true;
            }
        }
        else if (const std::optional<quint32> entry = ctx.u32(entryOffset))
        {
            value = *entry;
            readable = true;
        }
        if (!readable)
        {
            ctx.note(QStringLiteral("TLS callback array is truncated after %1 callback(s).").arg(index));
            return;
        }
        if (value == 0)
        {
            ctx.info.tls.endCallbacks = callbacksVa + static_cast<quint64>(index) * static_cast<quint64>(pointerSize);
            return;
        }
        ctx.info.tls.callbackAddresses.append(value);
    }
    ctx.note(QStringLiteral("TLS callback array exceeds %1 entries and was truncated.").arg(kMaxTlsCallbacks));
}

void parseRelocations(PeContext& ctx, const DataDirectory& dir)
{
    ctx.info.relocations.present = true;
    const std::optional<qint64> base = ctx.rvaToOffset(dir.rva);
    if (!base)
    {
        ctx.note(QStringLiteral("Base relocation directory RVA %1 lies outside the file.")
                     .arg(hexText(dir.rva, 8)));
        return;
    }
    QSet<quint32> seenPages;
    bool pageCapNoted = false;
    qint64 consumed = 0;
    const qint64 totalSize = dir.size;
    while (consumed + 8 <= totalSize)
    {
        const qint64 blockOffset = *base + consumed;
        const std::optional<quint32> pageRva = ctx.u32(blockOffset);
        const std::optional<quint32> blockSize = ctx.u32(blockOffset + 4);
        if (!pageRva || !blockSize)
        {
            ctx.note(QStringLiteral("Base relocation block header is truncated."));
            break;
        }
        if (*pageRva == 0 && *blockSize == 0)
        {
            break;
        }
        if (*blockSize < 8 || (*blockSize % 2u) != 0)
        {
            ctx.note(QStringLiteral("Base relocation block at RVA %1 has an invalid size %2.")
                         .arg(hexText(static_cast<quint64>(dir.rva) + static_cast<quint64>(consumed), 8))
                         .arg(*blockSize));
            break;
        }
        if (consumed + *blockSize > totalSize)
        {
            ctx.note(QStringLiteral("Base relocation block at RVA %1 extends past the relocation directory.")
                         .arg(hexText(static_cast<quint64>(dir.rva) + static_cast<quint64>(consumed), 8)));
            break;
        }
        ctx.info.relocations.entryCount += (*blockSize - 8u) / 2u;
        if (!seenPages.contains(*pageRva))
        {
            seenPages.insert(*pageRva);
            if (ctx.info.relocations.pageRvas.size() < kMaxRelocationPagesStored)
            {
                ctx.info.relocations.pageRvas.append(*pageRva);
            }
            else if (!pageCapNoted)
            {
                pageCapNoted = true;
                ctx.note(QStringLiteral("Base relocation page list exceeds %1 pages; further pages are not stored.")
                             .arg(kMaxRelocationPagesStored));
            }
        }
        consumed += *blockSize;
    }
}

void parseDebug(PeContext& ctx, const DataDirectory& dir)
{
    const std::optional<qint64> base = ctx.rvaToOffset(dir.rva);
    if (!base)
    {
        ctx.note(QStringLiteral("Debug directory RVA %1 lies outside the file.").arg(hexText(dir.rva, 8)));
        return;
    }
    quint32 count = dir.size / 28u;
    if (count > kMaxDebugEntries)
    {
        ctx.note(QStringLiteral("Debug entry count %1 exceeds the %2 entry cap and was truncated.")
                     .arg(count)
                     .arg(kMaxDebugEntries));
        count = kMaxDebugEntries;
    }
    for (quint32 index = 0; index < count; ++index)
    {
        const qint64 entryOffset = *base + static_cast<qint64>(index) * 28;
        if (!ctx.contains(entryOffset, 28))
        {
            ctx.note(QStringLiteral("Debug directory is truncated after %1 entries.").arg(index));
            break;
        }
        PeDebugEntry entry;
        entry.type = ctx.u32(entryOffset + 12).value_or(0);
        entry.typeName = debugTypeName(entry.type);
        entry.sizeOfData = ctx.u32(entryOffset + 16).value_or(0);
        entry.addressOfRawData = ctx.u32(entryOffset + 20).value_or(0);
        entry.pointerToRawData = ctx.u32(entryOffset + 24).value_or(0);
        const quint32 pointerToRawData = entry.pointerToRawData;
        if (entry.type == 2 && entry.sizeOfData != 0)
        {
            const qint64 wanted = static_cast<qint64>(
                std::min<quint64>(entry.sizeOfData, static_cast<quint64>(kMaxCodeViewBytes)));
            const QByteArray raw = ctx.readRange(pointerToRawData, wanted);
            if (raw.size() < 24)
            {
                ctx.note(QStringLiteral("CodeView debug entry %1 is truncated or unreadable.").arg(index));
            }
            else if (raw.left(4) != QByteArrayLiteral("RSDS"))
            {
                ctx.note(QStringLiteral(
                    "CodeView debug entry %1 does not use the RSDS signature (other formats are not parsed).")
                             .arg(index));
            }
            else
            {
                entry.codeViewGuid = formatGuid(raw, 4);
                entry.codeViewAge = le32At(raw, 20).value_or(0);
                const qsizetype pathLength = raw.indexOf('\0', 24);
                const QByteArray pathBytes = pathLength >= 0
                    ? raw.mid(24, pathLength - 24)
                    : raw.mid(24);
                entry.codeViewPdbPath = QString::fromLatin1(pathBytes);
            }
        }
        ctx.info.debugEntries.append(std::move(entry));
    }
}

void parseResources(PeContext& ctx, const DataDirectory& dir)
{
    const std::optional<qint64> baseOffset = ctx.rvaToOffset(dir.rva);
    if (!baseOffset)
    {
        ctx.note(QStringLiteral("Resource directory RVA %1 lies outside the file.").arg(hexText(dir.rva, 8)));
        return;
    }
    const qint64 base = *baseOffset;
    QSet<qint64> visitedDirectories;

    const auto readDirectoryString = [&](quint32 relativeOffset) -> QString {
        const qint64 offset = base + relativeOffset;
        const std::optional<quint16> length = ctx.u16(offset);
        if (!length)
        {
            ctx.note(QStringLiteral("Resource directory string is truncated."));
            return {};
        }
        quint32 charCount = *length;
        bool oversized = false;
        if (charCount > 4096u)
        {
            charCount = 4096;
            oversized = true;
        }
        QString text;
        for (quint32 index = 0; index < charCount; ++index)
        {
            const std::optional<quint16> unit = ctx.u16(offset + 2 + static_cast<qint64>(index) * 2);
            if (!unit)
            {
                oversized = true;
                break;
            }
            text += QChar(static_cast<char16_t>(*unit));
        }
        if (oversized)
        {
            ctx.note(QStringLiteral("Resource directory string is truncated or oversized."));
        }
        return text;
    };

    std::function<void(qint64, int, std::array<QString, 3>)> walk;
    walk = [&](qint64 relativeOffset, int level, std::array<QString, 3> labels) {
        if (ctx.info.resources.size() >= kMaxResourceEntries)
        {
            ctx.note(QStringLiteral("Resource entry count exceeds %1 and was truncated.")
                         .arg(kMaxResourceEntries));
            return;
        }
        if (level > 8)
        {
            ctx.note(QStringLiteral("Resource directory nesting is too deep."));
            return;
        }
        if (visitedDirectories.contains(relativeOffset))
        {
            ctx.note(QStringLiteral("Resource directory contains a cycle and was not followed again."));
            return;
        }
        if (visitedDirectories.size() >= kMaxResourceDirectories)
        {
            ctx.note(QStringLiteral("Resource directory count exceeds %1 and was truncated.")
                         .arg(kMaxResourceDirectories));
            return;
        }
        visitedDirectories.insert(relativeOffset);
        const qint64 directoryOffset = base + relativeOffset;
        if (!ctx.contains(directoryOffset, 16))
        {
            ctx.note(QStringLiteral("Resource directory is truncated."));
            return;
        }
        const quint32 namedCount = ctx.u16(directoryOffset + 12).value_or(0);
        const quint32 idCount = ctx.u16(directoryOffset + 14).value_or(0);
        const quint32 total = namedCount + idCount;
        for (quint32 index = 0; index < total; ++index)
        {
            if (ctx.info.resources.size() >= kMaxResourceEntries)
            {
                ctx.note(QStringLiteral("Resource entry count exceeds %1 and was truncated.")
                             .arg(kMaxResourceEntries));
                return;
            }
            const qint64 entryOffset = directoryOffset + 16 + static_cast<qint64>(index) * 8;
            if (!ctx.contains(entryOffset, 8))
            {
                ctx.note(QStringLiteral("Resource directory entries are truncated."));
                return;
            }
            const quint32 nameField = ctx.u32(entryOffset).value_or(0);
            const quint32 dataField = ctx.u32(entryOffset + 4).value_or(0);
            const bool named = (nameField & 0x80000000u) != 0;
            const quint32 nameId = nameField & 0x7FFFFFFFu;
            const QString namedText = named ? readDirectoryString(nameId) : QString();

            QString label;
            if (level == 0)
            {
                label = named ? namedText : resourceTypeName(nameId);
            }
            else if (level == 1)
            {
                label = named ? namedText : QStringLiteral("#%1").arg(nameId);
            }
            else if (level == 2)
            {
                label = named ? namedText : formatLangId(nameId);
            }
            else
            {
                label = named ? namedText : QStringLiteral("#%1").arg(nameId);
            }

            std::array<QString, 3> nextLabels = labels;
            if (level >= 0 && level < 3)
            {
                nextLabels[static_cast<std::size_t>(level)] = label;
            }

            if ((dataField & 0x80000000u) != 0)
            {
                walk(static_cast<qint64>(dataField & 0x7FFFFFFFu), level + 1, nextLabels);
            }
            else
            {
                const qint64 dataEntryOffset = base + static_cast<qint64>(dataField & 0x7FFFFFFFu);
                if (!ctx.contains(dataEntryOffset, 16))
                {
                    ctx.note(QStringLiteral("Resource data entry is truncated."));
                    continue;
                }
                PeResourceEntry entry;
                entry.type = nextLabels[0];
                entry.name = nextLabels[1];
                entry.language = nextLabels[2];
                entry.rva = ctx.u32(dataEntryOffset).value_or(0);
                entry.size = ctx.u32(dataEntryOffset + 4).value_or(0);
                entry.codePage = ctx.u32(dataEntryOffset + 8).value_or(0);
                if (const std::optional<qint64> dataOffset = ctx.rvaToOffset(entry.rva);
                    dataOffset && *dataOffset >= 0 && *dataOffset <= 0xFFFFFFFFLL)
                {
                    entry.offsetToData = static_cast<quint32>(*dataOffset);
                }
                ctx.info.resources.append(std::move(entry));
            }
        }
    };
    walk(0, 0, std::array<QString, 3>{});

    if (ctx.info.resources.size() >= kMaxResourceEntries)
    {
        ctx.note(QStringLiteral("Resource entry count exceeds %1 and was truncated.")
                     .arg(kMaxResourceEntries));
    }
}

void parseBoundImports(PeContext& ctx, const DataDirectory& dir)
{
    const ByteView view(ctx.data);
    const std::optional<qint64> base = ctx.rvaToOffset(dir.rva);
    if (!base)
    {
        ctx.note(QStringLiteral("Bound import directory RVA %1 lies outside the file.").arg(hexText(dir.rva, 8)));
        return;
    }
    const qint64 totalSize = dir.size;
    bool terminated = false;
    bool truncated = false;
    qint64 relative = 0;
    for (int index = 0; index < kMaxBoundImportDlls; ++index)
    {
        if (relative + 8 > totalSize)
        {
            truncated = true;
            break;
        }
        const qint64 descriptor = *base + relative;
        if (!ctx.contains(descriptor, 8))
        {
            truncated = true;
            break;
        }
        const quint32 timeDateStamp = ctx.u32(descriptor).value_or(0);
        const quint16 offsetModuleName = ctx.u16(descriptor + 4).value_or(0);
        const quint16 forwarderCount = ctx.u16(descriptor + 6).value_or(0);
        if (timeDateStamp == 0 && offsetModuleName == 0 && forwarderCount == 0)
        {
            terminated = true;
            break;
        }
        PeBoundImportDll dll;
        dll.timeDateStamp = timeDateStamp;
        // OffsetModuleName is relative to the start of the bound import
        // directory, not to this descriptor and not an RVA by itself.
        const qint64 nameOffset = *base + offsetModuleName;
        if (ctx.contains(nameOffset, 1))
        {
            dll.name = view.asciiZ(nameOffset, kMaxAsciiLength);
        }
        if (dll.name.isEmpty())
        {
            dll.name = QStringLiteral("DLL #%1").arg(index + 1);
            ctx.note(QStringLiteral("Bound import DLL name offset %1 is unreadable.").arg(offsetModuleName));
        }
        quint32 symbolCount = forwarderCount;
        if (symbolCount > kMaxBoundForwardersPerDll)
        {
            ctx.note(QStringLiteral("Bound import forwarder count %1 for %2 exceeds the %3 entry cap.")
                         .arg(forwarderCount)
                         .arg(dll.name)
                         .arg(kMaxBoundForwardersPerDll));
            symbolCount = kMaxBoundForwardersPerDll;
        }
        bool forwardersTruncated = false;
        for (quint32 symbolIndex = 0; symbolIndex < symbolCount; ++symbolIndex)
        {
            const qint64 forwarderRelative = relative + 8 + static_cast<qint64>(symbolIndex) * 8;
            const qint64 forwarderOffset = *base + forwarderRelative;
            if (forwarderRelative + 8 > totalSize || !ctx.contains(forwarderOffset, 8))
            {
                ctx.note(QStringLiteral("Bound import forwarder references of %1 are truncated.").arg(dll.name));
                forwardersTruncated = true;
                break;
            }
            const quint16 forwarderNameOffset = ctx.u16(forwarderOffset + 4).value_or(0);
            PeBoundSymbol symbol;
            // IMAGE_BOUND_FORWARDER_REF carries no separate thunk RVA field;
            // its OffsetModuleName is likewise relative to the directory
            // start, so dir.rva + offset is the RVA of the forwarder name.
            symbol.thunkRva =
                static_cast<quint32>(static_cast<quint64>(dir.rva) + forwarderNameOffset);
            const qint64 forwarderNameAt = *base + forwarderNameOffset;
            if (ctx.contains(forwarderNameAt, 1))
            {
                symbol.name = view.asciiZ(forwarderNameAt, kMaxAsciiLength);
            }
            if (symbol.name.isEmpty())
            {
                ctx.note(QStringLiteral("Bound import forwarder name offset %1 of %2 is unreadable.")
                             .arg(forwarderNameOffset)
                             .arg(dll.name));
            }
            dll.symbols.append(std::move(symbol));
        }
        ctx.info.boundImports.append(std::move(dll));
        if (forwardersTruncated)
        {
            truncated = true;
            break;
        }
        relative += 8 + static_cast<qint64>(forwarderCount) * 8;
    }
    if (truncated)
    {
        ctx.note(QStringLiteral("Bound import directory is truncated."));
    }
    else if (!terminated)
    {
        ctx.note(QStringLiteral(
            "Bound import table ended without a null descriptor (file may be truncated or patched)."));
    }
}

qint64 alignUp4(qint64 value)
{
    return (value + 3) & ~3LL;
}

struct VersionHeaderInfo
{
    quint16 length = 0;
    quint16 valueLength = 0;
    quint16 type = 0;
    QString key;
    qint64 afterKey = 0;
};

bool readVersionHeader(const ByteView& view, qint64 offset, qint64 blockEnd, VersionHeaderInfo& header)
{
    if (offset < 0 || !view.contains(offset, 6) || offset + 6 > blockEnd)
    {
        return false;
    }
    header.length = view.u16(offset).value_or(0);
    header.valueLength = view.u16(offset + 2).value_or(0);
    header.type = view.u16(offset + 4).value_or(0);
    qint64 pos = offset + 6;
    QString key;
    bool terminated = false;
    while (pos + 2 <= blockEnd)
    {
        const std::optional<quint16> unit = view.u16(pos);
        if (!unit)
        {
            break;
        }
        pos += 2;
        if (*unit == 0)
        {
            terminated = true;
            break;
        }
        key += QChar(static_cast<char16_t>(*unit));
        if (key.size() > kMaxVersionKeyChars)
        {
            break;
        }
    }
    if (!terminated)
    {
        return false;
    }
    header.key = key;
    header.afterKey = pos;
    return true;
}

void forEachVersionChild(PeContext& ctx,
                         const ByteView& view,
                         qint64 start,
                         qint64 end,
                         const QString& label,
                         const std::function<void(qint64, qint64, const VersionHeaderInfo&)>& handler)
{
    qint64 pos = alignUp4(start);
    while (pos >= 0 && pos + 6 <= end)
    {
        VersionHeaderInfo header;
        if (!readVersionHeader(view, pos, end, header))
        {
            ctx.note(QStringLiteral("%1 child header is truncated or malformed.").arg(label));
            return;
        }
        if (header.length == 0)
        {
            ctx.note(QStringLiteral("%1 child has a zero length and was skipped.").arg(label));
            return;
        }
        const qint64 childEnd = pos + header.length;
        qint64 effectiveEnd = childEnd;
        if (childEnd > end)
        {
            ctx.note(QStringLiteral("%1 child extends past its parent block.").arg(label));
            effectiveEnd = end;
        }
        handler(pos, effectiveEnd, header);
        const qint64 next = alignUp4(childEnd);
        if (next <= pos)
        {
            return;
        }
        pos = next;
    }
}

void parseVersionStringTable(PeContext& ctx,
                             const ByteView& view,
                             qint64 start,
                             qint64 end,
                             const QString& language,
                             qsizetype& stringCount)
{
    forEachVersionChild(ctx, view, start, end, QStringLiteral("Version StringFileInfo"),
                        [&](qint64 childPos, qint64 childEnd, const VersionHeaderInfo& header) {
                            (void)childPos;
                            const qint64 valueStart = alignUp4(header.afterKey);
                            QString value;
                            bool truncated = false;
                            if (header.type == 1)
                            {
                                for (quint32 unitIndex = 0; unitIndex < header.valueLength; ++unitIndex)
                                {
                                    const qint64 unitOffset = valueStart + static_cast<qint64>(unitIndex) * 2;
                                    if (unitOffset + 2 > childEnd)
                                    {
                                        truncated = true;
                                        break;
                                    }
                                    const std::optional<quint16> unit = view.u16(unitOffset);
                                    if (!unit)
                                    {
                                        truncated = true;
                                        break;
                                    }
                                    value += QChar(static_cast<char16_t>(*unit));
                                }
                            }
                            else if (header.type == 0)
                            {
                                for (quint32 byteIndex = 0; byteIndex < header.valueLength; ++byteIndex)
                                {
                                    const qint64 byteOffset = valueStart + byteIndex;
                                    if (byteOffset >= childEnd)
                                    {
                                        truncated = true;
                                        break;
                                    }
                                    const std::optional<quint8> byte = view.u8(byteOffset);
                                    if (!byte)
                                    {
                                        truncated = true;
                                        break;
                                    }
                                    value += QChar(static_cast<char16_t>(*byte));
                                }
                            }
                            else
                            {
                                ctx.note(QStringLiteral("Version string '%1' has unsupported type %2.")
                                             .arg(header.key)
                                             .arg(header.type));
                                return;
                            }
                            if (truncated)
                            {
                                ctx.note(QStringLiteral("Version string '%1' value is truncated.").arg(header.key));
                            }
                            const qsizetype nulIndex = value.indexOf(QChar(u'\0'));
                            if (nulIndex >= 0)
                            {
                                value.truncate(nulIndex);
                            }
                            if (header.key.isEmpty())
                            {
                                return;
                            }
                            if (stringCount >= kMaxVersionStrings)
                            {
                                ctx.note(QStringLiteral("Version string count exceeds %1 and was truncated.")
                                             .arg(kMaxVersionStrings));
                                return;
                            }
                            ctx.info.versionInfo.strings[language][header.key] = value;
                            ++stringCount;
                        });
}

bool parseVersionData(PeContext& ctx, const QByteArray& data)
{
    const ByteView view(data);
    VersionHeaderInfo root;
    if (!readVersionHeader(view, 0, view.size(), root))
    {
        ctx.note(QStringLiteral("Version resource is truncated or malformed (no VS_VERSION_INFO key)."));
        return false;
    }
    if (root.key != QStringLiteral("VS_VERSION_INFO"))
    {
        ctx.note(QStringLiteral("Version resource key '%1' is not VS_VERSION_INFO.").arg(root.key));
        return false;
    }
    const qint64 rootLength = root.length != 0 ? root.length : view.size();
    const qint64 rootEnd = std::min<qint64>(rootLength, view.size());
    if (rootLength > view.size())
    {
        ctx.note(QStringLiteral("Version resource is truncated (declared length exceeds the available data)."));
    }
    const qint64 fixedOffset = alignUp4(root.afterKey);
    constexpr qint64 kFixedFileInfoSize = 52;
    if (fixedOffset < 0 || fixedOffset + kFixedFileInfoSize > rootEnd || !view.contains(fixedOffset, kFixedFileInfoSize))
    {
        ctx.note(QStringLiteral("Version resource VS_FIXEDFILEINFO block is truncated."));
        return false;
    }
    const quint32 signature = view.u32(fixedOffset).value_or(0);
    if (signature != 0xFEEF04BDu)
    {
        ctx.note(QStringLiteral("Version resource VS_FIXEDFILEINFO signature %1 is unexpected.")
                     .arg(hexText(signature, 8)));
        return false;
    }
    PeVersionInfo& version = ctx.info.versionInfo;
    version.fileVersionMS = view.u32(fixedOffset + 8).value_or(0);
    version.fileVersionLS = view.u32(fixedOffset + 12).value_or(0);
    version.productVersionMS = view.u32(fixedOffset + 16).value_or(0);
    version.productVersionLS = view.u32(fixedOffset + 20).value_or(0);
    version.fileFlags = view.u32(fixedOffset + 28).value_or(0);
    version.fileOS = view.u32(fixedOffset + 32).value_or(0);
    version.fileType = view.u32(fixedOffset + 36).value_or(0);
    version.fileSubtype = view.u32(fixedOffset + 40).value_or(0);
    version.fileDateMS = view.u32(fixedOffset + 44).value_or(0);
    version.fileDateLS = view.u32(fixedOffset + 48).value_or(0);
    version.present = true;

    const qint64 valueBytes = root.valueLength >= kFixedFileInfoSize ? root.valueLength : kFixedFileInfoSize;
    const qint64 childrenStart = alignUp4(fixedOffset + valueBytes);
    qsizetype stringCount = 0;
    forEachVersionChild(ctx, view, childrenStart, rootEnd, QStringLiteral("Version info"),
                        [&](qint64 childPos, qint64 childEnd, const VersionHeaderInfo& header) {
                            (void)childPos;
                            const qint64 innerStart = alignUp4(header.afterKey);
                            if (header.key == QStringLiteral("StringFileInfo"))
                            {
                                forEachVersionChild(ctx, view, innerStart, childEnd,
                                                    QStringLiteral("Version StringFileInfo"),
                                                    [&](qint64 tablePos, qint64 tableEnd,
                                                        const VersionHeaderInfo& table) {
                                                        (void)tablePos;
                                                        parseVersionStringTable(ctx,
                                                                                view,
                                                                                alignUp4(table.afterKey),
                                                                                tableEnd,
                                                                                table.key,
                                                                                stringCount);
                                                    });
                            }
                            else if (header.key == QStringLiteral("VarFileInfo"))
                            {
                                forEachVersionChild(ctx, view, innerStart, childEnd,
                                                    QStringLiteral("Version VarFileInfo"),
                                                    [&](qint64 varPos, qint64 varEnd,
                                                        const VersionHeaderInfo& var) {
                                                        (void)varPos;
                                                        if (var.key != QStringLiteral("Translation")
                                                            || !ctx.info.versionInfo.translation.isEmpty())
                                                        {
                                                            return;
                                                        }
                                                        if (var.valueLength < 4)
                                                        {
                                                            return;
                                                        }
                                                        const qint64 valueAt = alignUp4(var.afterKey);
                                                        if (valueAt + 4 > varEnd)
                                                        {
                                                            ctx.note(QStringLiteral(
                                                                "Version Translation value is truncated."));
                                                            return;
                                                        }
                                                        const std::optional<quint32> translation =
                                                            view.u32(valueAt);
                                                        if (!translation)
                                                        {
                                                            return;
                                                        }
                                                        const quint32 languageId = *translation & 0xFFFFu;
                                                        const quint32 codePage = (*translation >> 16) & 0xFFFFu;
                                                        ctx.info.versionInfo.translation =
                                                            QStringLiteral("%1%2").arg(languageId, 4, 16, QLatin1Char('0'))
                                                                .arg(codePage, 4, 16, QLatin1Char('0'));
                                                    });
                            }
                        });
    return true;
}

void parseVersionInfo(PeContext& ctx)
{
    for (const PeResourceEntry& entry : ctx.info.resources)
    {
        if (entry.type != QStringLiteral("RT_VERSION") && entry.type != QStringLiteral("#16"))
        {
            continue;
        }
        if (entry.size == 0)
        {
            ctx.note(QStringLiteral("Version resource is empty."));
            continue;
        }
        const std::optional<qint64> dataOffset = ctx.rvaToOffset(entry.rva);
        if (!dataOffset)
        {
            ctx.note(QStringLiteral("Version resource data RVA %1 lies outside the file.").arg(hexText(entry.rva, 8)));
            continue;
        }
        if (static_cast<qint64>(entry.size) > kMaxVersionInfoBytes)
        {
            ctx.note(QStringLiteral("Version resource exceeds %1 bytes; only the first %2 bytes are parsed.")
                         .arg(kMaxVersionInfoBytes)
                         .arg(kMaxVersionInfoBytes));
        }
        const qint64 wanted =
            std::min<qint64>(static_cast<qint64>(entry.size), kMaxVersionInfoBytes);
        const QByteArray data = ctx.readRange(*dataOffset, wanted);
        if (data.size() < 6)
        {
            ctx.note(QStringLiteral("Version resource data is truncated or unreadable."));
            continue;
        }
        if (parseVersionData(ctx, data))
        {
            return;
        }
    }
}

QString certNameFromBlob(CERT_NAME_BLOB blob)
{
    return certNameToString(blob);
}

void extractSigner(const QByteArray& certBytes, PeCertificateInfo& certificate, PeContext& ctx)
{
    const DWORD encoding = X509_ASN_ENCODING | PKCS_7_ASN_ENCODING;
    CertStoreHolder store;
    CryptMsgHolder message;
    const void* contextPointer = nullptr;
    DWORD messageEncodingType = 0;
    DWORD contentType = 0;
    DWORD formatType = 0;
    // For CERT_QUERY_OBJECT_BLOB, pvObject points to a CERT_BLOB describing
    // the bytes; the next arguments are the expected content/format flags.
    CERT_BLOB certBlob{static_cast<DWORD>(certBytes.size()),
                       const_cast<BYTE*>(reinterpret_cast<const BYTE*>(certBytes.constData()))};
    const BOOL queried = CryptQueryObject(CERT_QUERY_OBJECT_BLOB,
                                          &certBlob,
                                          CERT_QUERY_CONTENT_FLAG_ALL,
                                          CERT_QUERY_FORMAT_FLAG_ALL,
                                          0,
                                          &messageEncodingType,
                                          &contentType,
                                          &formatType,
                                          &store.handle,
                                          &message.handle,
                                          &contextPointer);
    if (queried == FALSE)
    {
        ctx.note(QStringLiteral("Authenticode signer certificate could not be extracted (CryptQueryObject failed)."));
        return;
    }

    CertContextHolder signer;
    if (contextPointer != nullptr && contentType == CERT_QUERY_CONTENT_CERT)
    {
        signer.handle = static_cast<PCCERT_CONTEXT>(contextPointer);
    }
    else if (message.handle != nullptr)
    {
        DWORD signerCount = 0;
        DWORD countSize = sizeof(signerCount);
        if (CryptMsgGetParam(message.handle, CMSG_SIGNER_COUNT_PARAM, 0, &signerCount, &countSize)
            && signerCount > 0)
        {
            DWORD infoSize = 0;
            if (CryptMsgGetParam(message.handle, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &infoSize)
                && infoSize >= sizeof(CMSG_SIGNER_INFO))
            {
                std::vector<BYTE> infoBuffer(infoSize);
                DWORD actualSize = infoSize;
                if (CryptMsgGetParam(message.handle, CMSG_SIGNER_INFO_PARAM, 0, infoBuffer.data(), &actualSize)
                    && actualSize >= sizeof(CMSG_SIGNER_INFO))
                {
                    const auto* signerInfo = reinterpret_cast<const CMSG_SIGNER_INFO*>(infoBuffer.data());
                    if (store.handle != nullptr)
                    {
                        CERT_ID certId{};
                        certId.dwIdChoice = CERT_ID_ISSUER_SERIAL_NUMBER;
                        certId.IssuerSerialNumber.Issuer = signerInfo->Issuer;
                        certId.IssuerSerialNumber.SerialNumber = signerInfo->SerialNumber;
                        signer.handle = CertFindCertificateInStore(store.handle,
                                                                   encoding,
                                                                   0,
                                                                   CERT_FIND_CERT_ID,
                                                                   &certId,
                                                                   nullptr);
                    }
                }
            }
        }
    }
    if (signer.handle == nullptr && store.handle != nullptr)
    {
        signer.handle = CertEnumCertificatesInStore(store.handle, nullptr);
    }
    if (signer.handle == nullptr || signer.handle->pCertInfo == nullptr)
    {
        ctx.note(QStringLiteral("Authenticode signer certificate was not found in the PKCS#7 blob."));
        return;
    }

    const CERT_INFO* certInfo = signer.handle->pCertInfo;
    certificate.signerSubject = certNameFromBlob(certInfo->Subject);
    certificate.signerIssuer = certNameFromBlob(certInfo->Issuer);
    certificate.notBefore = fileTimeToDateTime(certInfo->NotBefore);
    certificate.notAfter = fileTimeToDateTime(certInfo->NotAfter);

    DWORD thumbprintSize = 0;
    if (CertGetCertificateContextProperty(signer.handle, CERT_HASH_PROP_ID, nullptr, &thumbprintSize)
        && thumbprintSize > 0)
    {
        std::vector<BYTE> thumbprint(thumbprintSize);
        DWORD actualSize = thumbprintSize;
        if (CertGetCertificateContextProperty(signer.handle,
                                              CERT_HASH_PROP_ID,
                                              thumbprint.data(),
                                              &actualSize)
            && actualSize > 0)
        {
            certificate.thumbprintSha1 = QByteArray(reinterpret_cast<const char*>(thumbprint.data()),
                                                    static_cast<qsizetype>(actualSize));
        }
    }
    if (certificate.signerSubject.isEmpty() && certificate.signerIssuer.isEmpty()
        && certificate.thumbprintSha1.isEmpty())
    {
        ctx.note(QStringLiteral("Authenticode signer certificate fields could not be read."));
    }
}

void parseCertificate(PeContext& ctx, const DataDirectory& dir)
{
    // For the security directory the "RVA" field is a file offset.
    ctx.info.certificate.present = true;
    ctx.info.certificate.tableSize = dir.size;
    if (dir.size < 8)
    {
        ctx.note(QStringLiteral("Certificate table is truncated (size %1).").arg(dir.size));
        return;
    }
    const qint64 tableOffset = dir.rva;
    if (tableOffset > ctx.fileSize || static_cast<quint64>(dir.size) > static_cast<quint64>(ctx.fileSize - tableOffset))
    {
        ctx.note(QStringLiteral("Certificate table at file offset %1 with size %2 lies outside the file.")
                     .arg(tableOffset)
                     .arg(static_cast<qint64>(dir.size)));
        return;
    }
    if (static_cast<qint64>(dir.size) > kMaxCertificateReadBytes)
    {
        ctx.note(QStringLiteral("Certificate table exceeds %1 bytes; only the first entry is examined.")
                     .arg(kMaxCertificateReadBytes));
    }
    const qint64 wanted = std::min<qint64>(dir.size, kMaxCertificateReadBytes);
    const QByteArray table = ctx.readRange(tableOffset, wanted);
    if (table.size() < 8)
    {
        ctx.note(QStringLiteral("Certificate table is unreadable or truncated."));
        return;
    }
    const ByteView view(table);
    const quint32 entryLength = view.u32(0).value_or(0);
    const quint16 revision = view.u16(4).value_or(0);
    const quint16 certType = view.u16(6).value_or(0);
    if (entryLength < 8 || static_cast<qint64>(entryLength) > table.size())
    {
        ctx.note(QStringLiteral("WIN_CERTIFICATE entry length %1 is invalid.").arg(entryLength));
        return;
    }
    if (revision != 0x0200 || certType != 2)
    {
        ctx.note(QStringLiteral("Certificate entry revision %1 / type %2 is not a PKCS#7 signed-data entry.")
                     .arg(hexText(revision, 4), hexText(certType, 4)));
        return;
    }
    const QByteArray certBytes = table.mid(8, static_cast<qsizetype>(entryLength) - 8);
    if (certBytes.isEmpty())
    {
        ctx.note(QStringLiteral("Certificate entry contains no certificate bytes."));
        return;
    }
    extractSigner(certBytes, ctx.info.certificate, ctx);
}

} // namespace

std::expected<PeFileInfo, QString> inspectPeFile(const QString& path)
{
    PeFileInfo info;
    PeContext ctx(info);

    ctx.file.setFileName(path);
    if (!ctx.file.open(QIODevice::ReadOnly))
    {
        return std::unexpected(QStringLiteral("Cannot open file '%1': %2").arg(path, ctx.file.errorString()));
    }
    ctx.fileSize = ctx.file.size();
    const qint64 readSize = ctx.fileSize <= kMaxWholeFileBytes ? ctx.fileSize : kHeadBytes;
    ctx.data = readUpTo(ctx.file, readSize);
    if (ctx.data.size() != readSize)
    {
        ctx.note(QStringLiteral("File read was truncated (%1 of %2 bytes).")
                     .arg(ctx.data.size())
                     .arg(readSize));
    }
    if (ctx.fileSize > readSize)
    {
        ctx.note(QStringLiteral("File exceeds %1 bytes; only the first %2 bytes are parsed in memory. "
                                "The certificate table is read separately by offset.")
                     .arg(kMaxWholeFileBytes)
                     .arg(kHeadBytes));
    }

    const ByteView view(ctx.data);

    const std::optional<quint16> dosMagic = view.u16(0);
    if (!dosMagic || *dosMagic != 0x5A4D)
    {
        ctx.note(QStringLiteral("Not a PE file: missing MZ signature."));
        return info;
    }
    info.dosHeader.present = true;
    info.dosHeader.lastPageBytes = view.u16(2).value_or(0);
    info.dosHeader.pagesInFile = view.u16(4).value_or(0);
    info.dosHeader.relocations = view.u16(6).value_or(0);
    info.dosHeader.headerParagraphs = view.u16(8).value_or(0);
    info.dosHeader.minAlloc = view.u16(10).value_or(0);
    info.dosHeader.maxAlloc = view.u16(12).value_or(0);
    info.dosHeader.initialSS = view.u16(14).value_or(0);
    info.dosHeader.initialSP = view.u16(16).value_or(0);
    info.dosHeader.checksum = view.u16(18).value_or(0);
    info.dosHeader.initialIP = view.u16(20).value_or(0);
    info.dosHeader.initialCS = view.u16(22).value_or(0);
    info.dosHeader.relocTableOffset = view.u16(24).value_or(0);
    info.dosHeader.overlayNumber = view.u16(26).value_or(0);
    info.dosHeader.peOffset = view.u32(0x3C).value_or(0);

    const std::optional<quint32> peOffset = view.u32(0x3C);
    if (!peOffset)
    {
        ctx.note(QStringLiteral("DOS header is truncated (no e_lfanew)."));
        return info;
    }
    const qint64 ntOffset = static_cast<qint64>(*peOffset);
    const std::optional<quint32> signature = view.u32(ntOffset);
    if (!signature || *signature != 0x00004550u)
    {
        ctx.note(QStringLiteral("PE signature not found at e_lfanew %1.").arg(hexText(*peOffset, 8)));
        return info;
    }
    info.isPe = true;

    const std::optional<quint16> machine = view.u16(ntOffset + 4);
    const std::optional<quint16> sectionCount = view.u16(ntOffset + 6);
    const std::optional<quint32> timeStamp = view.u32(ntOffset + 8);
    const std::optional<quint16> optionalSize = view.u16(ntOffset + 20);
    const std::optional<quint16> characteristics = view.u16(ntOffset + 22);
    info.machine = machine.value_or(0);
    info.timestamp = timeStamp.value_or(0);
    info.characteristics = characteristics.value_or(0);
    info.fileHeader.present = view.contains(ntOffset + 4, 20);
    info.fileHeader.machine = info.machine;
    info.fileHeader.numberOfSections = sectionCount.value_or(0);
    info.fileHeader.timeDateStamp = info.timestamp;
    info.fileHeader.pointerToSymbolTable = view.u32(ntOffset + 12).value_or(0);
    info.fileHeader.numberOfSymbols = view.u32(ntOffset + 16).value_or(0);
    info.fileHeader.sizeOfOptionalHeader = optionalSize.value_or(0);
    info.fileHeader.characteristics = info.characteristics;
    if (!machine || !sectionCount || !timeStamp || !optionalSize || !characteristics)
    {
        ctx.note(QStringLiteral("PE COFF header is truncated."));
        return info;
    }

    const qint64 optionalOffset = ntOffset + 24;
    bool hasDirectories = false;
    if (*optionalSize < 2)
    {
        ctx.note(QStringLiteral("Optional header is missing."));
    }
    else
    {
        const std::optional<quint16> optionalMagic = view.u16(optionalOffset);
        if (!optionalMagic)
        {
            ctx.note(QStringLiteral("Optional header is truncated."));
        }
        else if (*optionalMagic != 0x10B && *optionalMagic != 0x20B)
        {
            ctx.note(QStringLiteral("Optional header has unknown magic %1.").arg(hexText(*optionalMagic, 4)));
        }
        else
        {
            const bool is64 = *optionalMagic == 0x20B;
            info.is64 = is64;
            info.entryPointRva = view.u32(optionalOffset + 16).value_or(0);
            if (is64)
            {
                info.imageBase = view.u64(optionalOffset + 24).value_or(0);
            }
            else
            {
                info.imageBase = view.u32(optionalOffset + 28).value_or(0);
            }
            info.sizeOfImage = view.u32(optionalOffset + 56).value_or(0);
            ctx.sizeOfHeaders = view.u32(optionalOffset + 60).value_or(0);
            info.subsystem = view.u16(optionalOffset + 68).value_or(0);

            PeOptionalHeaderInfo& optional = info.optionalHeader;
            optional.present = true;
            optional.magic = *optionalMagic;
            optional.majorLinkerVersion = view.u8(optionalOffset + 2).value_or(0);
            optional.minorLinkerVersion = view.u8(optionalOffset + 3).value_or(0);
            optional.sizeOfCode = view.u32(optionalOffset + 4).value_or(0);
            optional.sizeOfInitializedData = view.u32(optionalOffset + 8).value_or(0);
            optional.sizeOfUninitializedData = view.u32(optionalOffset + 12).value_or(0);
            optional.entryPointRva = info.entryPointRva;
            optional.baseOfCode = view.u32(optionalOffset + 20).value_or(0);
            optional.baseOfData = is64 ? 0 : view.u32(optionalOffset + 24).value_or(0);
            optional.imageBase = info.imageBase;
            optional.sectionAlignment = view.u32(optionalOffset + 32).value_or(0);
            optional.fileAlignment = view.u32(optionalOffset + 36).value_or(0);
            optional.majorOperatingSystemVersion = view.u16(optionalOffset + 40).value_or(0);
            optional.minorOperatingSystemVersion = view.u16(optionalOffset + 42).value_or(0);
            optional.majorImageVersion = view.u16(optionalOffset + 44).value_or(0);
            optional.minorImageVersion = view.u16(optionalOffset + 46).value_or(0);
            optional.majorSubsystemVersion = view.u16(optionalOffset + 48).value_or(0);
            optional.minorSubsystemVersion = view.u16(optionalOffset + 50).value_or(0);
            optional.win32VersionValue = view.u32(optionalOffset + 52).value_or(0);
            optional.sizeOfImage = info.sizeOfImage;
            optional.sizeOfHeaders = ctx.sizeOfHeaders;
            optional.checksum = view.u32(optionalOffset + 64).value_or(0);
            optional.subsystem = info.subsystem;
            optional.dllCharacteristics = view.u16(optionalOffset + 70).value_or(0);
            if (is64)
            {
                optional.sizeOfStackReserve = view.u64(optionalOffset + 72).value_or(0);
                optional.sizeOfStackCommit = view.u64(optionalOffset + 80).value_or(0);
                optional.sizeOfHeapReserve = view.u64(optionalOffset + 88).value_or(0);
                optional.sizeOfHeapCommit = view.u64(optionalOffset + 96).value_or(0);
                optional.loaderFlags = view.u32(optionalOffset + 104).value_or(0);
            }
            else
            {
                optional.sizeOfStackReserve = view.u32(optionalOffset + 72).value_or(0);
                optional.sizeOfStackCommit = view.u32(optionalOffset + 76).value_or(0);
                optional.sizeOfHeapReserve = view.u32(optionalOffset + 80).value_or(0);
                optional.sizeOfHeapCommit = view.u32(optionalOffset + 84).value_or(0);
                optional.loaderFlags = view.u32(optionalOffset + 88).value_or(0);
            }

            const std::optional<quint32> directoryCount =
                view.u32(optionalOffset + (is64 ? 108 : 92));
            const qint64 directoriesOffset = optionalOffset + (is64 ? 112 : 96);
            if (!directoryCount)
            {
                ctx.note(QStringLiteral("Optional header data-directory count is truncated."));
            }
            else
            {
                hasDirectories = true;
                info.optionalHeader.numberOfRvaAndSizes = *directoryCount;
                const quint32 count = std::min<quint32>(*directoryCount, 16u);
                const qint64 optionalEnd = optionalOffset + *optionalSize;
                for (quint32 index = 0; index < count; ++index)
                {
                    const qint64 directoryOffset = directoriesOffset + static_cast<qint64>(index) * 8;
                    if (directoryOffset + 8 > optionalEnd)
                    {
                        ctx.note(QStringLiteral("Data directories extend past the optional header."));
                        break;
                    }
                    const std::optional<quint32> rva = view.u32(directoryOffset);
                    const std::optional<quint32> size = view.u32(directoryOffset + 4);
                    if (!rva || !size)
                    {
                        ctx.note(QStringLiteral("Data directories are truncated."));
                        break;
                    }
                    ctx.directories[index] = DataDirectory{*rva, *size};
                    PeDataDirectory named;
                    named.name = dataDirectoryName(index);
                    named.rva = *rva;
                    named.size = *size;
                    info.optionalHeader.dataDirectories.append(std::move(named));
                }
            }
        }
    }
    info.dataDirectories = info.optionalHeader.dataDirectories;
    if (hasDirectories)
    {
        const DataDirectory& clr = ctx.directories[14];
        info.isDotNet = clr.rva != 0 && clr.size != 0;
    }

    // Sections (parsed before any RVA translation).
    const qint64 sectionTableOffset = optionalOffset + static_cast<qint64>(*optionalSize);
    for (quint32 index = 0; index < *sectionCount; ++index)
    {
        const qint64 base = sectionTableOffset + static_cast<qint64>(index) * 40;
        const std::optional<quint32> virtualSize = view.u32(base + 8);
        const std::optional<quint32> virtualAddress = view.u32(base + 12);
        const std::optional<quint32> rawSize = view.u32(base + 16);
        const std::optional<quint32> rawOffset = view.u32(base + 20);
        const std::optional<quint32> sectionCharacteristics = view.u32(base + 36);
        if (!virtualSize || !virtualAddress || !rawSize || !rawOffset || !sectionCharacteristics)
        {
            ctx.note(QStringLiteral("Section table truncated after %1 section(s).").arg(index));
            break;
        }
        PeSectionInfo section;
        section.name = fixedName(view, base, 8);
        section.virtualAddress = *virtualAddress;
        section.virtualSize = *virtualSize;
        section.rawSize = *rawSize;
        section.rawPtr = *rawOffset;
        section.characteristics = *sectionCharacteristics;
        section.pointerToRelocations = view.u32(base + 24).value_or(0);
        section.pointerToLineNumbers = view.u32(base + 28).value_or(0);
        section.numberOfRelocations = view.u16(base + 32).value_or(0);
        section.numberOfLineNumbers = view.u16(base + 34).value_or(0);
        info.sections.append(std::move(section));
    }

    if (hasDirectories)
    {
        const auto present = [&ctx](std::size_t index) {
            const DataDirectory& dir = ctx.directories[index];
            return dir.rva != 0 && dir.size != 0;
        };
        if (present(0))
        {
            parseExports(ctx, ctx.directories[0]);
        }
        if (present(1))
        {
            parseNormalImports(ctx, ctx.directories[1]);
        }
        if (present(2))
        {
            parseResources(ctx, ctx.directories[2]);
            parseVersionInfo(ctx);
        }
        if (present(4))
        {
            parseCertificate(ctx, ctx.directories[4]);
        }
        if (present(5))
        {
            parseRelocations(ctx, ctx.directories[5]);
        }
        if (present(6))
        {
            parseDebug(ctx, ctx.directories[6]);
        }
        if (present(9))
        {
            parseTls(ctx, ctx.directories[9]);
        }
        if (present(13))
        {
            parseDelayImports(ctx, ctx.directories[13]);
        }
        if (present(11))
        {
            parseBoundImports(ctx, ctx.directories[11]);
        }
    }

    return info;
}

} // namespace fc::win
