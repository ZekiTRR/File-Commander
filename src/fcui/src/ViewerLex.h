#pragma once

#include "ViewerLanguages.h"

#include <QList>
#include <QStringList>

namespace fcsyntax {

enum class Role { Plain, Comment, Keyword, String, Number, Operator, Type, Preprocessor, Error };

struct Span {
    int start;
    int length;
    Role role;
};

struct FoldRegion {
    int headerLine = 0;
    int lastLine = 0;
    int level = 0;
};

QStringList lexerNames();
// Positions are UTF-16 code units from the beginning of text, across all lines.
QList<Span> lex(const QString &text, const Profile &profile);
// Lines are 0-based text lines matching QPlainTextEdit block numbers.
// level is the low 12 bits of the Lexilla fold level (0x400 at top level).
QList<FoldRegion> fold(const QString &text, const Profile &profile);

} // namespace fcsyntax
