#pragma once

#include "fcui/PlaceholderExpander.h"

#include <QList>
#include <QString>
#include <QStringList>

class QWidget;

namespace fc {

// One user-defined item added to the native shell context menu (or to
// the fallback Qt menu when no shell menu is available, e.g. inside
// archives). Persisted as JSON in Settings under
// "contextMenu/customItemsV1".
struct ContextMenuCustomItem
{
    QString name;                 // Menu caption (required)
    QString command;              // Program to launch
    QStringList arguments;        // One entry per argument, placeholders expanded
    QString appliesTo = QStringLiteral("any"); // any | files | folders | background
    bool enabled = true;
    bool separatorBefore = false; // Insert a separator above this item
    QString iconPath;             // Optional icon (pack or own image)
    int iconIndex = 0;
    QString workingDirectory;     // Optional start directory (placeholders allowed)
    int runMode = 0;              // 0 normal, 1 terminal stay, 2 terminal close, 3 hidden, 4 elevated
    bool throughShell = false;    // Run via generated .bat (one call per invocation)
    bool closeShell = true;       // throughShell: /C (close) vs /K (stay open)
};

[[nodiscard]] QList<ContextMenuCustomItem> loadContextMenuCustomItems();
void saveContextMenuCustomItems(const QList<ContextMenuCustomItem>& items);

// Enabled items applicable to this click: paths empty means a click on
// the directory background.
[[nodiscard]] QList<ContextMenuCustomItem> matchingContextMenuItems(
    const QList<ContextMenuCustomItem>& items, const QStringList& paths, const QString& directory);

// Single-pass placeholder expansion: %p active panel directory,
// %t other panel directory, %d clicked directory, %f first clicked
// path (or the directory on background clicks), %n all clicked paths
// quoted and space-joined (or the quoted directory), %% literal %.
[[nodiscard]] QString expandContextMenuPlaceholders(const QString& text, const QString& activeDirectory,
                                                    const QString& otherDirectory, const QStringList& paths,
                                                    const QString& directory);

bool runContextMenuCustomItem(const ContextMenuCustomItem& item, const placeholders::Context& ctx,
                              QWidget* parent = nullptr);

} // namespace fc
