#ifndef MEP_CLOJURE_LSP_ANALYSIS_H
#define MEP_CLOJURE_LSP_ANALYSIS_H

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "clojure_lsp.h"
#include "clojure_reader.h"

// The shared analysis behind every feature of mep-clojure-lsp: one walk
// over the reader's tree that knows what clojure.core's special forms and
// macros bind and evaluate, producing the file's namespace model, its vars,
// every binding with its scope, and every symbol occurrence resolved to
// what it names. clojure_lsp.c (features) and clojure_lsp_diagnostics.c
// (lints) read the result; nothing here reports anything itself except the
// shape errors the walk meets (an odd binding vector, `(if)` with one form).
//
// Every string of an analysis is a view into its reader result, its lines,
// or its arena; clj_analysis_free releases them all.

#ifdef __cplusplus
extern "C" {
#endif

// What an occurrence of a symbol names.
typedef enum CljTarget {
    CLJ_TARGET_LOCAL,        // a binding in scope (`binding` holds which)
    CLJ_TARGET_FILE_VAR,     // a var this file defines (`var` holds which)
    CLJ_TARGET_CORE_VAR,     // clojure.core or another shipped namespace, or a special form
    CLJ_TARGET_PROJECT_VAR,  // a var another file of the project defines
    CLJ_TARGET_OTHER_VAR,    // `alias/x` or a referred name in a namespace this server does not know
    CLJ_TARGET_CLASS,        // a Java class, interop (`.method`, `Foo.`, `Foo/bar`), or a record/type name
    CLJ_TARGET_SPECIAL,      // a name only meaningful in place: `&`, `catch`, `finally`, `%`
    CLJ_TARGET_UNRESOLVED,
} CljTarget;

typedef struct CljBinding {
    StrView name;
    int node;  // the symbol that binds it
    CljRange range;
    CljRange scope;    // where it is visible
    const char *kind;  // "let", "param", "fn-name", "for", "catch", "field", "macro", "loop", "letfn", "impl"
    int uses;
    bool soft;              // bound by an unknown macro's vector (no unused report)
    bool exempt;            // `_x`, `&form`, a protocol impl's or defmethod's params...
    bool destructured_key;  // from {:keys [...]}
} CljBinding;

typedef struct CljArity {
    int fixed;
    bool variadic;
} CljArity;

typedef ARRAY(StrView) CljViews;

typedef struct CljFileVar {
    StrView name;
    const char *kind;  // "defn", "defmacro", "def", "defonce", "defmulti", "defprotocol", "protocol-method",
                       // "defrecord", "deftype", "definterface", "declare", "defstruct", "deftest", "definline",
                       // "defn-", "constructor", "def-macro" (a library's def...)
    int name_node;
    int form;  // the defining form
    int top;   // index of the top-level form it is in
    CljRange range;       // the name
    CljRange form_range;
    CljViews arglists;    // "[x y]", "[x & more]" (an :arglists in the metadata wins)
    ARRAY(CljArity) arities;  // from the real parameter vectors
    StrView doc;
    bool is_private;
    bool declared_only;   // a `declare`
    bool in_comment;
    bool other_platform;  // defined in a :cljs (or other non-JVM) reader-conditional branch
    StrView parent;       // a protocol method's protocol, a record's constructor's record
    int uses;
    int next_same;        // the next var of the same name, -1 for none
} CljFileVar;

typedef struct CljOccurrence {
    StrView text;  // as written
    int node;
    CljRange range;
    CljTarget target;
    int binding;   // LOCAL
    int var;       // FILE_VAR
    StrView ns;    // CORE_VAR / PROJECT_VAR / OTHER_VAR: the namespace; CLASS: the class
    StrView name;  // the var's name
    bool is_definition;
    bool in_comment;     // inside (comment ...)
    bool checked;        // the name checks apply here
    int top;
    bool alias_unknown;  // `x/y` with `x` neither an alias nor a namespace
    bool not_public;     // `ns/x` naming a private var of a shipped namespace
} CljOccurrence;

// A call `(f a b)`, for argument counts.
typedef struct CljCall {
    int node;  // the list
    int head;  // the occurrence of the head symbol
    int argc;  // after threading macros inserted theirs
    bool checked;
} CljCall;

typedef struct CljRequire {
    StrView ns;
    StrView alias;
    int node;        // the namespace symbol
    int alias_node;  // the alias symbol
    CljNodeIndices refer_nodes;
    bool refer_all;
    bool is_use;
    bool side_effect;  // no alias, no refer: loaded for what it does
} CljRequire;

typedef struct CljShape {
    CljRange range;
    CljLspSeverity severity;
    const char *code;
    StrView message;
} CljShape;

typedef struct CljVarChain {
    int first, last;
} CljVarChain;

typedef struct CljAnalysis {
    Arena arena;
    CljReadResult read;
    const StrView *lines;  // borrowed from the caller
    size_t line_count;
    StrView path;
    StrView ext;  // "clj", "cljc", "cljs", "edn", "bb", ...
    const CljProject *project;

    StrView ns_name;
    int ns_form;
    int ns_name_node;
    bool has_in_ns;  // (in-ns 'x) without this file defining x

    StrMap aliases;  // alias -> StrView namespace
    StrMap refers;   // name -> StrView namespace
    StrMap renames;  // local name -> StrView core name (:refer-clojure :rename)
    ARRAY(CljRequire) reqs;
    StrMap refer_all;  // set: namespaces referred whole (:refer :all, :use)
    StrMap core_excluded;
    bool core_only;
    StrMap core_only_names;
    StrMap imports;  // set: simple class names imported

    ARRAY(CljFileVar) vars;
    StrMap var_index;  // name -> CljVarChain
    ARRAY(CljBinding) bindings;
    ARRAY(CljOccurrence) occs;
    ARRAY(CljCall) calls;
    ARRAY(CljShape) shape;  // errors the walk met
    CljNodeIndices keywords;       // keyword nodes, for completion
    CljNodeIndices comment_forms;  // (comment ...) forms
    bool clj_checks;    // the name checks are worth running in this file
    bool own_vocab_ns;  // the file is one of Clojure's own namespaces (clojure.core...)
} CljAnalysis;

/** @brief Reads and analyzes a file. `lines` must outlive the analysis. */
void clj_analyze(CljAnalysis *a, const StrView *lines, size_t count, StrView path, const CljProject *project);
void clj_analysis_free(CljAnalysis *a);

/** @brief The occurrence whose symbol covers (line, col), or -1. */
int clj_occurrence_at(const CljAnalysis *a, int line, int col);
/** @brief The innermost list containing (line, col), or -1. */
int clj_list_at(const CljAnalysis *a, int line, int col);
/** @brief The names in scope at a position: locals innermost first (caller frees). */
CljNodeIndices clj_locals_at(const CljAnalysis *a, int line, int col);
/** @brief The first file var named `name` (then follow next_same), or -1. */
int clj_first_var_named(const CljAnalysis *a, StrView name);
/** @brief How many file vars are named `name`. */
size_t clj_count_vars_named(const CljAnalysis *a, StrView name);
/** @brief The extension of a path, lowercased ("clj", "cljc", ...); "clj" when there is none (arena-owned). */
StrView clj_extension(Arena *arena, StrView path);
/** @brief The text of a node as written, appended to `out`. */
void clj_node_text(const CljAnalysis *a, int node, Str *out);
/** @brief Whether a position comes before another. */
bool clj_before(CljRange a, CljRange b);
/** @brief A sorted (bytewise) view of a string-keyed map's entry indices (caller frees). */
size_t *clj_sorted(const StrMap *m);
/** @brief The StrView value of a map entry, or NULL. */
const StrView *clj_map_view(const StrMap *m, StrView key);

#ifdef __cplusplus
}
#endif

#endif  // MEP_CLOJURE_LSP_ANALYSIS_H
