# Benchmark executable: measures the hot paths against the KPI targets.
# Not registered with ctest and excluded from the default "all" build; build
# explicitly via the fc_benchmarks aggregate target or by target name:
#   cmake --build --preset msvc-debug --target fc_benchmarks
#   build\msvc-debug\tests\bench\bench_filetable.exe [directory]

add_executable(bench_filetable EXCLUDE_FROM_ALL bench_filetable.cpp)
# Benchmark uses fcui/fcwin but defines no Q_OBJECT/.moc/.ui/.qrc itself.
set_target_properties(bench_filetable PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_link_libraries(bench_filetable PRIVATE fcui fcwin)

fc_set_project_options(bench_filetable)

add_custom_target(fc_benchmarks DEPENDS bench_filetable)
