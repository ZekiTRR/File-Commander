add_executable(filecommander main.cpp)
# GUI subsystem: without this the loader uses the console subsystem and a
# terminal window appears next to the main window on startup.
# Windows resource (.rc) is not AUTORCC; main.cpp has no Q_OBJECT/.moc/.ui.
set_target_properties(filecommander PROPERTIES WIN32_EXECUTABLE ON
                                               AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
if(WIN32)
    target_sources(filecommander PRIVATE file_commander.rc)
endif()
target_link_libraries(filecommander PRIVATE fcui Qt6::Network)

fc_set_project_options(filecommander)

add_custom_command(TARGET filecommander POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:filecommander>/licenses"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/scintilla/License.txt"
            "$<TARGET_FILE_DIR:filecommander>/licenses/Lexilla-Scintilla.txt" VERBATIM)

# Ship the bundled icon packs next to the executable. The portable bundle in
# CI copies everything from the build output directory, so the 74 .icl packs
# and the Miranda .dll icons are available immediately (and the Icon Pack
# Browse dialog opens this folder by default).
if(EXISTS "${CMAKE_SOURCE_DIR}/icons")
    add_custom_command(TARGET filecommander POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different
                "${CMAKE_SOURCE_DIR}/icons"
                "$<TARGET_FILE_DIR:filecommander>/icons"
        COMMENT "Copying bundled icon packs next to filecommander.exe"
        VERBATIM)
endif()

# Deploy the Qt runtime next to the executable so the installed app
# launches from its shortcut without Qt being on PATH.
if(WIN32 AND DEFINED Qt6Core_DIR)
    get_filename_component(_fc_qt_bin_dir "${Qt6Core_DIR}/../../../bin" ABSOLUTE)
    if(EXISTS "${_fc_qt_bin_dir}/windeployqt.exe")
        add_custom_command(TARGET filecommander POST_BUILD
            COMMAND "${_fc_qt_bin_dir}/windeployqt.exe" --no-translations "$<TARGET_FILE:filecommander>"
            COMMENT "Deploying Qt runtime next to filecommander.exe")
    endif()
endif()
