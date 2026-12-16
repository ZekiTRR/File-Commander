#pragma once

#include <QColor>
#include <QString>
#include <QtGlobal>

namespace fc {

// exactBytes == true: grouped digits (NBSP every 3 digits) followed by " B",
// e.g. 271 -> "271 B", 1024 -> "1\u00A0024 B".
// exactBytes == false: binary units B/KB/MB/GB/TB, decimal point '.', fixed
// number of decimals (default 1), e.g. 5 -> "5 B", 1024 -> "1.0 KB",
// 2053 -> "2.0 KB"; values < 1024 ignore decimals and use " B".
QString formatFileSize(quint64 bytes, bool exactBytes = false, int decimals = 1);

// 1 -> "1 file", 13 -> "13 files".
QString formatCount(qint64 count, const QString& singular, const QString& plural);

// "0 / 13 files" (plural chosen from total; total == 1 -> singular).
QString formatRatioCount(qint64 selected, qint64 total, const QString& singular, const QString& plural);

// Error/message text color with >= 4.5:1 contrast against the current palette's
// Base color: dark background -> QColor(255,107,107) (#FF6B6B),
// light background -> QColor(176,0,32) (#B00020).
QColor errorTextColor();

} // namespace fc
