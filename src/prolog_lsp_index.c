#include "prolog_lsp_index.h"

#include "base/array.h"

typedef ARRAY(int) Positions;

void prolog_predicate_index_init(PrologPredicateIndex *index) {
    strmap_init(&index->predicates, sizeof(int));
    strmap_init(&index->names, sizeof(Positions));
    strmap_init(&index->docs, sizeof(int));
    strmap_init(&index->exports, sizeof(bool));
    strmap_init(&index->discontiguous, sizeof(bool));
    strmap_init(&index->groups, sizeof(int));
    strmap_init(&index->declarations, sizeof(Str));
}

void prolog_predicate_index_free(PrologPredicateIndex *index) {
    for (size_t i = 0; i < strmap_len(&index->names); ++i) {
        Positions *positions = strmap_value_at(&index->names, i);
        array_free(positions);
    }
    strmap_free(&index->predicates);
    strmap_free(&index->names);
    strmap_free(&index->docs);
    strmap_free(&index->exports);
    strmap_free(&index->discontiguous);
    strmap_free(&index->groups);
    for (size_t i = 0; i < strmap_len(&index->declarations); ++i) {
        str_free(strmap_value_at(&index->declarations, i));
    }
    strmap_free(&index->declarations);
}

int prolog_predicate_index_group(PrologPredicateIndex *index, StrView key, bool qualified, int position, bool *added) {
    int *entry = strmap_put(&index->groups, key, added);
    if (*added) {
        *entry = position;
        if (!qualified) {
            int *predicate = strmap_put(&index->predicates, key, NULL);
            *predicate = position;
        }
    }
    return *entry;
}

void prolog_predicate_index_declare(PrologPredicateIndex *index, StrView key, StrView kind) {
    Str *entry = strmap_put(&index->declarations, key, NULL);
    str_set(entry, kind);
    if (sv_eq_cstr(kind, "discontiguous")) strmap_put(&index->discontiguous, key, NULL);
}

StrView prolog_predicate_index_declaration(const PrologPredicateIndex *index, StrView key) {
    const Str *kind = strmap_get(&index->declarations, key);
    return kind ? str_view(kind) : SV_LIT("");
}

void prolog_predicate_index_add_name(PrologPredicateIndex *index, StrView name, int position) {
    Positions *positions = strmap_put(&index->names, name, NULL);
    array_push(positions, position);
}

void prolog_predicate_index_add_doc(PrologPredicateIndex *index, StrView key, int position) {
    bool added;
    int *entry = strmap_put(&index->docs, key, &added);
    if (added) *entry = position;
}

static int find_position(const StrMap *map, StrView key) {
    const int *position = strmap_get(map, key);
    return position ? *position : -1;
}

int prolog_predicate_index_find(const PrologPredicateIndex *index, StrView key) {
    return find_position(&index->predicates, key);
}

int prolog_predicate_index_doc(const PrologPredicateIndex *index, StrView key) {
    return find_position(&index->docs, key);
}

PrologPredicateMatches prolog_predicate_index_name(const PrologPredicateIndex *index, StrView name) {
    const Positions *positions = strmap_get(&index->names, name);
    return positions ? (PrologPredicateMatches){positions->items, positions->len} : (PrologPredicateMatches){0};
}
