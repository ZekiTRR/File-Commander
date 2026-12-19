add_library(fccore STATIC
    include/fccore/Settings.h
    src/DirectorySnapshot.cpp
    src/NaturalCompare.cpp
    src/PathUtils.cpp
    src/Settings.cpp)

target_include_directories(fccore PUBLIC include)
target_link_libraries(fccore PUBLIC Qt6::Core)

fc_set_project_options(fccore)

# Q_OBJECT in include/fccore/Settings.h requires moc.
set_target_properties(fccore PROPERTIES AUTOMOC ON AUTOUIC OFF AUTORCC OFF)
