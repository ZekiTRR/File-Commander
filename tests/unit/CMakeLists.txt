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
fc_add_qt_test(tst_filetablemodel fcui)
