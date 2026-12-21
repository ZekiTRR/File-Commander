cmake_minimum_required(VERSION 3.30)

project(FileCommander
    VERSION 1.2.0
    DESCRIPTION "Fast native Windows file manager"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# No C++20 modules are used in this project. Disable C++ module scanning so
# Ninja does not emit .ddi/.modmap files, CXX.dd/CXXModules.json or "scanned"
# compile rules; C++23 remains enabled via CMAKE_CXX_STANDARD above.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Qt autogen is not enabled globally: only targets that actually need MOC,
# UIC or RCC turn it on via target properties in their own CMakeLists.txt.
# This keeps vendored C libraries and non-Qt targets free of empty
# mocs_compilation.cpp / autogen steps.

option(FC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(FC_ENABLE_LTO "Enable link-time optimization for first-party targets (experimental)" OFF)
option(FC_ENABLE_PCH "Enable precompiled headers for heavy libraries" ON)
option(FC_BUILD_BENCHMARKS "Build benchmark targets (tests/bench)" ON)
option(FC_BUILD_FUZZ "Build ASan parser fuzz harness (tests/fuzz)" OFF)

# Standard CMake testing switch: defines BUILD_TESTING (default ON) and calls
# enable_testing() when it is ON. Vendored subprojects below force
# BUILD_TESTING=OFF in the cache to suppress their own tests, so remember the
# project-level value and restore it after they are configured.
include(CTest)
set(_fc_build_tests ${BUILD_TESTING})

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
endfunction()

add_subdirectory(src/fccore)
add_subdirectory(src/fcwin)
add_subdirectory(src/fpfs)
add_subdirectory(src/fcops)
add_subdirectory(src/fcsearch)
add_subdirectory(src/fcui)
add_subdirectory(apps/filecommander)

# Vendored third-party subprojects (libssh2 in fcwin, xz in fpfs) force
# BUILD_TESTING=OFF in the cache to keep their own test suites disabled.
# Restore the project-level value so the cache and the tests/ tree below use
# the standard BUILD_TESTING switch.
if(_fc_build_tests AND NOT BUILD_TESTING)
    set(BUILD_TESTING ON CACHE BOOL "Build the testing tree." FORCE)
endif()

if(_fc_build_tests OR FC_BUILD_BENCHMARKS OR FC_BUILD_FUZZ)
    # EXCLUDE_FROM_ALL keeps tests, benchmarks and the fuzz harness out of the
    # default build; they are built only via fc_tests, fc_benchmarks or by
    # target name. Tests are still registered with ctest.
    add_subdirectory(tests EXCLUDE_FROM_ALL)
endif()

# --- Optional LTO profile ------------------------------------------------------
# LTO is opt-in (see the msvc-release-lto preset) and applies only to the
# first-party libraries and the application that links them. Tests,
# benchmarks, the fuzz harness, wdx_stub and vendored/third-party libraries
# (miniz, fclexilla, fclua, libssh2, libarchive, liblzma, zlib, bzip2) are
# intentionally excluded. The IPO check runs after all subdirectories have
# been added so that every language is already enabled (fpfs enables C for
# vendored miniz sources).
#
# Contract: the msvc-release-lto preset configures with BUILD_TESTING=OFF,
# FC_BUILD_BENCHMARKS=OFF and FC_BUILD_FUZZ=OFF, so by default no non-IPO
# target links /GL objects. MSVC's linker inevitably performs LTCG whenever
# it links /GL objects, even if the consuming target has no IPO property;
# enabling tests/benchmarks/fuzz in the same configuration as FC_ENABLE_LTO=ON
# therefore still triggers LTCG for them. Dual non-LTO/LTO library builds are
# not provided on purpose.
if(FC_ENABLE_LTO)
    if(BUILD_TESTING OR FC_BUILD_BENCHMARKS OR FC_BUILD_FUZZ)
        message(WARNING
            "FC_ENABLE_LTO=ON with tests/benchmarks/fuzz enabled: MSVC will run "
            "LTCG when those targets link /GL first-party libraries. The "
            "experimental LTO profile is meant for BUILD_TESTING=OFF, "
            "FC_BUILD_BENCHMARKS=OFF and FC_BUILD_FUZZ=OFF.")
    endif()
    include(CheckIPOSupported)
    set(_fc_lto_languages CXX)
    if(CMAKE_C_COMPILER_LOADED)
        list(APPEND _fc_lto_languages C)
    endif()
    check_ipo_supported(RESULT _fc_ipo_supported
        LANGUAGES ${_fc_lto_languages}
        OUTPUT _fc_ipo_error)
    if(NOT _fc_ipo_supported)
        message(FATAL_ERROR "FC_ENABLE_LTO=ON, but IPO is not supported: ${_fc_ipo_error}")
    endif()
    foreach(_fc_lto_target IN ITEMS fccore fcwin fpfs fcops fcsearch fcui filecommander)
        if(TARGET ${_fc_lto_target})
            set_property(TARGET ${_fc_lto_target} PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
        else()
            message(WARNING "FC_ENABLE_LTO: target '${_fc_lto_target}' does not exist; IPO not applied")
        endif()
    endforeach()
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
