cmake_minimum_required(VERSION 3.30)

project(FileCommander
    VERSION 0.1.0
    DESCRIPTION "Fast native Windows file manager"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

option(FC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(FC_ENABLE_LTO "Enable link-time optimization in Release builds" ON)

include(CheckIPOSupported)
check_ipo_supported(RESULT FC_IPO_SUPPORTED LANGUAGES CXX)

find_package(Qt6 6.6 REQUIRED COMPONENTS Core Gui Widgets Concurrent Sql Test Network Xml)

# Common compiler settings for every first-party target.
function(fc_set_project_options target)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4
            /permissive-
            /utf-8
            /Zc:__cplusplus
            /Zc:preprocessor
            /external:W0)
        if(FC_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    endif()
    if(FC_ENABLE_LTO AND FC_IPO_SUPPORTED AND CMAKE_BUILD_TYPE STREQUAL "Release")
        set_property(TARGET ${target} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
    endif()
endfunction()

enable_testing()

add_subdirectory(src/fccore)
add_subdirectory(src/fcwin)
add_subdirectory(src/fpfs)
add_subdirectory(src/fcops)
add_subdirectory(src/fcsearch)
add_subdirectory(src/fcui)
add_subdirectory(apps/filecommander)
add_subdirectory(tests)

option(FC_BUILD_FUZZ "Build ASan parser fuzz harness (tests/fuzz)" OFF)
if(FC_BUILD_FUZZ)
    add_subdirectory(tests/fuzz)
endif()

# --- Optional UI translations -------------------------------------------------
# translations/*.ts are compiled to .qm files and copied next to
# filecommander.exe (in its translations/ subdirectory) whenever such files
# exist. Without any .ts files -- or without Qt LinguistTools -- this block
# is inert and the build behaves exactly as before. At runtime main.cpp
# loads filecommander_<locale>.qm from <exe>/translations; see
# translations/README.md.
option(FC_BUILD_TRANSLATIONS "Compile translations/*.ts to .qm next to the executable" ON)
find_package(Qt6 COMPONENTS LinguistTools QUIET)
if(FC_BUILD_TRANSLATIONS AND Qt6LinguistTools_FOUND AND TARGET filecommander)
    file(GLOB _fc_translation_sources CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/translations/*.ts")
    if(_fc_translation_sources)
        qt_add_translations(filecommander
            TS_FILES ${_fc_translation_sources}
            SOURCE_TARGETS filecommander fcui fcwin fpfs fcops fcsearch fccore
            QM_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/translations"
            QM_FILES_OUTPUT_VARIABLE _fc_compiled_translations
            LRELEASE_TARGET fc_lrelease
            IMMEDIATE_CALL)
        add_dependencies(filecommander fc_lrelease)
        add_custom_command(TARGET filecommander POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:filecommander>/translations"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_fc_compiled_translations}
                    "$<TARGET_FILE_DIR:filecommander>/translations"
            COMMENT "Copying compiled translations next to filecommander.exe"
            VERBATIM)
    endif()
endif()
