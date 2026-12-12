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
