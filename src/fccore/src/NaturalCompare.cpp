#include "fccore/NaturalCompare.h"

#include <QChar>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>

namespace fc {
namespace {

constexpr bool isHighSurrogate(char16_t c) noexcept
{
    return c >= 0xD800 && c <= 0xDBFF;
}

constexpr bool isLowSurrogate(char16_t c) noexcept
{
    return c >= 0xDC00 && c <= 0xDFFF;
}

struct DecodedChar
{
    std::uint32_t codePoint = 0;
    std::uint32_t units = 0; // UTF-16 code units consumed
};

// Decodes the code point at `position`; caller guarantees position < size.
DecodedChar decodeAt(QStringView text, qsizetype position) noexcept
{
    const char16_t* const data = text.utf16();
    const char16_t first = data[position];
    if (isHighSurrogate(first) && position + 1 < text.size() && isLowSurrogate(data[position + 1]))
    {
        const auto codePoint = static_cast<std::uint32_t>(0x10000)
            + ((static_cast<std::uint32_t>(first) - 0xD800) << 10)
            + (static_cast<std::uint32_t>(data[position + 1]) - 0xDC00);
        return {codePoint, 2};
    }
    return {static_cast<std::uint32_t>(first), 1};
}

// Unicode decimal-digit ranges (category Nd): each run of ten consecutive
// code points is 0-9 in one script; a few entries span several scripts or
// styles back to back (e.g. mathematical digits), where the value repeats
// every ten. Superscripts and fractions are category No, not Nd, and are
// deliberately not treated as decimal digits.
struct DigitRange
{
    std::uint32_t first;
    std::uint32_t last;
};

constexpr std::array<DigitRange, 71> digitRanges{{
    {0x0030, 0x0039}, // ASCII
    {0x0660, 0x0669}, // Arabic-Indic
    {0x06F0, 0x06F9}, // Extended Arabic-Indic
    {0x07C0, 0x07C9}, // Nko
    {0x0966, 0x096F}, // Devanagari
    {0x09E6, 0x09EF}, // Bengali
    {0x0A66, 0x0A6F}, // Gurmukhi
    {0x0AE6, 0x0AEF}, // Gujarati
    {0x0B66, 0x0B6F}, // Oriya
    {0x0BE6, 0x0BEF}, // Tamil
    {0x0C66, 0x0C6F}, // Telugu
    {0x0CE6, 0x0CEF}, // Kannada
    {0x0D66, 0x0D6F}, // Malayalam
    {0x0DE6, 0x0DEF}, // Sinhala Lith
    {0x0E50, 0x0E59}, // Thai
    {0x0ED0, 0x0ED9}, // Lao
    {0x0F20, 0x0F29}, // Tibetan
    {0x1040, 0x1049}, // Myanmar
    {0x1090, 0x1099}, // Myanmar Shan
    {0x17E0, 0x17E9}, // Khmer
    {0x1810, 0x1819}, // Mongolian
    {0x1946, 0x194F}, // Limbu
    {0x19D0, 0x19D9}, // New Tai Lue
    {0x1A80, 0x1A89}, // Tai Tham Hora
    {0x1A90, 0x1A99}, // Tai Tham Tham
    {0x1B50, 0x1B59}, // Balinese
    {0x1BB0, 0x1BB9}, // Sundanese
    {0x1C40, 0x1C49}, // Lepcha
    {0x1C50, 0x1C59}, // Ol Chiki
    {0xA620, 0xA629}, // Vai
    {0xA8D0, 0xA8D9}, // Saurashtra
    {0xA900, 0xA909}, // Kayah Li
    {0xA9D0, 0xA9D9}, // Javanese
    {0xA9F0, 0xA9F9}, // Myanmar Tai Laing
    {0xAA50, 0xAA59}, // Cham
    {0xABF0, 0xABF9}, // Meetei Mayek
    {0xFF10, 0xFF19}, // Fullwidth
    {0x104A0, 0x104A9}, // Osmanya
    {0x10D30, 0x10D39}, // Hanifi Rohingya
    {0x10D40, 0x10D49}, // Garay
    {0x11066, 0x1106F}, // Brahmi
    {0x110F0, 0x110F9}, // Sora Sompeng
    {0x11136, 0x1113F}, // Chakma
    {0x111D0, 0x111D9}, // Sharada
    {0x112F0, 0x112F9}, // KhudaWadi
    {0x11450, 0x11459}, // Newa
    {0x114D0, 0x114D9}, // Tirhuta
    {0x11650, 0x11659}, // Modi
    {0x116C0, 0x116C9}, // Takri
    {0x116D0, 0x116E3}, // Myanmar Pao + Eastern Pwo Karen
    {0x11730, 0x11739}, // Ahom
    {0x118E0, 0x118E9}, // Warang Citi
    {0x11950, 0x11959}, // Dives Akuru
    {0x11BF0, 0x11BF9}, // Sunuwar
    {0x11C50, 0x11C59}, // Bhaiksuki
    {0x11D50, 0x11D59}, // Masaram Gondi
    {0x11DA0, 0x11DA9}, // Gunjala Gondi
    {0x11F50, 0x11F59}, // Kawi
    {0x16130, 0x16139}, // Gurung Khema
    {0x16A60, 0x16A69}, // Mro
    {0x16AC0, 0x16AC9}, // Tangsa
    {0x16B50, 0x16B59}, // Pahawh Hmong
    {0x16D70, 0x16D79}, // Kirat Rai
    {0x1CCF0, 0x1CCF9}, // Outlined (astral)
    {0x1D7CE, 0x1D7FF}, // Mathematical styles (astral)
    {0x1E140, 0x1E149}, // Nyiakeng Puachue Hmong
    {0x1E2F0, 0x1E2F9}, // Wancho
    {0x1E4F0, 0x1E4F9}, // Nag Mundari
    {0x1E5F1, 0x1E5FA}, // Ol Onal
    {0x1E950, 0x1E959}, // Adlam
    {0x1FBF0, 0x1FBF9}, // Segmented (astral)
}};

// 0-9 for a decimal digit, or -1. Binary search over the sorted ranges.
int decimalDigitValue(std::uint32_t codePoint) noexcept
{
    std::size_t low = 0;
    std::size_t high = digitRanges.size();
    while (low < high)
    {
        const std::size_t mid = low + (high - low) / 2;
        const DigitRange range = digitRanges[mid];
        if (codePoint < range.first)
        {
            high = mid;
        }
        else if (codePoint > range.last)
        {
            low = mid + 1;
        }
        else
        {
            return static_cast<int>((codePoint - range.first) % 10);
        }
    }
    return -1;
}

// Simple (1:1) case folding, no locale and no ICU. The common scripts are
// spelled out as regular ranges; everything else falls back to Qt's bundled
// simple case-folded mapping (still 1:1, e.g. Greek Extended, Latin
// Extended-B+, Cyrillic Supplement, Cherokee, fullwidth letters).
// Multi-character folds (ß -> ss, İ -> i + combining dot) are not expanded.
std::uint32_t foldCodePoint(std::uint32_t codePoint) noexcept
{
    if (codePoint >= u'A' && codePoint <= u'Z')
    {
        return codePoint + (u'a' - u'A');
    }
    switch (codePoint)
    {
    case 0x00B5: // µ MICRO SIGN folds to μ GREEK SMALL LETTER MU
        return 0x03BC;
    case 0x03C2: // ς GREEK FINAL SIGMA folds to σ
        return 0x03C3;
    case 0x017F: // ſ LATIN SMALL LETTER LONG S folds to s
        return 0x0073;
    case 0x0178: // Ÿ -> ÿ
        return 0x00FF;
    case 0x1E9E: // ẞ -> ß
        return 0x00DF;
    case 0x212A: // KELVIN SIGN -> k
        return 0x006B;
    case 0x212B: // ANGSTROM SIGN -> å
        return 0x00E5;
    default:
        break;
    }

    // Latin-1 Supplement: À-Þ except × (multiplication sign) -> +0x20.
    if (codePoint >= 0x00C0 && codePoint <= 0x00DE && codePoint != 0x00D7)
    {
        return codePoint + 0x20;
    }
    // Latin Extended-A: regular upper/lower pairs. The parity flips twice
    // (Ĺ-Ň are odd, Ŋ-Ŷ are even); İ (0130) has no simple lowercase mapping
    // and is left to the fallback, as are Ź-Ž (0179-017E, odd uppers).
    if (codePoint >= 0x0100 && codePoint <= 0x012E && (codePoint & 1) == 0)
    {
        return codePoint + 1;
    }
    if (codePoint >= 0x0132 && codePoint <= 0x0137 && (codePoint & 1) == 0)
    {
        return codePoint + 1;
    }
    if (codePoint >= 0x0139 && codePoint <= 0x0148 && (codePoint & 1) == 1)
    {
        return codePoint + 1;
    }
    if (codePoint >= 0x014A && codePoint <= 0x0177 && (codePoint & 1) == 0)
    {
        return codePoint + 1;
    }
    // Cyrillic: Ѐ-Џ -> ѐ-џ (+0x50, includes Ёё, Єє/Ukr AE, Іі, Її),
    // А-Я -> а-я (+0x20).
    if (codePoint >= 0x0400 && codePoint <= 0x042F)
    {
        return codePoint + (codePoint <= 0x040F ? 0x50 : 0x20);
    }
    // Cyrillic pairs (Ѡ-ҁ, Ґ-ҏ ranges are even code points), except the
    // palochka block: Ӏ (04C0) has no adjacent pair and Ӂ-ӎ (04C1-04CE)
    // are odd uppers. The fallback handles 04C0/04CF.
    if (codePoint >= 0x0460 && codePoint <= 0x0481 && (codePoint & 1) == 0)
    {
        return codePoint + 1;
    }
    if (codePoint >= 0x04A0 && codePoint <= 0x04BF && (codePoint & 1) == 0)
    {
        return codePoint + 1;
    }
    if (codePoint >= 0x04C1 && codePoint <= 0x04CE && (codePoint & 1) == 1)
    {
        return codePoint + 1;
    }
    if (codePoint >= 0x04D0 && codePoint <= 0x04FF && (codePoint & 1) == 0)
    {
        return codePoint + 1;
    }
    // Greek: Ά/ΈΉΊ/Ό/ΎΏ with tonos, then Α-Ρ and Σ-Ϋ (+0x20, Σ->σ).
    if (codePoint == 0x0386)
    {
        return 0x03AC;
    }
    if (codePoint >= 0x0388 && codePoint <= 0x038A)
    {
        return codePoint + 0x25;
    }
    if (codePoint == 0x038C)
    {
        return codePoint + 0x40;
    }
    if (codePoint >= 0x038E && codePoint <= 0x038F)
    {
        return codePoint + 0x3F;
    }
    if (codePoint >= 0x0391 && codePoint <= 0x03A1)
    {
        return codePoint + 0x20;
    }
    if (codePoint >= 0x03A3 && codePoint <= 0x03AB)
    {
        return codePoint + 0x20;
    }
    // Cased astral scripts with a simple offset; other astral letters
    // (e.g. mathematical alphanumeric symbols) compare by code point.
    if (codePoint >= 0x10400 && codePoint <= 0x10427) // Deseret capitals
    {
        return codePoint + 0x28;
    }
    if (codePoint >= 0x1E900 && codePoint <= 0x1E921) // Adlam capitals
    {
        return codePoint + 0x22;
    }

    if (codePoint <= 0xFFFF)
    {
        return QChar(static_cast<char16_t>(codePoint)).toCaseFolded().unicode();
    }
    return codePoint;
}

enum class TokenKind : std::uint8_t
{
    End,
    Char,
    Number,
};

struct Token
{
    TokenKind kind = TokenKind::End;
    std::uint64_t value = 0; // numeric value for Number, folded code point for Char
    // Number: digits in the run (not UTF-16 units, so an astral digit counts
    // once). Char: UTF-16 code units consumed.
    std::uint32_t length = 0;
};

// Single tokenizer shared by naturalCompare() and appendNaturalKey(), so
// both always apply exactly the same digit recognition and case folding.
Token nextToken(QStringView text, qsizetype& position) noexcept
{
    const qsizetype size = text.size();
    if (position >= size)
    {
        return {};
    }

    if (decimalDigitValue(decodeAt(text, position).codePoint) >= 0)
    {
        std::uint64_t value = 0;
        bool saturated = false;
        std::uint32_t digits = 0;
        while (position < size)
        {
            const DecodedChar decoded = decodeAt(text, position);
            const int digit = decimalDigitValue(decoded.codePoint);
            if (digit < 0)
            {
                break;
            }
            if (!saturated)
            {
                if (value > (std::numeric_limits<std::uint64_t>::max()
                             - static_cast<std::uint64_t>(digit))
                                / 10)
                {
                    saturated = true;
                }
                else
                {
                    value = value * 10 + static_cast<std::uint64_t>(digit);
                }
            }
            position += static_cast<qsizetype>(decoded.units);
            ++digits;
        }
        const std::uint64_t result = saturated ? std::numeric_limits<std::uint64_t>::max() : value;
        return {TokenKind::Number, result, digits};
    }

    const DecodedChar decoded = decodeAt(text, position);
    position += static_cast<qsizetype>(decoded.units);
    return {TokenKind::Char, foldCodePoint(decoded.codePoint), decoded.units};
}

int compareTokens(const Token& lhs, const Token& rhs) noexcept
{
    if (lhs.kind == TokenKind::End || rhs.kind == TokenKind::End)
    {
        if (lhs.kind == rhs.kind)
        {
            return 0;
        }
        return lhs.kind == TokenKind::End ? -1 : 1;
    }

    // Rank: characters by folded code point, numbers as if they were '0'.
    const auto lhsRank = lhs.kind == TokenKind::Char ? static_cast<std::uint32_t>(lhs.value) : u'0';
    const auto rhsRank = rhs.kind == TokenKind::Char ? static_cast<std::uint32_t>(rhs.value) : u'0';
    if (lhsRank != rhsRank)
    {
        return lhsRank < rhsRank ? -1 : 1;
    }
    if (lhs.kind != rhs.kind)
    {
        return lhs.kind == TokenKind::Number ? -1 : 1; // unreachable: digit chars are number tokens
    }
    if (lhs.value != rhs.value)
    {
        return lhs.value < rhs.value ? -1 : 1;
    }
    if (lhs.length != rhs.length)
    {
        return lhs.length < rhs.length ? -1 : 1;
    }
    return 0;
}

// Code points (max 0x10FFFF) as 3-byte big-endian: memcmp order equals
// code point order, and the number marker '0' ranks exactly like in
// compareTokens.
void appendCodePoint(std::string& key, std::uint32_t codePoint)
{
    key.push_back(static_cast<char>((codePoint >> 16) & 0xFF));
    key.push_back(static_cast<char>((codePoint >> 8) & 0xFF));
    key.push_back(static_cast<char>(codePoint & 0xFF));
}

} // namespace

int naturalCompare(QStringView lhs, QStringView rhs) noexcept
{
    qsizetype lhsPos = 0;
    qsizetype rhsPos = 0;
    for (;;)
    {
        const Token lhsToken = nextToken(lhs, lhsPos);
        const Token rhsToken = nextToken(rhs, rhsPos);
        const int result = compareTokens(lhsToken, rhsToken);
        if (result != 0)
        {
            return result;
        }
        if (lhsToken.kind == TokenKind::End)
        {
            return 0;
        }
    }
}

void appendNaturalKey(QStringView text, std::string& key)
{
    qsizetype position = 0;
    for (;;)
    {
        const Token token = nextToken(text, position);
        switch (token.kind)
        {
        case TokenKind::End:
            return;
        case TokenKind::Char:
            appendCodePoint(key, static_cast<std::uint32_t>(token.value));
            break;
        case TokenKind::Number:
            // '0' cannot appear as a Char token (digit runs are always Number
            // tokens, in any script), so it unambiguously marks a number.
            appendCodePoint(key, u'0');
            for (int shift = 56; shift >= 0; shift -= 8)
            {
                key.push_back(static_cast<char>((token.value >> shift) & 0xFF));
            }
            // Digit count as a fixed-width 32-bit field: memcmp order equals
            // length order for every run length, with no 16-bit cap that
            // could diverge from compareTokens on very long runs.
            for (int shift = 24; shift >= 0; shift -= 8)
            {
                key.push_back(static_cast<char>((token.length >> shift) & 0xFF));
            }
            break;
        }
    }
}

int compareNaturalKeys(std::string_view lhs, std::string_view rhs) noexcept
{
    const std::size_t common = std::min(lhs.size(), rhs.size());
    const int prefix = std::char_traits<char>::compare(lhs.data(), rhs.data(), common);
    if (prefix != 0)
    {
        return prefix < 0 ? -1 : 1;
    }
    if (lhs.size() == rhs.size())
    {
        return 0;
    }
    return lhs.size() < rhs.size() ? -1 : 1;
}

} // namespace fc
