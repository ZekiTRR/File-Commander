# Parser fuzz harness (built only on demand, e.g. with the msvc-asan preset).
#
# The option is declared here so this directory is harmless to include
# unconditionally; the top-level/tests CMake only has to add_subdirectory()
# it (see the integration note in scripts/fuzz.ps1). Passing
# -DFC_BUILD_FUZZ=ON on the command line pre-seeds the cache value, so the
# option() call below is a no-op in that case.
option(FC_BUILD_FUZZ "Build the parser fuzz harness (tests/fuzz/fuzz_parsers)" OFF)

if(NOT FC_BUILD_FUZZ)
    return()
endif()

# One executable, target selected by argv:
#   fuzz_parsers <target> <file> [file...]
#   fuzz_parsers --one <target> <file>
#   fuzz_parsers --gen-seeds <dir>
# Targets: pe, cab, iso, gzip, archive[:<ext>] (default ext: zip).
add_executable(fuzz_parsers fuzz_main.cpp)
target_link_libraries(fuzz_parsers PRIVATE fpfs fcwin Qt6::Core Qt6::Gui)

# fc_set_project_options() is defined by the top-level CMakeLists before
# tests/ is included; guard anyway so a stray include order cannot break
# configure of the (default, fuzz-off) build.
if(COMMAND fc_set_project_options)
    fc_set_project_options(fuzz_parsers)
endif()

# AddressSanitizer and LTO/IPO do not mix; the ASan preset is a Debug build
# (IPO off there), but never let a Release+ASan combination enable it.
# The harness has no Q_OBJECT/.moc/.ui/.qrc of its own: no Qt autogen.
set_target_properties(fuzz_parsers PROPERTIES INTERPROCEDURAL_OPTIMIZATION FALSE
                                              AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
