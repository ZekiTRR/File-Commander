# Test, benchmark and fuzz targets are separate opt-ins. The top-level
# CMakeLists adds this directory only when at least one of them is enabled.

if(BUILD_TESTING)
    add_subdirectory(unit)
endif()

if(FC_BUILD_BENCHMARKS)
    add_subdirectory(bench)
endif()

if(FC_BUILD_FUZZ)
    add_subdirectory(fuzz)
endif()
