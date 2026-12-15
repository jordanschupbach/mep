// Zig AST metadata queries, ported from Zig under the license in zig_ast_core.h.
#include "zig_ast_metadata.h"

#include <assert.h>

static ZigTokenTag tag(ZigAstView ast, ZigTokenIndex token) {
    return token < ast.token_count ? ast.tokens[token].tag : ZIG_TOKEN_invalid;
}

ZigDeclModifiers zig_ast_decl_modifiers(ZigAstView ast, ZigTokenIndex token, bool function) {
    ZigDeclModifiers out = {ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE};
    while (token) {
        token--;
        switch (tag(ast, token)) {
            case ZIG_TOKEN_keyword_extern:
            case ZIG_TOKEN_keyword_export: out.linkage = token; break;
            case ZIG_TOKEN_keyword_inline:
            case ZIG_TOKEN_keyword_noinline:
                if (!function) return out;
                out.linkage = token;
                break;
            case ZIG_TOKEN_keyword_threadlocal:
                if (function) return out;
                out.threadlocal_token = token;
                break;
            case ZIG_TOKEN_keyword_comptime:
                if (function) return out;
                out.comptime_token = token;
                break;
            case ZIG_TOKEN_keyword_pub: out.visibility = token; break;
            case ZIG_TOKEN_string_literal: out.library = token; break;
            default: return out;
        }
    }
    return out;
}

ZigTokenIndex zig_ast_destructure_comptime(ZigAstView ast, ZigNodeIndex first) {
    ZigTokenIndex token = zig_ast_first_token(ast, first);
    switch (ast.nodes[first].tag) {
        case ZIG_NODE_global_var_decl:
        case ZIG_NODE_local_var_decl:
        case ZIG_NODE_aligned_var_decl:
        case ZIG_NODE_simple_var_decl: break;
        default:
            if (!token) return ZIG_INDEX_NONE;
            token--;
            break;
    }
    return tag(ast, token) == ZIG_TOKEN_keyword_comptime ? token : ZIG_INDEX_NONE;
}

ZigTokenIndex zig_ast_field_comptime(ZigAstView ast, ZigTokenIndex token) {
    return token && tag(ast, token - 1) == ZIG_TOKEN_keyword_comptime ? token - 1 : ZIG_INDEX_NONE;
}

bool zig_ast_field_tuple_like(ZigAstView ast, ZigTokenIndex token) {
    return tag(ast, token) != ZIG_TOKEN_identifier || tag(ast, token + 1) != ZIG_TOKEN_colon;
}

ZigTokenIndex zig_ast_container_layout(ZigAstView ast, ZigTokenIndex token) {
    if (!token) return ZIG_INDEX_NONE;
    ZigTokenTag before = tag(ast, token - 1);
    return before == ZIG_TOKEN_keyword_extern || before == ZIG_TOKEN_keyword_packed ? token - 1 : ZIG_INDEX_NONE;
}

ZigTokenIndex zig_ast_label_before(ZigAstView ast, ZigTokenIndex token) {
    return token >= 2 && tag(ast, token - 1) == ZIG_TOKEN_colon && tag(ast, token - 2) == ZIG_TOKEN_identifier
        ? token - 2 : ZIG_INDEX_NONE;
}

ZigTokenIndex zig_ast_capture_after(ZigAstView ast, ZigTokenIndex token) {
    return tag(ast, token + 1) == ZIG_TOKEN_pipe ? token + 2 : ZIG_INDEX_NONE;
}

ZigTokenIndex zig_ast_case_inline(ZigAstView ast, ZigNodeIndex node, ZigTokenIndex arrow, ZigNodeSlice values) {
    ZigNodeTag kind = ast.nodes[node].tag;
    if (kind != ZIG_NODE_switch_case_inline && kind != ZIG_NODE_switch_case_inline_one) return ZIG_INDEX_NONE;
    return values.len ? zig_ast_first_token(ast, values.items[0]) - 1 : arrow - 2;
}

ZigFlowTokens zig_ast_flow_tokens(ZigAstView ast, ZigTokenIndex token, ZigNodeIndex condition,
                                  ZigNodeIndex then_expr, ZigNodeIndex else_expr, bool for_loop) {
    ZigFlowTokens out = {ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE};
    if (token != ZIG_INDEX_NONE) {
        if (token && tag(ast, token - 1) == ZIG_TOKEN_keyword_inline) out.inline_token = --token;
        out.label = zig_ast_label_before(ast, token);
    }
    ZigTokenIndex end = zig_ast_last_token(ast, condition);
    if (for_loop) out.payload = end + 3u + (tag(ast, end + 1) == ZIG_TOKEN_comma ? 1u : 0u);
    else out.payload = zig_ast_capture_after(ast, end + 1);
    if (else_expr != ZIG_INDEX_NONE) {
        out.else_token = zig_ast_last_token(ast, then_expr) + 1;
        if (!for_loop) out.error = zig_ast_capture_after(ast, out.else_token);
    }
    return out;
}

ZigPointerModifiers zig_ast_pointer_modifiers(ZigAstView ast, ZigTokenIndex token, ZigNodeIndex align,
                                               ZigNodeIndex addrspace, ZigNodeIndex sentinel, ZigNodeIndex bit_end,
                                               ZigNodeIndex child) {
    ZigPointerModifiers out = {ZIG_POINTER_ONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE};
    switch (tag(ast, token)) {
        case ZIG_TOKEN_asterisk:
        case ZIG_TOKEN_asterisk_asterisk: break;
        case ZIG_TOKEN_l_bracket:
            if (tag(ast, token + 1) == ZIG_TOKEN_asterisk) {
                out.size = tag(ast, token + 2) == ZIG_TOKEN_identifier ? ZIG_POINTER_C : ZIG_POINTER_MANY;
            } else out.size = ZIG_POINTER_SLICE;
            break;
        default: assert(false);
    }
    ZigTokenIndex i = token;
    if (sentinel != ZIG_INDEX_NONE) {
        i = zig_ast_last_token(ast, sentinel) + 1;
    } else {
        switch (out.size) {
            case ZIG_POINTER_ONE: break;
            case ZIG_POINTER_SLICE: i++; break;
            case ZIG_POINTER_MANY: i += 2; break;
            case ZIG_POINTER_C: i += 3; break;
        }
    }
    ZigTokenIndex end = zig_ast_first_token(ast, child);
    for (i++; i < end; i++) {
        switch (tag(ast, i)) {
            case ZIG_TOKEN_keyword_allowzero: out.allowzero = i; break;
            case ZIG_TOKEN_keyword_const: out.const_token = i; break;
            case ZIG_TOKEN_keyword_volatile: out.volatile_token = i; break;
            case ZIG_TOKEN_keyword_align:
                if (bit_end != ZIG_INDEX_NONE) i = zig_ast_last_token(ast, bit_end) + 1;
                else if (align != ZIG_INDEX_NONE) i = zig_ast_last_token(ast, align) + 1;
                else assert(false);
                break;
            case ZIG_TOKEN_keyword_addrspace: i = zig_ast_last_token(ast, addrspace) + 1; break;
            default: assert(false);
        }
    }
    return out;
}

size_t zig_ast_asm_outputs(ZigAstView ast, ZigNodeSlice items) {
    size_t i = 0;
    while (i < items.len && ast.nodes[items.items[i]].tag == ZIG_NODE_asm_output) i++;
    return i;
}

static ZigParameter typed_parameter(ZigParameterIterator *it, ZigNodeIndex type) {
    ZigParameter out = {ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, type};
    ZigTokenIndex token = zig_ast_first_token(it->ast, type);
    while (token) {
        token--;
        switch (tag(it->ast, token)) {
            case ZIG_TOKEN_colon: continue;
            case ZIG_TOKEN_identifier: out.name_token = token; break;
            case ZIG_TOKEN_doc_comment: out.first_doc_comment = token; break;
            case ZIG_TOKEN_keyword_comptime:
            case ZIG_TOKEN_keyword_noalias: out.comptime_noalias = token; break;
            default: return out;
        }
    }
    return out;
}

bool zig_ast_parameter_next(ZigParameterIterator *it, ZigParameter *out) {
    while (true) {
        if (!it->scan_token) {
            if (it->param_index >= it->parameters.len) return false;
            ZigNodeIndex type = it->parameters.items[it->param_index++];
            *out = typed_parameter(it, type);
            it->token = zig_ast_last_token(it->ast, type) + 1;
            if (tag(it->ast, it->token) == ZIG_TOKEN_comma) it->token++;
            it->scan_token = true;
            return true;
        }
        ZigParameter next = {ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE, ZIG_INDEX_NONE};
        ZigTokenIndex token = it->token;
        if (tag(it->ast, token) == ZIG_TOKEN_comma) token++;
        if (tag(it->ast, token) == ZIG_TOKEN_r_paren) {
            it->token = token;
            return false;
        }
        if (tag(it->ast, token) == ZIG_TOKEN_doc_comment) {
            next.first_doc_comment = token;
            do token++; while (tag(it->ast, token) == ZIG_TOKEN_doc_comment);
        }
        switch (tag(it->ast, token)) {
            case ZIG_TOKEN_ellipsis3:
                next.anytype_ellipsis = token;
                it->token = token;
                it->scan_token = false;
                *out = next;
                return true;
            case ZIG_TOKEN_keyword_noalias:
            case ZIG_TOKEN_keyword_comptime: next.comptime_noalias = token++; break;
            default: break;
        }
        if (tag(it->ast, token) == ZIG_TOKEN_identifier && tag(it->ast, token + 1) == ZIG_TOKEN_colon) {
            next.name_token = token;
            token += 2;
        }
        if (tag(it->ast, token) == ZIG_TOKEN_keyword_anytype) {
            next.anytype_ellipsis = token;
            it->token = token + 1;
            *out = next;
            return true;
        }
        it->token = token;
        it->scan_token = false;
    }
}

ZigNodeSlice zig_ast_optional_nodes(ZigNodeIndex *buffer, const ZigNodeIndex *items, size_t count) {
    size_t n = 0;
    for (; n < count && items[n] != ZIG_INDEX_NONE; n++) buffer[n] = items[n];
    return (ZigNodeSlice){buffer, n};
}

static ZigNodeSlice compact_list(ZigAstView ast, ZigAstData data) {
    return zig_ast_extra_slice(ast.extra, data.lhs, data.rhs - data.lhs);
}

ZigNodeSlice zig_ast_root_declarations(ZigAstView ast, bool zon) {
    if (zon) return (ZigNodeSlice){&ast.nodes[0].data.lhs, 1};
    return compact_list(ast, ast.nodes[0].data);
}

static ZigNodeSlice two_optional(ZigAstData data, ZigNodeIndex buffer[2]) {
    const ZigNodeIndex items[] = {data.lhs, data.rhs};
    return zig_ast_optional_nodes(buffer, items, 2);
}

bool zig_ast_builtin_parameters(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[2], ZigNodeSlice *out) {
    ZigAstNode item = ast.nodes[node];
    switch (item.tag) {
        case ZIG_NODE_builtin_call_two:
        case ZIG_NODE_builtin_call_two_comma:
            *out = two_optional(item.data, buffer);
            return true;
        case ZIG_NODE_builtin_call:
        case ZIG_NODE_builtin_call_comma:
            *out = compact_list(ast, item.data);
            return true;
        default: return false;
    }
}

bool zig_ast_block_statements(ZigAstView ast, ZigNodeIndex node, ZigNodeIndex buffer[2], ZigNodeSlice *out) {
    ZigAstNode item = ast.nodes[node];
    switch (item.tag) {
        case ZIG_NODE_block_two:
        case ZIG_NODE_block_two_semicolon:
            *out = two_optional(item.data, buffer);
            return true;
        case ZIG_NODE_block:
        case ZIG_NODE_block_semicolon:
            *out = compact_list(ast, item.data);
            return true;
        default: return false;
    }
}

ZigTokenIndex zig_ast_var_first(ZigDeclModifiers modifiers, ZigTokenIndex mut) {
    if (modifiers.visibility != ZIG_INDEX_NONE) return modifiers.visibility;
    if (modifiers.linkage != ZIG_INDEX_NONE) return modifiers.linkage;
    if (modifiers.threadlocal_token != ZIG_INDEX_NONE) return modifiers.threadlocal_token;
    if (modifiers.comptime_token != ZIG_INDEX_NONE) return modifiers.comptime_token;
    return mut;
}

bool zig_ast_tuple_to_named(ZigAstView ast, ZigNodeIndex type, bool tuple_like) {
    return tuple_like && type != ZIG_INDEX_NONE && ast.nodes[type].tag == ZIG_NODE_identifier;
}

ZigTokenIndex zig_ast_fn_name(ZigAstView ast, ZigTokenIndex fn, ZigTokenIndex *lparen) {
    ZigTokenIndex after = fn + 1;
    bool named = tag(ast, after) == ZIG_TOKEN_identifier;
    *lparen = after + (named ? 1u : 0u);
    assert(tag(ast, *lparen) == ZIG_TOKEN_l_paren);
    return named ? after : ZIG_INDEX_NONE;
}

ZigTokenIndex zig_ast_asm_volatile(ZigAstView ast, ZigTokenIndex token) {
    return tag(ast, token + 1) == ZIG_TOKEN_keyword_volatile ? token + 1 : ZIG_INDEX_NONE;
}
