add_library(fcops STATIC
    include/fcops/Operation.h
    include/fcops/OperationQueue.h
    src/Operation.cpp
    src/OperationQueue.cpp)

target_include_directories(fcops PUBLIC include)
target_link_libraries(fcops PUBLIC fccore fcwin fpfs Qt6::Core Qt6::Concurrent)

fc_set_project_options(fcops)

# Q_OBJECT in Operation.h and OperationQueue.h requires moc.
set_target_properties(fcops PROPERTIES AUTOMOC ON AUTOUIC OFF AUTORCC OFF)
