#include "fccore/NaturalCompare.h"

#include <QChar>

#include <algorithm>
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
    std::uint32_t length = 0; // code units consumed
};

Token nextToken(QStringView text, qsizetype& position) noexcept
{
    const qsizetype size = text.size();
    if (position >= size)
    {
        return {};
    }

    const char16_t* data = text.utf16();
    if (data[position] >= u'0' && data[position] <= u'9')
    {
        const qsizetype start = position;
        std::uint64_t value = 0;
        bool saturated = false;
        while (position < size && data[position] >= u'0' && data[position] <= u'9')
        {
            const auto digit = static_cast<std::uint64_t>(data[position] - u'0');
            if (!saturated)
            {
                if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10)
                {
                    saturated = true;
                }
                else
                {
                    value = value * 10 + digit;
                }
            }
            ++position;
        }
        const std::uint64_t result = saturated ? std::numeric_limits<std::uint64_t>::max() : value;
        return {TokenKind::Number, result, static_cast<std::uint32_t>(position - start)};
    }

    const char16_t first = data[position];
    if (isHighSurrogate(first) && position + 1 < size && isLowSurrogate(data[position + 1]))
    {
        // Astral code point: compare by value (no simple fold table for the
        // rare cased astral scripts; BMP folding below covers the rest).
        const auto codePoint = static_cast<std::uint32_t>(0x10000)
            + ((static_cast<std::uint32_t>(first) - 0xD800) << 10)
            + (static_cast<std::uint32_t>(data[position + 1]) - 0xDC00);
        position += 2;
        return {TokenKind::Char, codePoint, 2};
    }
    ++position;
    return {TokenKind::Char, QChar(first).toLower().unicode(), 1};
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

    // Rank: characters by folded code unit, numbers as if they were '0'.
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

// Big-endian UTF-16 unit keeps byte-wise (memcmp) order equal to unit order.
void appendUnit(std::string& key, char16_t unit)
{
    key.push_back(static_cast<char>(unit >> 8));
    key.push_back(static_cast<char>(unit & 0xFF));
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
            // tokens), so it unambiguously marks a number.
            appendCodePoint(key, u'0');
            for (int shift = 56; shift >= 0; shift -= 8)
            {
                key.push_back(static_cast<char>((token.value >> shift) & 0xFF));
            }
            {
                const auto length = static_cast<std::uint16_t>(
                    std::min<std::uint32_t>(token.length, std::numeric_limits<std::uint16_t>::max()));
                appendUnit(key, length);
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
