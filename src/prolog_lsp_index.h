#ifndef MEP_PROLOG_LSP_INDEX_H
#define MEP_PROLOG_LSP_INDEX_H

#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrMap predicates, names, docs, exports, discontiguous, groups, declarations;
} PrologPredicateIndex;

typedef struct {
    const int *items;
    size_t len;
} PrologPredicateMatches;

void prolog_predicate_index_init(PrologPredicateIndex *index);
void prolog_predicate_index_free(PrologPredicateIndex *index);
int prolog_predicate_index_group(PrologPredicateIndex *index, StrView key, bool qualified, int position, bool *added);
void prolog_predicate_index_declare(PrologPredicateIndex *index, StrView key, StrView kind);
StrView prolog_predicate_index_declaration(const PrologPredicateIndex *index, StrView key);
void prolog_predicate_index_add_name(PrologPredicateIndex *index, StrView name, int position);
void prolog_predicate_index_add_doc(PrologPredicateIndex *index, StrView key, int position);
int prolog_predicate_index_find(const PrologPredicateIndex *index, StrView key);
int prolog_predicate_index_doc(const PrologPredicateIndex *index, StrView key);
PrologPredicateMatches prolog_predicate_index_name(const PrologPredicateIndex *index, StrView name);

#ifdef __cplusplus
}
#endif
#endif
