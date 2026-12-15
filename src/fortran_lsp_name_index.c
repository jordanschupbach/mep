#include "fortran_lsp_name_index.h"

#include <stdlib.h>

void fortran_name_index_init(FortranNameIndex *index) {
    *index = (FortranNameIndex){0};
    strmap_init(&index->entries, sizeof(int));
}

void fortran_name_index_free(FortranNameIndex *index) {
    free(index->order);
    index->order = NULL;
    strmap_free(&index->entries);
}

int fortran_name_index_get(const FortranNameIndex *index, StrView name) {
    const int *value = strmap_get(&index->entries, name);
    return value ? *value : -1;
}

void fortran_name_index_put(FortranNameIndex *index, StrView name, int value) {
    bool added;
    int *slot = strmap_put(&index->entries, name, &added);
    *slot = value;
    if (added && index->order) {
        free(index->order);
        index->order = NULL;
    }
}

void fortran_name_index_seal(FortranNameIndex *index) {
    if (!index->order && strmap_len(&index->entries)) index->order = strmap_sorted_order(&index->entries);
}

StrView fortran_name_index_at(const FortranNameIndex *index, size_t position, int *value) {
    size_t entry = index->order[position];
    *value = *(const int *)strmap_value_at(&index->entries, entry);
    return strmap_key_at(&index->entries, entry);
}
