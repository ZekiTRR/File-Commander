# fpfs: archive browsing (ZIP through vendored miniz, TAR through a built-in
# ustar parser, GZIP through miniz inflate, ISO9660 through a built-in parser,
# CAB through the Windows FDI API and RAR through a dynamically loaded
# unrar.dll). ZIP creation/appending uses the miniz writer.

# miniz is plain C, while the main project only enables CXX.
if(NOT CMAKE_C_COMPILER_LOADED)
    enable_language(C)
endif()

set(FC_MINIZ_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/miniz")
set(FC_MINIZ_SOURCES
    "${FC_MINIZ_DIR}/miniz.c"
    "${FC_MINIZ_DIR}/miniz_tdef.c"
    "${FC_MINIZ_DIR}/miniz_tinfl.c"
    "${FC_MINIZ_DIR}/miniz_zip.c")

add_library(fpfs STATIC
    include/fpfs/ArchivePath.h
    include/fpfs/ArchiveProvider.h
    src/ArchiveBackend.h
    src/ArchivePath.cpp
    src/ArchiveUtils.h
    src/ArchiveUtils.cpp
    src/ArchiveProvider.cpp
    src/CabBackend.cpp
    src/GzBackend.cpp
    src/IsoBackend.cpp
    src/RarBackend.cpp
    src/TarBackend.cpp
    src/ZipBackend.cpp
    src/ZipWriter.cpp
    ${FC_MINIZ_SOURCES})

target_include_directories(fpfs
    PUBLIC include
    PRIVATE "${FC_MINIZ_DIR}")
target_link_libraries(fpfs PUBLIC fccore Qt6::Core)

# CAB support uses the Windows FDI API from cabinet.dll.
if(WIN32)
    target_link_libraries(fpfs PUBLIC cabinet)
endif()

# Vendored code is not held to the project warning level.
if(MSVC)
    set_source_files_properties(${FC_MINIZ_SOURCES} PROPERTIES COMPILE_OPTIONS "/W0")
endif()

fc_set_project_options(fpfs)
