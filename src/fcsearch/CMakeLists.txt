add_library(fcsearch STATIC
    include/fcsearch/SearchEngine.h
    include/fcsearch/SearchQuery.h
    src/SearchEngine.cpp)

target_include_directories(fcsearch PUBLIC include)
target_link_libraries(fcsearch PUBLIC fccore fcwin fpfs Qt6::Core Qt6::Concurrent)
fc_set_project_options(fcsearch)
