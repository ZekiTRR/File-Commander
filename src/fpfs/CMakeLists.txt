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

# Vendored miniz lives in its own static library so the experimental LTO
# profile never applies /GL to third-party code (IPO is set on fpfs only).
add_library(miniz_static STATIC ${FC_MINIZ_SOURCES})
# Plain C vendored library: no Qt autogen.
set_target_properties(miniz_static PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_include_directories(miniz_static PUBLIC "${FC_MINIZ_DIR}")
if(MSVC)
    # Vendored code is not held to the project warning level.
    target_compile_options(miniz_static PRIVATE /W0)
endif()

add_library(fpfs STATIC
    include/fpfs/ArchivePath.h
    include/fpfs/ArchiveProvider.h
    include/fpfs/PackerPluginBridge.h
    src/ArchiveBackend.h
    src/ExternalArchiverBackend.h
    src/ArchivePath.cpp
    src/ArchiveUtils.h
    src/ArchiveUtils.cpp
    src/ArchiveProvider.cpp
    src/CabBackend.cpp
    src/ExternalArchiverBackend.cpp
    src/GzBackend.cpp
    src/IsoBackend.cpp
    src/LibarchiveBackend.cpp
    src/PackerPluginBridge.cpp
    src/RarBackend.cpp
    src/SevenZipBackend.cpp
    src/TarBackend.cpp
    src/TarWriter.cpp
    src/WcxBackend.cpp
    src/ZipBackend.cpp
    src/ZipWriter.cpp)

target_include_directories(fpfs
    PUBLIC include
    PRIVATE "${FC_MINIZ_DIR}")
target_link_libraries(fpfs PUBLIC fccore Qt6::Core PRIVATE miniz_static)

# CAB support uses the Windows FDI API from cabinet.dll.
if(WIN32)
    target_link_libraries(fpfs PUBLIC cabinet)
endif()

# Vendored compression libraries feeding libarchive: zlib (deflate for
# encrypted ZIP reading), xz/liblzma (xz/lzma filters) and bzip2 (bz2 filter).
# BUILD_SHARED_LIBS is forced OFF below for every vendored target.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)

set(ZLIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/zlib)
# Compile vendored zlib directly (its own CMakeLists registers test projects
# we do not want); output name mirrors upstream: z.lib / zd.lib.
add_library(zlib_static STATIC
    ${ZLIB_DIR}/adler32.c
    ${ZLIB_DIR}/compress.c
    ${ZLIB_DIR}/crc32.c
    ${ZLIB_DIR}/deflate.c
    ${ZLIB_DIR}/infback.c
    ${ZLIB_DIR}/inffast.c
    ${ZLIB_DIR}/inflate.c
    ${ZLIB_DIR}/inftrees.c
    ${ZLIB_DIR}/trees.c
    ${ZLIB_DIR}/uncompr.c
    ${ZLIB_DIR}/zutil.c)
target_include_directories(zlib_static PUBLIC ${ZLIB_DIR})
set_target_properties(zlib_static PROPERTIES OUTPUT_NAME z DEBUG_POSTFIX d
                                             ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                                             AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
set(ZLIB_INCLUDE_DIR ${ZLIB_DIR} CACHE PATH "" FORCE)
set(ZLIB_LIBRARY "${CMAKE_CURRENT_BINARY_DIR}/$<IF:$<CONFIG:Debug>,zd.lib,z.lib>" CACHE FILEPATH "" FORCE)
set(ZLIB_FOUND TRUE CACHE BOOL "" FORCE)

set(XZ_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/xz)
set(XZ_TOOL_XZ OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_XZDEC OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_LZMADEC OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_LZMAINFO OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_SYMLINKS OFF CACHE BOOL "" FORCE)
set(XZ_TOOL_SCRIPTS OFF CACHE BOOL "" FORCE)
set(XZ_DOXYGEN OFF CACHE BOOL "" FORCE)
set(XZ_DOC OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
add_subdirectory(${XZ_DIR} ${CMAKE_CURRENT_BINARY_DIR}/xz-build EXCLUDE_FROM_ALL)
set(LIBLZMA_INCLUDE_DIR ${XZ_DIR}/src/liblzma/api CACHE PATH "" FORCE)
set(LIBLZMA_LIBRARY ${CMAKE_CURRENT_BINARY_DIR}/xz-build/lzma.lib CACHE FILEPATH "" FORCE)
set(LIBLZMA_FOUND TRUE CACHE BOOL "" FORCE)

set(BZIP2_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/bzip2)
# bzlib.c includes the generated bz_version.h.
set(BZ_VERSION 1.0.8)
configure_file(${BZIP2_DIR}/bz_version.h.in ${CMAKE_CURRENT_BINARY_DIR}/bz2-gen/bz_version.h @ONLY)
add_library(bz2_static STATIC
    ${BZIP2_DIR}/blocksort.c
    ${BZIP2_DIR}/bzlib.c
    ${BZIP2_DIR}/compress.c
    ${BZIP2_DIR}/crctable.c
    ${BZIP2_DIR}/decompress.c
    ${BZIP2_DIR}/huffman.c
    ${BZIP2_DIR}/randtable.c)
target_include_directories(bz2_static PUBLIC ${BZIP2_DIR} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/bz2-gen)
set_target_properties(bz2_static PROPERTIES OUTPUT_NAME bz2 ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                                           AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
set(BZIP2_INCLUDE_DIR ${BZIP2_DIR} CACHE PATH "" FORCE)
set(BZIP2_LIBRARY ${CMAKE_CURRENT_BINARY_DIR}/bz2.lib CACHE FILEPATH "" FORCE)
set(BZIP2_FOUND TRUE CACHE BOOL "" FORCE)

# libarchive (vendored) for 7z/xz/bzip2 reading and encrypted-ZIP reading.
# Windows CNG provides crypto (MD5/SHA/AES for encrypted entries); no OpenSSL.
set(ENABLE_TEST OFF CACHE BOOL "" FORCE)
set(ENABLE_TAR OFF CACHE BOOL "" FORCE)
set(ENABLE_CPIO OFF CACHE BOOL "" FORCE)
set(ENABLE_CAT OFF CACHE BOOL "" FORCE)
set(ENABLE_UNZIP OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_WERROR OFF CACHE BOOL "" FORCE)
set(ENABLE_OPENSSL OFF CACHE BOOL "" FORCE)
set(ENABLE_CNG ON CACHE BOOL "" FORCE)
set(ENABLE_MD ON CACHE BOOL "" FORCE)
set(ENABLE_ZLIB ON CACHE BOOL "" FORCE)
set(ENABLE_LZMA ON CACHE BOOL "" FORCE)
set(ENABLE_BZip2 ON CACHE BOOL "" FORCE)
set(ENABLE_ZSTD OFF CACHE BOOL "" FORCE)
set(ENABLE_LZ4 OFF CACHE BOOL "" FORCE)
set(ENABLE_LZO OFF CACHE BOOL "" FORCE)
set(ENABLE_LIBB2 OFF CACHE BOOL "" FORCE)
set(ENABLE_EXPAT OFF CACHE BOOL "" FORCE)
set(ENABLE_LIBXML2 OFF CACHE BOOL "" FORCE)
set(ENABLE_WIN32_XMLLITE OFF CACHE BOOL "" FORCE)
set(ENABLE_ICONV OFF CACHE BOOL "" FORCE)
set(ENABLE_ACL OFF CACHE BOOL "" FORCE)
set(ENABLE_XATTR OFF CACHE BOOL "" FORCE)
# The vendored liblzma/bzip2 .lib files do not exist yet on a first
# configure (they are built later), so libarchive's FIND_PACKAGE compile
# checks would fail and cache the failure permanently. Pre-seed the check
# results: these are in-tree static builds whose APIs are known-good.
set(LIBLZMA_HAS_AUTO_DECODER 1 CACHE INTERNAL "" FORCE)
set(LIBLZMA_HAS_EASY_ENCODER 1 CACHE INTERNAL "" FORCE)
set(LIBLZMA_HAS_LZMA_PRESET 1 CACHE INTERNAL "" FORCE)
set(HAVE_LZMA_STREAM_ENCODER_MT 1 CACHE INTERNAL "" FORCE)
set(LZMA_API_STATIC 1 CACHE INTERNAL "" FORCE)
set(USE_BZIP2_STATIC 1 CACHE INTERNAL "" FORCE)
# TRY_MACRO_FOR_LIBRARY re-checks (and clears the results above) when the
# recorded library list differs; pin those records to the vendored paths.
set(LZMA_API_STATIC_WITH_LIB ${CMAKE_CURRENT_BINARY_DIR}/xz-build/lzma.lib CACHE INTERNAL "" FORCE)
set(USE_BZIP2_STATIC_WITH_LIB ${CMAKE_CURRENT_BINARY_DIR}/bz2.lib CACHE INTERNAL "" FORCE)
set(LIBLZMA_LIBRARY_RELEASE ${CMAKE_CURRENT_BINARY_DIR}/xz-build/lzma.lib CACHE FILEPATH "" FORCE)
set(LIBLZMA_LIBRARY_DEBUG ${CMAKE_CURRENT_BINARY_DIR}/xz-build/lzma.lib CACHE FILEPATH "" FORCE)
set(BZIP2_LIBRARY_RELEASE ${CMAKE_CURRENT_BINARY_DIR}/bz2.lib CACHE FILEPATH "" FORCE)
set(BZIP2_LIBRARY_DEBUG ${CMAKE_CURRENT_BINARY_DIR}/bz2.lib CACHE FILEPATH "" FORCE)
add_subdirectory(../../third_party/libarchive ${CMAKE_CURRENT_BINARY_DIR}/libarchive-build EXCLUDE_FROM_ALL)
if(TARGET archive_static)
    target_link_libraries(fpfs PRIVATE archive_static)
    # The vendored zlib/liblzma are referenced by file path from libarchive's
    # find logic; make sure they are actually built.
    if(TARGET zlib_static)
        add_dependencies(archive_static zlib_static)
    endif()
    if(TARGET liblzma)
        add_dependencies(archive_static liblzma)
    endif()
elseif(TARGET archive)
    target_link_libraries(fpfs PRIVATE archive)
endif()

# Vendored code is not held to the project warning level.
# (miniz_static uses /W0 above.)

# fpfs has no Q_OBJECT/Q_GADGET/Q_NAMESPACE headers, no .ui and no .qrc.
set_target_properties(fpfs PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)

fc_set_project_options(fpfs)
