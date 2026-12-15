#include "ViewerSymbols.h"

#include <cstddef>
#include <string_view>

namespace fcsyntax {
namespace {

constexpr qsizetype kMaxResults = 2000;
constexpr qsizetype kMaxLook = 256; // bounded context scans
constexpr int kMaxArrayDepth = 16;

bool isIdentChar(QChar c)
{
    return c == u'_' || c == u'$' || c.isLetterOrNumber();
}

bool isLineSpace(QChar c)
{
    return c == u' ' || c == u'\t' || c == u'\r' || c == u'\f' || c == u'\v';
}

bool equalsAscii(const QString &text, qsizetype start, qsizetype end, std::string_view word)
{
    if (end - start != static_cast<qsizetype>(word.size()))
    {
        return false;
    }
    for (qsizetype i = 0; i < end - start; ++i)
    {
        const auto expected = static_cast<char16_t>(
            static_cast<unsigned char>(word[static_cast<std::size_t>(i)]));
        if (text[start + i].unicode() != expected)
        {
            return false;
        }
    }
    return true;
}

template <std::size_t N>
bool wordInList(const QString &text, qsizetype start, qsizetype end,
                const std::string_view (&words)[N])
{
    for (const std::string_view &word : words)
    {
        if (equalsAscii(text, start, end, word))
        {
            return true;
        }
    }
    return false;
}

constexpr std::string_view kPrefixDeclarationKeywords[] = {
    "class", "struct", "enum", "union", "interface", "trait", "record", "protocol",
    "namespace", "module", "type", "typedef",
    "def", "function", "func", "fun", "fn", "sub", "proc",
};

constexpr std::string_view kVariableKeywords[] = {
    "const", "let", "var", "val", "auto",
};

// Words that put the following token into an expression/call context.
constexpr std::string_view kExpressionKeywords[] = {
    "return", "new", "await", "if", "else", "elif", "for", "foreach", "while", "do",
    "switch", "case", "catch", "throw", "try", "finally", "delete", "typeof", "sizeof",
    "alignof", "instanceof", "in", "of", "is", "and", "or", "not", "yield", "assert",
    "print", "raise", "with", "import", "from", "as", "using", "package", "export",
    "default", "extends", "implements", "where", "when", "goto", "break", "continue",
    "co_await", "co_return", "co_yield", "go", "defer", "range", "select", "echo",
    "except", "pass", "global", "nonlocal", "del", "lambda", "async", "unless", "until",
    "match", "loop",
};

qsizetype previousNonSpaceOnLine(const QString &text, qsizetype pos)
{
    qsizetype i = pos;
    while (i > 0)
    {
        const QChar c = text[i - 1];
        if (c == u'\n')
        {
            return -1;
        }
        if (!isLineSpace(c))
        {
            return i - 1;
        }
        --i;
    }
    return -1;
}

qsizetype nextNonSpaceOnLine(const QString &text, qsizetype pos)
{
    const qsizetype n = text.size();
    qsizetype i = pos;
    while (i < n)
    {
        const QChar c = text[i];
        if (c == u'\n')
        {
            return -1;
        }
        if (!isLineSpace(c))
        {
            return i;
        }
        ++i;
    }
    return -1;
}

bool previousWordOnLine(const QString &text, qsizetype pos, qsizetype *start, qsizetype *end)
{
    const qsizetype p = previousNonSpaceOnLine(text, pos);
    if (p < 0 || !isIdentChar(text[p]))
    {
        return false;
    }
    qsizetype s = p;
    while (s > 0 && isIdentChar(text[s - 1]))
    {
        --s;
    }
    *start = s;
    *end = p + 1;
    return true;
}

bool isAtLineStart(const QString &text, qsizetype pos)
{
    qsizetype i = pos;
    while (i > 0)
    {
        const QChar c = text[i - 1];
        if (c == u'\n')
        {
            return true;
        }
        if (!isLineSpace(c))
        {
            return false;
        }
        --i;
    }
    return true;
}

bool isTemplateContentChar(QChar c)
{
    return isIdentChar(c) || isLineSpace(c) || c == u',' || c == u':' || c == u'*'
        || c == u'.' || c == u'?' || c == u'[' || c == u']' || c == u'(' || c == u')';
}

// True when closeIndex points at a '>' that closes a type-like <...> list
// (e.g. std::vector<int> or Foo<Bar<Baz>>).
bool looksLikeTemplateClose(const QString &text, qsizetype closeIndex)
{
    qsizetype i = closeIndex;
    int depth = 0;
    qsizetype steps = 0;
    while (i >= 0 && steps < kMaxLook)
    {
        const QChar c = text[i];
        if (c == u'\n')
        {
            return false;
        }
        if (c == u'>')
        {
            ++depth;
        }
        else if (c == u'<')
        {
            --depth;
            if (depth == 0)
            {
                qsizetype nameEnd = i;
                while (nameEnd > 0 && isLineSpace(text[nameEnd - 1]))
                {
                    --nameEnd;
                }
                return nameEnd > 0 && isIdentChar(text[nameEnd - 1]);
            }
            if (depth < 0)
            {
                return false;
            }
        }
        else if (!isTemplateContentChar(c))
        {
            return false;
        }
        --i;
        ++steps;
    }
    return false;
}

// True when closeBracket points at a ']' of a type array suffix such as
// int[] or int[,] (not an index expression like arr[i]).
bool arrayTypeBefore(const QString &text, qsizetype closeBracket, int depthLimit)
{
    if (depthLimit > kMaxArrayDepth)
    {
        return false;
    }
    qsizetype i = closeBracket;
    int depth = 0;
    qsizetype steps = 0;
    while (i >= 0 && steps < kMaxLook)
    {
        const QChar c = text[i];
        if (c == u'\n')
        {
            return false;
        }
        if (c == u']')
        {
            ++depth;
        }
        else if (c == u'[')
        {
            --depth;
            if (depth == 0)
            {
                qsizetype typeEnd = i;
                while (typeEnd > 0 && isLineSpace(text[typeEnd - 1]))
                {
                    --typeEnd;
                }
                if (typeEnd <= 0)
                {
                    return false;
                }
                const QChar before = text[typeEnd - 1];
                if (before == u']')
                {
                    return arrayTypeBefore(text, typeEnd - 1, depthLimit + 1);
                }
                if (before == u'>')
                {
                    return looksLikeTemplateClose(text, typeEnd - 1);
                }
                if (!isIdentChar(before))
                {
                    return false;
                }
                qsizetype start = typeEnd - 1;
                while (start > 0 && isIdentChar(text[start - 1]))
                {
                    --start;
                }
                return !wordInList(text, start, typeEnd, kExpressionKeywords);
            }
            if (depth < 0)
            {
                return false;
            }
        }
        else if (depth > 0)
        {
            if (!c.isDigit() && !isLineSpace(c) && c != u',')
            {
                return false;
            }
        }
        --i;
        ++steps;
    }
    return false;
}

// Walks back from a pointer/reference operator to the type or modifier
// that precedes it.
bool typeBeforePointer(const QString &text, qsizetype pointerIndex)
{
    qsizetype i = pointerIndex;
    qsizetype steps = 0;
    while (i >= 0 && steps < kMaxLook)
    {
        const QChar c = text[i];
        if (c == u'\n')
        {
            return false;
        }
        if (isLineSpace(c) || c == u'*' || c == u'&')
        {
            --i;
            ++steps;
            continue;
        }
        if (c == u'>')
        {
            return looksLikeTemplateClose(text, i);
        }
        if (c == u']')
        {
            return arrayTypeBefore(text, i, 0);
        }
        if (isIdentChar(c))
        {
            const qsizetype end = i + 1;
            qsizetype start = i;
            while (start > 0 && isIdentChar(text[start - 1]))
            {
                --start;
            }
            return !wordInList(text, start, end, kExpressionKeywords);
        }
        return false;
    }
    return false;
}

// Detects the Go method form func (receiver) Name(...).
bool hasGoFuncReceiver(const QString &text, qsizetype closeParen)
{
    qsizetype i = closeParen;
    qsizetype steps = 0;
    int depth = 0;
    while (i >= 0 && steps < kMaxLook)
    {
        const QChar c = text[i];
        if (c == u'\n')
        {
            return false;
        }
        if (c == u')')
        {
            ++depth;
        }
        else if (c == u'(')
        {
            --depth;
            if (depth == 0)
            {
                qsizetype wordEnd = i;
                while (wordEnd > 0 && isLineSpace(text[wordEnd - 1]))
                {
                    --wordEnd;
                }
                if (wordEnd <= 0 || !isIdentChar(text[wordEnd - 1]))
                {
                    return false;
                }
                qsizetype wordStart = wordEnd - 1;
                while (wordStart > 0 && isIdentChar(text[wordStart - 1]))
                {
                    --wordStart;
                }
                return equalsAscii(text, wordStart, wordEnd, "func");
            }
        }
        --i;
        ++steps;
    }
    return false;
}

bool isDeclarationAt(const QString &text, qsizetype pos, qsizetype length)
{
    const qsizetype end = pos + length;
    const qsizetype prevIdx = previousNonSpaceOnLine(text, pos);
    const QChar prevChar = prevIdx >= 0 ? text[prevIdx] : QChar();
    const qsizetype nextIdx = nextNonSpaceOnLine(text, end);
    const QChar nextChar = nextIdx >= 0 ? text[nextIdx] : QChar();

    // Python/JS style assignment at the start of a significant line.
    if (isAtLineStart(text, pos) && nextIdx >= 0)
    {
        if (nextChar == u'=')
        {
            const QChar after = nextIdx + 1 < text.size() ? text[nextIdx + 1] : QChar();
            if (after != u'=' && after != u'>')
            {
                return true;
            }
        }
        else if (nextChar == u':' && nextIdx + 1 < text.size() && text[nextIdx + 1] == u'=')
        {
            return true;
        }
    }

    bool nextIsDeclarator = false;
    if (nextIdx >= 0)
    {
        if (nextChar == u';' || nextChar == u':' || nextChar == u'[' || nextChar == u','
            || nextChar == u')')
        {
            nextIsDeclarator = true;
        }
        else if (nextChar == u'=')
        {
            const QChar after = nextIdx + 1 < text.size() ? text[nextIdx + 1] : QChar();
            nextIsDeclarator = after != u'=' && after != u'>';
        }
    }

    qsizetype prevWordStart = -1;
    qsizetype prevWordEnd = -1;
    const bool hasPrevWord = previousWordOnLine(text, pos, &prevWordStart, &prevWordEnd);

    if (hasPrevWord)
    {
        if (wordInList(text, prevWordStart, prevWordEnd, kPrefixDeclarationKeywords))
        {
            return true;
        }
        if (nextIsDeclarator && wordInList(text, prevWordStart, prevWordEnd, kVariableKeywords))
        {
            return true;
        }
    }

    // Go method declaration: func (receiver) Name(...)
    if (prevIdx >= 0 && prevChar == u')' && hasGoFuncReceiver(text, prevIdx))
    {
        return true;
    }

    bool prevType = false;
    if (hasPrevWord)
    {
        prevType = !wordInList(text, prevWordStart, prevWordEnd, kExpressionKeywords);
    }
    else if (prevIdx >= 0)
    {
        if (prevChar == u'*' || prevChar == u'&')
        {
            // A spaced "a * b" / "a & b" is multiplication/bitwise, not a
            // pointer or reference type.
            const bool spaceBeforeOp = prevIdx > 0 && isLineSpace(text[prevIdx - 1]);
            const bool spaceAfterOp = pos > 0 && isLineSpace(text[pos - 1]);
            const bool doubleAmp = prevChar == u'&' && prevIdx > 0 && text[prevIdx - 1] == u'&';
            if (doubleAmp)
            {
                // "&&" is only a type suffix when attached to the previous
                // token (Foo&& x =), not an expression (a && b()).
                const bool attached = prevIdx > 1 && isIdentChar(text[prevIdx - 2]);
                if (nextIsDeclarator && attached)
                {
                    prevType = typeBeforePointer(text, prevIdx);
                }
            }
            else if (!(spaceBeforeOp && spaceAfterOp))
            {
                prevType = typeBeforePointer(text, prevIdx);
            }
        }
        else if (prevChar == u'>')
        {
            prevType = looksLikeTemplateClose(text, prevIdx);
        }
        else if (prevChar == u']')
        {
            prevType = arrayTypeBefore(text, prevIdx, 0);
        }
    }

    if (!prevType)
    {
        return false;
    }

    // Function/method declaration: Type Name(...) with a non-empty prefix.
    if (nextChar == u'(')
    {
        return true;
    }

    // C-like variable/field/parameter: Type Name = ; : [ , )
    return nextIsDeclarator;
}

} // namespace

SymbolAnalysis analyzeSymbolAt(const QString &text, int position)
{
    SymbolAnalysis result;
    const qsizetype n = text.size();
    if (n <= 0 || position < 0 || position > n)
    {
        return result;
    }

    // Boundary handling: the caret may sit on the first character, inside
    // the identifier, or right after its last character.
    qsizetype probe = position;
    if (probe >= n || !isIdentChar(text[probe]))
    {
        if (probe > 0 && isIdentChar(text[probe - 1]))
        {
            --probe;
        }
        else
        {
            return result;
        }
    }

    qsizetype start = probe;
    while (start > 0 && isIdentChar(text[start - 1]))
    {
        --start;
    }
    qsizetype end = probe + 1;
    while (end < n && isIdentChar(text[end]))
    {
        ++end;
    }

    result.name = text.mid(start, end - start);
    result.start = static_cast<int>(start);
    result.length = static_cast<int>(end - start);

    enum class ScanState
    {
        Code,
        LineComment,
        BlockComment,
        DoubleQuote,
        SingleQuote,
        Backtick,
    };

    ScanState state = ScanState::Code;
    const qsizetype nameLength = result.name.size();
    qsizetype i = 0;
    while (i < n)
    {
        if (result.declarations.size() + result.usages.size() >= kMaxResults)
        {
            break;
        }
        const QChar c = text[i];

        if (state != ScanState::Code)
        {
            if (state == ScanState::LineComment)
            {
                if (c == u'\n' || c == u'\r')
                {
                    state = ScanState::Code;
                }
                ++i;
                continue;
            }
            if (state == ScanState::BlockComment)
            {
                if (c == u'*' && i + 1 < n && text[i + 1] == u'/')
                {
                    state = ScanState::Code;
                    i += 2;
                }
                else
                {
                    ++i;
                }
                continue;
            }
            // Quoted literal: ", ' or `
            const QChar quote = state == ScanState::DoubleQuote
                ? QChar(u'"')
                : (state == ScanState::SingleQuote ? QChar(u'\'') : QChar(u'`'));
            if (c == u'\\')
            {
                i += (i + 1 < n) ? 2 : 1;
                continue;
            }
            if (c == quote)
            {
                state = ScanState::Code;
                ++i;
                continue;
            }
            if (state != ScanState::Backtick && (c == u'\n' || c == u'\r'))
            {
                state = ScanState::Code;
            }
            ++i;
            continue;
        }

        // Code state.
        if (c == u'/' && i + 1 < n)
        {
            if (text[i + 1] == u'/')
            {
                state = ScanState::LineComment;
                i += 2;
                continue;
            }
            if (text[i + 1] == u'*')
            {
                state = ScanState::BlockComment;
                i += 2;
                continue;
            }
        }
        if (c == u'#')
        {
            state = ScanState::LineComment;
            ++i;
            continue;
        }
        if (c == u'"')
        {
            state = ScanState::DoubleQuote;
            ++i;
            continue;
        }
        if (c == u'\'')
        {
            // C++14 digit separator (1'000) starts after a numeric token.
            bool digitSeparator = false;
            if (i > 0 && isIdentChar(text[i - 1]))
            {
                qsizetype tokenStart = i - 1;
                while (tokenStart > 0 && isIdentChar(text[tokenStart - 1]))
                {
                    --tokenStart;
                }
                digitSeparator = text[tokenStart].isDigit();
            }
            if (!digitSeparator)
            {
                state = ScanState::SingleQuote;
            }
            ++i;
            continue;
        }
        if (c == u'`')
        {
            state = ScanState::Backtick;
            ++i;
            continue;
        }
        if (isIdentChar(c))
        {
            qsizetype tokenEnd = i + 1;
            while (tokenEnd < n && isIdentChar(text[tokenEnd]))
            {
                ++tokenEnd;
            }
            const qsizetype tokenLength = tokenEnd - i;
            if (tokenLength == nameLength)
            {
                bool matches = true;
                for (qsizetype k = 0; k < tokenLength; ++k)
                {
                    if (text[i + k] != result.name[k])
                    {
                        matches = false;
                        break;
                    }
                }
                if (matches)
                {
                    const int tokenStart = static_cast<int>(i);
                    if (isDeclarationAt(text, i, tokenLength))
                    {
                        result.declarations.append(tokenStart);
                    }
                    else
                    {
                        result.usages.append(tokenStart);
                    }
                }
            }
            i = tokenEnd;
            continue;
        }
        ++i;
    }

    return result;
}

} // namespace fcsyntax
