add_library(fcsearch STATIC
    include/fcsearch/FileIndex.h
    include/fcsearch/SearchEngine.h
    include/fcsearch/SearchQuery.h
    src/FileIndex.cpp
    src/SearchEngine.cpp)

target_include_directories(fcsearch PUBLIC include)
target_link_libraries(fcsearch PUBLIC fccore fcwin fpfs Qt6::Core Qt6::Concurrent PRIVATE Qt6::Sql)
fc_set_project_options(fcsearch)

# Q_OBJECT in FileIndex.h and SearchEngine.h requires moc.
set_target_properties(fcsearch PROPERTIES AUTOMOC ON AUTOUIC OFF AUTORCC OFF)
