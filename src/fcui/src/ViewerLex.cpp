#include "ViewerLex.h"

#include <ILexer.h>
#include <Lexilla.h>
#include <SciLexer.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>

namespace fcsyntax {
namespace {

using Pos = Sci_Position;

class Document final : public Scintilla::IDocument {
    struct Line {
        Pos start;
        int state = 0;
        int level = 0x400;
    };
    const QByteArray bytes;
    QByteArray styles;
    std::vector<Line> lines{{0}};
    Pos cursor = 0;

    bool validLine(Pos line) const { return line >= 0 && line < static_cast<Pos>(lines.size()); }
    unsigned char byte(Pos pos) const { return static_cast<unsigned char>(bytes.constData()[pos]); }

public:
    bool failed = false;

    explicit Document(const QString &text) : bytes(text.toUtf8()), styles(bytes.size(), '\0')
    {
        for (Pos i = 0; i < Length(); ++i) {
            if (byte(i) == '\n' || (byte(i) == '\r' && byte(i + 1) != '\n'))
                lines.push_back({i + 1});
        }
    }

    int SCI_METHOD Version() const override { return Scintilla::dvRelease4; }
    void SCI_METHOD SetErrorStatus(int status) override { failed |= status != 0; }
    Pos SCI_METHOD Length() const override { return bytes.size(); }
    int SCI_METHOD CodePage() const override { return 65001; }
    bool SCI_METHOD IsDBCSLeadByte(char) const override { return false; }
    const char *SCI_METHOD BufferPointer() override { return bytes.constData(); }

    void SCI_METHOD GetCharRange(char *out, Pos pos, Pos size) const override
    {
        if (size <= 0)
            return;
        if (pos < 0 || pos > Length() || size > Length() - pos) {
            std::memset(out, 0, size);
            return;
        }
        std::memcpy(out, bytes.constData() + pos, size);
    }

    Pos SCI_METHOD LineFromPosition(Pos pos) const override
    {
        if (pos <= 0)
            return 0;
        const auto it = std::upper_bound(lines.begin(), lines.end(), pos,
            [](Pos p, const Line &line) { return p < line.start; });
        return it - lines.begin() - 1;
    }

    Pos SCI_METHOD LineStart(Pos line) const override
    {
        return line < 0 ? 0 : validLine(line) ? lines[line].start : Length();
    }

    Pos SCI_METHOD LineEnd(Pos line) const override
    {
        if (line < 0 || line >= static_cast<Pos>(lines.size()) - 1)
            return line < 0 ? 0 : Length();
        Pos end = LineStart(line + 1) - 1;
        if (byte(end) == '\n' && end > LineStart(line) && byte(end - 1) == '\r')
            --end;
        return end;
    }

    int SCI_METHOD GetLineIndentation(Pos line) override
    {
        int column = 0;
        for (Pos i = LineStart(line); i < Length(); ++i) {
            if (byte(i) == ' ')
                ++column;
            else if (byte(i) == '\t')
                column += 8 - column % 8;
            else
                break;
        }
        return column;
    }

    int SCI_METHOD GetLevel(Pos line) const override { return validLine(line) ? lines[line].level : 0x400; }
    int SCI_METHOD GetLineState(Pos line) const override { return validLine(line) ? lines[line].state : 0; }
    int SCI_METHOD SetLevel(Pos line, int level) override
    {
        return validLine(line) ? (lines[line].level = level) : 0x400;
    }
    int SCI_METHOD SetLineState(Pos line, int state) override
    {
        return validLine(line) ? (lines[line].state = state) : 0;
    }

    char SCI_METHOD StyleAt(Pos pos) const override
    {
        return pos >= 0 && pos < Length() ? styles.constData()[pos] : 0;
    }
    void SCI_METHOD StartStyling(Pos pos) override { cursor = pos; }
    bool SCI_METHOD SetStyleFor(Pos size, char style) override
    {
        if (cursor < 0 || size < 0 || size > Length() - cursor)
            return false;
        std::memset(styles.data() + cursor, style, size);
        cursor += size;
        return true;
    }
    bool SCI_METHOD SetStyles(Pos size, const char *source) override
    {
        if (cursor < 0 || size < 0 || size > Length() - cursor || !source)
            return false;
        std::memcpy(styles.data() + cursor, source, size);
        cursor += size;
        return true;
    }

    void SCI_METHOD DecorationSetCurrentIndicator(int) override {}
    void SCI_METHOD DecorationFillRange(Pos, int, Pos) override {}
    void SCI_METHOD ChangeLexerState(Pos, Pos) override {}

    Pos SCI_METHOD GetRelativePosition(Pos pos, Pos offset) const override
    {
        if (pos < 0 || pos > Length())
            return -1;
        while (offset != 0) {
            const int step = offset < 0 ? -1 : 1;
            do {
                pos += step;
                if (pos < 0 || pos > Length())
                    return -1;
            } while ((byte(pos) & 0xc0) == 0x80);
            offset -= step;
        }
        return pos;
    }

    int SCI_METHOD GetCharacterAndWidth(Pos pos, Pos *width) const override
    {
        // QString::toUtf8 guarantees complete sequences. A byte-oriented lexer
        // may also query a continuation byte directly, which consumes one byte.
        const int first = pos >= 0 && pos < Length() ? byte(pos) : 0;
        const int count = first < 0xc0 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
        if (width)
            *width = count;
        if (count == 1)
            return first;
        int value = first & (0x7f >> count);
        for (int i = 1; i < count; ++i)
            value = (value << 6) | (byte(pos + i) & 0x3f);
        return value;
    }

    Pos lineCount() const { return static_cast<Pos>(lines.size()); }

    bool lineHasContent(Pos line) const
    {
        if (!validLine(line))
            return false;
        const Pos end = LineEnd(line);
        for (Pos i = LineStart(line); i < end; ++i) {
            const unsigned char c = byte(i);
            if (c != ' ' && c != '\t' && c != '\r' && c != '\v' && c != '\f')
                return true;
        }
        return false;
    }
};

constexpr int foldLevelNumberMask = 0x0FFF;
constexpr int foldLevelWhiteFlag = 0x1000;
constexpr int foldLevelHeaderFlag = 0x2000;

constexpr std::string_view fallbackStyles(int lexer)
{
    switch (lexer) {
#include "ViewerStyles.inc"
    default: return {};
    }
}

// Keep the sparse style ranges aligned with the bundled SciLexer.h.
static_assert(fallbackStyles(SCLEX_PERL).size() == SCE_PL_STRING_QR_VAR + 1);
static_assert(fallbackStyles(SCLEX_PERL)[SCE_PL_REGEX_VAR] == 't');
static_assert(fallbackStyles(SCLEX_RUBY).size() == SCE_RB_UPPER_BOUND);
static_assert(fallbackStyles(SCLEX_RUBY)[SCE_RB_STRING_W] == 's');
static_assert(fallbackStyles(SCLEX_ERRORLIST).size() == SCE_ERR_ES_WHITE + 1);

Role styleRole(ILexer5 &lexer, int style, std::string_view fallback)
{
    style = lexer.PrimaryStyleFromStyle(style);
    if (style < 0)
        return Role::Plain;
    if (style < lexer.NamedStyles()) {
        const QByteArray tags(lexer.TagsOfStyle(style));
        const QByteArray name(lexer.NameOfStyle(style));
        if (tags.contains("error") || name.contains("ERROR")) return Role::Error;
        if (tags.contains("comment") || name.contains("COMMENT")) return Role::Comment;
        if (tags.contains("preprocessor") || name.contains("PREPROCESSOR")) return Role::Preprocessor;
        if (tags.contains("numeric") || name.contains("NUMBER")) return Role::Number;
        if (tags.contains("string") || name.contains("STRING") || name.contains("CHARACTER")) return Role::String;
        if (tags.contains("operator") || name.contains("OPERATOR")) return Role::Operator;
        if (tags.contains("type") || name.contains("CLASSNAME")) return Role::Type;
        if (tags.contains("keyword") || name.contains("KEYWORD")) return Role::Keyword;
    }
    if (lexer.GetIdentifier() == SCLEX_ESCSEQ) {
        if (style == SCE_ESCSEQ_UNKNOWN)
            return Role::Error;
        if (style == SCE_ESCSEQ_IDENTIFIER)
            return Role::Preprocessor;
        // ANSI foreground colours repeat for each background and bold variant.
        if (style < SCE_ESCSEQ_IDENTIFIER)
            style %= 9;
    }
    if (static_cast<std::size_t>(style) >= fallback.size())
        return Role::Plain;
    switch (fallback[style]) {
    case 'c': return Role::Comment;
    case 'k': return Role::Keyword;
    case 's': return Role::String;
    case 'n': return Role::Number;
    case 'o': return Role::Operator;
    case 't': return Role::Type;
    case 'p': return Role::Preprocessor;
    case 'e': return Role::Error;
    default: return Role::Plain;
    }
}

// Function-local static initialization serializes the first AddEachLexer().
const QStringList &catalogue()
{
    static const QStringList names = [] {
        QStringList result;
        const int count = GetLexerCount();
        for (int i = 0; i < count; ++i) {
            char name[128]{};
            GetLexerName(i, name, sizeof(name));
            result.append(QString::fromLatin1(name));
        }
        return result;
    }();
    return names;
}

void releaseLexer(ILexer5 *lexer)
{
    if (lexer)
        lexer->Release();
}

using LexerPtr = std::unique_ptr<ILexer5, decltype(&releaseLexer)>;

void addDefaultProperty(Profile &profile, const char *key, const char *value)
{
    const QByteArray name(key);
    for (const auto &property : profile.properties) {
        if (property.first.compare(name, Qt::CaseInsensitive) == 0)
            return;
    }
    profile.properties.append(qMakePair(name, QByteArray(value)));
}

LexerPtr makeLexer(const Profile &profile, bool folding)
{
    catalogue();
    LexerPtr lexer(CreateLexer(profile.lexer.constData()), &releaseLexer);
    if (!lexer)
        return lexer;

    Profile local = profile;
    if (folding) {
        addDefaultProperty(local, "fold", "1");
        const QByteArray name = local.lexer.toLower();
        if (name == QByteArrayLiteral("hypertext") || name == QByteArrayLiteral("xml")
            || name == QByteArrayLiteral("phpscript")) {
            addDefaultProperty(local, "fold.html", "1");
        }
    }
    for (const auto &property : local.properties)
        lexer->PropertySet(property.first.constData(), property.second.constData());
    for (int i = 0; i < local.keywords.size(); ++i)
        lexer->WordListSet(i, local.keywords.at(i).constData());
    return lexer;
}

} // namespace

QStringList lexerNames()
{
    return catalogue();
}

QList<Span> lex(const QString &text, const Profile &profile)
{
    if (text.isEmpty() || profile.lexer.isEmpty() || profile.lexer.contains('\0'))
        return {};
    LexerPtr lexer = makeLexer(profile, false);
    if (!lexer)
        return {};

    Document doc(text);
    lexer->Lex(0, doc.Length(), 0, &doc);
    if (doc.failed)
        return {};

    const auto fallback = fallbackStyles(lexer->GetIdentifier());
    std::array<Role, 256> roles{};
    std::array<bool, 256> known{};
    QList<Span> spans;
    int start = 0;
    for (Pos pos = 0; pos < doc.Length();) {
        const auto style = static_cast<unsigned char>(doc.StyleAt(pos));
        if (!known[style]) {
            roles[style] = styleRole(*lexer, style, fallback);
            known[style] = true;
        }
        Pos width;
        const int character = doc.GetCharacterAndWidth(pos, &width);
        const int units = character > 0xffff ? 2 : 1;
        const Role role = roles[style];
        if (role != Role::Plain && !text.at(start).isSpace()) {
            if (!spans.isEmpty() && spans.last().role == role && spans.last().start + spans.last().length == start)
                spans.last().length += units;
            else
                spans.append(Span{start, units, role});
        }
        start += units;
        pos += width;
    }
    return spans;
}

QList<FoldRegion> fold(const QString &text, const Profile &profile)
{
    if (text.isEmpty() || profile.lexer.isEmpty() || profile.lexer.contains('\0'))
        return {};
    LexerPtr lexer = makeLexer(profile, true);
    if (!lexer)
        return {};

    Document doc(text);
    lexer->Lex(0, doc.Length(), 0, &doc);
    if (doc.failed)
        return {};
    lexer->Fold(0, doc.Length(), 0, &doc);
    if (doc.failed)
        return {};

    struct OpenRegion {
        int headerLine;
        int level;
    };
    QList<FoldRegion> regions;
    std::vector<OpenRegion> open;
    const Pos lines = doc.lineCount();
    for (Pos line = 0; line < lines; ++line) {
        const int raw = doc.GetLevel(line);
        const int level = raw & foldLevelNumberMask;
        while (!open.empty() && level <= open.back().level) {
            const OpenRegion region = open.back();
            open.pop_back();
            if (line - 1 > region.headerLine)
                regions.append(FoldRegion{region.headerLine, static_cast<int>(line - 1), region.level});
        }
        if ((raw & foldLevelHeaderFlag) && !(raw & foldLevelWhiteFlag) && doc.lineHasContent(line))
            open.push_back(OpenRegion{static_cast<int>(line), level});
    }
    if (!open.empty()) {
        const int lastLine = static_cast<int>(lines) - 1;
        for (const OpenRegion &region : open) {
            if (lastLine > region.headerLine)
                regions.append(FoldRegion{region.headerLine, lastLine, region.level});
        }
    }
    std::sort(regions.begin(), regions.end(), [](const FoldRegion &a, const FoldRegion &b) {
        return a.headerLine < b.headerLine;
    });
    return regions;
}

} // namespace fcsyntax
