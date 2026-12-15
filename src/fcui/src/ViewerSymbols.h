#pragma once

#include <QList>
#include <QString>

namespace fcsyntax {

struct SymbolAnalysis {
    QString name;
    int start = -1;          // position of the token under the cursor (UTF-16 in text)
    int length = 0;
    QList<int> declarations; // positions of declaration starts in the current text
    QList<int> usages;       // positions of uses (not declarations)
};

// Locates the identifier at position (UTF-16 offset, boundary aware) and
// classifies every occurrence in text with lightweight single-file
// heuristics. Occurrences inside comments and string literals are ignored.
// At most 2000 occurrences (declarations + usages) are returned.
SymbolAnalysis analyzeSymbolAt(const QString &text, int position);

} // namespace fcsyntax
