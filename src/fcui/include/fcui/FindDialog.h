#pragma once

#include <QDialog>
#include <QString>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableView;

namespace fc {

class SearchEngine;
struct SearchQuery;

// Search form plus a live results table. The dialog owns its SearchEngine;
// closing it cancels the running search and later results are ignored.
class FindDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit FindDialog(const QString& initialDirectory, QWidget* parent = nullptr);

signals:
    void navigateRequested(const QString& directory);

private:
    class ResultsModel;

    void browseDirectory();
    void startSearch();
    void stopSearch();
    void updateRunningState(bool running);
    void updateFieldStates();
    [[nodiscard]] SearchQuery buildQuery() const;

    SearchEngine* m_engine = nullptr;
    ResultsModel* m_model = nullptr;
    QLineEdit* m_directoryEdit = nullptr;
    QLineEdit* m_maskEdit = nullptr;
    QLineEdit* m_regexEdit = nullptr;
    QSpinBox* m_minSizeSpin = nullptr;
    QSpinBox* m_maxSizeSpin = nullptr;
    QLineEdit* m_contentEdit = nullptr;
    QLineEdit* m_hashEdit = nullptr;
    QLineEdit* m_signatureEdit = nullptr;
    QCheckBox* m_hexCheck = nullptr;
    QCheckBox* m_caseCheck = nullptr;
    QCheckBox* m_subdirectoriesCheck = nullptr;
    QCheckBox* m_duplicatesCheck = nullptr;
    QCheckBox* m_emptyFilesCheck = nullptr;
    QCheckBox* m_emptyDirsCheck = nullptr;
    QCheckBox* m_archivesCheck = nullptr;
    QPushButton* m_searchButton = nullptr;
    QPushButton* m_stopButton = nullptr;
    QLabel* m_progressLabel = nullptr;
    QTableView* m_resultsView = nullptr;
    bool m_closing = false;
};

} // namespace fc
