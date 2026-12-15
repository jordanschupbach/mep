#include "rust_format_closure_core.h"

#include "rust_format_spelling.h"

bool rust_format_closure_needs_block(size_t statements, bool unsafe_block, bool has_attrs, bool labeled,
                                      StrView prefix, RustFormatClosureComment comment,
                                      const void* context, const void* block) {
    return unsafe_block || statements > 1 || has_attrs || comment(context, block) ||
           sv_find_char(prefix, '\n', 0) != SV_NPOS || labeled;
}

bool rust_format_closure_veto_wrap(RustAstExprKind body, RustAstExprKind left) {
    switch (body) {
    case RUST_AST_EXPR_Call:
    case RUST_AST_EXPR_Binary:
    case RUST_AST_EXPR_Cast:
    case RUST_AST_EXPR_Type:
    case RUST_AST_EXPR_Assign:
    case RUST_AST_EXPR_AssignOp:
    case RUST_AST_EXPR_Field:
    case RUST_AST_EXPR_Index:
    case RUST_AST_EXPR_Range:
    case RUST_AST_EXPR_Try:
        return left != RUST_AST_EXPR_ConstBlock && rust_ast_expr_is_complete(left);
    default:
        return false;
    }
}

static bool look_through(RustAstExprKind kind) {
    return kind == RUST_AST_EXPR_AddrOf || kind == RUST_AST_EXPR_Try ||
           kind == RUST_AST_EXPR_Unary || kind == RUST_AST_EXPR_Cast;
}

static RustAstExprKind innermost_kind(const void* expr, RustFormatExprInspect inspect) {
    while (expr) {
        RustFormatExprView view = inspect(expr);
        if (!look_through(view.kind)) return view.kind;
        expr = view.lhs;
    }
    return RUST_AST_EXPR_Err;
}

bool rust_format_closure_force_block(const void* expr, bool in_macro, bool modern, RustFormatExprInspect inspect) {
    if (in_macro) return false;
    switch (innermost_kind(expr, inspect)) {
    case RUST_AST_EXPR_If:
    case RUST_AST_EXPR_While:
    case RUST_AST_EXPR_ForLoop: return true;
    case RUST_AST_EXPR_Loop: return modern;
    default: return false;
    }
}

bool rust_format_closure_allow_multiline(const void* expr, RustFormatExprInspect inspect) {
    switch (innermost_kind(expr, inspect)) {
    case RUST_AST_EXPR_Match:
    case RUST_AST_EXPR_Gen:
    case RUST_AST_EXPR_Block:
    case RUST_AST_EXPR_TryBlock:
    case RUST_AST_EXPR_Loop:
    case RUST_AST_EXPR_Struct: return true;
    default: return false;
    }
}

void rust_format_rewrite_closure_body(bool block, bool empty_without_comments, bool default_return,
                                      bool in_macro, RustFormatClosureRewrite rewrite, void* context) {
    if (block) {
        if (empty_without_comments) {
            rewrite(context, RUST_CLOSURE_EMPTY);
        } else if (!default_return || in_macro || !rewrite(context, RUST_CLOSURE_UNWRAP)) {
            rewrite(context, RUST_CLOSURE_KEEP_BLOCK);
        }
    } else if (!rewrite(context, RUST_CLOSURE_EXPRESSION)) {
        rewrite(context, RUST_CLOSURE_WRAP);
    }
}

const void* rust_format_unwrap_closure(const void* body, RustFormatClosureUnwrap unwrap, const void* context) {
    const void* nested;
    while ((nested = unwrap(context, body))) body = nested;
    return body;
}

bool rust_format_closure_retry_inline(StrView wrapped, bool default_return) {
    if (!default_return) return false;
    size_t count = 0;
    StrView line;
    while (rust_format_next_line(&wrapped, &line)) {
        if (++count > 7) return false;
    }
    return true;
}

bool rust_format_closure_wrap_condition(StrView condition, size_t width) {
    return condition.len > width || sv_find_char(condition, '\n', 0) != SV_NPOS;
}

void rust_format_closure_prefix(Str* out, bool binder, StrView lifetimes, bool constant,
                                bool immovable, uint8_t coroutine, uint8_t capture) {
    if (binder) {
        str_append_cstr(out, "for<");
        str_append(out, lifetimes);
        str_append_cstr(out, "> ");
    }
    str_append_cstr(out, rust_format_const_word(constant, false));
    if (immovable) str_append_cstr(out, "static ");
    str_append_cstr(out, rust_format_coro_word(coroutine));
    if (capture == RUST_CLOSURE_CAPTURE_MOVE) str_append_cstr(out, "move ");
    if (capture == RUST_CLOSURE_CAPTURE_USE) str_append_cstr(out, "use ");
}

bool rust_format_closure_param_shapes(RustFormatShape shape, size_t prefix_width, RustFormatShape* nested,
                                      RustFormatShape* param, size_t* failure_width) {
    *failure_width = shape.width;
    if (!rust_format_sub_shape(&shape, prefix_width, true)) return false;
    *failure_width = shape.width;
    if (!rust_format_sub_shape(&shape, 4, false)) return false;
    *nested = shape;
    *failure_width = shape.width;
    if (!rust_format_sub_shape(&shape, 1, false)) return false;
    ++shape.offset;
    *param = rust_format_visual_shape(shape, 0);
    return true;
}

size_t rust_format_closure_decl(Str* out, StrView prefix, StrView params, StrView return_type, StrView indent) {
    str_append(out, prefix);
    str_push(out, '|');
    str_append(out, params);
    str_push(out, '|');
    if (return_type.len) {
        if (sv_find_char(str_view(out), '\n', 0) != SV_NPOS) {
            str_push(out, '\n');
            str_append(out, indent);
        } else {
            str_push(out, ' ');
        }
        str_append(out, return_type);
    }
    return rust_format_last_line_width(str_view(out)) + 1;
}
