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

function(fc_add_qt_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE fccore Qt6::Test ${ARGN})
    fc_set_project_options(${name})
    add_test(NAME ${name} COMMAND ${name})
    if(_fc_qt_bin_dir AND IS_DIRECTORY "${_fc_qt_bin_dir}")
        set_tests_properties(${name} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_fc_qt_bin_dir}")
    endif()
endfunction()

fc_add_qt_test(tst_naturalcompare)
fc_add_qt_test(tst_directorysnapshot)
fc_add_qt_test(tst_pathutils)
fc_add_qt_test(tst_fileoperations fcops)
# Fake WDX plugin DLL used only by tst_fcwin's wdxHostLoadsStubPlugin slot.
# Plain Win32, no Qt. MSVC places the DLL next to tst_fcwin.exe, which is
# where the slot looks for it (applicationDirPath()/wdx_stub.dll).
add_library(wdx_stub SHARED wdx_stub.cpp)
set_target_properties(wdx_stub PROPERTIES OUTPUT_NAME "wdx_stub" PREFIX "")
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
fc_add_qt_test(tst_tcsettingsimport fcui)
fc_add_qt_test(tst_fcsearch fcsearch)
fc_add_qt_test(tst_toolbarformats fcui)
fc_add_qt_test(tst_toolbarautomation fcui)
set_tests_properties(tst_toolbarautomation PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
