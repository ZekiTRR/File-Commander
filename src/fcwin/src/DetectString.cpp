#include "fcwin/DetectString.h"

#include "fcwin/TcPluginApi.h"

#include <QByteArray>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <cstdint>
#include <limits>
#include <utility>

namespace fc::win {
namespace {

constexpr qint64 kDetectFileProbeBytes = 8192;
constexpr qint64 kMaxByteIndex = 8191;

enum class TokenKind
{
    End,
    Number,
    String,
    Ident,
    ByteIndex,
    LParen,
    RParen,
    Not,
    And,
    Or,
    Eq,
    Ne,
    Lt,
    Gt,
    Le,
    Ge,
};

struct Token
{
    TokenKind kind = TokenKind::End;
    qint64 number = 0;
    QString text;
};

bool isComparisonOp(TokenKind kind)
{
    return kind == TokenKind::Eq || kind == TokenKind::Ne || kind == TokenKind::Lt || kind == TokenKind::Gt
        || kind == TokenKind::Le || kind == TokenKind::Ge;
}

// Lazily opens/reads the target file so detect strings that only use EXT or
// SIZE never touch the file contents.
class FileProbe
{
public:
    explicit FileProbe(QString path)
        : m_path(std::move(path))
    {
    }

    qint64 size()
    {
        if (!m_sizeKnown)
        {
            const QFileInfo info(m_path);
            m_size = info.exists() ? info.size() : 0;
            m_sizeKnown = true;
        }
        return m_size;
    }

    // Returns the byte value 0..255, or -1 when the byte cannot be read
    // (missing/unreadable file or index past the probed data).
    int byteAt(qint64 index)
    {
        if (index < 0 || index > kMaxByteIndex)
        {
            return -1;
        }
        const QByteArray& data = probeData();
        if (index >= static_cast<qint64>(data.size()))
        {
            return -1;
        }
        return static_cast<unsigned char>(data.at(static_cast<qsizetype>(index)));
    }

    bool contains(const QString& needle, bool caseSensitive)
    {
        const QByteArray pattern = needle.toLocal8Bit();
        if (pattern.isEmpty())
        {
            return true;
        }
        const QByteArray& data = probeData();
        if (data.isEmpty())
        {
            return false;
        }
        if (caseSensitive)
        {
            return data.indexOf(pattern) >= 0;
        }
        return data.toLower().indexOf(pattern.toLower()) >= 0;
    }

private:
    const QByteArray& probeData()
    {
        if (!m_dataLoaded)
        {
            m_dataLoaded = true;
            if (!m_path.isEmpty())
            {
                QFile file(m_path);
                if (file.open(QIODevice::ReadOnly))
                {
                    m_data = file.read(kDetectFileProbeBytes);
                }
            }
        }
        return m_data;
    }

    QString m_path;
    bool m_sizeKnown = false;
    qint64 m_size = 0;
    bool m_dataLoaded = false;
    QByteArray m_data;
};

class Lexer
{
public:
    explicit Lexer(const QString& input)
        : m_input(input)
    {
    }

    Token next()
    {
        if (m_failed)
        {
            return {};
        }
        skipSpaces();
        if (m_pos >= m_input.size())
        {
            return Token{};
        }
        const QChar ch = m_input.at(m_pos);
        switch (ch.unicode())
        {
        case '(':
            ++m_pos;
            return Token{TokenKind::LParen, 0, {}};
        case ')':
            ++m_pos;
            return Token{TokenKind::RParen, 0, {}};
        case '&':
            ++m_pos;
            return Token{TokenKind::And, 0, {}};
        case '|':
            ++m_pos;
            return Token{TokenKind::Or, 0, {}};
        case '=':
            ++m_pos;
            return Token{TokenKind::Eq, 0, {}};
        case '!':
            if (m_pos + 1 < m_input.size() && m_input.at(m_pos + 1) == QLatin1Char('='))
            {
                m_pos += 2;
                return Token{TokenKind::Ne, 0, {}};
            }
            ++m_pos;
            return Token{TokenKind::Not, 0, {}};
        case '<':
            if (m_pos + 1 < m_input.size() && m_input.at(m_pos + 1) == QLatin1Char('='))
            {
                m_pos += 2;
                return Token{TokenKind::Le, 0, {}};
            }
            ++m_pos;
            return Token{TokenKind::Lt, 0, {}};
        case '>':
            if (m_pos + 1 < m_input.size() && m_input.at(m_pos + 1) == QLatin1Char('='))
            {
                m_pos += 2;
                return Token{TokenKind::Ge, 0, {}};
            }
            ++m_pos;
            return Token{TokenKind::Gt, 0, {}};
        case '"':
            return lexString();
        case '[':
            return lexByteIndex();
        default:
            break;
        }
        if (ch.isDigit())
        {
            return lexNumber();
        }
        if (ch.isLetter() || ch == QLatin1Char('_'))
        {
            return lexIdentifier();
        }
        fail(QStringLiteral("unexpected character '%1'").arg(ch));
        return {};
    }

    [[nodiscard]] bool failed() const
    {
        return m_failed;
    }

    [[nodiscard]] QString error() const
    {
        return m_error;
    }

private:
    void fail(const QString& message)
    {
        if (!m_failed)
        {
            m_failed = true;
            m_error = message;
        }
    }

    void skipSpaces()
    {
        while (m_pos < m_input.size() && m_input.at(m_pos).isSpace())
        {
            ++m_pos;
        }
    }

    Token lexString()
    {
        ++m_pos; // opening quote
        QString text;
        bool closed = false;
        while (m_pos < m_input.size())
        {
            const QChar ch = m_input.at(m_pos++);
            if (ch == QLatin1Char('\\'))
            {
                if (m_pos >= m_input.size())
                {
                    fail(QStringLiteral("unterminated escape sequence in string"));
                    return {};
                }
                const QChar escaped = m_input.at(m_pos++);
                switch (escaped.unicode())
                {
                case 'n':
                    text.append(QLatin1Char('\n'));
                    break;
                case 'r':
                    text.append(QLatin1Char('\r'));
                    break;
                case 't':
                    text.append(QLatin1Char('\t'));
                    break;
                default:
                    // \" \\ and any unknown escape keep the escaped character.
                    text.append(escaped);
                    break;
                }
            }
            else if (ch == QLatin1Char('"'))
            {
                closed = true;
                break;
            }
            else
            {
                text.append(ch);
            }
        }
        if (!closed)
        {
            fail(QStringLiteral("unterminated string literal"));
            return {};
        }
        return Token{TokenKind::String, 0, text};
    }

    Token lexByteIndex()
    {
        ++m_pos; // '['
        qint64 value = 0;
        bool anyDigit = false;
        while (m_pos < m_input.size() && m_input.at(m_pos).isDigit())
        {
            const int digit = m_input.at(m_pos).unicode() - '0';
            if (value > (std::numeric_limits<qint64>::max() - digit) / 10)
            {
                fail(QStringLiteral("byte index is too large"));
                return {};
            }
            value = value * 10 + digit;
            anyDigit = true;
            ++m_pos;
        }
        if (!anyDigit)
        {
            fail(QStringLiteral("invalid byte index in []"));
            return {};
        }
        if (m_pos >= m_input.size() || m_input.at(m_pos) != QLatin1Char(']'))
        {
            fail(QStringLiteral("missing ']' after byte index"));
            return {};
        }
        ++m_pos;
        if (value < 0 || value > kMaxByteIndex)
        {
            fail(QStringLiteral("byte index %1 is out of range (0..%2)").arg(value).arg(kMaxByteIndex));
            return {};
        }
        return Token{TokenKind::ByteIndex, value, {}};
    }

    Token lexNumber()
    {
        qint64 value = 0;
        while (m_pos < m_input.size() && m_input.at(m_pos).isDigit())
        {
            const int digit = m_input.at(m_pos).unicode() - '0';
            if (value > (std::numeric_limits<qint64>::max() - digit) / 10)
            {
                fail(QStringLiteral("number is too large"));
                return {};
            }
            value = value * 10 + digit;
            ++m_pos;
        }
        if (m_pos < m_input.size())
        {
            const QChar suffix = m_input.at(m_pos).toUpper();
            qint64 multiplier = 1;
            if (suffix == QLatin1Char('K'))
            {
                multiplier = 1024LL;
            }
            else if (suffix == QLatin1Char('M'))
            {
                multiplier = 1024LL * 1024LL;
            }
            else if (suffix == QLatin1Char('G'))
            {
                multiplier = 1024LL * 1024LL * 1024LL;
            }
            if (multiplier > 1)
            {
                if (value > std::numeric_limits<qint64>::max() / multiplier)
                {
                    fail(QStringLiteral("number is too large"));
                    return {};
                }
                value *= multiplier;
                ++m_pos;
            }
        }
        return Token{TokenKind::Number, value, {}};
    }

    Token lexIdentifier()
    {
        const qsizetype start = m_pos;
        while (m_pos < m_input.size())
        {
            const QChar ch = m_input.at(m_pos);
            if (ch.isLetterOrNumber() || ch == QLatin1Char('_'))
            {
                ++m_pos;
            }
            else
            {
                break;
            }
        }
        return Token{TokenKind::Ident, 0, m_input.mid(start, m_pos - start)};
    }

    const QString& m_input;
    qsizetype m_pos = 0;
    bool m_failed = false;
    QString m_error;
};

enum class ValueKind
{
    Invalid,
    Number,
    String,
    Find,
};

struct Value
{
    ValueKind kind = ValueKind::Invalid;
    qint64 number = 0;
    QString text;
    bool ext = false; // EXT operand: string comparisons are case-insensitive
    bool findCaseSensitive = true;

    static Value fromNumber(qint64 value)
    {
        Value result;
        result.kind = ValueKind::Number;
        result.number = value;
        return result;
    }

    static Value fromString(QString value)
    {
        Value result;
        result.kind = ValueKind::String;
        result.text = std::move(value);
        return result;
    }
};

bool applyOrder(int comparison, TokenKind op)
{
    switch (op)
    {
    case TokenKind::Eq:
        return comparison == 0;
    case TokenKind::Ne:
        return comparison != 0;
    case TokenKind::Lt:
        return comparison < 0;
    case TokenKind::Gt:
        return comparison > 0;
    case TokenKind::Le:
        return comparison <= 0;
    case TokenKind::Ge:
        return comparison >= 0;
    default:
        return false;
    }
}

QString extensionOf(const QString& filePath)
{
    const QString fileName = QFileInfo(filePath).fileName();
    const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot >= fileName.size() - 1)
    {
        return {};
    }
    return fileName.mid(dot + 1);
}

class Parser
{
public:
    Parser(const QString& input, const QString& filePath, int showFlags, bool force)
        : m_input(input)
        , m_filePath(filePath)
        , m_probe(filePath)
        , m_showFlags(showFlags)
        , m_force(force)
        , m_lexer(input)
    {
    }

    bool parse()
    {
        if (m_input.trimmed().isEmpty())
        {
            return true;
        }
        const bool result = parseOr();
        if (failed())
        {
            return false;
        }
        if (peek().kind != TokenKind::End)
        {
            fail(QStringLiteral("unexpected token after end of detect expression"));
            return false;
        }
        return result && !failed();
    }

    [[nodiscard]] QString error() const
    {
        return m_error;
    }

private:
    void fail(const QString& message)
    {
        if (m_error.isEmpty())
        {
            m_error = message;
        }
    }

    bool failed() const
    {
        return !m_error.isEmpty();
    }

    const Token& peek()
    {
        if (!m_hasCurrent)
        {
            m_current = m_lexer.next();
            m_hasCurrent = true;
            if (m_lexer.failed())
            {
                fail(m_lexer.error());
            }
        }
        return m_current;
    }

    void consume()
    {
        m_hasCurrent = false;
    }

    bool parseOr()
    {
        bool left = parseAnd();
        if (failed())
        {
            return false;
        }
        while (peek().kind == TokenKind::Or)
        {
            consume();
            const bool right = parseAnd();
            if (failed())
            {
                return false;
            }
            left = left || right;
        }
        return left;
    }

    bool parseAnd()
    {
        bool left = parseNot();
        if (failed())
        {
            return false;
        }
        while (peek().kind == TokenKind::And)
        {
            consume();
            const bool right = parseNot();
            if (failed())
            {
                return false;
            }
            left = left && right;
        }
        return left;
    }

    bool parseNot()
    {
        if (peek().kind == TokenKind::Not)
        {
            consume();
            const bool value = parseNot();
            if (failed())
            {
                return false;
            }
            return !value;
        }
        return parseComparison();
    }

    bool parseComparison()
    {
        const Value left = parseValue();
        if (failed())
        {
            return false;
        }
        if (left.kind == ValueKind::Find)
        {
            const TokenKind op = peek().kind;
            if (failed())
            {
                return false;
            }
            if (op != TokenKind::Eq && op != TokenKind::Ne)
            {
                fail(QStringLiteral("FIND/FINDI expects '=' or '!=' followed by a search string"));
                return false;
            }
            consume();
            const Value right = parseValue();
            if (failed())
            {
                return false;
            }
            if (right.kind != ValueKind::String)
            {
                fail(QStringLiteral("FIND/FINDI expects a quoted search string"));
                return false;
            }
            const bool found = m_probe.contains(right.text, left.findCaseSensitive);
            return op == TokenKind::Eq ? found : !found;
        }
        const TokenKind op = peek().kind;
        if (failed())
        {
            return false;
        }
        if (isComparisonOp(op))
        {
            consume();
            const Value right = parseValue();
            if (failed())
            {
                return false;
            }
            return compare(left, op, right);
        }
        return truthy(left);
    }

    Value parseValue()
    {
        const Token token = peek();
        if (failed())
        {
            return {};
        }
        switch (token.kind)
        {
        case TokenKind::Number:
            consume();
            return Value::fromNumber(token.number);
        case TokenKind::String:
            consume();
            return Value::fromString(token.text);
        case TokenKind::ByteIndex: {
            consume();
            const int byte = m_probe.byteAt(token.number);
            if (byte < 0)
            {
                return {};
            }
            return Value::fromNumber(byte);
        }
        case TokenKind::LParen: {
            consume();
            const bool inside = parseOr();
            if (failed())
            {
                return {};
            }
            if (peek().kind != TokenKind::RParen)
            {
                fail(QStringLiteral("expected ')'"));
                return {};
            }
            consume();
            return Value::fromNumber(inside ? 1 : 0);
        }
        case TokenKind::Ident:
            consume();
            return parseKeyword(token.text);
        default:
            fail(QStringLiteral("expected a value or condition"));
            return {};
        }
    }

    Value parseKeyword(const QString& identifier)
    {
        const QString keyword = identifier.toUpper();
        if (keyword == QStringLiteral("EXT"))
        {
            Value value = Value::fromString(extensionOf(m_filePath));
            value.ext = true;
            return value;
        }
        if (keyword == QStringLiteral("SIZE"))
        {
            return Value::fromNumber(m_probe.size());
        }
        if (keyword == QStringLiteral("FORCE"))
        {
            const bool active = m_force || (m_showFlags & lcp_forceshow) != 0;
            return Value::fromNumber(active ? 1 : 0);
        }
        if (keyword == QStringLiteral("MULTIMEDIA"))
        {
            return Value::fromNumber(1);
        }
        if (keyword == QStringLiteral("FIND") || keyword == QStringLiteral("FINDI"))
        {
            return parseFind(keyword == QStringLiteral("FIND"));
        }
        fail(QStringLiteral("unknown identifier '%1' in detect string").arg(identifier));
        return {};
    }

    Value parseFind(bool caseSensitive)
    {
        const TokenKind next = peek().kind;
        if (failed())
        {
            return {};
        }
        if (next == TokenKind::LParen)
        {
            consume();
            const Token argument = peek();
            if (failed())
            {
                return {};
            }
            if (argument.kind != TokenKind::String)
            {
                fail(QStringLiteral("FIND/FINDI expects a quoted search string"));
                return {};
            }
            consume();
            if (peek().kind != TokenKind::RParen)
            {
                fail(QStringLiteral("expected ')' after FIND/FINDI argument"));
                return {};
            }
            consume();
            return Value::fromNumber(m_probe.contains(argument.text, caseSensitive) ? 1 : 0);
        }
        if (next == TokenKind::Eq)
        {
            consume();
            const Value argument = parseValue();
            if (failed())
            {
                return {};
            }
            if (argument.kind != ValueKind::String)
            {
                fail(QStringLiteral("FIND/FINDI expects a quoted search string"));
                return {};
            }
            return Value::fromNumber(m_probe.contains(argument.text, caseSensitive) ? 1 : 0);
        }
        // "FIND != \"text\"" style: let parseComparison pair it with an
        // operator and a string operand.
        Value value;
        value.kind = ValueKind::Find;
        value.findCaseSensitive = caseSensitive;
        return value;
    }

    bool truthy(const Value& value) const
    {
        switch (value.kind)
        {
        case ValueKind::Number:
            return value.number != 0;
        case ValueKind::String:
            return !value.text.isEmpty();
        default:
            return false;
        }
    }

    // Compares a number with a string operand: a single ANSI character
    // compares by its byte code; otherwise a numeric string (with optional
    // K/M/G suffix) compares as a number. Anything else fails the comparison.
    static bool numberFromString(const QString& text, qint64& out)
    {
        const QString trimmed = text.trimmed();
        if (trimmed.isEmpty())
        {
            return false;
        }
        const QByteArray local = trimmed.toLocal8Bit();
        if (local.size() == 1)
        {
            out = static_cast<unsigned char>(local.at(0));
            return true;
        }
        qsizetype index = 0;
        bool negative = false;
        if (trimmed.at(0) == QLatin1Char('+') || trimmed.at(0) == QLatin1Char('-'))
        {
            negative = trimmed.at(0) == QLatin1Char('-');
            index = 1;
        }
        if (index >= trimmed.size())
        {
            return false;
        }
        qint64 value = 0;
        bool anyDigit = false;
        while (index < trimmed.size() && trimmed.at(index).isDigit())
        {
            const int digit = trimmed.at(index).unicode() - '0';
            if (value > (std::numeric_limits<qint64>::max() - digit) / 10)
            {
                return false;
            }
            value = value * 10 + digit;
            anyDigit = true;
            ++index;
        }
        if (!anyDigit)
        {
            return false;
        }
        if (index < trimmed.size())
        {
            qint64 multiplier = 1;
            const QChar suffix = trimmed.at(index).toUpper();
            if (suffix == QLatin1Char('K'))
            {
                multiplier = 1024LL;
            }
            else if (suffix == QLatin1Char('M'))
            {
                multiplier = 1024LL * 1024LL;
            }
            else if (suffix == QLatin1Char('G'))
            {
                multiplier = 1024LL * 1024LL * 1024LL;
            }
            else
            {
                return false;
            }
            if (index + 1 != trimmed.size())
            {
                return false;
            }
            if (value > std::numeric_limits<qint64>::max() / multiplier)
            {
                return false;
            }
            value *= multiplier;
        }
        out = negative ? -value : value;
        return true;
    }

    bool compare(const Value& left, TokenKind op, const Value& right) const
    {
        if (left.kind == ValueKind::Invalid || right.kind == ValueKind::Invalid)
        {
            return false;
        }
        if (left.kind == ValueKind::Find || right.kind == ValueKind::Find)
        {
            return false;
        }
        if (left.kind == ValueKind::Number && right.kind == ValueKind::Number)
        {
            const int order = left.number < right.number ? -1 : (left.number > right.number ? 1 : 0);
            return applyOrder(order, op);
        }
        if (left.kind == ValueKind::String && right.kind == ValueKind::String)
        {
            const Qt::CaseSensitivity sensitivity =
                (left.ext || right.ext) ? Qt::CaseInsensitive : Qt::CaseSensitive;
            const int order = QString::compare(left.text, right.text, sensitivity);
            return applyOrder(order, op);
        }
        // Mixed number/string comparison.
        const Value& numericSide = left.kind == ValueKind::Number ? left : right;
        const Value& stringSide = left.kind == ValueKind::String ? left : right;
        qint64 converted = 0;
        if (!numberFromString(stringSide.text, converted))
        {
            return false;
        }
        qint64 lhs = numericSide.number;
        qint64 rhs = converted;
        if (left.kind == ValueKind::String)
        {
            std::swap(lhs, rhs);
        }
        const int order = lhs < rhs ? -1 : (lhs > rhs ? 1 : 0);
        return applyOrder(order, op);
    }

    const QString& m_input;
    QString m_filePath;
    FileProbe m_probe;
    int m_showFlags = 0;
    bool m_force = false;
    Lexer m_lexer;
    Token m_current;
    bool m_hasCurrent = false;
    QString m_error;
};

} // namespace

bool detectStringMatches(const QString& detectString, const QString& filePath, int showFlags, bool force,
                         QString* error)
{
    if (error != nullptr)
    {
        error->clear();
    }
    Parser parser(detectString, filePath, showFlags, force);
    const bool result = parser.parse();
    if (error != nullptr)
    {
        *error = parser.error();
    }
    return parser.error().isEmpty() && result;
}

QString parseDetectStringError(const QString& detectString)
{
    QString error;
    (void)detectStringMatches(detectString, QString(), 0, false, &error);
    return error;
}

} // namespace fc::win
