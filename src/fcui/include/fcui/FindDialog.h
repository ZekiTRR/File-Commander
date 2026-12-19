#pragma once

#include "fcsearch/FileIndex.h"
#include "fcsearch/SearchEngine.h"
#include "fcsearch/SearchQuery.h"

#include <QDialog>
#include <QList>
#include <QPair>
#include <QString>

#include <atomic>
#include <memory>

class QCheckBox;
class QComboBox;
class QDateTimeEdit;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableView;
class QTimer;
template <typename T>
class QFutureWatcher;

namespace fc {

namespace win {
class DirectoryChangeWatcher;
} // namespace win

// Search form plus a live results table. The dialog owns its SearchEngine;
// closing it cancels the running search and later results are ignored.
class FindDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit FindDialog(const QString& initialDirectory, QWidget* parent = nullptr);
    ~FindDialog() override;

    // The query currently described by the controls (for Smart Folder
    // capture/edit flows that reuse this dialog as a query editor).
    [[nodiscard]] SearchQuery currentQuery() const;
    void seedQuery(const SearchQuery& query);

signals:
    void navigateRequested(const QString& directory);

private:
    class ResultsModel;

    void browseDirectory();
    void startSearch();
    void stopSearch();
    // Match coalescing: live-search batches are buffered and flushed to the
    // model in one insertRows range per ~50 ms window (and immediately on
    // search finish), instead of a begin/endInsertRows pair per batch -
    // the engine can deliver many small batches in a burst.
    void queueMatches(const QList<SearchMatchRecord>& batch);
    void flushPendingMatches();
    void discardPendingMatches();
    // File-index helpers (the index is per search root; see FileIndex).
    [[nodiscard]] QString indexRootPath() const;
    bool ensureIndexOpen(const QString& rootPath);
    void rebuildIndex();
    void updateIndex();
    void applyIndexAvailability();
    bool startIndexedSearch(const SearchQuery& query);
    void processIndexChunk();
    void discardIndexChunks();
    [[nodiscard]] bool indexQueryActive() const;
    void setProgressText(const QString& text);
    void updateRunningState(bool running);
    void updateFieldStates();
    [[nodiscard]] SearchQuery buildQuery() const;
    void applyQueryToControls(const SearchQuery& query);
    void loadSavedQueries();
    void saveSavedQueries() const;
    void refreshSavedCombo(const QString& selectName);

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
    QSpinBox* m_archiveDepthSpin = nullptr;
    QDateTimeEdit* m_modifiedAfterEdit = nullptr;
    QDateTimeEdit* m_modifiedBeforeEdit = nullptr;
    QCheckBox* m_modifiedAfterCheck = nullptr;
    QCheckBox* m_modifiedBeforeCheck = nullptr;
    QCheckBox* m_attrArchiveCheck = nullptr;
    QCheckBox* m_attrReadonlyCheck = nullptr;
    QCheckBox* m_attrHiddenCheck = nullptr;
    QCheckBox* m_attrSystemCheck = nullptr;
    QLineEdit* m_excludeDirsEdit = nullptr;
    QLineEdit* m_excludeExtEdit = nullptr;
    QLineEdit* m_excludeNamesEdit = nullptr;
    QLineEdit* m_metadataEdit = nullptr;
    QComboBox* m_savedCombo = nullptr;
    QCheckBox* m_useIndexCheck = nullptr;
    QPushButton* m_buildIndexButton = nullptr;
    QPushButton* m_updateIndexButton = nullptr;
    QLabel* m_indexStatusLabel = nullptr;
    FileIndex* m_index = nullptr;
    win::DirectoryChangeWatcher* m_dirWatcher = nullptr;
    bool m_indexDirtyWhileBusy = false;
    QFutureWatcher<QList<IndexedMatch>>* m_indexWatcher = nullptr;
    quint64 m_indexSearchToken = 0;
    quint64 m_indexChunkToken = 0;
    bool m_indexWorkerActive = false;
    std::shared_ptr<std::atomic_bool> m_indexCancelFlag;
    QList<IndexedMatch> m_indexPendingMatches;
    qsizetype m_indexPendingPos = 0;
    QTimer* m_indexChunkTimer = nullptr;
    bool m_searchRunning = false;
    qint64 m_lastProgressMsec = 0;
    QList<QPair<QString, SearchQuery>> m_savedQueries;
    bool m_loadingPreset = false;
    QPushButton* m_searchButton = nullptr;
    QPushButton* m_stopButton = nullptr;
    QLabel* m_progressLabel = nullptr;
    QTableView* m_resultsView = nullptr;
    QList<SearchMatchRecord> m_pendingMatches;
    QTimer* m_flushTimer = nullptr;
    bool m_closing = false;
};

} // namespace fc
