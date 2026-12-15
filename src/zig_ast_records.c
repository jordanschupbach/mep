// Compact Zig AST record decoding. See zig_ast_core.h for the upstream license.
#include "zig_ast_records.h"

#include "zig_ast_metadata.h"

bool zig_ast_var_record(ZigAstView ast, ZigNodeIndex node, ZigVarRecord *out) {
    ZigAstNode n = ast.nodes[node];
    const uint32_t *extra = ast.extra;
    ZigVarRecord r = {n.main_token, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, n.data.rhs};
    switch (n.tag) {
        case ZIG_NODE_global_var_decl:
        case ZIG_NODE_local_var_decl:
            if (n.tag == ZIG_NODE_global_var_decl) {
                r.addrspace = extra[n.data.lhs + 2];
                r.section = extra[n.data.lhs + 3];
            }
            r.type = extra[n.data.lhs];
            r.align = extra[n.data.lhs + 1];
            break;
        case ZIG_NODE_simple_var_decl: r.type = n.data.lhs; break;
        case ZIG_NODE_aligned_var_decl: r.align = n.data.lhs; break;
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_field_record(ZigAstView ast, ZigNodeIndex node, ZigFieldRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigFieldRecord r = {n.main_token, n.data.lhs, ZIG_INDEX_NONE, ZIG_INDEX_NONE, false};
    switch (n.tag) {
        case ZIG_NODE_container_field:
            r.align = ast.extra[n.data.rhs];
            r.value = ast.extra[n.data.rhs + 1];
            break;
        case ZIG_NODE_container_field_init: r.value = n.data.rhs; break;
        case ZIG_NODE_container_field_align: r.align = n.data.rhs; break;
        default: return false;
    }
    r.tuple_like = zig_ast_field_tuple_like(ast, n.main_token);
    *out = r;
    return true;
}

bool zig_ast_fn_record(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[1], ZigFnRecord *out) {
    if (ast.nodes[node].tag == ZIG_NODE_fn_decl) node = ast.nodes[node].data.lhs;
    ZigAstNode n = ast.nodes[node];
    const uint32_t *extra = ast.extra;
    ZigFnRecord r = {node, n.main_token, n.data.rhs, ZIG_INDEX_NONE, ZIG_INDEX_NONE,
                     ZIG_INDEX_NONE, ZIG_INDEX_NONE, {0}};
    switch (n.tag) {
        case ZIG_NODE_fn_proto_simple:
            r.params = zig_ast_optional_nodes(buffer, &n.data.lhs, 1);
            break;
        case ZIG_NODE_fn_proto_multi:
            extra += n.data.lhs;
            r.params = zig_ast_extra_slice(ast.extra, extra[0], extra[1] - extra[0]);
            break;
        case ZIG_NODE_fn_proto_one:
            extra += n.data.lhs;
            r.params = zig_ast_optional_nodes(buffer, extra, 1);
            r.align = extra[1];
            r.addrspace = extra[2];
            r.section = extra[3];
            r.callconv = extra[4];
            break;
        case ZIG_NODE_fn_proto:
            extra += n.data.lhs;
            r.params = zig_ast_extra_slice(ast.extra, extra[0], extra[1] - extra[0]);
            r.align = extra[2];
            r.addrspace = extra[3];
            r.section = extra[4];
            r.callconv = extra[5];
            break;
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_if_record(ZigAstView ast, ZigNodeIndex node, ZigIfRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigIfRecord r = {n.main_token, n.data.lhs, n.data.rhs, ZIG_INDEX_NONE};
    switch (n.tag) {
        case ZIG_NODE_if_simple: break;
        case ZIG_NODE_if_:
            r.then_expr = ast.extra[n.data.rhs];
            r.else_expr = ast.extra[n.data.rhs + 1];
            break;
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_while_record(ZigAstView ast, ZigNodeIndex node, ZigWhileRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigWhileRecord r = {n.main_token, n.data.lhs, ZIG_INDEX_NONE, n.data.rhs, ZIG_INDEX_NONE};
    switch (n.tag) {
        case ZIG_NODE_while_simple: break;
        case ZIG_NODE_while_:
        case ZIG_NODE_while_cont:
            if (n.tag == ZIG_NODE_while_) r.else_expr = ast.extra[n.data.rhs + 2];
            r.continuation = ast.extra[n.data.rhs];
            r.then_expr = ast.extra[n.data.rhs + 1];
            break;
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_for_record(ZigAstView ast, ZigNodeIndex node, ZigForRecord *out) {
    const ZigAstNode *n = &ast.nodes[node];
    ZigForRecord r = {n->main_token, {&n->data.lhs, 1}, n->data.rhs, ZIG_INDEX_NONE};
    switch (n->tag) {
        case ZIG_NODE_for_simple: break;
        case ZIG_NODE_for_: {
            uint32_t count = n->data.rhs & UINT32_C(0x7fffffff);
            r.inputs = zig_ast_extra_slice(ast.extra, n->data.lhs, count);
            r.then_expr = ast.extra[n->data.lhs + count];
            if (n->data.rhs >> 31) r.else_expr = ast.extra[n->data.lhs + count + 1];
            break;
        }
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_ptr_record(ZigAstView ast, ZigNodeIndex node, ZigPtrRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigPtrRecord r = {n.main_token, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE,
                      ZIG_INDEX_NONE, ZIG_INDEX_NONE, n.data.rhs};
    switch (n.tag) {
        case ZIG_NODE_ptr_type_aligned: r.align = n.data.lhs; break;
        case ZIG_NODE_ptr_type_sentinel: r.sentinel = n.data.lhs; break;
        case ZIG_NODE_ptr_type_bit_range:
        case ZIG_NODE_ptr_type:
            if (n.tag == ZIG_NODE_ptr_type_bit_range) {
                r.bit_start = ast.extra[n.data.lhs + 3];
                r.bit_end = ast.extra[n.data.lhs + 4];
            }
            r.sentinel = ast.extra[n.data.lhs];
            r.align = ast.extra[n.data.lhs + 1];
            r.addrspace = ast.extra[n.data.lhs + 2];
            break;
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_slice_record(ZigAstView ast, ZigNodeIndex node, ZigSliceRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigSliceRecord r = {n.data.lhs, n.main_token, n.data.rhs, ZIG_INDEX_NONE, ZIG_INDEX_NONE};
    switch (n.tag) {
        case ZIG_NODE_slice_open: break;
        case ZIG_NODE_slice_sentinel:
        case ZIG_NODE_slice:
            if (n.tag == ZIG_NODE_slice_sentinel) r.sentinel = ast.extra[n.data.rhs + 2];
            r.start = ast.extra[n.data.rhs];
            r.end = ast.extra[n.data.rhs + 1];
            break;
        default: return false;
    }
    *out = r;
    return true;
}

static ZigNodeSlice range_slice(ZigAstView ast, ZigExtraIndex start, ZigExtraIndex end) {
    return zig_ast_extra_slice(ast.extra, start, end - start);
}

static ZigNodeSlice extra_range_slice(ZigAstView ast, ZigExtraIndex index) {
    return range_slice(ast, ast.extra[index], ast.extra[index + 1]);
}

static ZigNodeSlice optional_pair(ZigAstData data, ZigNodeIndex buffer[2]) {
    ZigNodeIndex pair[] = {data.lhs, data.rhs};
    return zig_ast_optional_nodes(buffer, pair, 2);
}

bool zig_ast_init_record(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[2], bool array, ZigInitRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigInitRecord r = {n.main_token, ZIG_INDEX_NONE, {0}};
    switch (n.tag) {
        case ZIG_NODE_array_init_one:
        case ZIG_NODE_array_init_one_comma:
            if (!array) return false;
            r.type = n.data.lhs;
            buffer[0] = n.data.rhs;
            r.items = (ZigNodeSlice){buffer, 1};
            break;
        case ZIG_NODE_struct_init_one:
        case ZIG_NODE_struct_init_one_comma:
            if (array) return false;
            r.type = n.data.lhs;
            r.items = zig_ast_optional_nodes(buffer, &n.data.rhs, 1);
            break;
        case ZIG_NODE_array_init_dot_two:
        case ZIG_NODE_array_init_dot_two_comma:
        case ZIG_NODE_struct_init_dot_two:
        case ZIG_NODE_struct_init_dot_two_comma:
            if (array != (n.tag == ZIG_NODE_array_init_dot_two || n.tag == ZIG_NODE_array_init_dot_two_comma))
                return false;
            r.items = optional_pair(n.data, buffer);
            break;
        case ZIG_NODE_array_init_dot:
        case ZIG_NODE_array_init_dot_comma:
        case ZIG_NODE_struct_init_dot:
        case ZIG_NODE_struct_init_dot_comma:
            if (array != (n.tag == ZIG_NODE_array_init_dot || n.tag == ZIG_NODE_array_init_dot_comma)) return false;
            r.items = range_slice(ast, n.data.lhs, n.data.rhs);
            break;
        case ZIG_NODE_array_init:
        case ZIG_NODE_array_init_comma:
        case ZIG_NODE_struct_init:
        case ZIG_NODE_struct_init_comma:
            if (array != (n.tag == ZIG_NODE_array_init || n.tag == ZIG_NODE_array_init_comma)) return false;
            r.type = n.data.lhs;
            r.items = extra_range_slice(ast, n.data.rhs);
            break;
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_array_type_record(ZigAstView ast, ZigNodeIndex node, ZigArrayTypeRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigArrayTypeRecord r = {n.main_token, n.data.lhs, ZIG_INDEX_NONE, n.data.rhs};
    if (n.tag == ZIG_NODE_array_type_sentinel) {
        r.sentinel = ast.extra[n.data.rhs];
        r.element = ast.extra[n.data.rhs + 1];
    } else if (n.tag != ZIG_NODE_array_type) {
        return false;
    }
    *out = r;
    return true;
}

bool zig_ast_container_record(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[2], bool zon,
                              ZigContainerRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigContainerRecord r = {n.main_token, ZIG_INDEX_NONE, {0}, ZIG_INDEX_NONE};
    switch (n.tag) {
        case ZIG_NODE_root:
            r.token = 0;
            r.members = zig_ast_root_declarations(ast, zon);
            break;
        case ZIG_NODE_tagged_union_two:
        case ZIG_NODE_tagged_union_two_trailing:
        case ZIG_NODE_container_decl_two:
        case ZIG_NODE_container_decl_two_trailing:
            if (n.tag == ZIG_NODE_tagged_union_two || n.tag == ZIG_NODE_tagged_union_two_trailing)
                r.enum_token = n.main_token + 2;
            r.members = optional_pair(n.data, buffer);
            break;
        case ZIG_NODE_tagged_union:
        case ZIG_NODE_tagged_union_trailing:
        case ZIG_NODE_container_decl:
        case ZIG_NODE_container_decl_trailing:
            if (n.tag == ZIG_NODE_tagged_union || n.tag == ZIG_NODE_tagged_union_trailing)
                r.enum_token = n.main_token + 2;
            r.members = range_slice(ast, n.data.lhs, n.data.rhs);
            break;
        case ZIG_NODE_tagged_union_enum_tag:
        case ZIG_NODE_tagged_union_enum_tag_trailing:
        case ZIG_NODE_container_decl_arg:
        case ZIG_NODE_container_decl_arg_trailing:
            if (n.tag == ZIG_NODE_tagged_union_enum_tag || n.tag == ZIG_NODE_tagged_union_enum_tag_trailing)
                r.enum_token = n.main_token + 2;
            r.members = extra_range_slice(ast, n.data.rhs);
            r.arg = n.data.lhs;
            break;
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_switch_record(ZigAstView ast, ZigNodeIndex node, ZigSwitchRecord *out) {
    ZigAstNode n = ast.nodes[node];
    if (n.tag != ZIG_NODE_switch_ && n.tag != ZIG_NODE_switch_comma) return false;
    bool named = ast.tokens[n.main_token].tag == ZIG_TOKEN_identifier;
    *out = (ZigSwitchRecord){n.main_token + (named ? 2u : 0u), named ? n.main_token : ZIG_INDEX_NONE,
                             n.data.lhs, extra_range_slice(ast, n.data.rhs)};
    return true;
}

bool zig_ast_switch_case_record(ZigAstView ast, ZigNodeIndex node, ZigSwitchCaseRecord *out) {
    const ZigAstNode *n = &ast.nodes[node];
    ZigSwitchCaseRecord r = {{0}, n->main_token, n->data.rhs};
    switch (n->tag) {
        case ZIG_NODE_switch_case_one:
        case ZIG_NODE_switch_case_inline_one:
            if (n->data.lhs != ZIG_INDEX_NONE) r.values = (ZigNodeSlice){&n->data.lhs, 1};
            break;
        case ZIG_NODE_switch_case:
        case ZIG_NODE_switch_case_inline:
            r.values = extra_range_slice(ast, n->data.lhs);
            break;
        default: return false;
    }
    *out = r;
    return true;
}

bool zig_ast_asm_record(ZigAstView ast, ZigNodeIndex node, ZigAsmRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigAsmRecord r = {n.main_token, n.data.lhs, {0}, ZIG_INDEX_NONE, n.data.rhs};
    if (n.tag == ZIG_NODE_asm_) {
        const uint32_t *extra = ast.extra + n.data.rhs;
        r.items = range_slice(ast, extra[0], extra[1]);
        r.clobbers = extra[2];
        r.rparen = extra[3];
    } else if (n.tag != ZIG_NODE_asm_simple) {
        return false;
    }
    *out = r;
    return true;
}

bool zig_ast_call_record(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[1], ZigCallRecord *out) {
    ZigAstNode n = ast.nodes[node];
    ZigCallRecord r = {n.main_token, n.data.lhs, {0}};
    switch (n.tag) {
        case ZIG_NODE_call_one:
        case ZIG_NODE_call_one_comma:
            r.params = zig_ast_optional_nodes(buffer, &n.data.rhs, 1);
            break;
        case ZIG_NODE_call:
        case ZIG_NODE_call_comma:
            r.params = extra_range_slice(ast, n.data.rhs);
            break;
        default: return false;
    }
    *out = r;
    return true;
}

ZigDestructureRecord zig_ast_destructure_record(ZigAstView ast, ZigNodeIndex node) {
    ZigAstNode n = ast.nodes[node];
    return (ZigDestructureRecord){n.main_token, n.data.rhs,
                                  zig_ast_extra_slice(ast.extra, n.data.lhs + 1, ast.extra[n.data.lhs])};
}
