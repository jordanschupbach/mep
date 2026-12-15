#include "fortran_lsp_indexes.h"

typedef ARRAY(int) ComponentArray;

void fortran_lsp_indexes_init(FortranLspIndexes *indexes) {
    *indexes = (FortranLspIndexes){0};
    intmap_init(&indexes->components, sizeof(ComponentArray));
    intmap_init(&indexes->trailing_docs, sizeof(Str));
}

void fortran_lsp_indexes_free(FortranLspIndexes *indexes) {
    for (size_t i = 0; i < intmap_len(&indexes->components); i++) {
        ComponentArray *components = intmap_value_at(&indexes->components, i);
        array_free(components);
    }
    for (size_t i = 0; i < intmap_len(&indexes->trailing_docs); i++) {
        str_free(intmap_value_at(&indexes->trailing_docs, i));
    }
    array_free(&indexes->groups);
    array_free(&indexes->references);
    intmap_free(&indexes->components);
    intmap_free(&indexes->trailing_docs);
}

void fortran_lsp_add_component(FortranLspIndexes *indexes, int owner, int symbol) {
    ComponentArray *group = intmap_put(&indexes->components, (uint64_t)(uint32_t)owner, NULL);
    array_push(group, symbol);
    array_clear(&indexes->groups);
}

FortranResolveComponents fortran_lsp_components(const FortranLspIndexes *indexes, int owner) {
    const ComponentArray *group = intmap_get(&indexes->components, (uint64_t)(uint32_t)owner);
    return group ? (FortranResolveComponents){group->items, group->len} : (FortranResolveComponents){0};
}

void fortran_lsp_seal_components(FortranLspIndexes *indexes) {
    array_clear(&indexes->groups);
    size_t count = intmap_len(&indexes->components);
    if (!count) return;
    size_t *order = intmap_sorted_order(&indexes->components);
    array_reserve(&indexes->groups, count);
    for (size_t i = 0; i < count; i++) {
        size_t index = order[i];
        const ComponentArray *members = intmap_value_at(&indexes->components, index);
        FortranOutlineMemberGroup group = {(int)intmap_key_at(&indexes->components, index),
                                           members->items, members->len};
        array_push(&indexes->groups, group);
    }
    free(order);
}

void fortran_lsp_add_reference(FortranLspIndexes *indexes, int stmt, const FortranResolveRef *ref, int symbol) {
    FortranLintRef item = {ref->name, ref->pos.line, ref->pos.col, ref->end.col, symbol, stmt, ref->kind};
    array_push(&indexes->references, item);
}

void fortran_lsp_set_trailing_doc(FortranLspIndexes *indexes, int line, StrView text) {
    Str *entry = intmap_put(&indexes->trailing_docs, (uint64_t)(uint32_t)line, NULL);
    str_set(entry, text);
}

bool fortran_lsp_get_trailing_doc(const FortranLspIndexes *indexes, int line, StrView *text) {
    const Str *entry = intmap_get(&indexes->trailing_docs, (uint64_t)(uint32_t)line);
    if (!entry) return false;
    *text = str_view(entry);
    return true;
}
