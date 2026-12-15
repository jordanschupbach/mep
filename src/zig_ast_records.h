#ifndef MEP_ZIG_AST_RECORDS_H
#define MEP_ZIG_AST_RECORDS_H

#include "zig_ast_layout.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ZigVarRecord {
    ZigTokenIndex token;
    ZigNodeIndex type, align, addrspace, section, init;
} ZigVarRecord;

typedef struct ZigFieldRecord {
    ZigTokenIndex token;
    ZigNodeIndex type, align, value;
    bool tuple_like;
} ZigFieldRecord;

typedef struct ZigFnRecord {
    ZigNodeIndex node;
    ZigTokenIndex token;
    ZigNodeIndex result, align, addrspace, section, callconv;
    ZigNodeSlice params;
} ZigFnRecord;

typedef struct ZigIfRecord {
    ZigTokenIndex token;
    ZigNodeIndex cond, then_expr, else_expr;
} ZigIfRecord;

typedef struct ZigWhileRecord {
    ZigTokenIndex token;
    ZigNodeIndex cond, continuation, then_expr, else_expr;
} ZigWhileRecord;

typedef struct ZigForRecord {
    ZigTokenIndex token;
    ZigNodeSlice inputs;
    ZigNodeIndex then_expr, else_expr;
} ZigForRecord;

typedef struct ZigPtrRecord {
    ZigTokenIndex token;
    ZigNodeIndex align, addrspace, sentinel, bit_start, bit_end, child;
} ZigPtrRecord;

typedef struct ZigSliceRecord {
    ZigNodeIndex sliced;
    ZigTokenIndex bracket;
    ZigNodeIndex start, end, sentinel;
} ZigSliceRecord;

/* False indicates a node of a different kind. Optional indices are ZIG_INDEX_NONE. */
bool zig_ast_var_record(ZigAstView ast, ZigNodeIndex node, ZigVarRecord *out);
bool zig_ast_field_record(ZigAstView ast, ZigNodeIndex node, ZigFieldRecord *out);
bool zig_ast_fn_record(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[1], ZigFnRecord *out);
bool zig_ast_if_record(ZigAstView ast, ZigNodeIndex node, ZigIfRecord *out);
bool zig_ast_while_record(ZigAstView ast, ZigNodeIndex node, ZigWhileRecord *out);
bool zig_ast_for_record(ZigAstView ast, ZigNodeIndex node, ZigForRecord *out);
bool zig_ast_ptr_record(ZigAstView ast, ZigNodeIndex node, ZigPtrRecord *out);
bool zig_ast_slice_record(ZigAstView ast, ZigNodeIndex node, ZigSliceRecord *out);

typedef struct ZigInitRecord {
    ZigTokenIndex brace;
    ZigNodeIndex type;
    ZigNodeSlice items;
} ZigInitRecord;

typedef struct ZigArrayTypeRecord {
    ZigTokenIndex bracket;
    ZigNodeIndex count, sentinel, element;
} ZigArrayTypeRecord;

typedef struct ZigContainerRecord {
    ZigTokenIndex token, enum_token;
    ZigNodeSlice members;
    ZigNodeIndex arg;
} ZigContainerRecord;

typedef struct ZigSwitchRecord {
    ZigTokenIndex token, label;
    ZigNodeIndex cond;
    ZigNodeSlice cases;
} ZigSwitchRecord;

typedef struct ZigSwitchCaseRecord {
    ZigNodeSlice values;
    ZigTokenIndex arrow;
    ZigNodeIndex target;
} ZigSwitchCaseRecord;

typedef struct ZigAsmRecord {
    ZigTokenIndex token;
    ZigNodeIndex template_expr;
    ZigNodeSlice items;
    ZigNodeIndex clobbers;
    ZigTokenIndex rparen;
} ZigAsmRecord;

typedef struct ZigCallRecord {
    ZigTokenIndex paren;
    ZigNodeIndex callee;
    ZigNodeSlice params;
} ZigCallRecord;

bool zig_ast_init_record(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[2], bool array, ZigInitRecord *out);
bool zig_ast_array_type_record(ZigAstView ast, ZigNodeIndex node, ZigArrayTypeRecord *out);
bool zig_ast_container_record(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[2], bool zon,
                              ZigContainerRecord *out);
bool zig_ast_switch_record(ZigAstView ast, ZigNodeIndex node, ZigSwitchRecord *out);
bool zig_ast_switch_case_record(ZigAstView ast, ZigNodeIndex node, ZigSwitchCaseRecord *out);
bool zig_ast_asm_record(ZigAstView ast, ZigNodeIndex node, ZigAsmRecord *out);
bool zig_ast_call_record(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[1], ZigCallRecord *out);
typedef struct ZigDestructureRecord {
    ZigTokenIndex equal;
    ZigNodeIndex value;
    ZigNodeSlice variables;
} ZigDestructureRecord;

ZigDestructureRecord zig_ast_destructure_record(ZigAstView ast, ZigNodeIndex node);

#ifdef __cplusplus
}
#endif
#endif
