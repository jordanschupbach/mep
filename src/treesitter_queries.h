#pragma once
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
#include "embed/queries/kotlin_highlights.scm.h"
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

// Highlight queries for the dynamically-loaded languages (treesitter.cpp's
// TS_DYNAMIC_LANGUAGES); the compiled-in ones' are their grammars' own,
// embedded via <name>_queries.h. Embedded verbatim from each grammar
// repo's queries/highlights.scm at
// the tag pinned in CMakeLists.txt (add_ts_grammar / the TS_GRAMMARS
// table), fetched at vendoring time -- not regenerated at build time, so
// mep's build has no extra network dependency. A handful of grammars
// ship no highlights.scm of their own (hcl, kotlin, verilog, graphql);
// those four come from nvim-treesitter's community query set instead
// (github.com/nvim-treesitter/nvim-treesitter, MIT licensed), matched
// against the exact grammar/node-type version it was written for.
// Predicates ((#match? ...), (#eq? ...), (#any-of? ...), and
// nvim-treesitter's own (#lua-match? ...) alias) are evaluated at
// runtime by EvalPredicates in treesitter.cpp; scope-only predicates
// ((#is-not? local) and friends) are accepted as-is -- see the comment
// there for the exact list this integration does and doesn't handle.

static const char *kHighlightsCss = kEmbed_queries_css_highlights_scm;

static const char *kHighlightsHtml = kEmbed_queries_html_highlights_scm;

static const char *kHighlightsJson = kEmbed_queries_json_highlights_scm;

// tree-sitter-scala 0.26.0's own queries/highlights.scm (flake.nix's
// pinned grammar): the copy vendored before named a "forSome" token that
// version dropped, so ts_query_new rejected the whole query.
static const char *kHighlightsScala = kEmbed_queries_scala_highlights_scm;


static const char *kHighlightsCsv = kEmbed_queries_csv_highlights_scm;

// tree-sitter-diff 0.1.0's own queries/highlights.scm (flake.nix's pinned
// grammar); the query vendored before was written for a newer grammar
// (change/binary_hunk nodes) and failed to compile against this one.
static const char *kHighlightsDiff = kEmbed_queries_diff_highlights_scm;

static const char *kHighlightsMake = kEmbed_queries_make_highlights_scm;

// tree-sitter-scss 1.0.0's own queries/highlights.scm (flake.nix's pinned
// grammar), with its two `(match? ...)` predicates given the `#` upstream
// left off. The query vendored before named nodes this version lacks
// (js_comment, mixin/function statement fields), so ts_query_new
// rejected it and .scss had no highlighting.
static const char *kHighlightsScss = kEmbed_queries_scss_highlights_scm;

// tree-sitter-svelte 0.11.0's own queries/highlights.scm: the nvim query
// vendored before used keyword tokens ("as", "key", "snippet", ...) this
// version doesn't have, so the whole query failed to compile.
static const char *kHighlightsSvelte = kEmbed_queries_svelte_highlights_scm;

static const char *kHighlightsToml = kEmbed_queries_toml_highlights_scm;

static const char *kHighlightsVim = kEmbed_queries_vim_highlights_scm;

static const char *kHighlightsVue = kEmbed_queries_vue_highlights_scm;

static const char *kHighlightsXml = kEmbed_queries_xml_highlights_scm;

static const char *kHighlightsYaml = kEmbed_queries_yaml_highlights_scm;

static const char *kHighlightsCmake = kEmbed_queries_cmake_highlights_scm;


static const char *kHighlightsDockerfile = kEmbed_queries_dockerfile_highlights_scm;

static const char *kHighlightsProto = kEmbed_queries_proto_highlights_scm;

static const char *kHighlightsIni = kEmbed_queries_ini_highlights_scm;

static const char *kHighlightsGroovy = kEmbed_queries_groovy_highlights_scm;

static const char *kHighlightsElm = kEmbed_queries_elm_highlights_scm;

static const char *kHighlightsErlang = kEmbed_queries_erlang_highlights_scm;

static const char *kHighlightsElixir = kEmbed_queries_elixir_highlights_scm;

static const char *kHighlightsHcl = kEmbed_queries_hcl_highlights_scm;

static const char *kHighlightsKotlin = kEmbed_queries_kotlin_highlights_scm;

// nvim-treesitter v0.9.1's queries/verilog/highlights.scm (Apache-2.0), the
// last one written for tree-sitter/tree-sitter-verilog -- the grammar
// nixpkgs packages. Later nvim-treesitter moved verilog to a different
// (SystemVerilog) grammar, and the query vendored here before came from
// that, so most of it named nodes this grammar doesn't have. Minus the
// "config"/"endconfig" keywords, which this grammar has no tokens for.
static const char *kHighlightsVerilog = kEmbed_queries_verilog_highlights_scm;

static const char *kHighlightsGraphql = kEmbed_queries_graphql_highlights_scm;

// (Perl is compiled in: grammars/tree-sitter-perl/queries, tree-sitter-perl/
// tree-sitter-perl 2.1.2 generated by mep-ts-generate; it replaced the dynamically
// loaded ganezdragon/tree-sitter-perl this file had a query for.)

// (Fortran is compiled in: grammars/tree-sitter-fortran/queries.)

// (D is compiled in: grammars/tree-sitter-d/queries.)


// LaTeX (latex-lsp/tree-sitter-latex, a dynamically-loaded grammar like
// every other DynamicLanguageTable entry -- see flake.nix's tsGrammars
// list). Unlike most grammars, upstream ships no highlights.scm of its
// own, so this query is written from scratch against the grammar's
// node-types.json (verified against the nixpkgs-pinned 0.6.0 build by
// compiling a real TSQuery, same as every other query in this file) --
// with nvim-treesitter's community query as a structural reference, but
// captures renamed to ones mep.ts_capture_hl (kBuiltinSyntax, main.cpp)
// actually resolves: sectioning titles reuse markdown's own
// text.title.1..6 per-depth progression so a \section heading colors
// like the equivalent `##` markdown heading; math zones use text.math
// (added to ts_capture_hl alongside this query). Span ordering does the
// rest: TreesitterHighlight paints widest-first, so a whole
// displayed_equation's text.math wash goes down first and narrower
// captures inside it (command_name, delimiters) win over it.
static const char *kHighlightsLatex = kEmbed_queries_latex_highlights_scm;

// BibTeX (latex-lsp/tree-sitter-bibtex, dynamically loaded like the
// latex grammar above -- .bib files sit alongside .tex ones in any real
// LaTeX project, so the two ship together). Adapted from upstream's own
// queries/highlights.scm with captures renamed to mep.ts_capture_hl's
// vocabulary: entry keys use text.reference so a key colors the same in
// the .bib file as its \cite{key} usage does in the .tex one.
static const char *kHighlightsBibtex = kEmbed_queries_bibtex_highlights_scm;
