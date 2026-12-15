// Lexilla 5.6.0 SciLexer.h. Index each string by SCE_* value, including 0.
// . plain, c comment, k keyword, s string, n number, o operator, t type,
// p preprocessor, e error. Named styles take precedence in styleRole().
case SCLEX_NULL:
case SCLEX_INDENT: return {};
case SCLEX_NIMROD:
case SCLEX_GDSCRIPT:
case SCLEX_PYTHON: return ".cnssksstto.cetpsssst";
case SCLEX_BULLANT:
case SCLEX_COBOL:
case SCLEX_TACL:
case SCLEX_TAL:
case SCLEX_CPPNOCASE:
case SCLEX_CPP: return ".cccnkssspo.essctcetsssccpks";
case SCLEX_XML:
case SCLEX_PHPSCRIPT:
case SCLEX_HTML: return ".kkttnss.csoopppppsstpktssestcc."
                        "........"       // 32
                        "..cccn.kssoess." // 40 JavaScript
                        "..cccn.kssoess." // 55 ASP JavaScript
                        "..cnks.e.."     // 70 VBScript
                        "..cnks.e.."     // 80 ASP VBScript
                        "..cnssksstto..." // 90 Python
                        "..cnssksstto..s" // 105 ASP Python
                        "skntccto";      // 120 PHP
case SCLEX_PERL: return ".eccnkss" "opo.tttt" "tsss" "s.ssssss" "sssc" // 0–31
                        "........" "ttsts" // 32–44
                        "........."        // 45–53 unused
                        "tt.t...tt.ttt";  // 54–66 interpolated variables
case SCLEX_SQL: return ".cccnkssppo..c.c" "tcettttts";
case SCLEX_VB:
case SCLEX_VBSCRIPT:
case SCLEX_POWERBASIC:
case SCLEX_BLITZBASIC:
case SCLEX_FREEBASIC:
case SCLEX_PUREBASIC: return ".cnkspo.ntkkkttsetncsst";
case SCLEX_PROPERTIES: return ".cko.t";
case SCLEX_ERRORLIST: return ".eeeeeeeee" "eeeeeeeeee" "etkeeee" // 0–26
                             "............."                   // 27–39 unused
                             "tesnkpct" "tesnkpct";           // 40–55 ANSI colours
case SCLEX_MAKEFILE: return ".cptok...e";
case SCLEX_BATCH:
case SCLEX_TCMD: return ".cktpktosko";
case SCLEX_LATEX: return ".ktscstsscpte";
case SCLEX_LUA: return ".cccnkssspo.etkkkkkkt";
case SCLEX_DIFF: return ".cpkteskeses";
case SCLEX_CONF: return ".cn.tksont";
case SCLEX_PASCAL: return "..cccppnnksesott";
case SCLEX_AVE: return ".cnk..ses.okkkkkk";
case SCLEX_ADA: return ".k.nosesetce";
case SCLEX_LISP: return ".cnktts.e.otc";
case SCLEX_RUBY: return ".eccnkss" "tto.sttt" "tts.ssss" "sssssktt" // 0–31
                        "........" // 32–39 unused
                        "tssss";   // 40 stderr, 41–44 string forms
case SCLEX_EIFFEL:
case SCLEX_EIFFELKW: return ".cnksso.e";
case SCLEX_TCL: return ".ccnsso.ttoo" "kkkkkkkkkc";
case SCLEX_NNCRONTAB: return ".ccpkkknst.";
case SCLEX_BAAN: return ".ccnkspo.etttttkkkkkktttt";
case SCLEX_MATLAB:
case SCLEX_OCTAVE: return ".cpnkso.s";
case SCLEX_SCRIPTOL: return "..ccccnsseko.ttp";
case SCLEX_AS:
case SCLEX_ASM: return ".cnso.kktppcsekkc";
case SCLEX_F77:
case SCLEX_FORTRAN: return ".cnsseo.kkkpont";
case SCLEX_CSS: return ".ktttottsctssptttttttttt";
case SCLEX_POV: return ".ccno.seppkkkkkkk";
case SCLEX_LOUT: return ".cnkkkkso.e";
case SCLEX_ESCRIPT: return ".cccnkso.kkk";
case SCLEX_PS: return ".ccsn.kttsooosse";
case SCLEX_NSIS: return ".cssskttkkptstnckpp";
case SCLEX_MMIXAL: return ".ct.kkk..nttss.o.c";
case SCLEX_CLWNOCASE:
case SCLEX_CLW: return ".tcs.nnskttkkkkep";
case SCLEX_LOT: return ".ktnesc";
case SCLEX_YAML: return ".ctkntpseo";
case SCLEX_TEX: return ".ookk.";
case SCLEX_METAPOST: return ".ookk.t";
case SCLEX_FORTH: return ".cc.kkkkknst";
case SCLEX_ERLANG: return ".ctnksottsptptcccc" "tpttktt" "......e";
case SCLEX_MSSQL: return ".ccnso.tttkttktkk";
case SCLEX_VERILOG: return ".cccnksktpo.e......tctttt";
case SCLEX_KIX: return ".cssntpktoc";
case SCLEX_GUI4CLI: return ".cckkkkkso";
case SCLEX_SPECMAN: return "..ccnksktpo.est....t";
case SCLEX_AU3: return ".ccnkkpsottpkktt";
case SCLEX_APDL:
case SCLEX_ABAQUS: return ".ccnsokkkkttt";
case SCLEX_BASH: return ".ecnksso.ttsss";
case SCLEX_ASN1: return ".c.snokttto";
case SCLEX_VHDL: return ".ccnso.ektttttkc";
case SCLEX_SML:
case SCLEX_CAML: return "..tkkktonssscccc";
case SCLEX_HASKELL:
case SCLEX_LITERATEHASKELL: return "..knsstttttokccccppkoct";
case SCLEX_TADS3: return "..pccokn.sssott.skttt";
case SCLEX_REBOL: return ".ccposssnnnnnnnstttt.kkkkkkkk";
case SCLEX_SMALLTALK: return ".snctottkkktttosk";
case SCLEX_FLAGSHIP: return ".cccccekkkknspo.netoc" ".cckknspo.e";
case SCLEX_CSOUND: return ".cno..kkkcttttts";
case SCLEX_INNOSETUP: return ".cktptctkkss.";
case SCLEX_OPAL: return ".ccnktsoo";
case SCLEX_SPICE: return "..kkknosc";
case SCLEX_D: return ".ccccnkkktseso.cccetsss";
case SCLEX_CMAKE: return ".cssskttkkkkttn";
case SCLEX_GAP: return "..kkkkssocne";
case SCLEX_PLM: return ".csn.opk";
case SCLEX_PROGRESS: return ".nksspo.ekcccck";
case SCLEX_ASYMPTOTE: return ".ccnksso.etk";
case SCLEX_R: return ".ckkknsso.osssee";
case SCLEX_MAGIK: return ".cssn.ottkttekkkc";
case SCLEX_POWERSHELL: return ".cssnto.kkkkkcsst";
case SCLEX_MYSQL: return ".cctttnkkkksssot.ttppkt";
case SCLEX_PO: return ".ckskskspcccceee";
case SCLEX_SORCUS: return ".kkcss.one";
case SCLEX_POWERPRO: return ".ccnkkkkssso.tess";
case SCLEX_MARKDOWN: return "..kkttkkkkkkoooocotsssspt";
case SCLEX_TXT2TAGS: return "..kkttkkkkkkoooocotsssckpp";
case SCLEX_A68K: return ".cnnnnosstkkpp.tccc";
case SCLEX_MODULA: return ".ccpkknnnsssstttoe";
case SCLEX_COFFEESCRIPT: return ".cccnkssspo.essctcetsscsct";
case SCLEX_AVS: return ".cccno.sskkkktt";
case SCLEX_ECL: return ".ccnskostpk.etkkkcckkttttttt";
case SCLEX_OSCRIPT: return ".cccpnsss.tkotttttt";
case SCLEX_VISUALPROLOG: return ".kkpccce.ttnosss" "sse.s.ept";
case SCLEX_STTXT: return ".cckttknnnosste.ttt";
case SCLEX_KVIRC: return ".ccs.kkttnott";
case SCLEX_RUST: return ".ccccnktkkkkkssso.tpesssss";
case SCLEX_DMAP: return ".cnsseo.kkk";
case SCLEX_DMIS: return ".csnkkkttt";
case SCLEX_REGISTRY: return ".ctsntkesssto";
case SCLEX_BIBTEX: return ".kkttsc";
case SCLEX_SREC:
case SCLEX_IHEX:
case SCLEX_TEHEX: return ".okene.tntetnse.kee";
case SCLEX_JSON: return ".nsetsccosskke";
case SCLEX_EDIFACT:
case SCLEX_X12: return ".kooootte";
case SCLEX_MAXIMA: return "o.cnskt.";
case SCLEX_STATA:
case SCLEX_SAS: return ".cccno.sskttppkk";
case SCLEX_NIM: return ".ccccnsskssttepo.";
case SCLEX_CIL: return ".cckttsso.t";
case SCLEX_DATAFLEX: return "..ttcppnnksesok";
case SCLEX_HOLLYWOOD: return ".ccnkkttsspo.kt";
case SCLEX_RAKU: return ".ecccsttssssssstnpokt.tttsttt";
case SCLEX_FSHARP: return ".kkkkk..ccptonssssss";
case SCLEX_JULIA: return ".cnkkkkoo.ssssttttppte";
case SCLEX_ASCIIDOC: return "..ttkkkkkkootssstccppsss";
case SCLEX_TOML: return ".ctkntteosssssne";
case SCLEX_TROFF: return ".kpnoscssssnsssssssssssstttp";
case SCLEX_DART: return ".ccccsssssssss.tootonkkkkttt";
case SCLEX_ZIG: return ".cccnossss.kktkktse";
case SCLEX_NIX: return ".ccsss.oonkkttttt";
case SCLEX_SINEX: return ".ckttn";
case SCLEX_ESCSEQ: return "..esnkpt.";
