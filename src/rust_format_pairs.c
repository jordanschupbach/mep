// Paired expression layout ported from rustfmt (MIT OR Apache-2.0).
#include "rust_format_pairs.h"

#include "rust_format_internal.h"
#include "rust_format_text.h"

RustFormatOperands rust_format_flatten_pairs(const void* root, uint8_t op, RustFormatReadBinary read) {
    RustFormatOperands stack = ARRAY_INIT;
    RustFormatOperands output = ARRAY_INIT;
    const void* node = root;
    for (;;) {
        RustFormatBinaryNode binary = read(node);
        if (binary.binary && binary.op == op) {
            array_push(&stack, binary.rhs);
            node = binary.lhs;
            continue;
        }
        array_push(&output, node);
        if (stack.len == 0) break;
        node = array_pop(&stack);
    }
    array_free(&stack);
    return output;
}

static StrView first_line(StrView text) {
    size_t newline = sv_find_char(text, '\n', 0);
    return newline == SV_NPOS ? text : sv_sub(text, 0, newline);
}

static StrView last_line(StrView text) {
    size_t newline = sv_rfind_char(text, '\n');
    return newline == SV_NPOS ? text : sv_tail(text, newline + 1);
}

bool rust_format_pair_fits(StrView lhs, StrView rhs, size_t infix, size_t suffix, size_t width, size_t tab_spaces) {
    StrView first = first_line(rhs);
    // The Rust lines iterator strips CR only on a line that ends in LF.
    bool multiline = first.len != rhs.len;
    StrView trimmed = first;
    if (multiline && trimmed.len && trimmed.ptr[trimmed.len - 1] == '\r') --trimmed.len;
    if (multiline && lhs.len > tab_spaces && !(trimmed.len && trimmed.ptr[trimmed.len - 1] == '{')) return false;
    return rust_format_display_width(last_line(lhs)) + infix + rust_format_display_width(first) + suffix <= width;
}

bool rust_format_pair_tail_fits(StrView result, StrView last, size_t prefix_len, size_t width, size_t tab_spaces) {
    StrView first = first_line(result);
    if (rust_format_display_width(first) > width) return false;
    if (first.len == result.len || (last.len && last.ptr[0] == '{')) return true;
    return !(last.len && last.ptr[0] == '(') && prefix_len <= tab_spaces;
}

static size_t subtract_width(size_t width, size_t amount) {
    return amount < width ? width - amount : 0;
}

static bool pair_rhs_shape(RustFormatShape* shape, size_t left, size_t right) {
    if (!rust_format_sub_shape(shape, left, false)) return false;
    shape->offset += left;
    return rust_format_sub_shape(shape, right, false);
}

bool rust_format_rewrite_pair(StrView prefix, StrView infix, StrView suffix, RustFormatShape shape,
                              bool separator_back, size_t max_width, size_t tab_spaces,
                              const RustFormatPairOps* ops, void* context) {
    size_t used = shape.indent.block + shape.offset;
    RustFormatShape lhs = shape;
    size_t overhead = separator_back ? used + prefix.len + rust_format_trim_end(infix).len : used;
    lhs.width = subtract_width(max_width, overhead);
    StrView text;
    if (!ops->rewrite(context, false, lhs, &text)) return false;
    ops->append(context, prefix);
    ops->append(context, text);

    StrView left = ops->output(context);
    RustFormatShape rhs = shape;
    if (pair_rhs_shape(&rhs, rust_format_display_width(last_line(left)) + infix.len, suffix.len) &&
        ops->rewrite(context, true, rhs, &text) &&
        rust_format_pair_fits(left, text, infix.len, suffix.len, shape.width, tab_spaces)) {
        ops->append(context, infix);
        ops->append(context, text);
        ops->append(context, suffix);
        return true;
    }

    rhs.indent = rust_format_block_indent(shape.indent, tab_spaces);
    rhs.offset = rhs.indent.alignment;
    rhs.width = subtract_width(max_width, rhs.indent.block + rhs.indent.alignment);
    if (!rust_format_sub_shape(&rhs, subtract_width(max_width, used + shape.width), false)) {
        ops->exceeds(context, rhs.width);
        return false;
    }
    StrView separator = separator_back ? rust_format_trim_end(infix) : rust_format_trim_start(infix);
    if (!separator_back && !pair_rhs_shape(&rhs, separator.len, 0)) {
        ops->exceeds(context, rhs.width);
        return false;
    }
    if (!ops->rewrite(context, true, rhs, &text)) return false;
    if (separator_back) ops->append(context, separator);
    ops->newline_indent(context, rhs.indent);
    if (!separator_back) ops->append(context, separator);
    ops->append(context, text);
    ops->append(context, suffix);
    return true;
}

static void append_separator(const RustFormatChainOps* ops, void* context, StrView separator, bool leading_space) {
    if (leading_space) ops->append(context, SV_LIT(" "));
    ops->append(context, separator);
    ops->append(context, SV_LIT(" "));
}

static bool horizontal_chain(size_t count, StrView separator, RustFormatShape shape, size_t tab_spaces,
                             const RustFormatChainOps* ops, void* context) {
    for (size_t i = 0; i + 1 < count; ++i) {
        StrView text;
        if (!ops->default_operand(context, i, &text) || first_line(text).len != text.len ||
            ops->output(context).len > shape.width) return false;
        ops->append(context, text);
        append_separator(ops, context, separator, true);
    }
    StrView prefix = ops->output(context);
    RustFormatShape tail = shape;
    tail.indent.alignment = 0;
    StrView text;
    if (!pair_rhs_shape(&tail, rust_format_display_width(last_line(prefix)), 0) ||
        !ops->rewrite_operand(context, count - 1, tail, &text)) return false;
    ops->append(context, text);
    return rust_format_pair_tail_fits(ops->output(context), text, prefix.len, shape.width, tab_spaces) &&
           ops->fits(context);
}

bool rust_format_rewrite_chain(size_t count, StrView separator, RustFormatShape shape,
                               size_t max_width, size_t tab_spaces, bool allow_horizontal,
                               const RustFormatChainOps* ops, void* context) {
    if (allow_horizontal && horizontal_chain(count, separator, shape, tab_spaces, ops, context)) return true;
    ops->reset(context);
    size_t used = shape.indent.block + shape.offset;
    RustFormatShape nested = rust_format_block_shape(shape, tab_spaces);
    nested.width = subtract_width(max_width, nested.indent.block + nested.indent.alignment);
    if (!rust_format_sub_shape(&nested, subtract_width(max_width, used + shape.width), false)) {
        ops->exceeds(context, nested.width);
        return false;
    }

    StrView text;
    if (!ops->default_operand(context, 0, &text)) return false;
    ops->append(context, text);
    for (size_t i = 1; i < count; ++i) {
        StrView output = ops->output(context);
        StrView last = last_line(output);
        size_t offset = last.len == output.len ? used : 0;
        if (rust_format_display_width(last) + offset <= nested.indent.block + nested.offset) {
            StrView trimmed = rust_format_trim_end(rust_format_trim_start(last));
            RustFormatShape line = shape;
            if (pair_rhs_shape(&line, separator.len + 2 + rust_format_display_width(trimmed), 0) &&
                ops->rewrite_operand(context, i, line, &text)) {
                append_separator(ops, context, separator, true);
                ops->append(context, text);
                continue;
            }
        }
        ops->newline_indent(context, nested.indent);
        append_separator(ops, context, separator, false);
        if (!ops->default_operand(context, i, &text)) return false;
        ops->append(context, text);
    }
    return true;
}

// ===========================================================================
// rustfmt's pairs.rs (was rust_format_pairs.cpp).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.

static RfShape pairs_shape(RustFormatShape layout) {
    RfShape s = {layout.width, rf_indent_new(layout.indent.block, layout.indent.alignment), layout.offset};
    return s;
}

static RustFormatShape pairs_layout(RfShape shape) {
    RustFormatShape l = {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    return l;
}

// PairList<'_, '_, ast::Expr>: the flattened binop chain.
typedef struct {
    const Expr *expr;
    RfResult rewrite;
} PairEntry;
typedef ARRAY(PairEntry) PairEntryVec;
typedef struct {
    PairEntryVec list;
    StrView separator;
    Span span;
} PairList;

static bool is_ident_or_bool_lit(const Expr *expr) {
    switch (expr->kind) {
    case RUST_AST_EXPR_Path: return expr->qself == NULL && expr->path->segments.len == 1;
    case RUST_AST_EXPR_Lit: return expr->lit.kind == RUST_LIT_Bool;
    case RUST_AST_EXPR_Unary:
    case RUST_AST_EXPR_AddrOf:
    case RUST_AST_EXPR_Paren:
    case RUST_AST_EXPR_Try: return is_ident_or_bool_lit(expr->lhs);
    default: return false;
    }
}

static size_t let_chain_count(const PairList *pl) {
    size_t n = 0;
    for (size_t i = 0; i < pl->list.len; i++) {
        if (pl->list.items[i].expr->kind == RUST_AST_EXPR_Let) n++;
    }
    return n;
}

static bool can_rewrite_let_chain_single_line(const PairList *pl) {
    if (pl->list.len != 2) return false;

    bool fist_item_is_ident_or_bool_lit = is_ident_or_bool_lit(pl->list.items[0].expr);
    bool second_item_is_let_chain = pl->list.items[1].expr->kind == RUST_AST_EXPR_Let;

    return fist_item_is_ident_or_bool_lit && second_item_is_let_chain;
}

static RfResult flatten_default_rewrite(const RfCtx *ctx, RfShape shape, const Expr *node, size_t sep,
                                        bool is_first) {
    if (is_first) return rf_rewrite_expr(ctx, node, shape);
    size_t nested_overhead = sep + 1;
    size_t rhs_offset = rf_shape_rhs_overhead(shape, ctx->config);
    // non-default config: indent_style = Visual
    RfShape ns0 = rf_shape_with_max_width(rf_shape_block_indent(shape, rf_config_tab_spaces(ctx->config)), ctx->config);
    RfOptShape nested_shape = rf_shape_sub_width(ns0, rhs_offset);
    if (!nested_shape.has) return rf_err(rf_shape_exceeds(ns0, node->span));
    // binop_separator = Front (default)
    RfOptShape default_shape = rf_shape_offset_left(nested_shape.v, nested_overhead);
    if (!default_shape.has) return rf_err(rf_shape_exceeds(nested_shape.v, node->span));
    return rf_rewrite_expr(ctx, node, default_shape.v);
}

static RustFormatBinaryNode flatten_read_binary(const void *opaque) {
    const Expr *expr = opaque;
    RustFormatBinaryNode n = {expr->lhs, expr->rhs, (uint8_t)expr->binop, expr->kind == RUST_AST_EXPR_Binary};
    return n;
}

// impl FlattenPair for ast::Expr: flatten (has == false: None)
static bool flatten(const Expr *self, const RfCtx *ctx, RfShape shape, PairList *pl) {
    if (self->kind != RUST_AST_EXPR_Binary) return false;
    BinOpKind top_op = self->binop;

    RustFormatOperands heap = rust_format_flatten_pairs(self, (uint8_t)top_op, flatten_read_binary);
    // Copy the core's heap list into the arena before any rewrite can panic.
    ARRAY(const Expr *) operands = {NULL, 0, 0};
    for (size_t i = 0; i < heap.len; ++i) rf_push(&operands, (const Expr *)heap.items[i]);
    array_free(&heap);

    pl->list.items = NULL;
    pl->list.len = 0;
    pl->list.cap = 0;
    pl->span = rf_spanned_expr(self);
    pl->separator = sv_from_cstr(rust_ast_binop_str((uint8_t)top_op));
    for (size_t i = 0; i < operands.len; ++i) {
        const Expr *node = operands.items[i];
        PairEntry e;
        e.expr = node;
        e.rewrite = flatten_default_rewrite(ctx, shape, node, pl->separator.len, i == 0);
        rf_push(&pl->list, e);
    }

    return true;
}

typedef struct {
    const PairList *list;
    RfShape shape;
    const RfCtx *ctx;
    RfResult operand;
    RfBuf output;
} AllPairsCtx;

static bool all_pairs_default_operand(void *opaque, size_t i, StrView *output) {
    AllPairsCtx *c = opaque;
    const RfResult *def = &c->list->list.items[i].rewrite;
    if (!def->ok) {
        c->operand = rf_err(def->err);
        return false;
    }
    *output = def->v;
    return true;
}

static bool all_pairs_rewrite_operand(void *opaque, size_t i, RustFormatShape layout, StrView *output) {
    AllPairsCtx *c = opaque;
    c->operand = rf_rewrite_expr(c->ctx, c->list->list.items[i].expr, pairs_shape(layout));
    if (!c->operand.ok) return false;
    *output = c->operand.v;
    return true;
}

static void all_pairs_append(void *opaque, StrView text) {
    AllPairsCtx *c = opaque;
    if (text.len) rf_buf_push(&c->output, text);
}

static StrView all_pairs_output(void *opaque) {
    AllPairsCtx *c = opaque;
    return rf_buf_view(&c->output);
}

static void all_pairs_reset(void *opaque) {
    AllPairsCtx *c = opaque;
    rf_buf_truncate(&c->output, 0);
}

static void all_pairs_newline_indent(void *opaque, RustFormatIndent indent) {
    AllPairsCtx *c = opaque;
    rf_buf_push(&c->output,
                rf_indent_to_string_with_newline(rf_indent_new(indent.block, indent.alignment), c->ctx->config));
}

static void all_pairs_exceeds(void *opaque, size_t width) {
    AllPairsCtx *c = opaque;
    c->operand = rf_err(rf_error_exceeds(width, c->list->span));
}

static bool all_pairs_fits(void *opaque) {
    AllPairsCtx *c = opaque;
    return rf_filtered_str_fits(rf_buf_view(&c->output), rf_config_max_width(c->ctx->config), c->shape);
}

RfResult rf_rewrite_all_pairs(const Expr *expr, RfShape shape, const RfCtx *ctx) {
    PairList list;
    if (!flatten(expr, ctx, shape, &list)) return rf_err_unknown();
    AllPairsCtx context;
    context.list = &list;
    context.shape = shape;
    context.ctx = ctx;
    context.operand = rf_err_unknown();
    RfBuf empty = RF_BUF_INIT;
    context.output = empty;
    static const RustFormatChainOps ops = {
        all_pairs_default_operand, all_pairs_rewrite_operand, all_pairs_append, all_pairs_output,
        all_pairs_reset,           all_pairs_newline_indent,  all_pairs_exceeds, all_pairs_fits,
    };
    bool horizontal = let_chain_count(&list) == 0 || can_rewrite_let_chain_single_line(&list);
    if (!rust_format_rewrite_chain(list.list.len, list.separator, pairs_layout(shape), rf_config_max_width(ctx->config),
                                   rf_config_tab_spaces(ctx->config), horizontal, &ops, &context))
        return context.operand;
    return rf_ok(rf_buf_view(&context.output));
}

typedef struct {
    const RfRwNode *lhs;
    const RfRwNode *rhs;
    const RfCtx *ctx;
    RfResult operand;
    RfBuf output;
} PairCtx;

static bool pair_rewrite(void *opaque, bool rhs, RustFormatShape layout, StrView *output) {
    PairCtx *c = opaque;
    c->operand = rf_rewrite_rw(c->ctx, rhs ? c->rhs : c->lhs, pairs_shape(layout));
    if (!c->operand.ok) return false;
    *output = c->operand.v;
    return true;
}

static void pair_append(void *opaque, StrView text) {
    PairCtx *c = opaque;
    if (text.len) rf_buf_push(&c->output, text);
}

static StrView pair_output(void *opaque) {
    PairCtx *c = opaque;
    return rf_buf_view(&c->output);
}

static void pair_newline_indent(void *opaque, RustFormatIndent indent) {
    PairCtx *c = opaque;
    rf_buf_push(&c->output,
                rf_indent_to_string_with_newline(rf_indent_new(indent.block, indent.alignment), c->ctx->config));
}

static void pair_exceeds(void *opaque, size_t width) {
    PairCtx *c = opaque;
    c->operand = rf_err(rf_error_exceeds(width, rf_spanned_rw(c->rhs)));
}

// Rewrites a single pair.
RfResult rf_rewrite_pair(const RfRwNode *lhs, const RfRwNode *rhs, RfPairParts pp, const RfCtx *ctx, RfShape shape,
                         RfSeparatorPlace separator_place) {
    PairCtx context;
    context.lhs = lhs;
    context.rhs = rhs;
    context.ctx = ctx;
    context.operand = rf_err_unknown();
    RfBuf empty = RF_BUF_INIT;
    context.output = empty;
    static const RustFormatPairOps ops = {
        pair_rewrite, pair_append, pair_output, pair_newline_indent, pair_exceeds,
    };
    if (!rust_format_rewrite_pair(pp.prefix, pp.infix, pp.suffix, pairs_layout(shape),
                                  separator_place == RF_SEP_PLACE_BACK, rf_config_max_width(ctx->config),
                                  rf_config_tab_spaces(ctx->config), &ops, &context))
        return context.operand;
    return rf_ok(rf_buf_view(&context.output));
}
