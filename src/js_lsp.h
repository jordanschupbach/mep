#ifndef MEP_JS_LSP_H
#define MEP_JS_LSP_H

// The analysis half of mep's own JavaScript language server (the wire half
// is js_lsp_server.c, the `mep-js-lsp` binary; the `js_ls` entry in
// builtin_lua.c's `mep.lsp_servers` spawns it). Everything here is a pure
// function of the document text (plus the declaration files of the modules
// it loads, see js_lsp_analyze), so the whole server is testable without a
// client (js_lsp_test.c). Positions are 0-based lines and 0-based byte
// columns (`positionEncoding: "utf-8"`); the server converts when a client
// only speaks UTF-16.
//
// It sits on js_parse.h (acorn 8.15 + acorn-jsx, ported with exact error
// parity) and adds a scope analysis in the manner of eslint-scope
// (js_lsp_scope.c): every identifier is either a declaration, a
// reference resolved to the declaration it reads or writes, or a
// property/label name. The lints (js_lsp.c) use ESLint's rule names as
// their codes; hover, completion and navigation (js_lsp_features.c) use
// the same scopes plus the generated vocabulary of js_lsp_vocab.c.
//
// Dialects. JsLspDialectKind says how a document is parsed. Ts, Tsx and Dts
// use js_parse's TypeScript dialect (JsParseOptions.typescript,
// typescript-estree trees): syntax errors are tsc's parser's, the scope
// analysis knows the type namespace, and the lints are the ones
// typescript-eslint's recommended config keeps (no-undef is off: tsc checks
// names).
//
// Declaration files. A module a document loads by `require("x")` or
// `import ... from "x"` is typed from its TypeScript declaration file when
// one can be found (js_lsp_dts.h has the lookup and the reading, which
// js_parse's TypeScript dialect does): `x.d.ts` beside a relative module,
// the package's `types` in node_modules, `$MEP_JS_TYPES`. Hover, completion
// and signature help (js_lsp_features.c) then follow what it declares --
// the module's exports, `new` of its classes, methods by `extends`, the
// declared return types of calls -- with each declaration's JSDoc.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"

typedef struct JsLspRange {
    int line, col, end_line, end_col;
} JsLspRange;

typedef ARRAY(JsLspRange) JsLspRangeArray;

typedef enum JsLspDialectKind {
    JS_LSP_AUTO,    // .js: module, else script; JSX when that is what parses
    JS_LSP_MODULE,  // .mjs
    JS_LSP_SCRIPT,  // .cjs
    JS_LSP_JSX,     // .jsx: Auto with JSX on
    JS_LSP_TS,      // .ts / .mts / .cts
    JS_LSP_TSX,     // .tsx
    JS_LSP_DTS,     // .d.ts / .d.mts / .d.cts: a declaration file
} JsLspDialectKind;

/** @brief The dialect for a file name or URI by its extension (JS_LSP_AUTO for anything unknown). */
JsLspDialectKind js_lsp_dialect_for_path(StrView path);

typedef struct JsLspDoc JsLspDoc;

/**
 * @brief Parses and analyses a document; every query below runs on the result.
 *
 * `path` (the document's file, "" for none) is where `require("x")` and
 * `import ... from "x"` look for the module's TypeScript declaration file
 * (js_lsp_dts.h): beside a relative module, in `node_modules`, in the
 * package itself, and in `$MEP_JS_TYPES`. Those declarations give hover,
 * completion and signature help for what the module exports (a native
 * addon's classes and functions, typically) and simple types to the
 * variables built from them. A module without one is what it always was.
 * Free the result with js_lsp_doc_free.
 */
JsLspDoc *js_lsp_analyze(const StrView *lines, size_t n, JsLspDialectKind dialect, StrView path);
void js_lsp_doc_free(JsLspDoc *doc);

// --- Diagnostics ------------------------------------------------------------------

typedef enum JsLspSev {
    JS_LSP_SEV_ERROR = 1,
    JS_LSP_SEV_WARNING = 2,
    JS_LSP_SEV_INFORMATION = 3,
    JS_LSP_SEV_HINT = 4
} JsLspSev;

typedef struct JsLspDiag {
    JsLspRange range;
    JsLspSev severity;
    Str code;  // syntax-error, or ESLint's rule name: no-unused-vars, no-undef, ...
    Str message;
    bool unnecessary;  // LSP DiagnosticTag.Unnecessary
    bool deprecated;   // LSP DiagnosticTag.Deprecated
} JsLspDiag;

typedef ARRAY(JsLspDiag) JsLspDiagArray;

void js_lsp_diags_free(JsLspDiagArray *a);
/** @brief Appends the document's diagnostics. */
void js_lsp_diagnostics(const JsLspDoc *doc, JsLspDiagArray *out);
/** @brief Appends `path:line:col: severity: message [code]`, 1-based, as `--lint` prints it. */
void js_lsp_format_diagnostic(Str *out, StrView path, const JsLspDiag *d);
/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool js_lsp_diagnostic_fails(const JsLspDiag *d);

// --- Completion / hover / signature help -------------------------------------------

typedef enum JsLspItemKind {
    JS_LSP_KIND_TEXT = 1,
    JS_LSP_KIND_METHOD = 2,
    JS_LSP_KIND_FUNCTION = 3,
    JS_LSP_KIND_CONSTRUCTOR = 4,
    JS_LSP_KIND_FIELD = 5,
    JS_LSP_KIND_VARIABLE = 6,
    JS_LSP_KIND_CLASS = 7,
    JS_LSP_KIND_INTERFACE = 8,
    JS_LSP_KIND_MODULE = 9,
    JS_LSP_KIND_PROPERTY = 10,
    JS_LSP_KIND_VALUE = 12,
    JS_LSP_KIND_ENUM = 13,
    JS_LSP_KIND_KEYWORD = 14,
    JS_LSP_KIND_SNIPPET = 15,
    JS_LSP_KIND_ENUM_MEMBER = 20,
    JS_LSP_KIND_CONSTANT = 21,
    JS_LSP_KIND_STRUCT = 22,
} JsLspItemKind;

typedef struct JsLspItem {
    Str label;
    Str insert_text;
    JsLspItemKind kind;
    Str detail;
    Str documentation;
    int replace_start, replace_end;  // byte columns on the request's line
} JsLspItem;

typedef ARRAY(JsLspItem) JsLspItemArray;

void js_lsp_items_free(JsLspItemArray *a);
/** @brief Appends the completions at (line, col). */
void js_lsp_completions(const JsLspDoc *doc, int line, int col, JsLspItemArray *out);

typedef struct JsLspHoverResult {
    bool found;
    Str text;  // markdown
    JsLspRange range;
} JsLspHoverResult;

void js_lsp_hover_init(JsLspHoverResult *h);
void js_lsp_hover_free(JsLspHoverResult *h);
/** @brief Fills `out` (initialised by the caller). */
void js_lsp_hover(const JsLspDoc *doc, int line, int col, JsLspHoverResult *out);

/** @brief One overload of a signature help. */
typedef struct JsLspOverload {
    Str label;
    StrList params;  // substrings of label
    Str documentation;
} JsLspOverload;

typedef ARRAY(JsLspOverload) JsLspOverloadArray;

typedef struct JsLspSigHelp {
    bool found;
    Str label;
    StrList params;  // substrings of label
    Str documentation;
    int active_param;
    // Every overload, when a declaration file gives several (label/params/documentation above
    // are overloads[active_signature]'s); empty otherwise.
    JsLspOverloadArray overloads;
    int active_signature;
} JsLspSigHelp;

void js_lsp_sig_init(JsLspSigHelp *s);
void js_lsp_sig_free(JsLspSigHelp *s);
/** @brief Fills `out` (initialised by the caller). */
void js_lsp_signature_at(const JsLspDoc *doc, int line, int col, JsLspSigHelp *out);

// --- Navigation -------------------------------------------------------------------------

/** @brief Appends the definitions' ranges. */
void js_lsp_definition(const JsLspDoc *doc, int line, int col, JsLspRangeArray *out);

typedef struct JsLspRef {
    JsLspRange range;
    bool is_definition;
    bool is_write;
} JsLspRef;

typedef ARRAY(JsLspRef) JsLspRefArray;

void js_lsp_references(const JsLspDoc *doc, int line, int col, JsLspRefArray *out);

typedef struct JsLspEdit {
    JsLspRange range;
    Str new_text;
} JsLspEdit;

typedef ARRAY(JsLspEdit) JsLspEditArray;

void js_lsp_edits_free(JsLspEditArray *a);

typedef struct JsLspRenameResult {
    bool found;
    JsLspRange range;
    Str placeholder;
} JsLspRenameResult;

void js_lsp_rename_result_init(JsLspRenameResult *r);
void js_lsp_rename_result_free(JsLspRenameResult *r);
void js_lsp_prepare_rename(const JsLspDoc *doc, int line, int col, JsLspRenameResult *out);
/** @brief Appends the rename's edits; false (and `*error` set, nothing appended) when it cannot be done. */
bool js_lsp_rename(const JsLspDoc *doc, int line, int col, StrView new_name, JsLspEditArray *out, Str *error);

// --- Outline / folding --------------------------------------------------------------------

typedef enum JsLspSymKind {
    JS_LSP_SYM_FILE = 1, JS_LSP_SYM_MODULE = 2, JS_LSP_SYM_NAMESPACE = 3, JS_LSP_SYM_CLASS = 5,
    JS_LSP_SYM_METHOD = 6, JS_LSP_SYM_PROPERTY = 7, JS_LSP_SYM_FIELD = 8, JS_LSP_SYM_CONSTRUCTOR = 9,
    JS_LSP_SYM_ENUM = 10, JS_LSP_SYM_INTERFACE = 11, JS_LSP_SYM_FUNCTION = 12, JS_LSP_SYM_VARIABLE = 13,
    JS_LSP_SYM_CONSTANT = 14, JS_LSP_SYM_STRING = 15, JS_LSP_SYM_NUMBER = 16, JS_LSP_SYM_BOOLEAN = 17,
    JS_LSP_SYM_ARRAY = 18, JS_LSP_SYM_OBJECT = 19, JS_LSP_SYM_KEY = 20, JS_LSP_SYM_NULL = 21,
    JS_LSP_SYM_ENUM_MEMBER = 22, JS_LSP_SYM_STRUCT = 23, JS_LSP_SYM_TYPE_PARAMETER = 26,
} JsLspSymKind;

typedef struct JsLspSym {
    Str name;
    Str detail;
    JsLspSymKind kind;
    JsLspRange range;
    JsLspRange sel_range;
    int parent;  // index into the array, -1 for top level
} JsLspSym;

typedef ARRAY(JsLspSym) JsLspSymArray;

void js_lsp_syms_free(JsLspSymArray *a);
void js_lsp_symbols(const JsLspDoc *doc, JsLspSymArray *out);

typedef struct JsLspFoldRange {
    int start_line, end_line;
    const char *kind;  // "", "comment" or "imports"
} JsLspFoldRange;

typedef ARRAY(JsLspFoldRange) JsLspFoldRangeArray;

void js_lsp_folds(const JsLspDoc *doc, JsLspFoldRangeArray *out);

// --- Formatting ------------------------------------------------------------------------------
//
// Formatting is the Prettier port (src/js_format*), wired into
// js_lsp_server.c's `textDocument/formatting` the way mep-lua-lsp wires
// lua_format.h, and into `mep.format_js`.

#endif  // MEP_JS_LSP_H
