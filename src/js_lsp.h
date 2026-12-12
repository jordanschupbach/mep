#ifndef MEP_JS_LSP_H
#define MEP_JS_LSP_H

// The analysis half of mep's own JavaScript language server (the wire half
// is js_lsp_server.c, the `mep-js-lsp` binary; the `js_ls` entry in
// main.cpp's `mep.lsp_servers` spawns it). Everything here is a pure
// function of the document text (plus the declaration files of the modules
// it loads, see js_lsp_analyze), so the whole server is testable without a
// client (js_lsp_test.cpp). Positions are 0-based lines and 0-based byte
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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The old names and std:: types for js_lsp_test.cpp; see the C declarations
// above for what each does. Results are converted at the boundary.

#ifdef __cplusplus

#include <memory>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

enum class JsLspDialect { Auto, Module, Script, Jsx, Ts, Tsx, Dts };

inline JsLspDialect JsLspDialectForPath(const std::string &path) {
    return static_cast<JsLspDialect>(js_lsp_dialect_for_path(mepc::sv(path)));
}

/** @brief An analysed document (owns the C one). */
class JsLspDocument {
public:
    explicit JsLspDocument(JsLspDoc *d) : doc(d) {}
    ~JsLspDocument() { js_lsp_doc_free(doc); }
    JsLspDocument(const JsLspDocument &) = delete;
    JsLspDocument &operator=(const JsLspDocument &) = delete;
    JsLspDoc *doc;
};

inline std::shared_ptr<const JsLspDocument> JsLspAnalyze(const std::vector<std::string> &lines,
                                                          JsLspDialect dialect = JsLspDialect::Auto,
                                                          const std::string &path = std::string()) {
    const std::vector<StrView> v = mepc::views(lines);
    return std::make_shared<const JsLspDocument>(
        js_lsp_analyze(v.data(), v.size(), static_cast<JsLspDialectKind>(dialect), mepc::sv(path)));
}

enum class JsLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct JsLspDiagnostic {
    JsLspRange range = {0, 0, 0, 0};
    JsLspSeverity severity = JsLspSeverity::Error;
    std::string code;
    std::string message;
    bool unnecessary = false;
    bool deprecated = false;
};

inline std::vector<JsLspDiagnostic> JsLspDiagnostics(const JsLspDocument &doc) {
    JsLspDiagArray a = ARRAY_INIT;
    js_lsp_diagnostics(doc.doc, &a);
    std::vector<JsLspDiagnostic> out;
    for (size_t i = 0; i < a.len; i++) {
        const JsLspDiag &d = a.items[i];
        out.push_back({d.range, static_cast<JsLspSeverity>(d.severity), mepc::to_std(d.code),
                       mepc::to_std(d.message), d.unnecessary, d.deprecated});
    }
    js_lsp_diags_free(&a);
    return out;
}

inline std::string JsLspFormatDiagnostic(const std::string &path, const JsLspDiagnostic &d) {
    JsLspDiag c;
    c.range = d.range;
    c.severity = static_cast<JsLspSev>(d.severity);
    c.code = str_from(mepc::sv(d.code));
    c.message = str_from(mepc::sv(d.message));
    c.unnecessary = d.unnecessary;
    c.deprecated = d.deprecated;
    Str s = STR_INIT;
    js_lsp_format_diagnostic(&s, mepc::sv(path), &c);
    str_free(&c.code);
    str_free(&c.message);
    return mepc::take_std(s);
}

inline bool JsLspDiagnosticFails(const JsLspDiagnostic &d) {
    return d.severity == JsLspSeverity::Error || d.severity == JsLspSeverity::Warning;
}

enum class JsLspKind {
    Text = 1, Method = 2, Function = 3, Constructor = 4, Field = 5, Variable = 6, Class = 7, Interface = 8,
    Module = 9, Property = 10, Value = 12, Enum = 13, Keyword = 14, Snippet = 15,
    EnumMember = 20, Constant = 21, Struct = 22,
};

struct JsLspCompletionItem {
    std::string label;
    std::string insert_text;
    JsLspKind kind = JsLspKind::Text;
    std::string detail;
    std::string documentation;
    int replace_start = 0, replace_end = 0;
};

inline std::vector<JsLspCompletionItem> JsLspCompletions(const JsLspDocument &doc, int line, int col) {
    JsLspItemArray a = ARRAY_INIT;
    js_lsp_completions(doc.doc, line, col, &a);
    std::vector<JsLspCompletionItem> out;
    for (size_t i = 0; i < a.len; i++) {
        const JsLspItem &it = a.items[i];
        out.push_back({mepc::to_std(it.label), mepc::to_std(it.insert_text), static_cast<JsLspKind>(it.kind),
                       mepc::to_std(it.detail), mepc::to_std(it.documentation), it.replace_start, it.replace_end});
    }
    js_lsp_items_free(&a);
    return out;
}

struct JsLspHoverInfo {
    bool found = false;
    std::string text;
    JsLspRange range = {0, 0, 0, 0};
};

inline JsLspHoverInfo JsLspHover(const JsLspDocument &doc, int line, int col) {
    JsLspHoverResult h;
    js_lsp_hover_init(&h);
    js_lsp_hover(doc.doc, line, col, &h);
    JsLspHoverInfo out{h.found, mepc::to_std(h.text), h.range};
    js_lsp_hover_free(&h);
    return out;
}

struct JsLspSignatureHelp {
    bool found = false;
    std::string label;
    std::vector<std::string> params;
    std::string documentation;
    int active_param = 0;
    struct Overload {
        std::string label;
        std::vector<std::string> params;
        std::string documentation;
    };
    std::vector<Overload> overloads;
    int active_signature = 0;
};

inline JsLspSignatureHelp JsLspSignatureAt(const JsLspDocument &doc, int line, int col) {
    JsLspSigHelp s;
    js_lsp_sig_init(&s);
    js_lsp_signature_at(doc.doc, line, col, &s);
    JsLspSignatureHelp out;
    out.found = s.found;
    out.label = mepc::to_std(s.label);
    out.params = mepc::to_std(s.params);
    out.documentation = mepc::to_std(s.documentation);
    out.active_param = s.active_param;
    for (size_t i = 0; i < s.overloads.len; i++) {
        const JsLspOverload &o = s.overloads.items[i];
        out.overloads.push_back({mepc::to_std(o.label), mepc::to_std(o.params), mepc::to_std(o.documentation)});
    }
    out.active_signature = s.active_signature;
    js_lsp_sig_free(&s);
    return out;
}

struct JsLspLocation {
    JsLspRange range;
};

inline std::vector<JsLspLocation> JsLspDefinition(const JsLspDocument &doc, int line, int col) {
    JsLspRangeArray a = ARRAY_INIT;
    js_lsp_definition(doc.doc, line, col, &a);
    std::vector<JsLspLocation> out;
    for (size_t i = 0; i < a.len; i++) out.push_back({a.items[i]});
    free(a.items);
    return out;
}

struct JsLspReference {
    JsLspRange range;
    bool is_definition = false;
    bool is_write = false;
};

inline std::vector<JsLspReference> JsLspReferences(const JsLspDocument &doc, int line, int col) {
    JsLspRefArray a = ARRAY_INIT;
    js_lsp_references(doc.doc, line, col, &a);
    std::vector<JsLspReference> out;
    for (size_t i = 0; i < a.len; i++) out.push_back({a.items[i].range, a.items[i].is_definition, a.items[i].is_write});
    free(a.items);
    return out;
}

struct JsLspTextEdit {
    JsLspRange range;
    std::string new_text;
};

struct JsLspRenameTarget {
    bool found = false;
    JsLspRange range = {0, 0, 0, 0};
    std::string placeholder;
};

inline JsLspRenameTarget JsLspPrepareRename(const JsLspDocument &doc, int line, int col) {
    JsLspRenameResult r;
    js_lsp_rename_result_init(&r);
    js_lsp_prepare_rename(doc.doc, line, col, &r);
    JsLspRenameTarget out{r.found, r.range, mepc::to_std(r.placeholder)};
    js_lsp_rename_result_free(&r);
    return out;
}

inline std::vector<JsLspTextEdit> JsLspRename(const JsLspDocument &doc, int line, int col,
                                              const std::string &new_name, std::string *error) {
    JsLspEditArray a = ARRAY_INIT;
    Str err = STR_INIT;
    if (!js_lsp_rename(doc.doc, line, col, mepc::sv(new_name), &a, &err)) *error = mepc::to_std(err);
    str_free(&err);
    std::vector<JsLspTextEdit> out;
    for (size_t i = 0; i < a.len; i++) out.push_back({a.items[i].range, mepc::to_std(a.items[i].new_text)});
    js_lsp_edits_free(&a);
    return out;
}

enum class JsLspSymbolKind {
    File = 1, Module = 2, Namespace = 3, Class = 5, Method = 6, Property = 7, Field = 8, Constructor = 9,
    Enum = 10, Interface = 11, Function = 12, Variable = 13, Constant = 14, String = 15, Number = 16, Boolean = 17,
    Array = 18, Object = 19, Key = 20, Null = 21, EnumMember = 22, Struct = 23, TypeParameter = 26,
};

struct JsLspSymbol {
    std::string name;
    std::string detail;
    JsLspSymbolKind kind = JsLspSymbolKind::Variable;
    JsLspRange range;
    JsLspRange sel_range;
    int parent = -1;
};

inline std::vector<JsLspSymbol> JsLspSymbols(const JsLspDocument &doc) {
    JsLspSymArray a = ARRAY_INIT;
    js_lsp_symbols(doc.doc, &a);
    std::vector<JsLspSymbol> out;
    for (size_t i = 0; i < a.len; i++) {
        const JsLspSym &s = a.items[i];
        out.push_back({mepc::to_std(s.name), mepc::to_std(s.detail), static_cast<JsLspSymbolKind>(s.kind), s.range,
                       s.sel_range, s.parent});
    }
    js_lsp_syms_free(&a);
    return out;
}

struct JsLspFold {
    int start_line = 0, end_line = 0;
    std::string kind;
};

inline std::vector<JsLspFold> JsLspFolds(const JsLspDocument &doc) {
    JsLspFoldRangeArray a = ARRAY_INIT;
    js_lsp_folds(doc.doc, &a);
    std::vector<JsLspFold> out;
    for (size_t i = 0; i < a.len; i++) out.push_back({a.items[i].start_line, a.items[i].end_line, a.items[i].kind});
    free(a.items);
    return out;
}

#endif  // __cplusplus

#endif  // MEP_JS_LSP_H
