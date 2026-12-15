#ifndef MEP_CLOJURE_LSP_H
#define MEP_CLOJURE_LSP_H

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "clojure_lsp_core_names.h"
#include "clojure_reader.h"

// The analysis half of mep's own Clojure language server (the wire half is
// clojure_lsp_server.c, the `mep-clojure-lsp` binary, also a command-line
// linter with `--lint`). No JVM is started and nothing is evaluated: the
// file is read by clojure_reader.h and analyzed here, with clojure.core and
// the namespaces that ship with Clojure known from a table generated from
// Clojure itself (clojure_lsp_core_names.c).
//
// Scope, named rather than silently omitted:
//   - One file at a time, plus what the rest of the project defines when
//     the caller passes a CljProject (the server indexes the workspace's
//     .clj/.cljc files): its namespaces' public vars, their arglists and
//     docstrings, and where they are.
//   - Macros are not expanded. clojure.core's are known form by form (what
//     `let`, `fn`, `for`, `defrecord`, `case`, `->`... bind and evaluate).
//     A call this server cannot identify -- a library's macro, say -- is
//     walked as code, and every symbol written in a vector among its
//     arguments counts as bound inside it (`go-loop [x 1]`, `are [x y]`):
//     the common shape of a macro that binds names.
//   - The name checks (unresolved symbol, namespace or var) run on Clojure
//     code: a .clj/.bb file, or the :clj and :default branches of a .cljc
//     one -- not on ClojureScript, whose cljs.core and js/ interop this
//     server does not know -- and they calibrate themselves to the file:
//     a file that :use's or :refer :all's a namespace the server does not
//     know, or has more than five names it cannot place, is part of a
//     context it cannot see, and gets none.
//
// Positions are 0-based lines and 0-based byte columns.

#ifdef __cplusplus
extern "C" {
#endif

// Every function taking `lines` reads the document as one entry per line
// (no trailing newlines); `path` may be empty.

// --- The project ---------------------------------------------------------

typedef struct CljProjectVar {
    Str ns, name;
    const char *kind;  // "function", "macro", "var"
    Str arglists;      // one per line: "[x]\n[x y]"
    Str doc;
    Str path;          // the file defining it
    CljRange range;    // its name there
    bool is_private;
} CljProjectVar;

typedef struct CljProject {
    ARRAY(CljProjectVar) vars;
    StrMap ns_paths;  // namespace -> Str, the file declaring it
} CljProject;

void clj_project_init(CljProject *project);
void clj_project_free(CljProject *project);
/** @brief Adds (or replaces) what one file declares: its namespace and its vars. */
void clj_project_add_file(CljProject *project, StrView path, const StrView *lines, size_t count);

// --- Diagnostics -----------------------------------------------------------

typedef enum CljLspSeverity {
    CLJ_LSP_ERROR = 1,
    CLJ_LSP_WARNING = 2,
    CLJ_LSP_INFORMATION = 3,
    CLJ_LSP_HINT = 4,
} CljLspSeverity;

typedef struct CljLspDiagnostic {
    CljRange range;
    CljLspSeverity severity;
    const char *code;  // static
    Str message;
} CljLspDiagnostic;

typedef ARRAY(CljLspDiagnostic) CljLspDiagnostics;

/**
 * @brief Lints a Clojure file: reader errors, then the compiler's own errors this server can see (an unresolved
 *        name, a use before its definition, a wrong argument count, a malformed binding form), then style.
 * @param path the file's path: its extension decides .clj/.cljc/.cljs/.edn, and the `ns` name is checked against it
 */
CljLspDiagnostics clj_lsp_diagnostics(const StrView *lines, size_t count, StrView path, const CljProject *project);
void clj_lsp_diagnostics_free(CljLspDiagnostics *diagnostics);

/** @brief One diagnostic as `--lint` prints it: `path:line:col: severity: message [code]` (1-based). */
Str clj_lsp_format_diagnostic(StrView path, const CljLspDiagnostic *d);

/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool clj_lsp_diagnostic_fails(const CljLspDiagnostic *d);

// --- Completion --------------------------------------------------------------

typedef enum CljLspKind {
    CLJ_KIND_TEXT = 1,
    CLJ_KIND_METHOD = 2,
    CLJ_KIND_FUNCTION = 3,
    CLJ_KIND_FIELD = 5,
    CLJ_KIND_VARIABLE = 6,
    CLJ_KIND_CLASS = 7,
    CLJ_KIND_INTERFACE = 8,
    CLJ_KIND_MODULE = 9,
    CLJ_KIND_KEYWORD = 14,
    CLJ_KIND_SNIPPET = 15,
    CLJ_KIND_CONSTANT = 21,
    CLJ_KIND_STRUCT = 22,
    CLJ_KIND_OPERATOR = 24,
} CljLspKind;

typedef struct CljLspCompletionItem {
    Str label, insert_text;
    CljLspKind kind;
    Str detail, documentation;
    int replace_start, replace_end;  // byte columns on the request's line
    Str sort_text;
} CljLspCompletionItem;

typedef ARRAY(CljLspCompletionItem) CljLspCompletions;

/**
 * @brief Completions at a cursor: locals in scope first, then the file's vars, referred names, clojure.core
 *        and special forms; after `alias/`, that namespace's public vars; after `:`, the keywords the file uses;
 *        after `(:require [`, namespace names.
 */
CljLspCompletions clj_lsp_completions(const StrView *lines, size_t count, int line, int col, StrView path,
                                      const CljProject *project);
void clj_lsp_completions_free(CljLspCompletions *items);

// --- Hover ---------------------------------------------------------------------

typedef struct CljLspHoverInfo {
    bool found;
    Str text;  // markdown
    CljRange range;
} CljLspHoverInfo;

/** @brief What the symbol under the cursor is: its arglists and docstring, its namespace, or the local it names. */
CljLspHoverInfo clj_lsp_hover(const StrView *lines, size_t count, int line, int col, StrView path,
                              const CljProject *project);

// --- Signature help --------------------------------------------------------------

typedef struct CljLspSignature {
    Str label;       // "(assoc map key val & kvs)"
    StrList params;  // substrings of `label`
} CljLspSignature;

typedef struct CljLspSignatureHelp {
    bool found;
    ARRAY(CljLspSignature) signatures;  // one per arity
    int active_signature;
    int active_param;
    Str documentation;
} CljLspSignatureHelp;

/** @brief The arglists of the function the cursor is in a call to, the matching arity and argument active. */
CljLspSignatureHelp clj_lsp_signatures(const StrView *lines, size_t count, int line, int col, StrView path,
                                       const CljProject *project);
void clj_lsp_signature_help_free(CljLspSignatureHelp *help);

// --- Symbols, folds ------------------------------------------------------------

typedef enum CljLspSymbolKind {
    CLJ_SYMBOL_MODULE = 2,
    CLJ_SYMBOL_NAMESPACE = 3,
    CLJ_SYMBOL_CLASS = 5,
    CLJ_SYMBOL_METHOD = 6,
    CLJ_SYMBOL_FIELD = 8,
    CLJ_SYMBOL_INTERFACE = 11,
    CLJ_SYMBOL_FUNCTION = 12,
    CLJ_SYMBOL_VARIABLE = 13,
    CLJ_SYMBOL_CONSTANT = 14,
    CLJ_SYMBOL_STRUCT = 23,
} CljLspSymbolKind;

typedef struct CljLspSymbol {
    Str name, detail;
    CljLspSymbolKind kind;
    CljRange range, sel_range;
    int parent;
} CljLspSymbol;

typedef ARRAY(CljLspSymbol) CljLspSymbols;

/** @brief The outline: the namespace, then each definition; a protocol's methods and a record's fields under it. */
CljLspSymbols clj_lsp_symbols(const StrView *lines, size_t count);
void clj_lsp_symbols_free(CljLspSymbols *symbols);

typedef struct CljLspFold {
    int start_line, end_line;
    const char *kind;  // "" or "comment"
} CljLspFold;

typedef ARRAY(CljLspFold) CljLspFolds;

/** @brief Every multi-line form, and runs of comment lines. */
CljLspFolds clj_lsp_folds(const StrView *lines, size_t count);

// --- Navigation ------------------------------------------------------------------

typedef struct CljLspLocation {
    bool found;
    Str path;  // "" for the file itself
    CljRange range;
} CljLspLocation;

/** @brief Where the name under the cursor is defined: a local's binding, the file's def, a project var. */
CljLspLocation clj_lsp_definition(const StrView *lines, size_t count, int line, int col, StrView path,
                                  const CljProject *project);

typedef struct CljLspReference {
    CljRange range;
    bool is_definition;
} CljLspReference;

typedef ARRAY(CljLspReference) CljLspReferences;

/** @brief Every occurrence in the file of the local or var under the cursor (a local: in its scope). */
CljLspReferences clj_lsp_references(const StrView *lines, size_t count, int line, int col, StrView path);

typedef struct CljLspRenameTarget {
    bool found;
    CljRange range;
    Str placeholder;
} CljLspRenameTarget;

/** @brief The name prepareRename offers: a local, or one of the file's own vars; not core, not a keyword. */
CljLspRenameTarget clj_lsp_prepare_rename(const StrView *lines, size_t count, int line, int col, StrView path);

typedef struct CljLspTextEdit {
    CljRange range;
    Str new_text;
} CljLspTextEdit;

typedef ARRAY(CljLspTextEdit) CljLspTextEdits;

/** @brief The edits renaming the local or var under the cursor in this file; on failure none, and `*error`
 *         (if non-NULL) says why. */
CljLspTextEdits clj_lsp_rename(const StrView *lines, size_t count, int line, int col, StrView new_name, Str *error,
                               StrView path);
void clj_lsp_text_edits_free(CljLspTextEdits *edits);

// --- Vocabulary (exposed for tests) ------------------------------------------------

/** @brief A var (public or private) of clojure.core or another shipped namespace, or a special form (ns "");
 *         NULL if unknown. */
const CljCoreName *clj_lsp_core_var(StrView ns, StrView name);

/** @brief Every public var of a shipped namespace (none for one this server does not know): a borrowed array. */
const CljCoreName *const *clj_lsp_namespace_vars(StrView ns, size_t *count);

#ifdef __cplusplus
}
#endif

#endif  // MEP_CLOJURE_LSP_H
