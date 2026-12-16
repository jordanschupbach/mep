#ifndef MEP_SCHEME_LSP_INTERNAL_H
#define MEP_SCHEME_LSP_INTERNAL_H
#include "scheme_lsp.h"
#include "scheme_lsp_names.h"
#include "indexed_lsp_text.h"

typedef enum {
    BK_GLOBAL,
    BK_FUNCTION,
    BK_MACRO,
    BK_RECORD,
    BK_LEXICAL,
    BK_DESTRUCTURED,
    BK_PARAM,
    BK_INTERNAL,
    BK_PATTERN,
    BK_LOOP_NAME
} BK;
typedef struct {
    int first, second;
} Clause;
typedef ARRAY(Clause) Clauses;
typedef struct {
    bool known;
    Clauses clauses;
} Arity;
typedef struct {
    StrView name;
    BK kind;
    int node;
    SchemeRange range, def_range;
    int scope, reads, def_count;
    bool assigned, exported;
    Arity arity;
    StrView sig, origin, doc;
} Binding;
typedef struct {
    int parent;
    SchemeRange range;
    SchemeIndices bindings;
    bool opaque;
} Scope;
typedef struct {
    int node;
    SchemeRange range;
    int binding;
    bool def;
} Occ;

struct IndexedDocument {
    Arena arena;
    IndexedWorkspace *workspace;
    StrView path;
    IndexedStrings lines;
    SchemeReadResult read;
    ARRAY(Scope) scopes;
    ARRAY(Binding) bindings;
    ARRAY(Occ) occs;
    // Dense node indices, -1 when absent.
    int *occ_of_node, *def_binding;
    IndexedDiagnostics diags;
    bool guile_visible, unknown_imports, declares_imports;
    IndexedStrings modules, other_modules;
    SchemeIndices export_nodes;
    int in_macro_use, in_cond_expand;
};
typedef struct {
    const SchemeVocabEntry *begin, *end;
} SchemeVocabSpan;
StrView scheme_binding_title(Arena *a, const Binding *b);
SchemeVocabSpan scheme_vocab(StrView name);
bool scheme_has(IndexedStrings names, StrView key);
static inline IndexedRange to_lsp(SchemeRange r) {
    return (IndexedRange){r.line, r.col, r.end_line, r.end_col};
}
static inline bool pos_less(int l1, int c1, int l2, int c2) {
    return l1 < l2 || (l1 == l2 && c1 < c2);
}
#endif
