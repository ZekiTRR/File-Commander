#include "ViewerLanguages.h"

#include <QStringList>
#include <string_view>

namespace fcsyntax {
namespace {

using View = std::string_view;

struct Language {
    const char *lexer;
    View extensions;
    const char *dialect = nullptr;
    const char *displayName = nullptr;
};

// Names are case-sensitive in Lexilla, including PL/M, fcST and SML.
constexpr Language languages[] = {
    {"cpp", "cpp cc cxx c++ h hpp hh hxx h++ ipp tpp inl ixx cppm cxxm cu cuh ino pde rc idl"},
    {"cpp", "c i hlsl glsl vert frag cl", "c", "C"},
    {"cpp", "js jsx mjs cjs es es6 jsm qml", "js", "JavaScript"},
    {"cpp", "ts tsx mts cts", "ts", "TypeScript"},
    {"cpp", "java jav", "java", "Java"}, {"cpp", "cs csx", "cs", "C#"},
    {"cpp", "go", "go", "Go"}, {"cpp", "kt kts", "kotlin", "Kotlin"},
    {"cpp", "scala sc", "scala", "Scala"}, {"cpp", "swift", "swift", "Swift"},
    {"cpp", "mm", "objc", "Objective-C"},
    {"python", "py pyw pyi pyx pxd pxi scons"},
    {"hypertext", "html htm shtml shtm xhtml hta asp aspx jsp php php3 php4 php5 php7 php8 phtml phps phpt vue svelte"},
    {"xml", "xml xsl xslt xsd svg dtd xul xaml ui qrc plist rss atom rdf wsdl kml gpx manifest csproj vcxproj props targets resx pom nuspec axaml"},
    {"json", "json jsonc json5 jsonl ndjson geojson ipynb webmanifest har map code-workspace"},
    {"css", "css scss sass less"}, {"markdown", "md markdown mdown mkd mkdn mdx rmd"},
    {"bash", "sh bsh bash zsh ksh csh tcsh fish bashrc zshrc profile bash_profile bash_aliases zprofile env"},
    {"props", "ini cfg inf properties desktop url gitconfig editorconfig gitmodules service timer socket netdev network"},
    {"yaml", "yaml yml eyaml"}, {"toml", "toml"}, {"sql", "sql ddl dml pks pkb plsql pls pgsql"},
    {"a68k", "a68k asm68k 68k"}, {"abaqus", "inp abaqus"}, {"ada", "ada adb ads"},
    {"apdl", "apdl macro"}, {"as", "s sx gas"}, {"asciidoc", "adoc asciidoc asc"},
    {"asm", "asm nasm masm inc"}, {"asn1", "asn asn1 mib"}, {"asy", "asy"},
    {"au3", "au3"}, {"ave", "ave"}, {"avs", "avs avsi"}, {"baan", "bc baan"},
    {"batch", "bat cmd"}, {"bib", "bib bibtex"}, {"blitzbasic", "bb"}, {"bullant", "ant bullant"},
    {"caml", "ml mli mll mly"}, {"cil", "il cil"}, {"clarion", "clw"}, {"clarionnocase", "clwinc equ"},
    {"cmake", "cmake ctest"}, {"COBOL", "cob cbl cpy cobol"}, {"coffeescript", "coffee litcoffee"},
    {"conf", "conf cnf htaccess"}, {"cppnocase", "cppnocase"}, {"csound", "csd orc sco"},
    {"d", "d di"}, {"dart", "dart"}, {"dataflex", "df dg pkg dd wo"}, {"diff", "diff patch rej"},
    {"DMAP", "dmap"}, {"DMIS", "dmis dmi"}, {"ecl", "ecl eclmod"}, {"edifact", "edi edifact"},
    {"eiffel", "e"}, {"eiffelkw", "eiffel"}, {"erlang", "erl hrl escript"}, {"errorlist", "err log"},
    {"escript", "em src escriptinc"}, {"escseq", "ans esc ansi ansicolor"}, {"f77", "f f77 for ftn"},
    {"flagship", "prg ch"}, {"forth", "forth fth fs4 4th"}, {"fortran", "f90 f95 f03 f08 f18 f23"},
    {"freebasic", "bas bi"}, {"fsharp", "fs fsi fsx fsscript"}, {"gap", "g gap gi gdgap"},
    {"gdscript", "gd"}, {"gui4cli", "gui gc"}, {"haskell", "hs hsc"}, {"hollywood", "hws"},
    {"ihex", "hex ihex ihx"}, {"indent", "indent"}, {"inno", "iss isl"}, {"julia", "jl"},
    {"kix", "kix"}, {"kvirc", "kvs kvc"}, {"latex", "tex latex ltx sty clsltx dtx"},
    {"lisp", "lisp lsp el clj cljs cljc scm ss rkt lspx"}, {"literatehaskell", "lhs"},
    {"lot", "lot"}, {"lout", "lt lout"}, {"lua", "lua luau wlua rockspec"}, {"magiksf", "magik"},
    {"makefile", "mak mk make makefile gmk am"}, {"matlab", "m matlab"}, {"maxima", "mac maxima wxm"},
    {"metapost", "mp mpiv"}, {"mmixal", "mms mmixal"}, {"modula", "mod def m2 m3 i3 mg ig"},
    {"mssql", "mssql tsql"}, {"mysql", "mysql"}, {"nim", "nim nims nimble"}, {"nimrod", "nimrod"},
    {"nix", "nix"}, {"nncrontab", "tab cron crontab"}, {"nsis", "nsi nsh"}, {"null", "null"},
    {"octave", "octave octaverc"}, {"opal", "opal impl sign"}, {"oscript", "os oscript"},
    {"pascal", "pas pp dpr dpk lpr lpk"}, {"powerbasic", "pbas sll"}, {"perl", "pl pm perl pod t psgi"},
    {"phpscript", "phpscript"}, {"PL/M", "plm pl80 pl86"}, {"po", "po pot"}, {"pov", "pov"},
    {"powerpro", "powerpro ppro"}, {"powershell", "ps1 psd1 psm1 pssc psrc"}, {"abl", "p abl w"},
    {"ps", "ps eps ps2 epsf"}, {"purebasic", "pb pbi pbp"}, {"r", "r rscript rprofile"},
    {"raku", "raku rakumod rakutest rakudoc p6 pm6 pl6"}, {"rebol", "reb rebol r3"},
    {"registry", "reg"}, {"ruby", "rb rbw rbx ru rake gemspec podspec thor"}, {"rust", "rs"},
    {"sas", "sas"}, {"scriptol", "sol scriptol"}, {"sinex", "snx sinex"}, {"smalltalk", "st smalltalk"},
    {"SML", "sml sig fun"}, {"sorcins", "sor ins sorcus"}, {"specman", "specman epro"},
    {"spice", "sp spi spice cir net"}, {"srec", "srec s19 s28 s37 mot srecord"}, {"stata", "do ado mata"},
    {"fcST", "sttxt stx iecst"}, {"TACL", "tacl"}, {"tads3", "t3 tads"}, {"TAL", "tal"},
    {"tcl", "tcl tk itcl expect exp"}, {"tcmd", "btm"}, {"tehex", "tek tehex teh"}, {"tex", "texi texinfo context"},
    {"troff", "roff troff man nroff 1 2 3 4 5 6 7 8 9"}, {"txt2tags", "t2t"},
    {"vb", "vb vba frm cls vbp vbw"}, {"vbscript", "vbs vbe wsf"}, {"verilog", "v vh sv svh"},
    {"vhdl", "vhd vhdl vho vht"}, {"visualprolog", "pro vip vipprj pack"}, {"x12", "x12 835 837"},
    {"zig", "zig zon"},
};

bool contains(View words, View token)
{
    while (!words.empty()) {
        const auto end = words.find(' ');
        if (words.substr(0, end) == token)
            return true;
        if (end == View::npos)
            break;
        words.remove_prefix(end + 1);
    }
    return false;
}

Language interpreter(const QString &line)
{
    const auto args = line.mid(2).simplified().split(QLatin1Char(' '));
    for (const QString &arg : args) {
        if (arg.startsWith(QLatin1Char('-')) || arg.contains(QLatin1Char('=')))
            continue;
        auto command = arg.section(QLatin1Char('/'), -1).toLower().toLatin1();
        if (command == "env")
            continue;
        if (command.endsWith(".exe"))
            command.chop(4);
        if (command == "perl6")
            return {"raku", {}};
        while (!command.isEmpty() && QByteArrayLiteral(".0123456789").contains(command.back()))
            command.chop(1);
        constexpr Language commands[] = {
            {"python", "python pythonw pypy"}, {"bash", "sh bash dash zsh ksh csh tcsh ash fish"},
            {"cpp", "node nodejs deno bun js", "js"}, {"cpp", "ts-node tsx", "ts"},
            {"ruby", "ruby jruby"}, {"perl", "perl"}, {"raku", "raku rakudo"}, {"lua", "lua luajit"},
            {"hypertext", "php"}, {"powershell", "pwsh powershell"}, {"tcl", "tclsh wish expect"},
            {"r", "rscript"}, {"julia", "julia"}, {"erlang", "escript"}, {"haskell", "runghc runhaskell"},
            {"octave", "octave octave-cli"}, {"lisp", "guile sbcl racket"}, {"makefile", "make gmake"},
            {"nix", "nix-shell"}, {"dart", "dart"}, {"coffeescript", "coffee"},
        };
        for (const auto &entry : commands)
            if (contains(entry.extensions, command.constData()))
                return entry;
        break;
    }
    return {};
}

Language detect(const QByteArray &name, const QByteArray &extension, const QString &line)
{
    if (line.startsWith(QLatin1String("#!"))) {
        const auto script = interpreter(line);
        if (script.lexer)
            return script;
    }
    constexpr Language filenames[] = {
        {"makefile", "makefile gnumakefile bsdmakefile makefile.in makefile.am nmakefile"},
        {"cmake", "cmakelists.txt"}, {"props", "cmakecache.txt"}, {"ruby", "gemfile rakefile guardfile vagrantfile podfile fastfile brewfile"},
        {"python", "sconstruct sconscript wscript"}, {"bash", "dockerfile containerfile pkgbuild .env .bash_login .bash_logout .zshenv"},
        {"props", ".npmrc .yarnrc .gitconfig .editorconfig .gitmodules .gitattributes .gitignore .dockerignore"},
        {"json", ".babelrc .eslintrc .prettierrc .jshintrc composer.lock"}, {"toml", "cargo.lock pipfile poetry.lock uv.lock"},
        {"yaml", ".clang-format .clang-tidy"}, {"nncrontab", "crontab"}, {"lua", ".luarc"},
    };
    for (const auto &entry : filenames)
        if (contains(entry.extensions, name.constData()))
            return entry;
    if (name.startsWith(".env.") || name.startsWith("dockerfile."))
        return {"bash", {}};
    if (name.endsWith(".cmake.in") || name == "cmakelists.txt.in")
        return {"cmake", {}};
    if (name.endsWith(".mysql.sql"))
        return {"mysql", {}};
    if (name.endsWith(".mssql.sql") || name.endsWith(".tsql.sql"))
        return {"mssql", {}};
    if (extension == "m" && (line.startsWith(QLatin1String("#import")) || line.startsWith(QLatin1Char('@')) || line.startsWith(QLatin1String("//"))))
        return {"cpp", {}, "objc"};
    if (extension == "m" && line.startsWith(QLatin1Char('#')))
        return {"octave", {}};
    if (extension == "e" && line.startsWith(QLatin1String("<'")))
        return {"specman", {}};
    if (extension == "bas" && line.startsWith(QLatin1String("Attribute VB_"), Qt::CaseInsensitive))
        return {"vb", {}};
    if (extension == "ts" && line.startsWith(QLatin1String("<?xml")))
        return {"xml", {}};
    if (extension == "st" && (line.startsWith(QLatin1String("PROGRAM")) || line.startsWith(QLatin1String("FUNCTION"))))
        return {"fcST", {}};
    if (extension == "edi" && line.startsWith(QLatin1String("ISA")))
        return {"x12", {}};
    if (!extension.isEmpty()) {
        for (const auto &entry : languages)
            if (contains(entry.extensions, extension.constData()))
                return entry;
    }
    if (line.startsWith(QLatin1String("<?xml")))
        return {"xml", {}};
    if (line.startsWith(QLatin1String("<!doctype html"), Qt::CaseInsensitive) || line.startsWith(QLatin1String("<?php")))
        return {"hypertext", {}};
    if (line.startsWith(QLatin1String("diff --git ")))
        return {"diff", {}};
    return {};
}

#include "ViewerKeywords.inc"

} // namespace

QList<QPair<QString, QByteArray>> dialects()
{
    QList<QPair<QString, QByteArray>> result;
    for (const auto &entry : languages) {
        if (entry.dialect && entry.displayName)
            result.append(qMakePair(QString::fromLatin1(entry.displayName), QByteArrayLiteral("@") + entry.dialect));
    }
    return result;
}

Profile profileFor(const QString &path, const QString &firstLine, const QByteArray &forcedLexer)
{
    const auto name = path.mid(qMax(path.lastIndexOf(QLatin1Char('/')), path.lastIndexOf(QLatin1Char('\\'))) + 1).toLower().toUtf8();
    const auto dot = name.lastIndexOf('.');
    const auto extension = dot < 0 ? QByteArray{} : name.mid(dot + 1);
    Profile profile;
    QByteArray dialect;
    if (forcedLexer.isEmpty()) {
        const auto line = firstLine.left(512).remove(QChar(0xfeff)).trimmed();
        const auto match = detect(name, extension, line);
        if (!match.lexer)
            return {};
        profile.lexer = match.lexer;
        dialect = match.dialect ? QByteArray(match.dialect) : profile.lexer;
    } else if (forcedLexer.startsWith('@')) {
        dialect = forcedLexer.mid(1);
        for (const auto &entry : languages) {
            if (entry.dialect && dialect == entry.dialect) {
                profile.lexer = entry.lexer;
                break;
            }
        }
        if (profile.lexer.isEmpty())
            return {};
    } else {
        profile.lexer = forcedLexer;
        dialect = forcedLexer;
    }
    fillKeywords(profile, dialect);
    if (profile.lexer == "cpp" || profile.lexer == "cppnocase") {
        profile.properties.append(qMakePair(QByteArrayLiteral("lexer.cpp.escape.sequence"), QByteArrayLiteral("1")));
        if (dialect == "js" || dialect == "ts" || dialect == "go")
            profile.properties.append(qMakePair(QByteArrayLiteral("lexer.cpp.backquoted.strings"), QByteArrayLiteral("1")));
        if (dialect == "java" || dialect == "kotlin" || dialect == "scala" || dialect == "cs" || dialect == "swift")
            profile.properties.append(qMakePair(QByteArrayLiteral("lexer.cpp.triplequoted.strings"), QByteArrayLiteral("1")));
    } else if (profile.lexer == "json") {
        profile.properties.append(qMakePair(QByteArrayLiteral("lexer.json.escape.sequence"), QByteArrayLiteral("1")));
        if (extension != "json")
            profile.properties.append(qMakePair(QByteArrayLiteral("lexer.json.allow.comments"), QByteArrayLiteral("1")));
    } else if (profile.lexer == "css") {
        if (extension == "scss" || extension == "sass")
            profile.properties.append(qMakePair(QByteArrayLiteral("lexer.css.scss.language"), QByteArrayLiteral("1")));
        if (extension == "less")
            profile.properties.append(qMakePair(QByteArrayLiteral("lexer.css.less.language"), QByteArrayLiteral("1")));
    } else if (profile.lexer == "escseq") {
        profile.properties.append(qMakePair(QByteArrayLiteral("lexer.escseq.colour.text"), QByteArrayLiteral("1")));
    }
    return profile;
}

} // namespace fcsyntax
