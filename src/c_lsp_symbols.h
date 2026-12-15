#ifndef MEP_C_LSP_SYMBOLS_H
#define MEP_C_LSP_SYMBOLS_H

#include "base/array.h"
#include "c_ast_node.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspOutlineSymbol {
    Str name, detail;
    int kind, line_start, line_end, parent;
    int sel_line, sel_col_start, sel_col_end;
} CLspOutlineSymbol;

typedef ARRAY(CLspOutlineSymbol) CLspOutline;

CLspOutline c_lsp_outline(const StrView *lines, size_t count);
void c_lsp_outline_free(CLspOutline *outline);
Str c_lsp_describe_declaration(const CNode *node);
Str c_lsp_describe_parameter(const CNode *node);

#ifdef __cplusplus
}
#endif
#endif
