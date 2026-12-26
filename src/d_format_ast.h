#ifndef MEP_D_FORMAT_AST_H
#define MEP_D_FORMAT_AST_H

// What dfmt's FormatVisitor (dfmt/ast_info.d) learns from libdparse's AST,
// learnt here from tree-sitter-d's tree instead: the byte offsets (token
// starts) and lines the formatter (d_format.c) asks about. Each list is
// sorted; `ok` is false when the tree has a syntax error.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"

typedef ARRAY(size_t) DSizeList;

typedef struct DBraceIndentInfo {
    size_t start, end;  // the braces' offsets
    unsigned flags;     // D_BRACE_TEMP_INDENT
    int begin_indent_level;
} DBraceIndentInfo;

enum { D_BRACE_TEMP_INDENT = 1 };

typedef ARRAY(DBraceIndentInfo) DBraceIndentList;

typedef struct DAstInfo {
    bool ok;
    size_t error_line;  // 1-based line of the first syntax error, when !ok
    DSizeList double_newline, space_after, unary, attribute_lines, at_attribute_start, case_end;
    DSizeList struct_init_start, struct_init_end, fun_lit_start, fun_lit_end;
    DSizeList conditional_with_else, conditional_statement, array_start, assoc_array_start;
    DSizeList contract, constraint, ctor_dtor, static_ctor_dtor, shared_static_ctor_dtor;
    DSizeList ufcs_hint, ternary_colon, named_arg_colon;
    DBraceIndentList indent_info;  // sorted by `end`
    DBraceIndentList struct_info;  // struct initializers, sorted by `end`
} DAstInfo;

/** @brief Parses `src` with tree-sitter-d and collects the formatter's AST facts. */
DAstInfo d_ast_info(const char *src, size_t len);
void d_ast_info_free(DAstInfo *info);

/** @brief Whether the sorted `list` holds `value`. */
bool d_size_list_has(const DSizeList *list, size_t value);

#endif  // MEP_D_FORMAT_AST_H
