add_library(fcwin STATIC
    include/fcwin/ClipboardFiles.h
    include/fcwin/FileMetadata.h
    include/fcwin/Hash.h
    include/fcwin/ShellProperties.h
    include/fcwin/ShellShortcut.h
    src/ClipboardFiles.cpp
    src/DirectoryReader.cpp
    src/FileMetadata.cpp
    src/FileOps.cpp
    src/Hash.cpp
    src/ShellActions.cpp
    src/ShellContextMenu.cpp
    src/ShellIcons.cpp
    src/ShellProperties.cpp
    src/ShellShortcut.cpp)

target_include_directories(fcwin PUBLIC include)
target_link_libraries(fcwin
    PUBLIC fccore Qt6::Core Qt6::Gui
    PRIVATE shell32 ole32 oleaut32 user32 advapi32 bcrypt version)

target_compile_definitions(fcwin PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE)

fc_set_project_options(fcwin)
