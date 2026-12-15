#ifndef MEP_PROLOG_LSP_TREE_H
#define MEP_PROLOG_LSP_TREE_H

#include "base/array.h"
#include "base/str.h"
#include "tree_sitter/api.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(TSNode) PrologNodes;
typedef struct {
    StrView op;
    bool prefix, paren;
    TSNode left, right;
} PrologOperator;

typedef struct {
    TSNode head, body, term;
    StrView neck;
    Str qualifier;
} PrologClause;

typedef struct {
    TSNode name_node;
    StrView name, qualifier;
    int arity;
    bool head, indicator;
} PrologOccurrence;

typedef void (*PrologOccurrenceFn)(void *context, const PrologOccurrence *occurrence);
void prolog_walk_occurrences(StrView source, TSNode item, PrologOccurrenceFn fn, void *context);

typedef struct {
    Str name, qualifier, key;
    StrView head;
    int arity, line, col, end_col, first, last;
    bool dcg;
} PrologPredicateClause;

bool prolog_lsp_predicate_clause(StrView source, TSNode node, PrologPredicateClause *out);
void prolog_lsp_predicate_clause_free(PrologPredicateClause *clause);

bool prolog_node_callable(StrView source, TSNode node, Str *name, int *arity, TSNode *name_node);
bool prolog_node_indicator(StrView source, TSNode node, Str *name, int *arity);
void prolog_node_clause(StrView source, TSNode node, PrologClause *out);
PrologNodes prolog_node_comma_items(StrView source, TSNode node);

typedef struct {
    int start_line, end_line;
    const char *kind;
} PrologFold;
typedef ARRAY(PrologFold) PrologFolds;

PrologFolds prolog_lsp_clause_folds(StrView source, const TSTree *tree);
void prolog_lsp_folds_free(PrologFolds *folds);

typedef enum {
    PROLOG_DIRECTIVE_OTHER, PROLOG_DIRECTIVE_CONSULT, PROLOG_DIRECTIVE_MODULE,
    PROLOG_DIRECTIVE_IMPORT, PROLOG_DIRECTIVE_DECLARE,
} PrologDirectiveKind;

typedef struct {
    TSNode body;
    Str name;
    PrologNodes args;
    PrologDirectiveKind kind;
    bool selective;
} PrologDirective;

bool prolog_lsp_declaration_name(StrView name);
void prolog_lsp_directive(StrView source, TSNode node, PrologDirective *out);
void prolog_lsp_directive_free(PrologDirective *directive);
void prolog_lsp_import_spec(StrView source, TSNode node, Str *library, Str *path);

bool prolog_node_is(TSNode node, const char *type);
StrView prolog_node_text(StrView source, TSNode node);
PrologNodes prolog_node_children(TSNode node);
PrologNodes prolog_node_terms(TSNode node);
PrologNodes prolog_node_arguments(TSNode node);
PrologNodes prolog_node_list_items(TSNode node);
PrologNodes prolog_node_variables(TSNode node);
void prolog_nodes_free(PrologNodes *nodes);
void prolog_node_operator(StrView source, TSNode node, PrologOperator *out);
TSNode prolog_top_level_at(const TSTree *tree, size_t offset);
TSNode prolog_node_at(const TSTree *tree, StrView text, int line, int col);

#ifdef __cplusplus
}
#endif
#endif
