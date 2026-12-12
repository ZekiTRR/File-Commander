# Vendored Lua 5.4.7

Sources in `src/` are from https://www.lua.org/ftp/lua-5.4.7.tar.gz
(interpreter/compiler mains `lua.c`, `luac.c`, `print.c` excluded).
Lua is distributed under the MIT-style license in `lua.h`
(copyright Lua.org / PUC-Rio); see `README-upstream.txt`.

Built as the static target `fclua` with the project-wide default MSVC
runtime — do not force `/MT`.
