add_executable(filecommander main.cpp)
# GUI subsystem: without this the loader uses the console subsystem and a
# terminal window appears next to the main window on startup.
set_target_properties(filecommander PROPERTIES WIN32_EXECUTABLE ON)
target_link_libraries(filecommander PRIVATE fcui)

fc_set_project_options(filecommander)
