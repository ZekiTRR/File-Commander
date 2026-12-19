#include "fcui/NameFilter.h"

#include <QChar>
#include <QRegularExpression>
#include <QStringList>

#include <utility>

namespace fc {
namespace {

// ReDoS guard for every compiled user expression. Qt 6.12's public
// QRegularExpression API has no match timeout (setMatchTimeout is not part of
// it), so the guard relies on PCRE2's built-in per-match backtracking and
// depth limits (10,000,000 calls in the bundled PCRE2 configuration). A
// pathological pattern like "(a+)+$" therefore aborts the match attempt and is
// treated as "no match" instead of freezing the UI thread. MatchTimeoutMs
// documents the budget for engines that do expose a timeout.

} // namespace

NameFilter::NameFilter(const QString& pattern, const NameFilterOptions& options)
    : m_pattern(pattern)
    , m_options(options)
{
    compile();
}

QString NameFilter::stripDiacritics(const QString& text)
{
    // Decompose accented letters into base + combining mark, then drop the
    // combining marks: "é" -> "e", "й" -> "и" + breve -> "и".
    const QString decomposed = text.normalized(QString::NormalizationForm_D);
    QString result;
    result.reserve(decomposed.size());
    for (const QChar ch : decomposed)
    {
        const QChar::Category category = ch.category();
        if (category == QChar::Mark_NonSpacing || category == QChar::Mark_SpacingCombining
            || category == QChar::Mark_Enclosing)
        {
            continue;
        }
        result.append(ch);
    }
    return result;
}

bool NameFilter::hasRegexSyntax(const QString& text)
{
    // Characters that mean "regular expression" in the smart mode. '*' and
    // '?' are deliberately absent (they select wildcard mode), and '[' / ']'
    // are shared with wildcard character classes.
    for (const QChar ch : text)
    {
        switch (ch.unicode())
        {
        case u'^':
        case u'$':
        case u'\\':
        case u'(':
        case u')':
        case u'{':
        case u'}':
        case u'|':
        case u'+':
            return true;
        default:
            break;
        }
    }
    return false;
}

QStringList NameFilter::splitWords(const QString& text)
{
    return text.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
}

void NameFilter::compile()
{
    m_kind = Kind::Empty;
    m_branches.clear();
    m_valid = true;
    m_error.clear();
    m_prefixLiteral = false;
    m_exactLiteral = false;
    m_substringLiteral = false;
    m_anyWord = m_options.anyWord;
    m_stripNameDiacritics = m_options.ignoreDiacritics;

    if (m_pattern.isEmpty())
    {
        return;
    }

    bool useRegex = m_options.regex;
    bool useWildcards = !useRegex && m_options.wildcards;
    if (!useRegex && !useWildcards && m_options.smart)
    {
        if (hasRegexSyntax(m_pattern))
        {
            useRegex = true;
        }
        else if (m_pattern.contains(u'*') || m_pattern.contains(u'?'))
        {
            useWildcards = true;
        }
    }

    const QRegularExpression::PatternOptions patternOptions =
        m_options.caseSensitive ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption;

    if (useRegex || useWildcards)
    {
        QString source = m_pattern;
        if (m_options.ignoreDiacritics)
        {
            source = stripDiacritics(source);
        }
        QStringList parts;
        if (m_anyWord)
        {
            parts = splitWords(source);
        }
        if (parts.isEmpty())
        {
            parts.append(source);
        }
        for (const QString& part : parts)
        {
            if (part.isEmpty())
            {
                continue;
            }
            QString regexSource;
            if (useRegex)
            {
                regexSource = m_options.partial ? part : QRegularExpression::anchoredPattern(part);
            }
            else
            {
                // Wildcards are whole-name globs: "*exe" matches names that
                // end with "exe", "f*" names that start with "f".
                regexSource = QRegularExpression::anchoredPattern(
                    QRegularExpression::wildcardToRegularExpression(part));
            }
            QRegularExpression expression(regexSource, patternOptions);
            if (!expression.isValid())
            {
                m_kind = Kind::Invalid;
                m_valid = false;
                m_error = expression.errorString();
                m_branches.clear();
                return;
            }
            Branch branch;
            branch.regex = expression;
            branch.regexSource = regexSource;
            m_branches.append(std::move(branch));
        }
        m_kind = m_branches.isEmpty() ? Kind::Empty : Kind::Regex;
        return;
    }

    // Literal mode.
    QStringList parts;
    if (m_anyWord)
    {
        parts = splitWords(m_pattern);
    }
    if (parts.isEmpty())
    {
        parts.append(m_pattern);
    }
    for (const QString& part : parts)
    {
        Branch branch;
        branch.literal = m_options.ignoreDiacritics ? stripDiacritics(part) : part;
        m_branches.append(std::move(branch));
    }
    if (m_options.smart)
    {
        // Smart literal: prefix match when partial, whole name otherwise.
        m_prefixLiteral = m_options.partial;
        m_exactLiteral = !m_options.partial;
    }
    else
    {
        m_substringLiteral = m_options.partial;
        m_exactLiteral = !m_options.partial;
    }
    if (m_anyWord)
    {
        // Any-word literal tokens match as substrings (unless whole-name mode).
        m_prefixLiteral = false;
        m_substringLiteral = m_options.partial;
    }
    m_kind = Kind::Literal;
}

bool NameFilter::matches(QStringView name) const
{
    if (m_kind == Kind::Empty)
    {
        return true;
    }
    if (m_kind == Kind::Invalid || m_branches.isEmpty())
    {
        return false;
    }
    QString normalizedName;
    QStringView view = name;
    if (m_stripNameDiacritics)
    {
        normalizedName = stripDiacritics(name.toString());
        view = normalizedName;
    }
    const Qt::CaseSensitivity sensitivity =
        m_options.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    if (m_kind == Kind::Literal)
    {
        for (const Branch& branch : m_branches)
        {
            const QStringView literal = branch.literal;
            if (m_exactLiteral)
            {
                if (view.compare(literal, sensitivity) == 0)
                {
                    return true;
                }
            }
            else if (m_prefixLiteral)
            {
                if (view.startsWith(literal, sensitivity))
                {
                    return true;
                }
            }
            else if (m_substringLiteral)
            {
                if (view.contains(literal, sensitivity))
                {
                    return true;
                }
            }
        }
        return false;
    }
    for (const Branch& branch : m_branches)
    {
        // A match-limit abort (PCRE2's ReDoS guard) makes hasMatch() return
        // false, which is treated as a normal "does not match" result.
        if (branch.regex.matchView(view).hasMatch())
        {
            return true;
        }
    }
    return false;
}

bool NameFilter::matches(QStringView name, QStringView leafName, bool isDirectory) const
{
    if (m_kind == Kind::Empty)
    {
        return true;
    }
    if (leafName.isEmpty())
    {
        leafName = name;
    }
    if (matches(leafName))
    {
        return true;
    }
    // Flat listings store relative paths ("sub/dir"). Keep folders that used
    // to match by their relative path visible as well, while files are
    // matched by their leaf name only.
    if (isDirectory && leafName.size() != name.size())
    {
        return matches(name);
    }
    return false;
}

bool NameFilter::isRefinementOf(const NameFilter& other) const
{
    if (other.m_kind == Kind::Empty)
    {
        return true; // everything is a subset of the match-all filter
    }
    if (m_kind == Kind::Empty)
    {
        return false;
    }
    // Only the common narrowing path (same literal-prefix options, longer
    // pattern with the old pattern as prefix) is treated as incremental.
    if (m_kind != Kind::Literal || other.m_kind != Kind::Literal)
    {
        return false;
    }
    if (m_options != other.m_options || m_anyWord || other.m_anyWord)
    {
        return false;
    }
    if (!m_prefixLiteral || !other.m_prefixLiteral || m_exactLiteral || other.m_exactLiteral
        || m_substringLiteral || other.m_substringLiteral)
    {
        return false;
    }
    if (m_branches.size() != 1 || other.m_branches.size() != 1)
    {
        return false;
    }
    const Qt::CaseSensitivity sensitivity =
        m_options.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    return QStringView(m_branches.constFirst().literal)
        .startsWith(other.m_branches.constFirst().literal, sensitivity);
}

QString NameFilter::toRegexPattern() const
{
    if (m_kind == Kind::Empty || m_kind == Kind::Invalid || m_branches.isEmpty())
    {
        return {};
    }
    QStringList sources;
    sources.reserve(m_branches.size());
    if (m_kind == Kind::Literal)
    {
        for (const Branch& branch : m_branches)
        {
            const QString escaped = QRegularExpression::escape(branch.literal);
            if (m_exactLiteral)
            {
                sources.append(QStringLiteral("\\A(?:%1)\\z").arg(escaped));
            }
            else if (m_prefixLiteral)
            {
                sources.append(QStringLiteral("\\A(?:%1)").arg(escaped));
            }
            else
            {
                sources.append(QStringLiteral("(?:%1)").arg(escaped));
            }
        }
    }
    else
    {
        for (const Branch& branch : m_branches)
        {
            sources.append(QStringLiteral("(?:%1)").arg(branch.regexSource));
        }
    }
    if (sources.size() == 1)
    {
        return sources.first();
    }
    return sources.join(u'|');
}

bool NameFilter::sameAs(const QString& pattern, const NameFilterOptions& options) const
{
    // An empty pattern is the match-all filter regardless of the mode flags:
    // switching regex/wildcard options on an empty field is not a change.
    if (m_pattern.isEmpty() || pattern.isEmpty())
    {
        return m_pattern.isEmpty() && pattern.isEmpty();
    }
    return m_pattern == pattern && m_options == options;
}

bool NameFilter::operator==(const NameFilter& other) const
{
    return sameAs(other.m_pattern, other.m_options);
}

} // namespace fc
