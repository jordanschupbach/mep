#include "c_ast_fields.h"

bool c_ast_position_less(CPos a, CPos b) {
    return a.line != b.line ? a.line < b.line : a.col < b.col;
}

bool c_ast_type_is_void(const CAstTypeFields *type, StrView base) {
    return type->pointers == 0 && type->array_dims == 0 && !type->is_function && sv_eq_cstr(base, "void");
}
