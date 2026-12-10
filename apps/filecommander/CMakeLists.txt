add_executable(filecommander main.cpp)
target_link_libraries(filecommander PRIVATE fcui)

fc_set_project_options(filecommander)
