#include "treesitter_structure_queries.h"

// Generated headers also carry highlight and fold queries consumed by other units.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#endif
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
#include "commonlisp_queries.h"
#include "bash_queries.h"
#include "clojure_queries.h"
#include "crystal_queries.h"
#include "c_sharp_queries.h"
#include "sql_queries.h"
#include "maxima_queries.h"
#include "typescript_queries.h"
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
#include "haskell_queries.h"
#include "kotlin_queries.h"
#include "rust_queries.h"
#include "zig_queries.h"
#include "d_queries.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

extern const TSLanguage *tree_sitter_ada(void);
extern const TSLanguage *tree_sitter_apl(void);
extern const TSLanguage *tree_sitter_bash(void);
extern const TSLanguage *tree_sitter_c(void);
extern const TSLanguage *tree_sitter_c_sharp(void);
extern const TSLanguage *tree_sitter_clojure(void);
extern const TSLanguage *tree_sitter_cobol(void);
extern const TSLanguage *tree_sitter_commonlisp(void);
extern const TSLanguage *tree_sitter_cpp(void);
extern const TSLanguage *tree_sitter_crystal(void);
extern const TSLanguage *tree_sitter_d(void);
extern const TSLanguage *tree_sitter_dart(void);
extern const TSLanguage *tree_sitter_kotlin(void);
extern const TSLanguage *tree_sitter_fish(void);
extern const TSLanguage *tree_sitter_fortran(void);
extern const TSLanguage *tree_sitter_gap(void);
extern const TSLanguage *tree_sitter_go(void);
extern const TSLanguage *tree_sitter_haskell(void);
extern const TSLanguage *tree_sitter_java(void);
extern const TSLanguage *tree_sitter_javascript(void);
extern const TSLanguage *tree_sitter_julia(void);
extern const TSLanguage *tree_sitter_just(void);
extern const TSLanguage *tree_sitter_lua(void);
extern const TSLanguage *tree_sitter_markdown(void);
extern const TSLanguage *tree_sitter_matlab(void);
extern const TSLanguage *tree_sitter_maxima(void);
extern const TSLanguage *tree_sitter_nim(void);
extern const TSLanguage *tree_sitter_nix(void);
extern const TSLanguage *tree_sitter_objc(void);
extern const TSLanguage *tree_sitter_ocaml(void);
extern const TSLanguage *tree_sitter_ocaml_interface(void);
extern const TSLanguage *tree_sitter_org(void);
extern const TSLanguage *tree_sitter_pascal(void);
extern const TSLanguage *tree_sitter_perl(void);
extern const TSLanguage *tree_sitter_php(void);
extern const TSLanguage *tree_sitter_prolog(void);
extern const TSLanguage *tree_sitter_python(void);
extern const TSLanguage *tree_sitter_r(void);
extern const TSLanguage *tree_sitter_ruby(void);
extern const TSLanguage *tree_sitter_rust(void);
extern const TSLanguage *tree_sitter_scheme(void);
extern const TSLanguage *tree_sitter_sql(void);
extern const TSLanguage *tree_sitter_swift(void);
extern const TSLanguage *tree_sitter_tcl(void);
extern const TSLanguage *tree_sitter_tsx(void);
extern const TSLanguage *tree_sitter_typescript(void);
extern const TSLanguage *tree_sitter_vb(void);
extern const TSLanguage *tree_sitter_zig(void);

// Outline patterns capture whole definitions as @definition.<kind> and
// their display names as @name. Overlapping type and concrete-kind patterns
// can share a span, which the outline engine deduplicates.
static const struct {
    const char *filetype;
    TsGrammarQuery query;
} structures[] = {
    {"c", {tree_sitter_c, kStructureC}},
    {"h", {tree_sitter_c, kStructureC}},
    {"cpp", {tree_sitter_cpp, kStructureCpp}},
    {"cc", {tree_sitter_cpp, kStructureCpp}},
    {"cxx", {tree_sitter_cpp, kStructureCpp}},
    {"hpp", {tree_sitter_cpp, kStructureCpp}},
    {"hh", {tree_sitter_cpp, kStructureCpp}},
    {"hxx", {tree_sitter_cpp, kStructureCpp}},
    {"lua", {tree_sitter_lua, kStructureLua}},
    {"py", {tree_sitter_python, kStructurePython}},
    {"pyi", {tree_sitter_python, kStructurePython}},
    {"js", {tree_sitter_javascript, kStructureJavascript}},
    {"mjs", {tree_sitter_javascript, kStructureJavascript}},
    {"cjs", {tree_sitter_javascript, kStructureJavascript}},
    {"jsx", {tree_sitter_javascript, kStructureJavascript}},
    {"org", {tree_sitter_org, kStructureOrg}},
    {"md", {tree_sitter_markdown, kStructureMarkdown}},
    {"markdown", {tree_sitter_markdown, kStructureMarkdown}},
    {"r", {tree_sitter_r, kStructureR}},
    {"R", {tree_sitter_r, kStructureR}},
    // mep's own grammars keep theirs in grammars/tree-sitter-<name>/
    // queries/structure.scm (embedded via <name>_queries.h).
    {"nix", {tree_sitter_nix, kStructureNix}},
    {"mac", {tree_sitter_maxima, kStructureMaxima}},
    {"max", {tree_sitter_maxima, kStructureMaxima}},
    {"just", {tree_sitter_just, kStructureJust}},
    {"lisp", {tree_sitter_commonlisp, kStructureCommonlisp}},
    {"lsp", {tree_sitter_commonlisp, kStructureCommonlisp}},
    {"cl", {tree_sitter_commonlisp, kStructureCommonlisp}},
    {"asd", {tree_sitter_commonlisp, kStructureCommonlisp}},
    {"sh", {tree_sitter_bash, kStructureBash}},
    {"bash", {tree_sitter_bash, kStructureBash}},
    {"zsh", {tree_sitter_bash, kStructureBash}},
    {"clj", {tree_sitter_clojure, kStructureClojure}},
    {"cljs", {tree_sitter_clojure, kStructureClojure}},
    {"cljc", {tree_sitter_clojure, kStructureClojure}},
    {"cljd", {tree_sitter_clojure, kStructureClojure}},
    {"edn", {tree_sitter_clojure, kStructureClojure}},
    {"bb", {tree_sitter_clojure, kStructureClojure}},
    {"cr", {tree_sitter_crystal, kStructureCrystal}},
    {"cs", {tree_sitter_c_sharp, kStructureCSharp}},
    {"sql", {tree_sitter_sql, kStructureSQL}},
    // One outline query for both dialects: JSX adds no declarations.
    {"ts", {tree_sitter_typescript, kStructureTypescript}},
    {"mts", {tree_sitter_typescript, kStructureTypescript}},
    {"cts", {tree_sitter_typescript, kStructureTypescript}},
    {"tsx", {tree_sitter_tsx, kStructureTypescript}},
    {"scm", {tree_sitter_scheme, kStructureScheme}},
    {"ss", {tree_sitter_scheme, kStructureScheme}},
    {"sld", {tree_sitter_scheme, kStructureScheme}},
    {"sls", {tree_sitter_scheme, kStructureScheme}},
    {"sps", {tree_sitter_scheme, kStructureScheme}},
    {"fish", {tree_sitter_fish, kStructureFish}},
    {"tcl", {tree_sitter_tcl, kStructureTcl}},
    {"tk", {tree_sitter_tcl, kStructureTcl}},
    {"tm", {tree_sitter_tcl, kStructureTcl}},
    {"g", {tree_sitter_gap, kStructureGap}},
    {"gi", {tree_sitter_gap, kStructureGap}},
    {"gd", {tree_sitter_gap, kStructureGap}},
    {"gap", {tree_sitter_gap, kStructureGap}},
    {"go", {tree_sitter_go, kStructureGo}},
    {"java", {tree_sitter_java, kStructureJava}},
    {"nim", {tree_sitter_nim, kStructureNim}},
    {"nims", {tree_sitter_nim, kStructureNim}},
    {"nimble", {tree_sitter_nim, kStructureNim}},
    {"cob", {tree_sitter_cobol, kStructureCobol}},
    {"cbl", {tree_sitter_cobol, kStructureCobol}},
    {"cobol", {tree_sitter_cobol, kStructureCobol}},
    {"cpy", {tree_sitter_cobol, kStructureCobol}},
    {"COB", {tree_sitter_cobol, kStructureCobol}},
    {"CBL", {tree_sitter_cobol, kStructureCobol}},
    {"COBOL", {tree_sitter_cobol, kStructureCobol}},
    {"CPY", {tree_sitter_cobol, kStructureCobol}},
    {"apl", {tree_sitter_apl, kStructureApl}},
    {"apls", {tree_sitter_apl, kStructureApl}},
    {"aplf", {tree_sitter_apl, kStructureApl}},
    {"aplo", {tree_sitter_apl, kStructureApl}},
    {"apln", {tree_sitter_apl, kStructureApl}},
    {"aplc", {tree_sitter_apl, kStructureApl}},
    {"apli", {tree_sitter_apl, kStructureApl}},
    {"dyalog", {tree_sitter_apl, kStructureApl}},
    {"rs", {tree_sitter_rust, kStructureRust}},
    {"zig", {tree_sitter_zig, kStructureZig}},
    {"d", {tree_sitter_d, kStructureD}},
    {"di", {tree_sitter_d, kStructureD}},
    {"jl", {tree_sitter_julia, kStructureJulia}},
    {"vb", {tree_sitter_vb, kStructureVb}},
    {"php", {tree_sitter_php, kStructurePhp}},
    {"phtml", {tree_sitter_php, kStructurePhp}},
    {"php8", {tree_sitter_php, kStructurePhp}},
    {"phpt", {tree_sitter_php, kStructurePhp}},
    {"pl", {tree_sitter_perl, kStructurePerl}},
    {"pm", {tree_sitter_perl, kStructurePerl}},
    {"t", {tree_sitter_perl, kStructurePerl}},
    {"swift", {tree_sitter_swift, kStructureSwift}},
    {"pas", {tree_sitter_pascal, kStructurePascal}},
    {"dart", {tree_sitter_dart, kStructureDart}},
    {"kt", {tree_sitter_kotlin, kStructureKotlin}},
    {"kts", {tree_sitter_kotlin, kStructureKotlin}},
    {"adb", {tree_sitter_ada, kStructureAda}},
    {"ads", {tree_sitter_ada, kStructureAda}},
    {"ada", {tree_sitter_ada, kStructureAda}},
    // Objective-C: .mm, and the "objc" pseudo-filetype builtin_lua.c's
    // mep.syntax_filetype gives a .m or .h that reads as Objective-C
    // (m_dialect.h); a plain .m stays Octave's, a plain .h C's.
    {"objc", {tree_sitter_objc, kStructureObjc}},
    {"mm", {tree_sitter_objc, kStructureObjc}},
    // Prolog: .pro, .prolog, and the "prolog" pseudo-filetype builtin_lua.c's
    // mep.syntax_filetype gives a .pl that reads as Prolog (pl_dialect.h);
    // a plain .pl stays Perl's.
    {"prolog", {tree_sitter_prolog, kStructureProlog}},
    {"pro", {tree_sitter_prolog, kStructureProlog}},
    {"pp", {tree_sitter_pascal, kStructurePascal}},
    {"lpr", {tree_sitter_pascal, kStructurePascal}},
    {"dpr", {tree_sitter_pascal, kStructurePascal}},
    {"inc", {tree_sitter_pascal, kStructurePascal}},
    {"hs", {tree_sitter_haskell, kStructureHaskell}},
    {"hs-boot", {tree_sitter_haskell, kStructureHaskell}},
    {"rb", {tree_sitter_ruby, kStructureRuby}},
    {"rake", {tree_sitter_ruby, kStructureRuby}},
    {"gemspec", {tree_sitter_ruby, kStructureRuby}},
    {"ru", {tree_sitter_ruby, kStructureRuby}},
    {"ml", {tree_sitter_ocaml, kStructureOcaml}},
    {"mli", {tree_sitter_ocaml_interface, kStructureOcamlInterface}},
    {"f90", {tree_sitter_fortran, kStructureFortran}},
    {"f95", {tree_sitter_fortran, kStructureFortran}},
    {"f03", {tree_sitter_fortran, kStructureFortran}},
    {"f08", {tree_sitter_fortran, kStructureFortran}},
    {"f", {tree_sitter_fortran, kStructureFortran}},
    {"for", {tree_sitter_fortran, kStructureFortran}},
    {"fortran", {tree_sitter_fortran, kStructureFortran}},
    {"m", {tree_sitter_matlab, kStructureMatlab}},
};

const TsGrammarQuery *ts_structure_query(StrView filetype) {
    for (size_t i = 0; i < sizeof structures / sizeof *structures; ++i) {
        if (sv_eq_cstr(filetype, structures[i].filetype)) return &structures[i].query;
    }
    return NULL;
}
