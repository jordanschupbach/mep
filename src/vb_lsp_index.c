#include "vb_lsp_index.h"

#include <ctype.h>
#include <stdlib.h>

static Str lower_key(StrView text) {
    Str key = str_from(text);
    for (size_t i = 0; i < key.len; i++) key.ptr[i] = (char)tolower((unsigned char)key.ptr[i]);
    return key;
}

static void add_entry(StrMap *map, StrView name, int position) {
    Str key = lower_key(name);
    VbDeclIndices *indices = strmap_put(map, str_view(&key), NULL);
    array_push(indices, position);
    str_free(&key);
}

static void free_entries(StrMap *map) {
    for (size_t i = 0; i < strmap_len(map); i++) {
        VbDeclIndices *indices = strmap_value_at(map, i);
        array_free(indices);
    }
    strmap_free(map);
}

void vb_decl_index_init(VbDeclIndex *index) {
    strmap_init(&index->names, sizeof(VbDeclIndices));
    strmap_init(&index->containers, sizeof(VbDeclIndices));
}

void vb_decl_index_free(VbDeclIndex *index) {
    free_entries(&index->names);
    free_entries(&index->containers);
}

void vb_decl_index_add(VbDeclIndex *index, StrView name, StrView container, int position) {
    add_entry(&index->names, name, position);
    add_entry(&index->containers, container, position);
}

const VbDeclIndices *vb_decl_index_find(const VbDeclIndex *index, bool by_container, StrView name) {
    static const VbDeclIndices empty = ARRAY_INIT;
    const StrMap *map = by_container ? &index->containers : &index->names;
    Str key = lower_key(name);
    const VbDeclIndices *indices = strmap_get(map, str_view(&key));
    str_free(&key);
    return indices ? indices : &empty;
}
