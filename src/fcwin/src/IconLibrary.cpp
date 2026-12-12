#include "fcwin/IconLibrary.h"

#include "fcwin/WicImage.h"

#include <QFile>
#include <QFileInfo>
#include <QImageReader>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

namespace fc::win {
namespace {

QString suffixOf(const QString& path)
{
    return QFileInfo(path).suffix().toLower();
}

bool isLibrarySuffix(const QString& suffix)
{
    return suffix == QStringLiteral("icl") || suffix == QStringLiteral("dll") || suffix == QStringLiteral("exe")
           || suffix == QStringLiteral("ico");
}

bool isImageSuffix(const QString& suffix)
{
    return suffix == QStringLiteral("png") || suffix == QStringLiteral("jpg") || suffix == QStringLiteral("jpeg")
           || suffix == QStringLiteral("bmp");
}

bool isSvgSuffix(const QString& suffix)
{
    return suffix == QStringLiteral("svg");
}

std::uint16_t readU16(const QByteArray& bytes, qsizetype offset)
{
    return static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset]))
           | (static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset + 1])) << 8);
}

std::uint32_t readU32(const QByteArray& bytes, qsizetype offset)
{
    return static_cast<std::uint32_t>(readU16(bytes, offset))
           | (static_cast<std::uint32_t>(readU16(bytes, offset + 2)) << 16);
}

std::uint32_t readBE32(const QByteArray& bytes, qsizetype offset)
{
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) << 24)
           | (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 16)
           | (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 8)
           | static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3]));
}

bool startsWithPng(const QByteArray& bytes, qsizetype offset, qsizetype size)
{
    return size > 8 && offset + 8 <= bytes.size()
           && static_cast<unsigned char>(bytes[offset]) == 0x89 && bytes[offset + 1] == 'P'
           && bytes[offset + 2] == 'N' && bytes[offset + 3] == 'G';
}

bool inRange(const QByteArray& bytes, qsizetype offset, qsizetype size)
{
    return offset >= 0 && size >= 0 && offset <= bytes.size() && size <= bytes.size() - offset;
}

QImage loadImageBytes(const QString& path)
{
    QImageReader reader(path);
    QImage image = reader.read();
    if (!image.isNull())
    {
        return image;
    }
    QFile file(path);
    if (file.open(QIODevice::ReadOnly))
    {
        return decodeImageWithWic(file.readAll());
    }
    return {};
}

// One icon image as stored inside a library (RT_ICON resource or an
// .ico directory entry): dimensions plus the raw image bytes.
struct IconImageInfo
{
    int width = 0;
    int height = 0;
    int bitCount = 0;
    qsizetype dataOffset = 0;
    qsizetype dataSize = 0;
};

// Decodes one icon image (PNG-compressed or DIB/BMP-style with XOR/AND masks).
QImage decodeIconImage(const QByteArray& bytes, const IconImageInfo& info)
{
    if (!inRange(bytes, info.dataOffset, info.dataSize) || info.dataSize < 16)
    {
        return {};
    }
    const QByteArrayView raw(bytes.constData() + info.dataOffset, info.dataSize);
    // PNG-compressed icon image.
    if (raw.size() > 8 && raw.startsWith("\x89PNG"))
    {
        QImage image;
        if (image.loadFromData(raw))
        {
            return image;
        }
        return decodeImageWithWic(QByteArray(raw));
    }

    // Icon DIB: BITMAPINFOHEADER (40 bytes, Windows) or BITMAPCOREHEADER
    // (12 bytes, OS/2). Height counts XOR+AND masks together and is
    // positive for the usual bottom-up storage.
    const std::uint32_t headerSize = readU32(bytes, info.dataOffset);
    int dibWidth = 0;
    int dibHeight = 0;
    int bitCount = 0;
    qsizetype paletteOffset = 0;
    qsizetype paletteEntrySize = 4;
    int paletteCount = 0;
    if (headerSize == 40)
    {
        if (!inRange(bytes, info.dataOffset, 40))
        {
            return {};
        }
        dibWidth = static_cast<std::int32_t>(readU32(bytes, info.dataOffset + 4));
        dibHeight = static_cast<std::int32_t>(readU32(bytes, info.dataOffset + 8));
        bitCount = readU16(bytes, info.dataOffset + 14);
        const std::uint32_t clrUsed = readU32(bytes, info.dataOffset + 32);
        paletteOffset = info.dataOffset + 40;
        paletteCount =
            bitCount > 8 ? 0 : (clrUsed != 0 ? static_cast<int>(clrUsed) : (1 << bitCount));
    }
    else if (headerSize == 12)
    {
        if (!inRange(bytes, info.dataOffset, 12))
        {
            return {};
        }
        dibWidth = readU16(bytes, info.dataOffset + 4);
        dibHeight = readU16(bytes, info.dataOffset + 6);
        bitCount = readU16(bytes, info.dataOffset + 10);
        paletteOffset = info.dataOffset + 12;
        paletteEntrySize = 3;
        paletteCount = bitCount > 8 ? 0 : (1 << bitCount);
    }
    else
    {
        return {};
    }
    if (bitCount != 1 && bitCount != 4 && bitCount != 8 && bitCount != 24 && bitCount != 32)
    {
        return {};
    }
    const int width = dibWidth > 0 ? dibWidth : info.width;
    int height = dibHeight != 0 ? std::abs(dibHeight) / 2 : info.height;
    if (height <= 0)
    {
        height = info.height;
    }
    const bool bottomUp = dibHeight >= 0;
    if (width <= 0 || height <= 0 || width > 4096 || height > 4096)
    {
        return {};
    }
    const qsizetype xorOffset = paletteOffset + static_cast<qsizetype>(paletteCount) * paletteEntrySize;
    const qsizetype xorRowBytes = ((static_cast<qsizetype>(width) * bitCount + 31) / 32) * 4;
    const qsizetype xorSize = xorRowBytes * height;
    if (!inRange(bytes, paletteOffset, static_cast<qsizetype>(paletteCount) * paletteEntrySize)
        || !inRange(bytes, xorOffset, xorSize))
    {
        return {};
    }
    const qsizetype maskRowBytes = ((static_cast<qsizetype>(width) + 31) / 32) * 4;
    const qsizetype maskOffset = xorOffset + xorSize;
    const bool hasMask = inRange(bytes, maskOffset, maskRowBytes * height);

    const auto paletteColor = [&bytes, paletteOffset, paletteEntrySize, paletteCount](int index,
                                                                                       uchar& red, uchar& green,
                                                                                       uchar& blue) {
        if (index < 0 || index >= paletteCount)
        {
            red = green = blue = static_cast<uchar>(index < 0 ? 0 : index > 255 ? 255 : index);
            return;
        }
        const qsizetype src = paletteOffset + static_cast<qsizetype>(index) * paletteEntrySize;
        blue = static_cast<unsigned char>(bytes[src]);
        green = static_cast<unsigned char>(bytes[src + 1]);
        red = static_cast<unsigned char>(bytes[src + 2]);
    };

    QImage image(width, height, QImage::Format_RGBA8888);
    for (int y = 0; y < height; ++y)
    {
        const qsizetype sourceRowIndex = bottomUp ? (height - 1 - y) : y;
        const qsizetype sourceRow = xorOffset + sourceRowIndex * xorRowBytes;
        uchar* destRow = image.scanLine(y);
        for (int x = 0; x < width; ++x)
        {
            uchar red = 0;
            uchar green = 0;
            uchar blue = 0;
            uchar alpha = 255;
            if (bitCount == 32)
            {
                const qsizetype src = sourceRow + static_cast<qsizetype>(x) * 4;
                blue = static_cast<unsigned char>(bytes[src]);
                green = static_cast<unsigned char>(bytes[src + 1]);
                red = static_cast<unsigned char>(bytes[src + 2]);
                alpha = static_cast<unsigned char>(bytes[src + 3]);
            }
            else if (bitCount == 24)
            {
                const qsizetype src = sourceRow + static_cast<qsizetype>(x) * 3;
                blue = static_cast<unsigned char>(bytes[src]);
                green = static_cast<unsigned char>(bytes[src + 1]);
                red = static_cast<unsigned char>(bytes[src + 2]);
            }
            else
            {
                int index = 0;
                if (bitCount == 8)
                {
                    index = static_cast<unsigned char>(bytes[sourceRow + x]);
                }
                else if (bitCount == 4)
                {
                    const unsigned char packed = static_cast<unsigned char>(bytes[sourceRow + x / 2]);
                    index = (x % 2 == 0) ? (packed >> 4) : (packed & 0x0F);
                }
                else // 1 bpp
                {
                    const unsigned char packed = static_cast<unsigned char>(bytes[sourceRow + x / 8]);
                    index = (packed >> (7 - (x % 8))) & 1;
                }
                paletteColor(index, red, green, blue);
            }
            if (bitCount != 32 || alpha == 0)
            {
                if (hasMask)
                {
                    const qsizetype maskRow = maskOffset + sourceRowIndex * maskRowBytes;
                    const unsigned char maskByte = static_cast<unsigned char>(bytes[maskRow + x / 8]);
                    if ((maskByte & (0x80 >> (x % 8))) != 0)
                    {
                        alpha = 0;
                    }
                }
            }
            destRow[x * 4] = red;
            destRow[x * 4 + 1] = green;
            destRow[x * 4 + 2] = blue;
            destRow[x * 4 + 3] = alpha;
        }
    }
    return image;
}

using IconImages = std::vector<IconImageInfo>;

// Parses one .ico file's directory into image infos.
IconImages parseIcoFile(const QByteArray& bytes)
{
    IconImages images;
    if (bytes.size() < 6 || readU16(bytes, 0) != 0 || readU16(bytes, 2) != 1)
    {
        return images;
    }
    const std::uint16_t count = readU16(bytes, 4);
    for (std::uint16_t i = 0; i < count; ++i)
    {
        const qsizetype entry = 6 + static_cast<qsizetype>(i) * 16;
        if (!inRange(bytes, entry, 16))
        {
            break;
        }
        IconImageInfo info;
        info.width = bytes[entry] == 0 ? 256 : static_cast<unsigned char>(bytes[entry]);
        info.height = bytes[entry + 1] == 0 ? 256 : static_cast<unsigned char>(bytes[entry + 1]);
        info.bitCount = readU16(bytes, entry + 6);
        info.dataSize = readU32(bytes, entry + 8);
        info.dataOffset = readU32(bytes, entry + 12);
        images.push_back(info);
    }
    return images;
}

// Walks the PE resource directory collecting RT_ICON images grouped by
// RT_GROUP_ICON. Returns groups in directory order (flattened by the
// caller); each group is one icon with its size variants.
std::vector<IconImages> parsePeIconGroups(const QByteArray& bytes)
{
    std::vector<IconImages> groups;
    if (bytes.size() < 0x40 || bytes[0] != 'M' || bytes[1] != 'Z')
    {
        return groups;
    }
    const std::uint32_t peOffset = readU32(bytes, 0x3C);
    if (!inRange(bytes, peOffset, 24) || bytes.mid(static_cast<qsizetype>(peOffset), 4) != QByteArrayLiteral("PE\0\0"))
    {
        return groups;
    }
    const qsizetype coff = static_cast<qsizetype>(peOffset) + 4;
    const std::uint16_t sectionCount = readU16(bytes, coff + 2);
    const std::uint16_t optionalSize = readU16(bytes, coff + 16);
    const qsizetype optional = coff + 20;
    if (!inRange(bytes, optional, optionalSize) || optionalSize < 96)
    {
        return groups;
    }
    const std::uint16_t magic = readU16(bytes, optional);
    const qsizetype directoryOffset = optional + (magic == 0x20B ? 112 : 96);
    if (magic != 0x10B && magic != 0x20B || !inRange(bytes, directoryOffset, 8 * 3))
    {
        return groups;
    }
    const std::uint32_t resourceRva = readU32(bytes, directoryOffset + 2 * 8);
    const std::uint32_t resourceSize = readU32(bytes, directoryOffset + 2 * 8 + 4);
    if (resourceRva == 0 || resourceSize == 0)
    {
        return groups;
    }
    const qsizetype sectionTable = optional + optionalSize;
    const auto rvaToOffset = [&bytes, sectionTable, sectionCount](std::uint32_t rva) -> qsizetype {
        for (std::uint16_t i = 0; i < sectionCount; ++i)
        {
            const qsizetype entry = sectionTable + static_cast<qsizetype>(i) * 40;
            if (!inRange(bytes, entry, 40))
            {
                return -1;
            }
            const std::uint32_t virtualSize = readU32(bytes, entry + 8);
            const std::uint32_t virtualAddress = readU32(bytes, entry + 12);
            const std::uint32_t rawSize = readU32(bytes, entry + 16);
            const std::uint32_t rawPtr = readU32(bytes, entry + 20);
            const std::uint32_t span = std::max(virtualSize, rawSize);
            if (rva >= virtualAddress && rva < virtualAddress + span)
            {
                return static_cast<qsizetype>(rawPtr + (rva - virtualAddress));
            }
        }
        return -1;
    };
    const qsizetype resourceBase = rvaToOffset(resourceRva);
    if (resourceBase < 0)
    {
        return groups;
    }

    struct DirEntry
    {
        bool isDirectory = false;
        std::uint32_t id = 0; // numeric id (named entries skipped by callers as needed)
        std::uint32_t targetOffset = 0; // offset from resourceBase
    };
    const auto readDirectory = [&bytes, resourceBase](std::uint32_t relOffset) {
        struct Directory
        {
            std::uint16_t namedCount = 0;
            std::uint16_t idCount = 0;
            std::vector<DirEntry> entries;
        };
        Directory directory;
        const qsizetype base = resourceBase + relOffset;
        if (!inRange(bytes, base, 16))
        {
            return directory;
        }
        directory.namedCount = readU16(bytes, base + 12);
        directory.idCount = readU16(bytes, base + 14);
        const std::uint16_t total = static_cast<std::uint16_t>(directory.namedCount + directory.idCount);
        for (std::uint16_t i = 0; i < total; ++i)
        {
            const qsizetype entry = base + 16 + static_cast<qsizetype>(i) * 8;
            if (!inRange(bytes, entry, 8))
            {
                break;
            }
            const std::uint32_t nameField = readU32(bytes, entry);
            const std::uint32_t offsetField = readU32(bytes, entry + 4);
            DirEntry dirEntry;
            dirEntry.isDirectory = (offsetField & 0x80000000U) != 0;
            dirEntry.targetOffset = offsetField & 0x7FFFFFFFU;
            dirEntry.id = nameField & 0x7FFFFFFFU;
            const bool isNamed = (nameField & 0x80000000U) != 0;
            if (!isNamed)
            {
                directory.entries.push_back(dirEntry);
            }
        }
        return directory;
    };

    const auto resourceData = [&bytes, resourceBase, &rvaToOffset](std::uint32_t relOffset, IconImageInfo& info) {
        const qsizetype entry = resourceBase + relOffset;
        if (!inRange(bytes, entry, 16))
        {
            return false;
        }
        const std::uint32_t dataRva = readU32(bytes, entry);
        info.dataSize = readU32(bytes, entry + 4);
        const qsizetype offset = rvaToOffset(dataRva);
        if (offset < 0 || !inRange(bytes, offset, info.dataSize))
        {
            return false;
        }
        info.dataOffset = offset;
        return true;
    };

    // RT_ICON images by numeric resource id.
    struct IconById
    {
        std::uint32_t id = 0;
        IconImageInfo info;
    };
    std::vector<IconById> iconsById;
    const auto typeDirectory = readDirectory(0);
    for (const DirEntry& typeEntry : typeDirectory.entries)
    {
        if (typeEntry.id == 3 && typeEntry.isDirectory) // RT_ICON
        {
            for (const DirEntry& nameEntry : readDirectory(typeEntry.targetOffset).entries)
            {
                if (!nameEntry.isDirectory)
                {
                    continue;
                }
                for (const DirEntry& langEntry : readDirectory(nameEntry.targetOffset).entries)
                {
                    if (!langEntry.isDirectory)
                    {
                        IconImageInfo info;
                        if (resourceData(langEntry.targetOffset, info))
                        {
                            // Dimensions/bit count live in the image header itself
                            // (PNG IHDR for PNG-compressed images, DIB otherwise).
                            if (startsWithPng(bytes, info.dataOffset, info.dataSize)
                                && inRange(bytes, info.dataOffset + 16, 8))
                            {
                                info.width = static_cast<int>(readBE32(bytes, info.dataOffset + 16));
                                info.height = static_cast<int>(readBE32(bytes, info.dataOffset + 20));
                                info.bitCount = 32;
                            }
                            else if (info.dataSize >= 16 && inRange(bytes, info.dataOffset, 16))
                            {
                                const auto dibHeight =
                                    static_cast<std::int32_t>(readU32(bytes, info.dataOffset + 8));
                                info.width = static_cast<std::int32_t>(readU32(bytes, info.dataOffset + 4));
                                info.height = std::abs(dibHeight) / 2;
                                info.bitCount = readU16(bytes, info.dataOffset + 14);
                            }
                            iconsById.push_back({nameEntry.id, info});
                        }
                    }
                }
            }
        }
    }

    // RT_GROUP_ICON groups: header + per-image entries referencing RT_ICON ids.
    for (const DirEntry& typeEntry : typeDirectory.entries)
    {
        if (typeEntry.id != 14 || !typeEntry.isDirectory) // RT_GROUP_ICON
        {
            continue;
        }
        for (const DirEntry& nameEntry : readDirectory(typeEntry.targetOffset).entries)
        {
            if (!nameEntry.isDirectory)
            {
                continue;
            }
            for (const DirEntry& langEntry : readDirectory(nameEntry.targetOffset).entries)
            {
                if (langEntry.isDirectory)
                {
                    continue;
                }
                IconImageInfo groupInfo;
                if (!resourceData(langEntry.targetOffset, groupInfo))
                {
                    continue;
                }
                IconImages group;
                if (inRange(bytes, groupInfo.dataOffset, 6))
                {
                    const std::uint16_t count = readU16(bytes, groupInfo.dataOffset + 4);
                    for (std::uint16_t i = 0; i < count; ++i)
                    {
                        const qsizetype entry = groupInfo.dataOffset + 6 + static_cast<qsizetype>(i) * 14;
                        if (!inRange(bytes, entry, 14))
                        {
                            break;
                        }
                        const unsigned char entryWidth = static_cast<unsigned char>(bytes[entry]);
                        const unsigned char entryHeight = static_cast<unsigned char>(bytes[entry + 1]);
                        const std::uint16_t entryBits = readU16(bytes, entry + 6);
                        const std::uint16_t iconId = readU16(bytes, entry + 12);
                        for (const IconById& candidate : iconsById)
                        {
                            if (candidate.id == iconId)
                            {
                                IconImageInfo info = candidate.info;
                                info.width = entryWidth == 0 ? 256 : entryWidth;
                                info.height = entryHeight == 0 ? 256 : entryHeight;
                                if (entryBits != 0)
                                {
                                    info.bitCount = entryBits;
                                }
                                group.push_back(info);
                                break;
                            }
                        }
                    }
                }
                if (!group.empty())
                {
                    groups.push_back(std::move(group));
                }
            }
        }
    }
    return groups;
}

// Walks a 16-bit NE (New Executable) resource table, as used by classic
// .icl icon libraries: an alignment shift word, then TYPEINFO blocks
// (type id with the top bit set for numbered types, resource count,
// reserved word), each followed by 12-byte NAMEINFO records whose
// offsets/lengths are in units of 2^shift bytes, terminated by a zero
// type word. Group entries reference RT_ICON resources by numeric id
// (the low 15 bits of rnID when its top bit is set).
std::vector<IconImages> parseNeIconGroups(const QByteArray& bytes)
{
    std::vector<IconImages> groups;
    if (bytes.size() < 0x40 || bytes[0] != 'M' || bytes[1] != 'Z')
    {
        return groups;
    }
    const std::uint32_t neOffset = readU32(bytes, 0x3C);
    if (!inRange(bytes, neOffset, 0x26) || bytes[neOffset] != 'N' || bytes[neOffset + 1] != 'E')
    {
        return groups;
    }
    const std::uint16_t rsrctabRel = readU16(bytes, neOffset + 0x24);
    const std::uint16_t restabRel = readU16(bytes, neOffset + 0x26);
    const qsizetype rsrcBase = static_cast<qsizetype>(neOffset) + rsrctabRel;
    if (!inRange(bytes, rsrcBase, 2))
    {
        return groups;
    }
    const std::uint16_t shift = readU16(bytes, rsrcBase);
    if (shift > 20)
    {
        return groups;
    }
    const qsizetype unit = static_cast<qsizetype>(1) << shift;
    qsizetype tableEnd = bytes.size();
    if (restabRel > rsrctabRel)
    {
        tableEnd = std::min<qsizetype>(bytes.size(), static_cast<qsizetype>(neOffset) + restabRel);
    }

    struct NeResource
    {
        std::uint32_t id = 0; // low 15 bits when numbered
        bool numbered = false;
        qsizetype dataOffset = 0;
        qsizetype dataSize = 0;
    };
    std::vector<NeResource> icons;
    std::vector<NeResource> groupResources;

    qsizetype pos = rsrcBase + 2;
    bool truncated = false;
    while (!truncated && pos + 8 <= tableEnd)
    {
        const std::uint16_t typeField = readU16(bytes, pos);
        if (typeField == 0)
        {
            break;
        }
        const std::uint16_t count = readU16(bytes, pos + 2);
        const bool typeNumbered = (typeField & 0x8000U) != 0;
        const std::uint32_t typeNum = typeField & 0x7FFFU;
        pos += 8; // TYPEINFO: type, count, reserved double word
        for (std::uint16_t i = 0; i < count; ++i)
        {
            if (pos + 12 > tableEnd)
            {
                truncated = true;
                break;
            }
            NeResource resource;
            resource.dataOffset = static_cast<qsizetype>(readU16(bytes, pos)) * unit;
            resource.dataSize = static_cast<qsizetype>(readU16(bytes, pos + 2)) * unit;
            const std::uint16_t rnId = readU16(bytes, pos + 6);
            resource.numbered = (rnId & 0x8000U) != 0;
            resource.id = rnId & 0x7FFFU;
            if (typeNumbered && typeNum == 3)
            {
                icons.push_back(resource);
            }
            else if (typeNumbered && typeNum == 14)
            {
                groupResources.push_back(resource);
            }
            pos += 12;
        }
    }

    for (const NeResource& groupResource : groupResources)
    {
        if (!inRange(bytes, groupResource.dataOffset, 6))
        {
            continue;
        }
        const std::uint16_t count = readU16(bytes, groupResource.dataOffset + 4);
        IconImages group;
        for (std::uint16_t i = 0; i < count; ++i)
        {
            const qsizetype entry = groupResource.dataOffset + 6 + static_cast<qsizetype>(i) * 14;
            if (!inRange(bytes, entry, 14))
            {
                break;
            }
            const unsigned char entryWidth = static_cast<unsigned char>(bytes[entry]);
            const unsigned char entryHeight = static_cast<unsigned char>(bytes[entry + 1]);
            const std::uint16_t entryBits = readU16(bytes, entry + 6);
            const std::uint32_t bytesInRes = readU32(bytes, entry + 8);
            const std::uint16_t iconId = readU16(bytes, entry + 12);
            const NeResource* found = nullptr;
            for (const NeResource& icon : icons)
            {
                if (icon.numbered && icon.id == iconId)
                {
                    found = &icon;
                    break;
                }
            }
            if (found == nullptr && iconId >= 1 && iconId <= icons.size())
            {
                // Fall back to the 1-based position among RT_ICON records.
                found = &icons.at(iconId - 1);
            }
            if (found == nullptr)
            {
                continue;
            }
            IconImageInfo info;
            info.width = entryWidth == 0 ? 256 : entryWidth;
            info.height = entryHeight == 0 ? 256 : entryHeight;
            info.bitCount = entryBits;
            info.dataOffset = found->dataOffset;
            info.dataSize = found->dataSize;
            if (bytesInRes > 0 && static_cast<qsizetype>(bytesInRes) < info.dataSize)
            {
                info.dataSize = bytesInRes;
            }
            group.push_back(info);
        }
        if (!group.empty())
        {
            groups.push_back(std::move(group));
        }
    }
    return groups;
}

std::vector<IconImages> parseLibraryGroups(const QByteArray& bytes, const QString& suffix)
{
    if (suffix == QStringLiteral("ico"))
    {
        IconImages images = parseIcoFile(bytes);
        return images.empty() ? std::vector<IconImages>{} : std::vector<IconImages>{std::move(images)};
    }
    if (bytes.size() >= 0x40 && bytes[0] == 'M' && bytes[1] == 'Z')
    {
        const std::uint32_t signatureOffset = readU32(bytes, 0x3C);
        if (inRange(bytes, signatureOffset, 2) && bytes[signatureOffset] == 'N'
            && bytes[signatureOffset + 1] == 'E')
        {
            // Classic 16-bit .icl libraries (and some 16-bit DLLs).
            return parseNeIconGroups(bytes);
        }
    }
    return parsePeIconGroups(bytes);
}

bool readWholeFile(const QString& path, QByteArray& bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024 * 1024)
    {
        return false;
    }
    bytes = file.readAll();
    return !bytes.isEmpty();
}

const IconImageInfo* bestImage(const IconImages& group, int requestedSize)
{
    if (group.empty())
    {
        return nullptr;
    }
    if (requestedSize <= 0)
    {
        // Largest available variant.
        const IconImageInfo* best = &group.front();
        for (const IconImageInfo& info : group)
        {
            if (info.width * info.height > best->width * best->height)
            {
                best = &info;
            }
        }
        return best;
    }
    const IconImageInfo* best = nullptr;
    for (const IconImageInfo& info : group)
    {
        const int extent = std::max(info.width, info.height);
        if (extent >= requestedSize && (best == nullptr || std::max(best->width, best->height) > extent))
        {
            best = &info;
        }
    }
    if (best != nullptr)
    {
        return best;
    }
    best = &group.front();
    for (const IconImageInfo& info : group)
    {
        if (std::max(info.width, info.height) > std::max(best->width, best->height))
        {
            best = &info;
        }
    }
    return best;
}

} // namespace

bool isIconLibraryFile(const QString& path)
{
    const QString suffix = suffixOf(path);
    return isLibrarySuffix(suffix) || isImageSuffix(suffix) || isSvgSuffix(suffix);
}

int iconLibraryCount(const QString& path)
{
    const QString suffix = suffixOf(path);
    if (isSvgSuffix(suffix))
    {
        return QIcon(path).isNull() ? 0 : 1;
    }
    if (isImageSuffix(suffix))
    {
        return loadImageBytes(path).isNull() ? 0 : 1;
    }
    if (!isLibrarySuffix(suffix))
    {
        return 0;
    }
    QByteArray bytes;
    if (!readWholeFile(path, bytes))
    {
        return 0;
    }
    return static_cast<int>(parseLibraryGroups(bytes, suffix).size());
}

QIcon loadLibraryIcon(const QString& path, int index, int requestedSize)
{
    const QString suffix = suffixOf(path);
    if (isSvgSuffix(suffix))
    {
        // Vector icons have no index; defer to Qt's SVG image plugin.
        return QIcon(path);
    }
    if (isImageSuffix(suffix))
    {
        const QImage image = loadImageBytes(path);
        return image.isNull() ? QIcon{} : QIcon(QPixmap::fromImage(image));
    }
    if (!isLibrarySuffix(suffix) || index < 0)
    {
        return {};
    }
    QByteArray bytes;
    if (!readWholeFile(path, bytes))
    {
        return {};
    }
    const std::vector<IconImages> groups = parseLibraryGroups(bytes, suffix);
    if (index >= static_cast<int>(groups.size()))
    {
        return {};
    }
    const IconImageInfo* imageInfo = bestImage(groups.at(static_cast<std::size_t>(index)), requestedSize);
    if (imageInfo == nullptr)
    {
        return {};
    }
    const QImage image = decodeIconImage(bytes, *imageInfo);
    return image.isNull() ? QIcon{} : QIcon(QPixmap::fromImage(image));
}

QList<QIcon> loadLibraryPreviewIcons(const QString& path, int maxCount, int pixelSize)
{
    QList<QIcon> icons;
    if (maxCount <= 0)
    {
        return icons;
    }
    const QString suffix = suffixOf(path);
    if (isImageSuffix(suffix) || isSvgSuffix(suffix))
    {
        if (QIcon icon = loadLibraryIcon(path, 0, pixelSize); !icon.isNull())
        {
            icons.append(icon);
        }
        return icons;
    }
    if (!isLibrarySuffix(suffix))
    {
        return icons;
    }
    QByteArray bytes;
    if (!readWholeFile(path, bytes))
    {
        return icons;
    }
    const std::vector<IconImages> groups = parseLibraryGroups(bytes, suffix);
    const std::size_t take = std::min<std::size_t>(groups.size(), static_cast<std::size_t>(maxCount));
    icons.reserve(static_cast<qsizetype>(take));
    for (std::size_t i = 0; i < take; ++i)
    {
        if (const IconImageInfo* imageInfo = bestImage(groups[i], pixelSize); imageInfo != nullptr)
        {
            if (const QImage image = decodeIconImage(bytes, *imageInfo); !image.isNull())
            {
                icons.append(QIcon(QPixmap::fromImage(image)));
            }
        }
    }
    return icons;
}

} // namespace fc::win
