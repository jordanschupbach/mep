#ifndef MEP_ZIG_AST_METADATA_H
#define MEP_ZIG_AST_METADATA_H

#include "zig_ast_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigDeclModifiers {
    ZigTokenIndex visibility, linkage, library, threadlocal_token, comptime_token;
} ZigDeclModifiers;

typedef struct ZigFlowTokens {
    ZigTokenIndex inline_token, label, payload, error, else_token;
} ZigFlowTokens;

typedef enum ZigPointerSize {
    ZIG_POINTER_ONE, ZIG_POINTER_MANY, ZIG_POINTER_SLICE, ZIG_POINTER_C
} ZigPointerSize;

typedef struct ZigPointerModifiers {
    ZigPointerSize size;
    ZigTokenIndex allowzero, const_token, volatile_token;
} ZigPointerModifiers;

/* Optional tokens are ZIG_INDEX_NONE. */
ZigDeclModifiers zig_ast_decl_modifiers(ZigAstView ast, ZigTokenIndex token, bool function);
ZigTokenIndex zig_ast_destructure_comptime(ZigAstView ast, ZigNodeIndex first);
ZigTokenIndex zig_ast_field_comptime(ZigAstView ast, ZigTokenIndex token);
bool zig_ast_field_tuple_like(ZigAstView ast, ZigTokenIndex token);
ZigTokenIndex zig_ast_container_layout(ZigAstView ast, ZigTokenIndex token);
ZigTokenIndex zig_ast_label_before(ZigAstView ast, ZigTokenIndex token);
ZigTokenIndex zig_ast_capture_after(ZigAstView ast, ZigTokenIndex token);
ZigTokenIndex zig_ast_case_inline(ZigAstView ast, ZigNodeIndex node, ZigTokenIndex arrow, ZigNodeSlice values);
ZigFlowTokens zig_ast_flow_tokens(ZigAstView ast, ZigTokenIndex token, ZigNodeIndex condition,
                                  ZigNodeIndex then_expr, ZigNodeIndex else_expr, bool for_loop);
ZigPointerModifiers zig_ast_pointer_modifiers(ZigAstView ast, ZigTokenIndex token, ZigNodeIndex align,
                                               ZigNodeIndex addrspace, ZigNodeIndex sentinel, ZigNodeIndex bit_end,
                                               ZigNodeIndex child);
size_t zig_ast_asm_outputs(ZigAstView ast, ZigNodeSlice items);

bool zig_ast_preceded_by(ZigAstView ast, ZigTokenIndex token, const ZigTokenTag *tags, size_t count);
ZigTokenIndex zig_ast_var_first(ZigDeclModifiers modifiers, ZigTokenIndex mut);
bool zig_ast_tuple_to_named(ZigAstView ast, ZigNodeIndex type, bool tuple_like);
ZigTokenIndex zig_ast_fn_name(ZigAstView ast, ZigTokenIndex fn, ZigTokenIndex *lparen);
ZigTokenIndex zig_ast_asm_volatile(ZigAstView ast, ZigTokenIndex token);

typedef struct ZigParameterIterator {
    ZigAstView ast;
    ZigNodeSlice parameters;
    size_t param_index;
    ZigTokenIndex token;
    bool scan_token;
} ZigParameterIterator;

typedef struct ZigParameter {
    ZigTokenIndex first_doc_comment, name_token, comptime_noalias, anytype_ellipsis;
    ZigNodeIndex type;
} ZigParameter;

bool zig_ast_parameter_next(ZigParameterIterator *iterator, ZigParameter *out);
ZigNodeSlice zig_ast_optional_nodes(ZigNodeIndex *buffer, const ZigNodeIndex *items, size_t count);
ZigNodeSlice zig_ast_root_declarations(ZigAstView ast, bool zon);
bool zig_ast_builtin_parameters(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[2], ZigNodeSlice *out);
bool zig_ast_block_statements(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[2], ZigNodeSlice *out);

#ifdef __cplusplus
}
#endif
#endif
