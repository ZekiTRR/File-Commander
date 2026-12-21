# Scintilla 5.6.0

`include/ILexer.h`, `include/Sci_Position.h`, `include/Scintilla.h` and
`License.txt` were copied unchanged from the official
[Scintilla 5.6.0 archive](https://www.scintilla.org/scintilla560.zip).

Archive SHA-256 `DE2AEEA011BE643592906AF06603768FA4830C0435E01905DF0B3F266F23464C`

The static Lexilla 5.6.0 target uses these headers directly and requires no
Scintilla DLL.

## Lexilla 5.6.0 sources

CMake first looks for `third_party/lexilla560/lexilla/` in the repository. If
this directory is absent, FetchContent downloads the official
[Lexilla 5.6.0 archive](https://www.scintilla.org/lexilla560.zip) at configure
time and verifies its SHA-256 hash.

Archive SHA-256 `141F6B226E537205AE42EBBC847D912884AFF7B6DC3A0B2B63A1225348AC2FB9`

For offline configuration, verify the archive against this hash and extract it
into `third_party/` so that `third_party/lexilla560/lexilla/` exists before
running CMake. Keep the archive's `lexilla/` directory so that
`third_party/lexilla560/lexilla/src/Lexilla.cxx` exists. CMake uses this local
copy without downloading Lexilla.
