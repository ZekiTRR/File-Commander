add_library(fcui STATIC
    include/fcui/DirectoryTree.h
    include/fcui/DirectoryTreeModel.h
    include/fcui/ExternalPreviewer.h
    include/fcui/FileItemDelegate.h
    include/fcui/FileTableModel.h
    include/fcui/HexView.h
    include/fcui/IconService.h
    include/fcui/MainWindow.h
    include/fcui/OperationsModel.h
    include/fcui/OperationsPanel.h
    include/fcui/PanelTabs.h
    include/fcui/PanelWidget.h
    include/fcui/SettingsDialog.h
    include/fcui/ThemeManager.h
    include/fcui/ViewerWindow.h
    src/DirectoryTree.cpp
    src/DirectoryTreeModel.cpp
    src/ExternalPreviewer.cpp
    src/FileTableModel.cpp
    src/FileItemDelegate.cpp
    src/HexView.cpp
    src/IconService.cpp
    src/OperationsModel.cpp
    src/OperationsPanel.cpp
    src/PanelTabs.cpp
    src/PanelWidget.cpp
    src/SettingsDialog.cpp
    src/ThemeManager.cpp
    src/ViewerWindow.cpp
    src/MainWindow.cpp)

target_include_directories(fcui PUBLIC include)
target_link_libraries(fcui PUBLIC fccore fcwin fcops Qt6::Widgets Qt6::Concurrent)

fc_set_project_options(fcui)
