# Vendored Lua 5.4.7 (https://www.lua.org/ftp/lua-5.4.7.tar.gz), MIT-style
# license (see lua.h copyright header and README-upstream.txt). Built as a
# static library with the project-wide default MSVC runtime (/MD(d)) to
# match Qt 6.12 msvc2022_64; do NOT apply fc_set_project_options (C++ flags)
# to this C target.
if(NOT CMAKE_C_COMPILER_LOADED)
    enable_language(C)
endif()
add_library(fclua STATIC
    src/lapi.c src/lcode.c src/lctype.c src/ldebug.c src/ldo.c src/ldump.c
    src/lfunc.c src/lgc.c src/llex.c src/lmem.c src/lobject.c src/lopcodes.c
    src/lparser.c src/lstate.c src/lstring.c src/ltable.c src/ltm.c
    src/lundump.c src/lvm.c src/lzio.c src/lauxlib.c src/lbaselib.c
    src/lcorolib.c src/ldblib.c src/liolib.c src/lmathlib.c src/loadlib.c
    src/loslib.c src/lstrlib.c src/ltablib.c src/lutf8lib.c src/linit.c)
# Plain C vendored library: never run Qt autogen on it.
set_target_properties(fclua PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
target_include_directories(fclua PUBLIC src)
target_compile_definitions(fclua PRIVATE LUA_USE_WINDOWS)
set_target_properties(fclua PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON OUTPUT_NAME lua)
if(MSVC)
    target_compile_options(fclua PRIVATE /W0)
endif()
