# Benchmark executable: measures the hot paths against the KPI targets.
# Not registered with ctest; run manually:
#   bench\msvc-debug\tests\bench\bench_filetable.exe [directory]

add_executable(bench_filetable bench_filetable.cpp)
target_link_libraries(bench_filetable PRIVATE fcui fcwin)

fc_set_project_options(bench_filetable)
