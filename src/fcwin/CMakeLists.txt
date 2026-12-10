add_library(fcwin STATIC
    include/fcwin/Hash.h
    src/DirectoryReader.cpp
    src/FileOps.cpp
    src/Hash.cpp
    src/ShellActions.cpp
    src/ShellContextMenu.cpp
    src/ShellIcons.cpp)

target_include_directories(fcwin PUBLIC include)
target_link_libraries(fcwin
    PUBLIC fccore Qt6::Core Qt6::Gui
    PRIVATE shell32 ole32)

target_compile_definitions(fcwin PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE)

fc_set_project_options(fcwin)
