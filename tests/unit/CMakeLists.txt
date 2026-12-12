function(fc_add_qt_test name)
    add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE fccore Qt6::Test ${ARGN})
    fc_set_project_options(${name})
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:E:/Qt/6.12.0/msvc2022_64/bin")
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
fc_add_qt_test(tst_multirename fcui)
fc_add_qt_test(tst_fcsearch fcsearch)
