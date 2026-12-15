#ifndef MEP_LISP_LSP_SCOPE_H
#define MEP_LISP_LSP_SCOPE_H

#include "base/map.h"
#include "lisp_reader_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispScopeNamespace {
    LISP_SCOPE_VAR, LISP_SCOPE_FUNC, LISP_SCOPE_BLOCK, LISP_SCOPE_TAG, LISP_SCOPE_TYPE, LISP_SCOPE_DATA,
} LispScopeNamespace;

typedef struct LispLexicalScope {
    int parent;
    LispReaderRange range;
    LispReaderIndices bindings;
} LispLexicalScope;

typedef struct LispOccurrence {
    int node;
    LispScopeNamespace ns;
    LispReaderRange range;
    int binding;
    int scope;
    bool write, call, def, checked, in_template;
} LispOccurrence;

typedef struct LispBindingUses {
    int reads, checked_reads, writes;
} LispBindingUses;

typedef struct LispUnresolvedName {
    int node;
    LispReaderRange range;
} LispUnresolvedName;

typedef struct LispScopeIndex {
    ARRAY(LispLexicalScope) scopes;
    ARRAY(LispOccurrence) occurrences;
    ARRAY(LispBindingUses) uses;
    ARRAY(LispReaderRange) read_evals;
    ARRAY(LispReaderRange) capturing_calls;
    ARRAY(LispUnresolvedName) unknown_calls;
    ARRAY(LispUnresolvedName) unknown_writes;
} LispScopeIndex;

typedef struct LispBindingName {
    StrView name;
    LispScopeNamespace ns;
    int scope;
    int node;
} LispBindingName;

typedef LispBindingName (*LispBindingNameAt)(const void *bindings, int id);

typedef struct LispScopeReference {
    LispReaderRange range;
    bool write, definition;
} LispScopeReference;

typedef ARRAY(LispScopeReference) LispScopeReferences;

int lisp_scope_symbol_at(const LispReaderTree *tree, int line, int col);
int lisp_scope_binding_at(const LispScopeIndex *index, const LispReaderTree *tree, const void *bindings,
                          LispBindingNameAt at, int line, int col, int *node);
LispScopeReferences lisp_scope_references(const LispScopeIndex *index, const LispReaderTree *tree, const void *bindings,
                                         LispBindingNameAt at, int line, int col);

void lisp_scope_index_free(LispScopeIndex *index);
int lisp_scope_add(LispScopeIndex *index, int parent, LispReaderRange range);
void lisp_scope_add_binding(LispScopeIndex *index, int scope, int binding);
int lisp_scope_add_occurrence(LispScopeIndex *index, LispOccurrence occurrence);
void lisp_scope_drop_occurrence(LispScopeIndex *index);
int lisp_scope_occurrence_at(const LispScopeIndex *index, int node);
void lisp_scope_count_use(LispScopeIndex *index, int binding, bool write, bool checked);
/** @brief Resolves and counts late uses once the scope walk has visited all forms. */
void lisp_scope_resolve(LispScopeIndex *index, const LispReaderTree *tree, const StrMap *own_packages,
                        const void *bindings, LispBindingNameAt at);
/** @brief Looks up the most recent matching binding, optionally walking outward. */
int lisp_scope_lookup(const LispScopeIndex *index, const void *bindings, LispBindingNameAt at,
                      StrView name, LispScopeNamespace ns, int scope, bool inherit);
/** @brief Finds the earliest global binding in a particular namespace. */
int lisp_scope_first_global(const LispScopeIndex *index, const void *bindings, LispBindingNameAt at,
                            StrView name, LispScopeNamespace ns);
/** @brief Finds the earliest global matching a name, preferring a function binding. */
int lisp_scope_global_by_name(const LispScopeIndex *index, const void *bindings, LispBindingNameAt at, StrView name);

#ifdef __cplusplus
}
#endif
#endif
