#pragma once

#include "fcui/FileTableModel.h"

#include <QDialog>
#include <QList>

class QTableWidget;

namespace fc {

// Editor for file-type highlight rules (pattern -> color). Rules persist in
// Settings under view/fileColorsV1; panels reload them on Settings::changed.
class FileColorsDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit FileColorsDialog(QWidget* parent = nullptr);

    void setRules(const QList<FileTableModel::FileColorRule>& rules);
    [[nodiscard]] QList<FileTableModel::FileColorRule> rules() const;

    [[nodiscard]] static QList<FileTableModel::FileColorRule> defaultRules();
    [[nodiscard]] static QList<FileTableModel::FileColorRule> loadFromSettings();
    static void saveToSettings(const QList<FileTableModel::FileColorRule>& rules);

private:
    void addRow(const FileTableModel::FileColorRule& rule);
    QTableWidget* m_table = nullptr;
};

} // namespace fc
