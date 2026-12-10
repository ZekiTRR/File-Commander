add_library(fccore STATIC
    src/DirectorySnapshot.cpp
    src/NaturalCompare.cpp
    src/PathUtils.cpp)

target_include_directories(fccore PUBLIC include)
target_link_libraries(fccore PUBLIC Qt6::Core)

fc_set_project_options(fccore)
