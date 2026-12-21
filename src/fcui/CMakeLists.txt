# Match Lexilla's src/makefile: 139 modules share 125 lexer sources.
# The local checkout lives under third_party/ (next to Scintilla).
set(lexilla_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/lexilla560/lexilla")
if(NOT IS_DIRECTORY "${lexilla_dir}")
    include(FetchContent)
    FetchContent_Declare(lexilla560
        URL https://www.scintilla.org/lexilla560.zip
        URL_HASH SHA256=141F6B226E537205AE42EBBC847D912884AFF7B6DC3A0B2B63A1225348AC2FB9)
    FetchContent_MakeAvailable(lexilla560)
    # FetchContent strips the archive's single top-level lexilla/ directory.
    set(lexilla_dir "${lexilla560_SOURCE_DIR}")
endif()

file(GLOB lexilla_sources CONFIGURE_DEPENDS
    "${lexilla_dir}/lexers/Lex*.cxx"
    "${lexilla_dir}/lexlib/*.cxx")
add_library(fclexilla STATIC "${lexilla_dir}/src/Lexilla.cxx" ${lexilla_sources})
set_target_properties(fclexilla PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF UNITY_BUILD OFF)
target_compile_features(fclexilla PRIVATE cxx_std_20)
target_include_directories(fclexilla
    PUBLIC "${lexilla_dir}/include" "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/scintilla/include"
    PRIVATE "${lexilla_dir}/lexlib")

add_library(fcui STATIC
    include/fcui/DirectoryTree.h
    include/fcui/DirectoryTreeModel.h
    include/fcui/DirectorySizeService.h
    include/fcui/EntryInfoService.h
    include/fcui/PreviewPane.h
    include/fcui/DirectoryTreeListModel.h
    include/fcui/DiskAnalyzerDialog.h
    include/fcui/DiskToolsDialog.h
    include/fcui/DeveloperToolsDialog.h
    include/fcui/FolderIntelligenceDialog.h
    include/fcui/GitGraphLayout.h
    include/fcui/GitHistoryDialog.h
    include/fcui/PeReport.h
    include/fcui/PerfMonitorDialog.h
    include/fcui/SmartWorkspace.h
    include/fcui/SyncDialog.h
    include/fcui/SystemMonitor.h
    include/fcui/ActionIcons.h
    include/fcui/IconResolver.h
    include/fcui/ContextMenuItems.h
    include/fcui/IconPickerDialog.h
    include/fcui/LuaScriptEngine.h
    include/fcui/ToolbarDefinitions.h
    include/fcui/ToolbarEditorDialog.h
    include/fcui/ToolbarTcBar.h
    include/fcui/ToolbarDcBar.h
    include/fcui/ToolbarHost.h
    include/fcui/TcColorScheme.h
    include/fcui/TcSettingsImport.h
    include/fcui/TcUsercmdImport.h
    include/fcui/TreeExportDialog.h
    include/fcui/ExternalPreviewer.h
    include/fcui/CompareDialog.h
    include/fcui/FileCompareDialog.h
    include/fcui/FileItemDelegate.h
    include/fcui/FileTableModel.h
    include/fcui/NameFilter.h
    include/fcui/FileTags.h
    include/fcui/Formatting.h
    include/fcui/UiStyle.h
    include/fcui/GitStatusService.h
    include/fcui/FileColorsDialog.h
    include/fcui/FilterDialog.h
    include/fcui/FindDialog.h
    include/fcui/FindPanel.h
    include/fcui/HashDialog.h
    include/fcui/HexEditorView.h
    include/fcui/IconService.h
    include/fcui/LanTransferDialog.h
    include/fcui/ImageDecodeService.h
    include/fcui/ImageConverterDialog.h
    include/fcui/ImageViewerWidget.h
    include/fcui/MainWindow.h
    include/fcui/MultiRenameDialog.h
    include/fcui/MultiRenameEngine.h
    include/fcui/ArchiveDialog.h
    include/fcui/AttributesDialog.h
    include/fcui/BookmarksDialog.h
    include/fcui/ConflictDialog.h
    include/fcui/CreateShortcutDialog.h
    include/fcui/OperationsModel.h
    include/fcui/OperationsPanel.h
    include/fcui/OperationHistoryDialog.h
    include/fcui/PanelTabs.h
    include/fcui/DialogTabBarOverlay.h
    include/fcui/DialogTabBarController.h
    include/fcui/CommandLineBar.h
    include/fcui/ColumnBrowserWidget.h
    include/fcui/PanelWidget.h
    include/fcui/PlaceholderExpander.h
    include/fcui/ProfileDialog.h
    include/fcui/QuickAccessPanel.h
    include/fcui/SettingsDialog.h
    include/fcui/ThemeManager.h
    include/fcui/TerminalWidget.h
    include/fcui/NetworkConnectDialog.h
    include/fcui/VfsCredentialsDialog.h
    include/fcui/VirtualFolders.h
    include/fcui/WcxArchiveBridge.h
    include/fcui/ViewerWindow.h
    src/DirectoryTree.cpp
    src/DirectoryTreeModel.cpp
    src/DirectorySizeService.cpp
    src/EntryInfoService.cpp
    src/PreviewPane.cpp
    src/DirectoryTreeListModel.cpp
    src/DiskAnalyzerDialog.cpp
    src/DiskToolsDialog.cpp
    src/DeveloperToolsDialog.cpp
    src/FolderIntelligenceDialog.cpp
    src/GitGraphLayout.cpp
    src/GitHistoryDialog.cpp
    src/PeReport.cpp
    src/PerfMonitorDialog.cpp
    src/SmartWorkspace.cpp
    src/SyncDialog.cpp
    src/SystemMonitor.cpp
    src/ActionIcons.cpp
    src/IconResolver.cpp
    src/ContextMenuItems.cpp
    src/IconPickerDialog.cpp
    src/LuaScriptEngine.cpp
    src/ToolbarDefinitions.cpp
    src/ToolbarEditorDialog.cpp
    src/ToolbarTcBar.cpp
    src/ToolbarDcBar.cpp
    src/ToolbarHost.cpp
    src/TcColorScheme.cpp
    src/TcSettingsImport.cpp
    src/TcUsercmdImport.cpp
    src/TreeExportDialog.cpp
    src/ExternalPreviewer.cpp
    src/CompareDialog.cpp
    src/FileCompareDialog.cpp
    src/FileTableModel.cpp
    src/NameFilter.cpp
    src/FileTags.cpp
    src/Formatting.cpp
    src/UiStyle.cpp
    src/GitStatusService.cpp
    src/FileColorsDialog.cpp
    src/FilterDialog.cpp
    src/FileItemDelegate.cpp
    src/FindDialog.cpp
    src/FindPanel.cpp
    src/HashDialog.cpp
    src/HexEditorView.cpp
    src/IconService.cpp
    src/LanTransferDialog.cpp
    src/ImageConverterDialog.cpp
    src/ImageDecodeService.cpp
    src/ImageViewerWidget.cpp
    src/MultiRenameDialog.cpp
    src/MultiRenameEngine.cpp
    src/ArchiveDialog.cpp
    src/AttributesDialog.cpp
    src/BookmarksDialog.cpp
    src/ConflictDialog.cpp
    src/CreateShortcutDialog.cpp
    src/OperationsModel.cpp
    src/OperationsPanel.cpp
    src/OperationHistoryDialog.cpp
    src/PanelTabs.cpp
    src/DialogTabBarOverlay.cpp
    src/DialogTabBarController.cpp
    src/CommandLineBar.cpp
    src/ColumnBrowserWidget.cpp
    src/PanelWidget.cpp
    src/PlaceholderExpander.cpp
    src/ProfileDialog.cpp
    src/QuickAccessPanel.cpp
    src/SettingsDialog.cpp
    src/AppearanceRuntime.cpp
    src/ThemeManager.cpp
    src/TerminalWidget.cpp
    src/NetworkConnectDialog.cpp
    src/VfsCredentialsDialog.cpp
    src/VirtualFolders.cpp
    src/WcxArchiveBridge.cpp
    src/ViewerLex.h
    src/ViewerLex.cpp
    src/ViewerLanguages.h
    src/ViewerLanguages.cpp
    src/ViewerSyntax.h
    src/ViewerSyntax.cpp
    src/ViewerTextEdit.h
    src/ViewerTextEdit.cpp
    src/ViewerFindBar.h
    src/ViewerFindBar.cpp
    src/ViewerSymbols.h
    src/ViewerSymbols.cpp
    src/ViewerWindow.cpp
    src/MainWindow.cpp
    resources.qrc
    ../../icons/tcicons/tcicons.qrc)

target_include_directories(fcui PUBLIC include)
target_link_libraries(fcui PUBLIC fccore fcwin fcops fcsearch fpfs Qt6::Widgets Qt6::Concurrent PRIVATE Qt6::Xml)

# Vendored Lua 5.4 (static, project-default MSVC runtime to match Qt).
add_subdirectory(../../third_party/lua ${CMAKE_CURRENT_BINARY_DIR}/lua-build EXCLUDE_FROM_ALL)
target_link_libraries(fcui PRIVATE fclua fclexilla)

fc_set_project_options(fcui)

# Q_OBJECT/Q_GADGET headers require moc; resources.qrc and the TC icon pack
# qrc (icons/tcicons/tcicons.qrc) require rcc. There are no .ui files.
set_target_properties(fcui PROPERTIES AUTOMOC ON AUTOUIC OFF AUTORCC ON)

# Managed PRIVATE precompiled header for the heavy Qt/STL headers shared by
# the fcui translation units. Only external stable headers: no project
# headers (Q_OBJECT headers must be moc-processed) and no <windows.h> (it
# would leak Win32 macros into every TU and break include ordering in code
# that includes winsock2.h first). Skip with -DFC_ENABLE_PCH=OFF.
if(FC_ENABLE_PCH)
    target_precompile_headers(fcui PRIVATE
        # Qt Core
        <QString>
        <QStringList>
        <QByteArray>
        <QDir>
        <QFileInfo>
        <QFile>
        <QDateTime>
        <QJsonDocument>
        <QJsonObject>
        <QJsonArray>
        <QRegularExpression>
        <QSet>
        <QHash>
        <QList>
        <QPointer>
        <QStandardPaths>
        <QColor>
        <QFont>
        <QTimer>
        <QCoreApplication>
        <QApplication>
        # Qt Gui / Widgets
        <QWidget>
        <QDialog>
        <QLabel>
        <QPushButton>
        <QLineEdit>
        <QCheckBox>
        <QComboBox>
        <QMessageBox>
        <QFileDialog>
        <QInputDialog>
        <QDialogButtonBox>
        <QVBoxLayout>
        <QHBoxLayout>
        <QFormLayout>
        <QHeaderView>
        <QPainter>
        <QTableView>
        <QPlainTextEdit>
        <QFontMetrics>
        <QAbstractTableModel>
        # Qt Concurrent (QtConcurrentRun, as included across fcui)
        <QFutureWatcher>
        <QtConcurrentRun>
        # STL
        <algorithm>
        <utility>
        <memory>
        <cstdint>
        <vector>
        <optional>
        <functional>
        <array>
        <atomic>
        <expected>
        <limits>
        <cmath>
    )
endif()
