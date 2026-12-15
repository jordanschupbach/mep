#ifndef MEP_ZIG_AST_DIAGNOSTICS_H
#define MEP_ZIG_AST_DIAGNOSTICS_H

#include "base/array.h"
#include "zig_ast_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigRenderedError {
    size_t byte_offset, line, column;
    Str message;
    bool is_note;
} ZigRenderedError;

typedef ARRAY(ZigRenderedError) ZigRenderedErrors;

StrView zig_ast_node_source(StrView source, ZigAstView ast, ZigNodeIndex index);
StrView zig_ast_token_slice(StrView source, ZigAstView ast, ZigTokenIndex index);
ZigAstSpan zig_ast_tokens_to_span(StrView source, ZigAstView ast, ZigTokenIndex start,
                                 ZigTokenIndex end, ZigTokenIndex main);
bool zig_ast_tokens_same_line(StrView source, ZigAstView ast, ZigTokenIndex first, ZigTokenIndex last);
Str zig_ast_render_error(StrView source, ZigAstView ast, const ZigAstError *error);
ZigRenderedErrors zig_ast_render_errors(StrView source, ZigAstView ast, const ZigAstError *errors, size_t count);
void zig_ast_rendered_errors_free(ZigRenderedErrors *errors);

#ifdef __cplusplus
}
#endif
#endif
