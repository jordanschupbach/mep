#ifndef MEP_GO_SORT_IMPORTS_H
#define MEP_GO_SORT_IMPORTS_H

#include "go_ast_nodes.h"
#include "go_lines.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoImportSpec {
    size_t index;
    int start;
    int end;
    StrView literal;
    StrView name;
    StrView comment;
    bool has_comment;
    bool moved;
} GoImportSpec;

typedef struct GoImportComment {
    size_t index;
    int start;
    int end;
    int last_width;
    bool moved;
} GoImportComment;

/** @brief Sorts a parenthesized import block in place and returns its retained spec count. */
size_t go_sort_import_block(GoLineTable *lines, int closing, GoImportSpec *specs, size_t count,
                            GoImportComment *comments, size_t comment_count);

/** @brief Sorts grouped imports, updates comment and AST positions, and merges source lines. */
void go_sort_imports(GoLineTable *lines, GoAstFile *file);

#ifdef __cplusplus
}
#endif

#endif
