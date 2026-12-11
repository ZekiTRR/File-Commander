add_library(fcui STATIC
    include/fcui/DirectoryTree.h
    include/fcui/DirectoryTreeModel.h
    include/fcui/DirectorySizeService.h
    include/fcui/DiskAnalyzerDialog.h
    include/fcui/DeveloperToolsDialog.h
    include/fcui/ExternalPreviewer.h
    include/fcui/CompareDialog.h
    include/fcui/FileCompareDialog.h
    include/fcui/FileItemDelegate.h
    include/fcui/FileTableModel.h
    include/fcui/FindDialog.h
    include/fcui/HashDialog.h
    include/fcui/HexView.h
    include/fcui/IconService.h
    include/fcui/MainWindow.h
    include/fcui/MultiRenameDialog.h
    include/fcui/OperationsModel.h
    include/fcui/OperationsPanel.h
    include/fcui/OperationHistoryDialog.h
    include/fcui/PanelTabs.h
    include/fcui/PanelWidget.h
    include/fcui/ProfileDialog.h
    include/fcui/QuickAccessPanel.h
    include/fcui/SettingsDialog.h
    include/fcui/ThemeManager.h
    include/fcui/ViewerWindow.h
    src/DirectoryTree.cpp
    src/DirectoryTreeModel.cpp
    src/DirectorySizeService.cpp
    src/DiskAnalyzerDialog.cpp
    src/DeveloperToolsDialog.cpp
    src/ExternalPreviewer.cpp
    src/CompareDialog.cpp
    src/FileCompareDialog.cpp
    src/FileTableModel.cpp
    src/FileItemDelegate.cpp
    src/FindDialog.cpp
    src/HashDialog.cpp
    src/HexView.cpp
    src/IconService.cpp
    src/MultiRenameDialog.cpp
    src/OperationsModel.cpp
    src/OperationsPanel.cpp
    src/OperationHistoryDialog.cpp
    src/PanelTabs.cpp
    src/PanelWidget.cpp
    src/ProfileDialog.cpp
    src/QuickAccessPanel.cpp
    src/SettingsDialog.cpp
    src/ThemeManager.cpp
    src/ViewerWindow.cpp
    src/MainWindow.cpp)

target_include_directories(fcui PUBLIC include)
target_link_libraries(fcui PUBLIC fccore fcwin fcops fcsearch fpfs Qt6::Widgets Qt6::Concurrent)

fc_set_project_options(fcui)
