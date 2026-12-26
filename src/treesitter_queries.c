#include "treesitter_queries.h"
#include "treesitter_dynamic.h"

#include "base/thread.h"
#include "base/map.h"

#include <tree_sitter/api.h>

#include <string.h>

// The generated headers also include outline queries consumed separately.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#endif
#include "mepml_queries.h"
#include "nix_queries.h"
#include "just_queries.h"
#include "r_queries.h"
#include "lua_queries.h"
#include "c_queries.h"
#include "python_queries.h"
#include "javascript_queries.h"
#include "cpp_queries.h"
#include "org_queries.h"
#include "markdown_queries.h"
#include "markdown_inline_queries.h"
#include "commonlisp_queries.h"
#include "bash_queries.h"
#include "clojure_queries.h"
#include "crystal_queries.h"
#include "c_sharp_queries.h"
#include "sql_queries.h"
#include "maxima_queries.h"
#include "typescript_queries.h"
#include "tsx_queries.h"
#include "scheme_queries.h"
#include "fish_queries.h"
#include "tcl_queries.h"
#include "fortran_queries.h"
#include "matlab_queries.h"
#include "gap_queries.h"
#include "go_queries.h"
#include "java_queries.h"
#include "julia_queries.h"
#include "ruby_queries.h"
#include "ocaml_queries.h"
#include "ocaml_interface_queries.h"
#include "nim_queries.h"
#include "cobol_queries.h"
#include "apl_queries.h"
#include "vb_queries.h"
#include "php_queries.h"
#include "perl_queries.h"
#include "swift_queries.h"
#include "pascal_queries.h"
#include "dart_queries.h"
#include "ada_queries.h"
#include "objc_queries.h"
#include "prolog_queries.h"
#include "kotlin_queries.h"
#include "haskell_queries.h"
#include "rust_queries.h"
#include "zig_queries.h"
#include "d_queries.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

const TSLanguage *tree_sitter_mepml(void);
const TSLanguage *tree_sitter_maxima(void);
const TSLanguage *tree_sitter_nix(void);
const TSLanguage *tree_sitter_just(void);
const TSLanguage *tree_sitter_r(void);
const TSLanguage *tree_sitter_lua(void);
const TSLanguage *tree_sitter_c(void);
const TSLanguage *tree_sitter_python(void);
const TSLanguage *tree_sitter_javascript(void);
const TSLanguage *tree_sitter_cpp(void);
const TSLanguage *tree_sitter_org(void);
const TSLanguage *tree_sitter_markdown(void);
const TSLanguage *tree_sitter_markdown_inline(void);
const TSLanguage *tree_sitter_commonlisp(void);
const TSLanguage *tree_sitter_bash(void);
const TSLanguage *tree_sitter_clojure(void);
const TSLanguage *tree_sitter_crystal(void);
const TSLanguage *tree_sitter_c_sharp(void);
const TSLanguage *tree_sitter_sql(void);
const TSLanguage *tree_sitter_typescript(void);
const TSLanguage *tree_sitter_tsx(void);
const TSLanguage *tree_sitter_scheme(void);
const TSLanguage *tree_sitter_fish(void);
const TSLanguage *tree_sitter_tcl(void);
const TSLanguage *tree_sitter_fortran(void);
const TSLanguage *tree_sitter_matlab(void);
const TSLanguage *tree_sitter_gap(void);
const TSLanguage *tree_sitter_go(void);
const TSLanguage *tree_sitter_java(void);
const TSLanguage *tree_sitter_julia(void);
const TSLanguage *tree_sitter_ruby(void);
const TSLanguage *tree_sitter_ocaml(void);
const TSLanguage *tree_sitter_ocaml_interface(void);
const TSLanguage *tree_sitter_nim(void);
const TSLanguage *tree_sitter_cobol(void);
const TSLanguage *tree_sitter_apl(void);
const TSLanguage *tree_sitter_vb(void);
const TSLanguage *tree_sitter_php(void);
const TSLanguage *tree_sitter_perl(void);
const TSLanguage *tree_sitter_swift(void);
const TSLanguage *tree_sitter_pascal(void);
const TSLanguage *tree_sitter_dart(void);
const TSLanguage *tree_sitter_ada(void);
const TSLanguage *tree_sitter_objc(void);
const TSLanguage *tree_sitter_prolog(void);
const TSLanguage *tree_sitter_haskell(void);
const TSLanguage *tree_sitter_rust(void);
const TSLanguage *tree_sitter_zig(void);
const TSLanguage *tree_sitter_d(void);
const TSLanguage *tree_sitter_kotlin(void);

// JavaScript patterns precede TypeScript's so the latter take precedence.
// The grammar-specific JavaScript section is excluded from both forms.
// Only TSX gets the JSX section. All sources have stable cache-key addresses.
static char typescript_highlights[sizeof kHighlightsJavascript + sizeof kHighlightsTypescript];
static char tsx_highlights[2 * sizeof kHighlightsJavascript + sizeof kHighlightsTypescript];
static char tsx_folds[sizeof kFoldsTypescript + sizeof kFoldsTsx];

static void init_layered_queries(void) {
    StrView js = sv_from_cstr(kHighlightsJavascript);
    size_t js_only = sv_find(js, SV_LIT("; ---- JavaScript only"), 0);
    if (js_only == SV_NPOS) js_only = js.len;
    size_t jsx = sv_find(js, SV_LIT("; ---- JSX"), 0);
    size_t jsx_len = jsx == SV_NPOS ? 0 : js.len - jsx;

    memcpy(typescript_highlights, js.ptr, js_only);
    memcpy(typescript_highlights + js_only, kHighlightsTypescript, sizeof kHighlightsTypescript);
    memcpy(tsx_highlights, js.ptr, js_only);
    if (jsx_len) memcpy(tsx_highlights + js_only, js.ptr + jsx, jsx_len);
    memcpy(tsx_highlights + js_only + jsx_len, kHighlightsTypescript, sizeof kHighlightsTypescript);

    size_t ts_fold_len = strlen(kFoldsTypescript);
    memcpy(tsx_folds, kFoldsTypescript, ts_fold_len);
    memcpy(tsx_folds + ts_fold_len, kFoldsTsx, sizeof kFoldsTsx);
}

typedef struct TsQueryAlias {
    const char *filetype;
    TsGrammarQuery query;
} TsQueryAlias;

static const TsQueryAlias core_highlights[] = {
    {"c", {tree_sitter_c, kHighlightsC}},
    {"h", {tree_sitter_c, kHighlightsC}},
    {"cpp", {tree_sitter_cpp, kHighlightsCpp}},
    {"cc", {tree_sitter_cpp, kHighlightsCpp}},
    {"cxx", {tree_sitter_cpp, kHighlightsCpp}},
    {"hpp", {tree_sitter_cpp, kHighlightsCpp}},
    {"hh", {tree_sitter_cpp, kHighlightsCpp}},
    {"hxx", {tree_sitter_cpp, kHighlightsCpp}},
    {"lua", {tree_sitter_lua, kHighlightsLua}},
    {"py", {tree_sitter_python, kHighlightsPython}},
    // .pyi stub files are a strict syntactic subset of regular Python
    // (no runtime statements, just signatures/annotations) -- the same
    // grammar/query pairing parses them fine, this was just a missing
    // table entry (mep_lsp_filetype in lua_bind_lsp_util.c already resolves
    // "foo.pyi" to the bare extension "pyi", same as any other file).
    {"pyi", {tree_sitter_python, kHighlightsPython}},
    {"js", {tree_sitter_javascript, kHighlightsJavascript}},
    {"mjs", {tree_sitter_javascript, kHighlightsJavascript}},
    {"cjs", {tree_sitter_javascript, kHighlightsJavascript}},
    {"jsx", {tree_sitter_javascript, kHighlightsJavascript}},
    // markdown's entry here is only consulted for
    // TreesitterHasGrammar/query-source lookups -- TreesitterHighlight
    // special-cases "md"/"markdown" to also run the markdown_inline
    // injection pass (see HighlightMarkdown below).
    {"md", {tree_sitter_markdown, kHighlightsMarkdown}},
    {"markdown", {tree_sitter_markdown, kHighlightsMarkdown}},
    {"org", {tree_sitter_org, kHighlightsOrg}},
    {"r", {tree_sitter_r, kHighlightsR}},
    {"R", {tree_sitter_r, kHighlightsR}},
    {"mepml", {tree_sitter_mepml, kHighlightsMepml}},
    {"nix", {tree_sitter_nix, kHighlightsNix}},
    // Maxima: .mac batch files, .max the older spelling.
    {"mac", {tree_sitter_maxima, kHighlightsMaxima}},
    {"max", {tree_sitter_maxima, kHighlightsMaxima}},
    // justfiles: LspFiletype maps `justfile`, `Justfile` and `.justfile` here too.
    {"just", {tree_sitter_just, kHighlightsJust}},
    // Common Lisp: .lisp and .cl for source, .lsp the older spelling,
    // .asd an ASDF system definition (which is Lisp read by ASDF).
    {"lisp", {tree_sitter_commonlisp, kHighlightsCommonlisp}},
    {"lsp", {tree_sitter_commonlisp, kHighlightsCommonlisp}},
    {"cl", {tree_sitter_commonlisp, kHighlightsCommonlisp}},
    {"asd", {tree_sitter_commonlisp, kHighlightsCommonlisp}},
    // Shell scripts. zsh is not bash, but close enough for a highlighter
    // (the same pairing the dynamically loaded grammar had).
    {"sh", {tree_sitter_bash, kHighlightsBash}},
    {"bash", {tree_sitter_bash, kHighlightsBash}},
    {"zsh", {tree_sitter_bash, kHighlightsBash}},
    // Clojure, ClojureScript, .cljc for both, ClojureDart, EDN data, and
    // babashka scripts.
    {"clj", {tree_sitter_clojure, kHighlightsClojure}},
    {"cljs", {tree_sitter_clojure, kHighlightsClojure}},
    {"cljc", {tree_sitter_clojure, kHighlightsClojure}},
    {"cljd", {tree_sitter_clojure, kHighlightsClojure}},
    {"edn", {tree_sitter_clojure, kHighlightsClojure}},
    {"bb", {tree_sitter_clojure, kHighlightsClojure}},
    {"cr", {tree_sitter_crystal, kHighlightsCrystal}},
    {"cs", {tree_sitter_c_sharp, kHighlightsCSharp}},
    {"sql", {tree_sitter_sql, kHighlightsSQL}},
    // TypeScript (.mts/.cts: its ES-module and CommonJS spellings) and
    // TSX, layered over JavaScript's query (LayeredTypescriptHighlights).
    {"ts", {tree_sitter_typescript, typescript_highlights}},
    {"mts", {tree_sitter_typescript, typescript_highlights}},
    {"cts", {tree_sitter_typescript, typescript_highlights}},
    {"tsx", {tree_sitter_tsx, tsx_highlights}},
    // Scheme: .scm, .ss (Chez), R7RS .sld libraries, R6RS .sls/.sps.
    {"scm", {tree_sitter_scheme, kHighlightsScheme}},
    {"ss", {tree_sitter_scheme, kHighlightsScheme}},
    {"sld", {tree_sitter_scheme, kHighlightsScheme}},
    {"sls", {tree_sitter_scheme, kHighlightsScheme}},
    {"sps", {tree_sitter_scheme, kHighlightsScheme}},
    {"fish", {tree_sitter_fish, kHighlightsFish}},
    // Tcl: scripts, Tk scripts, Tcl modules.
    {"tcl", {tree_sitter_tcl, kHighlightsTcl}},
    {"tk", {tree_sitter_tcl, kHighlightsTcl}},
    {"tm", {tree_sitter_tcl, kHighlightsTcl}},
    {"g", {tree_sitter_gap, kHighlightsGap}},
    {"gi", {tree_sitter_gap, kHighlightsGap}},
    {"gd", {tree_sitter_gap, kHighlightsGap}},
    {"gap", {tree_sitter_gap, kHighlightsGap}},
    {"go", {tree_sitter_go, kHighlightsGo}},
    {"java", {tree_sitter_java, kHighlightsJava}},
    {"nim", {tree_sitter_nim, kHighlightsNim}},
    {"nims", {tree_sitter_nim, kHighlightsNim}},
    {"nimble", {tree_sitter_nim, kHighlightsNim}},
    // COBOL: programs and copybooks, fixed and free format (the scanner tells them apart).
    {"cob", {tree_sitter_cobol, kHighlightsCobol}},
    {"cbl", {tree_sitter_cobol, kHighlightsCobol}},
    {"cobol", {tree_sitter_cobol, kHighlightsCobol}},
    {"cpy", {tree_sitter_cobol, kHighlightsCobol}},
    {"COB", {tree_sitter_cobol, kHighlightsCobol}},
    {"CBL", {tree_sitter_cobol, kHighlightsCobol}},
    {"COBOL", {tree_sitter_cobol, kHighlightsCobol}},
    {"CPY", {tree_sitter_cobol, kHighlightsCobol}},
    // APL: GNU APL and Dyalog APL scripts, functions, namespaces and classes.
    {"apl", {tree_sitter_apl, kHighlightsApl}},
    {"apls", {tree_sitter_apl, kHighlightsApl}},
    {"aplf", {tree_sitter_apl, kHighlightsApl}},
    {"aplo", {tree_sitter_apl, kHighlightsApl}},
    {"apln", {tree_sitter_apl, kHighlightsApl}},
    {"aplc", {tree_sitter_apl, kHighlightsApl}},
    {"apli", {tree_sitter_apl, kHighlightsApl}},
    {"dyalog", {tree_sitter_apl, kHighlightsApl}},
    {"rs", {tree_sitter_rust, kHighlightsRust}},
    {"zig", {tree_sitter_zig, kHighlightsZig}},
    {"zon", {tree_sitter_zig, kHighlightsZig}},
    {"d", {tree_sitter_d, kHighlightsD}},
    {"di", {tree_sitter_d, kHighlightsD}},
    {"jl", {tree_sitter_julia, kHighlightsJulia}},
    {"vb", {tree_sitter_vb, kHighlightsVb}},
    {"php", {tree_sitter_php, kHighlightsPhp}},
    {"phtml", {tree_sitter_php, kHighlightsPhp}},
    {"php8", {tree_sitter_php, kHighlightsPhp}},
    {"phpt", {tree_sitter_php, kHighlightsPhp}},
    {"pl", {tree_sitter_perl, kHighlightsPerl}},
    {"pm", {tree_sitter_perl, kHighlightsPerl}},
    {"t", {tree_sitter_perl, kHighlightsPerl}},
    {"swift", {tree_sitter_swift, kHighlightsSwift}},
    {"pas", {tree_sitter_pascal, kHighlightsPascal}},
    {"dart", {tree_sitter_dart, kHighlightsDart}},
    {"kt", {tree_sitter_kotlin, kHighlightsKotlin}},
    {"kts", {tree_sitter_kotlin, kHighlightsKotlin}},
    {"adb", {tree_sitter_ada, kHighlightsAda}},
    {"ads", {tree_sitter_ada, kHighlightsAda}},
    {"ada", {tree_sitter_ada, kHighlightsAda}},
    // Objective-C: .mm, and the "objc" pseudo-filetype builtin_lua.c's
    // mep.syntax_filetype gives a .m or .h that reads as Objective-C
    // (m_dialect.h); a plain .m stays Octave's, a plain .h C's.
    {"objc", {tree_sitter_objc, kHighlightsObjc}},
    {"mm", {tree_sitter_objc, kHighlightsObjc}},
    // Prolog: .pro, .prolog, and the "prolog" pseudo-filetype builtin_lua.c's
    // mep.syntax_filetype gives a .pl that reads as Prolog (pl_dialect.h);
    // a plain .pl stays Perl's.
    {"prolog", {tree_sitter_prolog, kHighlightsProlog}},
    {"pro", {tree_sitter_prolog, kHighlightsProlog}},
    {"pp", {tree_sitter_pascal, kHighlightsPascal}},
    {"lpr", {tree_sitter_pascal, kHighlightsPascal}},
    {"dpr", {tree_sitter_pascal, kHighlightsPascal}},
    {"inc", {tree_sitter_pascal, kHighlightsPascal}},
    {"hs", {tree_sitter_haskell, kHighlightsHaskell}},
    {"hs-boot", {tree_sitter_haskell, kHighlightsHaskell}},
    {"rb", {tree_sitter_ruby, kHighlightsRuby}},
    {"rake", {tree_sitter_ruby, kHighlightsRuby}},
    {"gemspec", {tree_sitter_ruby, kHighlightsRuby}},
    {"ru", {tree_sitter_ruby, kHighlightsRuby}},
    {"ml", {tree_sitter_ocaml, kHighlightsOcaml}},
    {"mli", {tree_sitter_ocaml_interface, kHighlightsOcamlInterface}},
    {"f90", {tree_sitter_fortran, kHighlightsFortran}},
    {"f95", {tree_sitter_fortran, kHighlightsFortran}},
    {"f03", {tree_sitter_fortran, kHighlightsFortran}},
    {"f08", {tree_sitter_fortran, kHighlightsFortran}},
    {"f", {tree_sitter_fortran, kHighlightsFortran}},
    {"for", {tree_sitter_fortran, kHighlightsFortran}},
    {"fortran", {tree_sitter_fortran, kHighlightsFortran}},
    // .m is MATLAB/Octave here, not Objective-C (no ObjC grammar is
    // wired up at all).
    {"m", {tree_sitter_matlab, kHighlightsMatlab}},
};

static const TsQueryAlias core_folds[] = {
    {"c", {tree_sitter_c, kFoldsC}},
    {"h", {tree_sitter_c, kFoldsC}},
    {"cpp", {tree_sitter_cpp, kFoldsCpp}},
    {"cc", {tree_sitter_cpp, kFoldsCpp}},
    {"cxx", {tree_sitter_cpp, kFoldsCpp}},
    {"hpp", {tree_sitter_cpp, kFoldsCpp}},
    {"hh", {tree_sitter_cpp, kFoldsCpp}},
    {"hxx", {tree_sitter_cpp, kFoldsCpp}},
    {"lua", {tree_sitter_lua, kFoldsLua}},
    {"py", {tree_sitter_python, kFoldsPython}},
    {"pyi", {tree_sitter_python, kFoldsPython}},
    {"js", {tree_sitter_javascript, kFoldsJavascript}},
    {"mjs", {tree_sitter_javascript, kFoldsJavascript}},
    {"cjs", {tree_sitter_javascript, kFoldsJavascript}},
    {"jsx", {tree_sitter_javascript, kFoldsJavascript}},
    {"r", {tree_sitter_r, kFoldsR}},
    {"R", {tree_sitter_r, kFoldsR}},
    {"org", {tree_sitter_org, kFoldsOrg}},
    {"mepml", {tree_sitter_mepml, kFoldsMepml}},
    {"nix", {tree_sitter_nix, kFoldsNix}},
    {"mac", {tree_sitter_maxima, kFoldsMaxima}},
    {"max", {tree_sitter_maxima, kFoldsMaxima}},
    {"just", {tree_sitter_just, kFoldsJust}},
    {"lisp", {tree_sitter_commonlisp, kFoldsCommonlisp}},
    {"lsp", {tree_sitter_commonlisp, kFoldsCommonlisp}},
    {"cl", {tree_sitter_commonlisp, kFoldsCommonlisp}},
    {"asd", {tree_sitter_commonlisp, kFoldsCommonlisp}},
    {"sh", {tree_sitter_bash, kFoldsBash}},
    {"bash", {tree_sitter_bash, kFoldsBash}},
    {"zsh", {tree_sitter_bash, kFoldsBash}},
    {"clj", {tree_sitter_clojure, kFoldsClojure}},
    {"cljs", {tree_sitter_clojure, kFoldsClojure}},
    {"cljc", {tree_sitter_clojure, kFoldsClojure}},
    {"cljd", {tree_sitter_clojure, kFoldsClojure}},
    {"edn", {tree_sitter_clojure, kFoldsClojure}},
    {"bb", {tree_sitter_clojure, kFoldsClojure}},
    {"cr", {tree_sitter_crystal, kFoldsCrystal}},
    {"cs", {tree_sitter_c_sharp, kFoldsCSharp}},
    {"sql", {tree_sitter_sql, kFoldsSQL}},
    {"ts", {tree_sitter_typescript, kFoldsTypescript}},
    {"mts", {tree_sitter_typescript, kFoldsTypescript}},
    {"cts", {tree_sitter_typescript, kFoldsTypescript}},
    {"tsx", {tree_sitter_tsx, tsx_folds}},
    {"scm", {tree_sitter_scheme, kFoldsScheme}},
    {"ss", {tree_sitter_scheme, kFoldsScheme}},
    {"sld", {tree_sitter_scheme, kFoldsScheme}},
    {"sls", {tree_sitter_scheme, kFoldsScheme}},
    {"sps", {tree_sitter_scheme, kFoldsScheme}},
    {"fish", {tree_sitter_fish, kFoldsFish}},
    {"tcl", {tree_sitter_tcl, kFoldsTcl}},
    {"tk", {tree_sitter_tcl, kFoldsTcl}},
    {"tm", {tree_sitter_tcl, kFoldsTcl}},
    {"g", {tree_sitter_gap, kFoldsGap}},
    {"gi", {tree_sitter_gap, kFoldsGap}},
    {"gd", {tree_sitter_gap, kFoldsGap}},
    {"gap", {tree_sitter_gap, kFoldsGap}},
    {"go", {tree_sitter_go, kFoldsGo}},
    {"java", {tree_sitter_java, kFoldsJava}},
    {"nim", {tree_sitter_nim, kFoldsNim}},
    {"nims", {tree_sitter_nim, kFoldsNim}},
    {"nimble", {tree_sitter_nim, kFoldsNim}},
    {"cob", {tree_sitter_cobol, kFoldsCobol}},
    {"cbl", {tree_sitter_cobol, kFoldsCobol}},
    {"cobol", {tree_sitter_cobol, kFoldsCobol}},
    {"cpy", {tree_sitter_cobol, kFoldsCobol}},
    {"COB", {tree_sitter_cobol, kFoldsCobol}},
    {"CBL", {tree_sitter_cobol, kFoldsCobol}},
    {"COBOL", {tree_sitter_cobol, kFoldsCobol}},
    {"CPY", {tree_sitter_cobol, kFoldsCobol}},
    {"apl", {tree_sitter_apl, kFoldsApl}},
    {"apls", {tree_sitter_apl, kFoldsApl}},
    {"aplf", {tree_sitter_apl, kFoldsApl}},
    {"aplo", {tree_sitter_apl, kFoldsApl}},
    {"apln", {tree_sitter_apl, kFoldsApl}},
    {"aplc", {tree_sitter_apl, kFoldsApl}},
    {"apli", {tree_sitter_apl, kFoldsApl}},
    {"dyalog", {tree_sitter_apl, kFoldsApl}},
    {"rs", {tree_sitter_rust, kFoldsRust}},
    {"zig", {tree_sitter_zig, kFoldsZig}},
    {"zon", {tree_sitter_zig, kFoldsZig}},
    {"d", {tree_sitter_d, kFoldsD}},
    {"di", {tree_sitter_d, kFoldsD}},
    {"jl", {tree_sitter_julia, kFoldsJulia}},
    {"vb", {tree_sitter_vb, kFoldsVb}},
    {"php", {tree_sitter_php, kFoldsPhp}},
    {"phtml", {tree_sitter_php, kFoldsPhp}},
    {"php8", {tree_sitter_php, kFoldsPhp}},
    {"phpt", {tree_sitter_php, kFoldsPhp}},
    {"pl", {tree_sitter_perl, kFoldsPerl}},
    {"pm", {tree_sitter_perl, kFoldsPerl}},
    {"t", {tree_sitter_perl, kFoldsPerl}},
    {"swift", {tree_sitter_swift, kFoldsSwift}},
    {"pas", {tree_sitter_pascal, kFoldsPascal}},
    {"dart", {tree_sitter_dart, kFoldsDart}},
    {"kt", {tree_sitter_kotlin, kFoldsKotlin}},
    {"kts", {tree_sitter_kotlin, kFoldsKotlin}},
    {"adb", {tree_sitter_ada, kFoldsAda}},
    {"ads", {tree_sitter_ada, kFoldsAda}},
    {"ada", {tree_sitter_ada, kFoldsAda}},
    // Objective-C: .mm, and the "objc" pseudo-filetype builtin_lua.c's
    // mep.syntax_filetype gives a .m or .h that reads as Objective-C
    // (m_dialect.h); a plain .m stays Octave's, a plain .h C's.
    {"objc", {tree_sitter_objc, kFoldsObjc}},
    {"mm", {tree_sitter_objc, kFoldsObjc}},
    // Prolog: .pro, .prolog, and the "prolog" pseudo-filetype builtin_lua.c's
    // mep.syntax_filetype gives a .pl that reads as Prolog (pl_dialect.h);
    // a plain .pl stays Perl's.
    {"prolog", {tree_sitter_prolog, kFoldsProlog}},
    {"pro", {tree_sitter_prolog, kFoldsProlog}},
    {"pp", {tree_sitter_pascal, kFoldsPascal}},
    {"lpr", {tree_sitter_pascal, kFoldsPascal}},
    {"dpr", {tree_sitter_pascal, kFoldsPascal}},
    {"inc", {tree_sitter_pascal, kFoldsPascal}},
    {"hs", {tree_sitter_haskell, kFoldsHaskell}},
    {"hs-boot", {tree_sitter_haskell, kFoldsHaskell}},
    {"rb", {tree_sitter_ruby, kFoldsRuby}},
    {"rake", {tree_sitter_ruby, kFoldsRuby}},
    {"gemspec", {tree_sitter_ruby, kFoldsRuby}},
    {"ru", {tree_sitter_ruby, kFoldsRuby}},
    {"ml", {tree_sitter_ocaml, kFoldsOcaml}},
    {"mli", {tree_sitter_ocaml_interface, kFoldsOcamlInterface}},
    {"f90", {tree_sitter_fortran, kFoldsFortran}},
    {"f95", {tree_sitter_fortran, kFoldsFortran}},
    {"f03", {tree_sitter_fortran, kFoldsFortran}},
    {"f08", {tree_sitter_fortran, kFoldsFortran}},
    {"f", {tree_sitter_fortran, kFoldsFortran}},
    {"for", {tree_sitter_fortran, kFoldsFortran}},
    {"fortran", {tree_sitter_fortran, kFoldsFortran}},
    {"m", {tree_sitter_matlab, kFoldsMatlab}},
};

static const TsGrammarQuery *lookup_core(StrView filetype, const TsQueryAlias *entries, size_t count) {
    static Once layered = ONCE_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (!sv_eq_cstr(filetype, entries[i].filetype)) continue;
        const TsGrammarQuery *entry = &entries[i].query;
        const char *source = entry->query_source;
        if (source == typescript_highlights || source == tsx_highlights || source == tsx_folds)
            once_run(&layered, init_layered_queries);
        return entry;
    }
    return NULL;
}

const TsGrammarQuery *ts_highlight_query(StrView filetype) {
    return lookup_core(filetype, core_highlights, sizeof core_highlights / sizeof *core_highlights);
}

const TsGrammarQuery *ts_fold_query(StrView filetype) {
    return lookup_core(filetype, core_folds, sizeof core_folds / sizeof *core_folds);
}

const TsGrammarQuery *ts_markdown_inline_query(void) {
    static const TsGrammarQuery query = {tree_sitter_markdown_inline, kHighlightsMarkdownInline};
    return &query;
}

#if !defined(__EMSCRIPTEN__)
#include "embed/queries/bibtex_highlights.scm.h"
#include "embed/queries/cmake_highlights.scm.h"
#include "embed/queries/css_highlights.scm.h"
#include "embed/queries/csv_highlights.scm.h"
#include "embed/queries/diff_highlights.scm.h"
#include "embed/queries/dockerfile_highlights.scm.h"
#include "embed/queries/elixir_highlights.scm.h"
#include "embed/queries/elm_highlights.scm.h"
#include "embed/queries/erlang_highlights.scm.h"
#include "embed/queries/graphql_highlights.scm.h"
#include "embed/queries/groovy_highlights.scm.h"
#include "embed/queries/hcl_highlights.scm.h"
#include "embed/queries/html_highlights.scm.h"
#include "embed/queries/ini_highlights.scm.h"
#include "embed/queries/json_highlights.scm.h"
#include "embed/queries/latex_highlights.scm.h"
#include "embed/queries/make_highlights.scm.h"
#include "embed/queries/proto_highlights.scm.h"
#include "embed/queries/scala_highlights.scm.h"
#include "embed/queries/scss_highlights.scm.h"
#include "embed/queries/svelte_highlights.scm.h"
#include "embed/queries/toml_highlights.scm.h"
#include "embed/queries/verilog_highlights.scm.h"
#include "embed/queries/vim_highlights.scm.h"
#include "embed/queries/vue_highlights.scm.h"
#include "embed/queries/xml_highlights.scm.h"
#include "embed/queries/yaml_highlights.scm.h"

// Queries are embedded from the pinned grammar revisions, with community
// queries for HCL, Verilog, and GraphQL. The canonical name is
// the grammar export and shared-library stem used by the native loader.
static const struct {
    const char *filetype;
    TsDynamicHighlightQuery query;
} highlights[] = {
    {"css", {"css", kEmbed_queries_css_highlights_scm}},
    // mepml style sheets are CSS in syntax (docs/mepml-spec/style.md).
    {"mepss", {"css", kEmbed_queries_css_highlights_scm}},
    {"html", {"html", kEmbed_queries_html_highlights_scm}},
    {"htm", {"html", kEmbed_queries_html_highlights_scm}},
    {"json", {"json", kEmbed_queries_json_highlights_scm}},
    {"scala", {"scala", kEmbed_queries_scala_highlights_scm}},
    {"sbt", {"scala", kEmbed_queries_scala_highlights_scm}},
    {"v", {"verilog", kEmbed_queries_verilog_highlights_scm}},
    {"sv", {"verilog", kEmbed_queries_verilog_highlights_scm}},
    {"vh", {"verilog", kEmbed_queries_verilog_highlights_scm}},
    {"yaml", {"yaml", kEmbed_queries_yaml_highlights_scm}},
    {"yml", {"yaml", kEmbed_queries_yaml_highlights_scm}},
    {"toml", {"toml", kEmbed_queries_toml_highlights_scm}},
    {"elm", {"elm", kEmbed_queries_elm_highlights_scm}},
    {"scss", {"scss", kEmbed_queries_scss_highlights_scm}},
    {"svelte", {"svelte", kEmbed_queries_svelte_highlights_scm}},
    {"vue", {"vue", kEmbed_queries_vue_highlights_scm}},
    {"csv", {"csv", kEmbed_queries_csv_highlights_scm}},
    {"diff", {"diff", kEmbed_queries_diff_highlights_scm}},
    {"patch", {"diff", kEmbed_queries_diff_highlights_scm}},
    {"hcl", {"hcl", kEmbed_queries_hcl_highlights_scm}},
    {"tf", {"hcl", kEmbed_queries_hcl_highlights_scm}},
    {"tfvars", {"hcl", kEmbed_queries_hcl_highlights_scm}},
    {"mk", {"make", kEmbed_queries_make_highlights_scm}},
    {"vim", {"vim", kEmbed_queries_vim_highlights_scm}},
    {"xml", {"xml", kEmbed_queries_xml_highlights_scm}},
    {"cmake", {"cmake", kEmbed_queries_cmake_highlights_scm}},
    {"dockerfile", {"dockerfile", kEmbed_queries_dockerfile_highlights_scm}},
    {"graphql", {"graphql", kEmbed_queries_graphql_highlights_scm}},
    {"gql", {"graphql", kEmbed_queries_graphql_highlights_scm}},
    {"proto", {"proto", kEmbed_queries_proto_highlights_scm}},
    {"ini", {"ini", kEmbed_queries_ini_highlights_scm}},
    {"groovy", {"groovy", kEmbed_queries_groovy_highlights_scm}},
    {"gradle", {"groovy", kEmbed_queries_groovy_highlights_scm}},
    {"ex", {"elixir", kEmbed_queries_elixir_highlights_scm}},
    {"exs", {"elixir", kEmbed_queries_elixir_highlights_scm}},
    {"erl", {"erlang", kEmbed_queries_erlang_highlights_scm}},
    {"hrl", {"erlang", kEmbed_queries_erlang_highlights_scm}},
    // The LaTeX query was written against the pinned grammar's node types.
    // The BibTeX query uses the grammar's upstream patterns with mep capture names.
    // Package and class files follow the same grammar as .tex files.
    {"tex", {"latex", kEmbed_queries_latex_highlights_scm}},
    {"sty", {"latex", kEmbed_queries_latex_highlights_scm}},
    {"cls", {"latex", kEmbed_queries_latex_highlights_scm}},
    {"bib", {"bibtex", kEmbed_queries_bibtex_highlights_scm}},
};

const TsDynamicHighlightQuery *ts_dynamic_highlight_query(StrView filetype) {
    for (size_t i = 0; i < sizeof highlights / sizeof *highlights; ++i) {
        if (sv_eq_cstr(filetype, highlights[i].filetype)) return &highlights[i].query;
    }
    return NULL;
}
#endif


TSQuery *mep_ts_compiled_query(const TSLanguage *language, const char *source) {
    static StrMap cache;
    static bool initialized;
    if (!initialized) {
        strmap_init(&cache, sizeof(TSQuery *));
        initialized = true;
    }

    const uintptr_t identity[] = {(uintptr_t)language, (uintptr_t)source};
    bool added;
    TSQuery **slot = strmap_put(&cache, sv_make((const char *)identity, sizeof(identity)), &added);
    if (added) {
        uint32_t offset;
        TSQueryError error;
        *slot = ts_query_new(language, source, (uint32_t)strlen(source), &offset, &error);
    }
    return *slot;
}

TsResolvedHighlight mep_ts_resolve_highlight(StrView filetype, bool compile_query) {
    TsResolvedHighlight result = {0};
    const char *source = NULL;
    const TsGrammarQuery *entry = ts_highlight_query(filetype);
    if (entry) {
        result.language = entry->language();
        result.markdown = sv_eq_cstr(filetype, "md") || sv_eq_cstr(filetype, "markdown");
        source = entry->query_source;
    }
#if !defined(__EMSCRIPTEN__)
    else {
        const TsDynamicHighlightQuery *dynamic = ts_dynamic_highlight_query(filetype);
        if (dynamic) {
            result.language = mep_ts_load_dynamic_language(dynamic->canonical_name);
            source = dynamic->query_source;
        }
    }
#endif
    if (compile_query && result.language) result.query = mep_ts_compiled_query(result.language, source);
    return result;
}
