#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

namespace fcsyntax {

struct Profile {
    QByteArray lexer;
    QList<QByteArray> keywords;
    QList<QPair<QByteArray, QByteArray>> properties;
};

// Display name and opaque @key accepted by profileFor as forcedLexer.
QList<QPair<QString, QByteArray>> dialects();
Profile profileFor(const QString &path, const QString &firstLine = {}, const QByteArray &forcedLexer = {});

} // namespace fcsyntax
