add_library(fcui STATIC
    include/fcui/FileItemDelegate.h
    include/fcui/FileTableModel.h
    include/fcui/IconService.h
    include/fcui/MainWindow.h
    include/fcui/PanelWidget.h
    src/FileTableModel.cpp
    src/FileItemDelegate.cpp
    src/IconService.cpp
    src/PanelWidget.cpp
    src/MainWindow.cpp)

target_include_directories(fcui PUBLIC include)
target_link_libraries(fcui PUBLIC fccore fcwin Qt6::Widgets Qt6::Concurrent)

fc_set_project_options(fcui)
