#pragma once

#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QStringView>

namespace fc {

// Options for NameFilter. The defaults describe the smart live-filter mode
// used by the Find panel's Name field:
//  - plain text is a prefix match ("a" -> asm, "f" -> free, file.exe, file.dll)
//  - a pattern containing * or ? is a wildcard glob ("*exe" -> *.exe files)
//  - a pattern containing regex-only syntax (^ $ \ ( ) { } | +) is a regular
//    expression ("^file\\.(exe|dll)$", "\\.exe$")
// Explicit regex / wildcards modes force the corresponding interpretation;
// partial=false turns literal/regex matching into a whole-name match.
struct NameFilterOptions
{
    bool regex = false;
    bool wildcards = false;
    bool caseSensitive = false;
    bool anyWord = false;
    bool ignoreDiacritics = false;
    bool partial = true;
    bool smart = true;
    bool operator==(const NameFilterOptions&) const = default;
};

// Compiled name matcher shared by the live panel filter and recursive search.
// An empty pattern matches everything; an invalid regex matches nothing and
// reports isValid() == false with errorString() describing the problem.
class NameFilter final
{
public:
    // ReDoS guard budget: a pathological regex match attempt is aborted and
    // treated as "no match". Qt 6.12's QRegularExpression has no public
    // timeout setter, so the compiled expression relies on PCRE2's bounded
    // backtracking/depth limits.
    static constexpr int MatchTimeoutMs = 250;

    NameFilter() = default;
    explicit NameFilter(const QString& pattern, const NameFilterOptions& options = {});

    [[nodiscard]] bool isEmpty() const noexcept { return m_pattern.isEmpty(); }
    [[nodiscard]] bool isValid() const noexcept { return m_valid; }
    [[nodiscard]] QString errorString() const { return m_error; }
    [[nodiscard]] const QString& pattern() const noexcept { return m_pattern; }
    [[nodiscard]] const NameFilterOptions& options() const noexcept { return m_options; }
    [[nodiscard]] bool matches(QStringView name) const;
    // Flat-listing friendly overload: `name` may be a relative path
    // ("sub/file.txt"), `leafName` is its last component ("file.txt").
    // Files match by leaf name (so "a" finds "sub/alpha.txt" by its name, not
    // by a path prefix). Directories keep matching by either leaf or the full
    // relative path so previously visible folders stay visible.
    [[nodiscard]] bool matches(QStringView name, QStringView leafName, bool isDirectory) const;

    // Conservative semantic refinement check used by the live filter: returns
    // true only when every name matched by *this is guaranteed to be matched
    // by `other` as well (e.g. the same literal-prefix filter with a longer
    // prefix, or any filter refined from the empty match-all filter).
    [[nodiscard]] bool isRefinementOf(const NameFilter& other) const;

    // Regex source equivalent to matches() for QRegularExpression::match().
    // Case sensitivity is NOT embedded here: callers prepend (?i) / (?-i)
    // when the engine's own case flag differs.
    [[nodiscard]] QString toRegexPattern() const;

    [[nodiscard]] bool sameAs(const QString& pattern, const NameFilterOptions& options) const;
    bool operator==(const NameFilter& other) const;

private:
    enum class Kind
    {
        Empty,
        Literal,
        Regex,
        Invalid
    };

    struct Branch
    {
        QString literal; // Literal: pattern text (diacritics stripped when requested)
        QRegularExpression regex; // Regex/Wildcard: compiled expression
        QString regexSource; // Equivalent regex source for toRegexPattern()
    };

    void compile();
    [[nodiscard]] static QString stripDiacritics(const QString& text);
    [[nodiscard]] static bool hasRegexSyntax(const QString& text);
    [[nodiscard]] static QStringList splitWords(const QString& text);

    QString m_pattern;
    NameFilterOptions m_options;
    Kind m_kind = Kind::Empty;
    QList<Branch> m_branches;
    bool m_valid = true;
    QString m_error;
    bool m_prefixLiteral = false;
    bool m_exactLiteral = false;
    bool m_substringLiteral = false;
    bool m_anyWord = false;
    bool m_stripNameDiacritics = false;
};

} // namespace fc
