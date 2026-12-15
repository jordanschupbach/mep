#include "c_ast_typedefs.h"

void c_ast_typedefs_init(CAstTypedefs *table) {
    strmap_init(&table->names, sizeof(bool));
}

void c_ast_typedefs_free(CAstTypedefs *table) {
    strmap_free(&table->names);
}

void c_ast_typedefs_add(CAstTypedefs *table, StrView name) {
    if (name.len) strmap_put(&table->names, name, NULL);
}

bool c_ast_typedefs_has(const CAstTypedefs *table, StrView name) {
    return strmap_has(&table->names, name);
}

size_t c_ast_typedefs_count(const CAstTypedefs *table) {
    return strmap_len(&table->names);
}

StrView c_ast_typedefs_name_at(const CAstTypedefs *table, size_t index) {
    return strmap_key_at(&table->names, index);
}
