#pragma once

#include "fcsearch/SearchEngine.h"
#include "fcsearch/SearchQuery.h"
#include "fcui/NameFilter.h"

#include <QList>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <atomic>
#include <memory>

class QCheckBox;
class QComboBox;
class QDateEdit;
class QHideEvent;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QSpinBox;
class QSplitter;
class QTableView;
class QTimeEdit;
class QTimer;
template <typename T>
class QFutureWatcher;

namespace fc {

class ChipBox;
class FileIndex;

// Directory Opus style Find panel, docked into the main window and opened
// with Ctrl+F. Its Name field is a live filter: typing filters the active
// panel's listing (files and folders) through NameFilter (plain text =
// prefix, * / ? = wildcard, regex syntax = regular expression; the
// checkboxes force an interpretation); fast typing bursts are coalesced with
// a short debounce. The Find button additionally runs a recursive search over
// the "Look in" locations and shows the matches in the embedded results table.
class FindPanel final : public QWidget
{
    Q_OBJECT

public:
    explicit FindPanel(QWidget* parent = nullptr);
    ~FindPanel() override;

    // Focuses and selects the Name field (Ctrl+F).
    void focusNameField();
    // Adds path to the "Look in" chips when the list is still empty.
    void ensureLocation(const QString& path);
    // Mirrors a panel's live filter into the Name field without re-emitting.
    void syncNameFilter(const NameFilter& filter);
    // Current active-panel path, used when "Look in" is empty and for the
    // "Active panel" result source.
    void setActivePanelPath(const QString& path);

    [[nodiscard]] NameFilter currentNameFilter() const;
    [[nodiscard]] bool isSearching() const;
    [[nodiscard]] QSize sizeHint() const override;

signals:
    void liveFilterChanged(const NameFilter& filter);
    void resultActivated(const QString& path);
    void closeRequested();
    void floatRequested(bool floating);
    void resultsVisibilityChanged(bool visible);

protected:
    void hideEvent(QHideEvent* event) override;

private:
    class ResultsModel;

    enum TypeMode : int
    {
        AllEntries = 0,
        FilesOnly,
        FoldersOnly,
        ArchivesOnly,
        CustomExtensions
    };

    [[nodiscard]] QWidget* buildLeftColumn(QWidget* parent);
    [[nodiscard]] QWidget* buildRightColumn(QWidget* parent);
    [[nodiscard]] QWidget* buildResultsArea(QWidget* parent);

    [[nodiscard]] NameFilterOptions nameOptions() const;
    void onNameEdited(bool typed);
    void onLiveFilterTimeout();
    void applyLiveFilter(const NameFilter& filter);
    void flushPendingLiveFilter();
    void updateFilterStatus(const NameFilter& filter);
    void setStatusPlain(const QString& text);
    void setStatusError(const QString& text);
    void clearStatusError();
    void updateTypeFields();
    void updateDateTimeSizeFields();
    void updateButtons();

    [[nodiscard]] QString compiledContentPattern(QString* error) const;
    void buildQueryForRoot(const QString& root, SearchQuery& query, QString* error) const;
    [[nodiscard]] bool typeAllows(const QString& path, bool isDirectory) const;
    [[nodiscard]] QStringList archiveExtensions() const;
    [[nodiscard]] bool canUseIndex(const SearchQuery& query, const NameFilter& filter,
                                   QString* nameContains) const;

    void startFind();
    void beginFindWithRoots(const QStringList& roots, const NameFilter& nameFilter);
    void cancelValidation();
    void stopFind();
    void startNextRoot();
    void startIndexedSearch(const SearchQuery& query, const QString& nameContains);
    void processIndexChunk();
    void handleMatches(const QList<SearchMatchRecord>& batch);
    void queueMatches(const QList<SearchMatchRecord>& batch);
    void flushPendingMatches();
    void handleFinished(int scannedFiles, int matches, bool cancelled);
    void finishSearch(bool cancelled);
    void clearResults();

    void addLocation(const QString& path);
    void addExcludePattern();

    SearchEngine* m_engine = nullptr;
    FileIndex* m_index = nullptr;
    QFutureWatcher<QList<SearchMatchRecord>>* m_indexWatcher = nullptr;
    quint64 m_indexSearchToken = 0;

    // Name row
    QComboBox* m_nameCombo = nullptr;
    QCheckBox* m_nameWildcards = nullptr;
    QCheckBox* m_nameAnyWord = nullptr;
    QCheckBox* m_nameCase = nullptr;
    QCheckBox* m_nameRegex = nullptr;
    QCheckBox* m_nameDiacritics = nullptr;
    QCheckBox* m_namePartial = nullptr;

    // Contains row
    QComboBox* m_containsCombo = nullptr;
    QCheckBox* m_containsWildcards = nullptr;
    QCheckBox* m_containsAnyWord = nullptr;
    QCheckBox* m_containsCase = nullptr;
    QCheckBox* m_containsUtf8 = nullptr;
    QCheckBox* m_containsRegex = nullptr;
    QCheckBox* m_containsDiacritics = nullptr;
    QCheckBox* m_containsPartial = nullptr;

    // Type / date / time / size
    QComboBox* m_typeCombo = nullptr;
    QComboBox* m_typeExtCombo = nullptr;
    QComboBox* m_dateCombo = nullptr;
    QDateEdit* m_dateEdit = nullptr;
    QComboBox* m_timeCombo = nullptr;
    QTimeEdit* m_timeEdit = nullptr;
    QComboBox* m_sizeCombo = nullptr;
    QSpinBox* m_sizeMinSpin = nullptr;
    QLabel* m_sizeToLabel = nullptr;
    QSpinBox* m_sizeMaxSpin = nullptr;
    QComboBox* m_sizeUnitCombo = nullptr;

    // Right column
    ChipBox* m_locations = nullptr;
    ChipBox* m_excludes = nullptr;
    QCheckBox* m_subdirsCheck = nullptr;
    QCheckBox* m_archivesCheck = nullptr;
    QCheckBox* m_hideUacCheck = nullptr;
    QComboBox* m_indexCombo = nullptr;
    QComboBox* m_resultsSourceCombo = nullptr;
    QComboBox* m_resultsViewCombo = nullptr;
    QCheckBox* m_clearPreviousCheck = nullptr;
    QPushButton* m_refineButton = nullptr;
    QPushButton* m_findButton = nullptr;
    QLabel* m_statusLabel = nullptr;

    QWidget* m_resultsContainer = nullptr;
    QSplitter* m_contentSplitter = nullptr;
    QScrollArea* m_scrollArea = nullptr;
    QTableView* m_resultsView = nullptr;
    ResultsModel* m_model = nullptr;
    QTimer* m_flushTimer = nullptr;
    QTimer* m_liveFilterTimer = nullptr;
    QTimer* m_indexChunkTimer = nullptr;
    QList<SearchMatchRecord> m_pendingMatches;
    QList<SearchMatchRecord> m_indexPendingRecords;
    qsizetype m_indexPendingPos = 0;

    // Live filter debounce / status state.
    NameFilter m_pendingLiveFilter;
    bool m_hasPendingLiveFilter = false;
    bool m_lastLiveFilterEmpty = true;
    bool m_nameTextEdited = false;
    bool m_statusInvalid = false;

    // Asynchronous "Look in" root validation.
    QFutureWatcher<QString>* m_validateWatcher = nullptr;
    quint64 m_validateToken = 0;
    bool m_validating = false;

    // Indexed search worker state (at most one worker at a time).
    bool m_indexWorkerActive = false;
    std::shared_ptr<std::atomic_bool> m_indexCancelFlag;
    qint64 m_lastProgressMsec = 0;

    // Search state
    // Roots are stored as paths and rebuilt per search: copying a
    // SearchQuery through a QList is unnecessary (and MSVC debug builds
    // left one of its mode bytes uninitialised in that copy).
    QStringList m_pendingRootPaths;
    NameFilter m_runningNameFilter;
    TypeMode m_runningTypeMode = AllEntries;
    QStringList m_runningArchiveExtensions;
    QList<QRegularExpression> m_runningTypePatterns;
    bool m_searching = false;
    bool m_cancelRequested = false;
    int m_displayedMatches = 0;
    int m_rootsTotal = 0;
    int m_rootsDone = 0;
    QString m_activePanelPath;
    QString m_autoLocation; // Look in chip auto-filled from the active panel (replaceable)
    bool m_syncingName = false;
    bool m_closing = false;
};

} // namespace fc
