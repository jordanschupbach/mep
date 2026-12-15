#ifndef MEP_C_AST_TYPEDEFS_H
#define MEP_C_AST_TYPEDEFS_H

#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstTypedefs {
    StrMap names;
} CAstTypedefs;

void c_ast_typedefs_init(CAstTypedefs *table);
void c_ast_typedefs_free(CAstTypedefs *table);
void c_ast_typedefs_add(CAstTypedefs *table, StrView name);
bool c_ast_typedefs_has(const CAstTypedefs *table, StrView name);
size_t c_ast_typedefs_count(const CAstTypedefs *table);
StrView c_ast_typedefs_name_at(const CAstTypedefs *table, size_t index);

#ifdef __cplusplus
}
#endif
#endif
