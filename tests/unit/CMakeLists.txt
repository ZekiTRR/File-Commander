# Qt runtime directory derived from the Qt6 package the root CMakeLists
# already located via find_package(Qt6 ...) (<prefix>/lib/cmake/Qt6 ->
# <prefix>/bin). No machine-local Qt path is hardcoded here: CI overrides
# CMAKE_PREFIX_PATH with its own Qt install and the derived bin directory
# follows it. Test executables need the Qt DLLs on PATH at runtime because
# (unlike the app) they get no windeployqt step next to the exe.
set(_fc_qt_bin_dir "")
if(Qt6_DIR)
    get_filename_component(_fc_qt_bin_dir "${Qt6_DIR}/../../../bin" ABSOLUTE)
endif()

set(FC_TEST_TARGETS "")

function(fc_add_qt_test name)
    # Tests are not part of the default "all" build; build them explicitly via
    # the fc_tests aggregate target or by naming a tst_* target.
    add_executable(${name} EXCLUDE_FROM_ALL ${name}.cpp)
    # Each tst_*.cpp defines a Q_OBJECT class and includes "tst_*.moc".
    set_target_properties(${name} PROPERTIES AUTOMOC ON AUTOUIC OFF AUTORCC OFF)
    target_link_libraries(${name} PRIVATE fccore Qt6::Test ${ARGN})
    fc_set_project_options(${name})
    add_test(NAME ${name} COMMAND ${name})
    if(_fc_qt_bin_dir AND IS_DIRECTORY "${_fc_qt_bin_dir}")
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_fc_qt_bin_dir}")
    endif()
    list(APPEND FC_TEST_TARGETS ${name})
    set(FC_TEST_TARGETS "${FC_TEST_TARGETS}" PARENT_SCOPE)
endfunction()

fc_add_qt_test(tst_naturalcompare)
fc_add_qt_test(tst_directorysnapshot)
fc_add_qt_test(tst_pathutils)
fc_add_qt_test(tst_fileoperations fcops)
# Fake WDX plugin DLL used only by tst_fcwin's wdxHostLoadsStubPlugin slot.
# Plain Win32, no Qt. MSVC places the DLL next to tst_fcwin.exe, which is
# where the slot looks for it (applicationDirPath()/wdx_stub.dll).
add_library(wdx_stub SHARED EXCLUDE_FROM_ALL wdx_stub.cpp)
# wdx_stub is plain Win32: no Q_OBJECT, .moc, .ui or .qrc.
set_target_properties(wdx_stub PROPERTIES OUTPUT_NAME "wdx_stub" PREFIX ""
                                       AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
fc_set_project_options(wdx_stub)
fc_add_qt_test(tst_fcwin fcwin)
add_dependencies(tst_fcwin wdx_stub)
fc_add_qt_test(tst_fpfs fpfs)
target_compile_definitions(tst_fpfs PRIVATE FC_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../fixtures")
fc_add_qt_test(tst_operationqueue fcops)
fc_add_qt_test(tst_filetablemodel fcui)
fc_add_qt_test(tst_panelwidget fcui)
fc_add_qt_test(tst_viewersyntax fcui fclexilla)
target_include_directories(tst_viewersyntax PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src/fcui/src")
fc_add_qt_test(tst_viewerfeatures fcui fclexilla)
target_include_directories(tst_viewerfeatures PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src/fcui/src")
fc_add_qt_test(tst_multirename fcui)
fc_add_qt_test(tst_tcusercmdimport fcui)
fc_add_qt_test(tst_tccolorscheme fcui)
fc_add_qt_test(tst_thememanager fcui)
target_include_directories(tst_thememanager PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src/fcui/src")
# Portable settings live beside the executable, independently of the working directory.
set_target_properties(tst_thememanager PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/theme-test-profile")
fc_add_qt_test(tst_systemmonitor fcui)
# Portable settings live beside the executable, independently of the working directory.
set_target_properties(tst_systemmonitor PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/systemmonitor-test-profile")
fc_add_qt_test(tst_tcsettingsimport fcui)
fc_add_qt_test(tst_fcsearch fcsearch)
fc_add_qt_test(tst_toolbarformats fcui)
fc_add_qt_test(tst_iconpack fcui)
fc_add_qt_test(tst_toolbarautomation fcui)
set_tests_properties(tst_toolbarautomation PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# --- CTest labels --------------------------------------------------------------
# Labels are metadata for selecting subsets with ctest -L/-LE; they do not
# filter the default run: `ctest --preset msvc-release` still runs all tests.
#   unit        - pure logic/fast tests without GUI or external tools
#   gui         - create Qt Widgets / touch GUI classes (need a platform plugin)
#   integration - exercise filesystem, Win32 Shell/COM, registry or services
#   external    - spawn external tools (cmd mklink, 7z.exe, powershell, ...)
#   slow        - noticeably longer than a typical unit test
# Examples:
#   ctest --preset msvc-release -LE "slow|external" --output-on-failure
#   ctest --preset msvc-release -L unit --output-on-failure
set_tests_properties(tst_naturalcompare       PROPERTIES LABELS "unit")
set_tests_properties(tst_directorysnapshot    PROPERTIES LABELS "unit")
set_tests_properties(tst_pathutils            PROPERTIES LABELS "unit")
set_tests_properties(tst_fileoperations       PROPERTIES LABELS "unit;integration;external")
set_tests_properties(tst_fcwin                PROPERTIES LABELS "gui;integration;external;slow")
set_tests_properties(tst_fpfs                 PROPERTIES LABELS "integration;external;slow")
set_tests_properties(tst_operationqueue       PROPERTIES LABELS "unit")
set_tests_properties(tst_filetablemodel       PROPERTIES LABELS "gui;unit")
set_tests_properties(tst_panelwidget          PROPERTIES LABELS "gui;integration;external;slow")
set_tests_properties(tst_viewersyntax         PROPERTIES LABELS "gui;unit")
set_tests_properties(tst_viewerfeatures       PROPERTIES LABELS "gui")
set_tests_properties(tst_multirename          PROPERTIES LABELS "gui;unit")
set_tests_properties(tst_tcusercmdimport      PROPERTIES LABELS "unit")
set_tests_properties(tst_tccolorscheme        PROPERTIES LABELS "unit")
set_tests_properties(tst_thememanager         PROPERTIES LABELS "gui;slow")
set_tests_properties(tst_systemmonitor        PROPERTIES LABELS "gui;unit")
set_tests_properties(tst_tcsettingsimport     PROPERTIES LABELS "unit")
set_tests_properties(tst_fcsearch             PROPERTIES LABELS "integration")
set_tests_properties(tst_toolbarformats       PROPERTIES LABELS "unit")
set_tests_properties(tst_iconpack             PROPERTIES LABELS "unit")
set_tests_properties(tst_toolbarautomation    PROPERTIES LABELS "gui")

# Aggregate target that builds every test executable and its fixtures on
# demand: cmake --build --preset <preset> --target fc_tests
add_custom_target(fc_tests DEPENDS ${FC_TEST_TARGETS} wdx_stub)
