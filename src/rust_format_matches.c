// rust_format_matches.c -- rustfmt's matches.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//! Format match expression.
#include "rust_format_internal.h"
#include "rust_format_match_core.h"

/// A non-NULL view (std::string::data() is never NULL; the cores test .ptr).
static StrView nn(StrView s) { return s.ptr ? s : sv_make("", 0); }

static RfShape match_shape(RustFormatShape l) {
    RfShape s = {l.width, rf_indent_new(l.indent.block, l.indent.alignment), l.offset};
    return s;
}

static RustFormatShape match_layout(RfShape shape) {
    RustFormatShape l = {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    return l;
}

static RfResult rewrite_match_arms(const RfCtx *ctx, const ArmVec *arms, RfShape shape, Span span,
                                   uint32_t open_brace_pos);
static RfResult rewrite_match_arm(const RfCtx *ctx, const Arm *arm, RfShape shape, bool is_last);
static RfResult rewrite_match_body(const RfCtx *ctx, const Expr *body, StrView pats_str, RfShape shape,
                                   bool has_guard, Span arrow_span, bool is_last);
static RfResult rewrite_guard(const RfCtx *ctx, const Guard *guard, RfShape shape, size_t pattern_width,
                              bool multiline_pattern);
static RfResult nop_block_collapse(RfResult block_str, size_t budget);

RfResult rf_rewrite_match(const RfCtx *ctx, const Expr *cond, const ArmVec *arms, RfShape shape, Span span,
                          const AttrVec *attrs, MatchKind match_kind) {
    const RfConfig *config = ctx->config;
    RustFormatShape c_shape = match_layout(shape);
    if (!rust_format_match_condition_shape(&c_shape, rf_config_max_width(config))) {
        return rf_err(rf_error_exceeds(c_shape.width, span));
    }
    RfShape cond_shape = match_shape(c_shape);
    RfResult cond_r = rf_rewrite_expr(ctx, cond, cond_shape);
    if (!cond_r.ok) return rf_err(cond_r.err);
    StrView cond_str = cond_r.v;

    // match_arm_indent = true
    RfIndent nested_indent = rf_indent_block_indent(shape.indent, config);
    StrView nested_indent_str = rf_indent_to_string(nested_indent, config);

    // Inner attributes.
    AttrVec inner_attrs = rf_inner_attributes(attrs);
    StrView inner_attrs_str = sv_make("", 0);
    if (inner_attrs.len != 0) {
        RfShape s = rf_config_style_edition(config) <= RF_STYLE_2021
            ? shape : rf_shape_block_indent(shape, rf_config_tab_spaces(config));
        RfResult r = rf_rewrite_attrs(ctx, &inner_attrs, s);
        if (!r.ok) return rf_err(r.err);
        inner_attrs_str = r.v;
    }

    uint32_t open_brace_pos;
    if (inner_attrs.len == 0) {
        uint32_t hi = arms->len == 0 ? span.hi : rf_spanned_arm(&arms->items[0]).lo;
        open_brace_pos = rf_sp_span_after(ctx->snippet_provider, rf_mk_sp(cond->span.hi, hi), SV_LIT("{"));
    } else {
        open_brace_pos = inner_attrs.items[inner_attrs.len - 1].span.hi;
    }

    StrView arms_str = sv_make("", 0);
    StrView empty_body = {NULL, 0}, original = {NULL, 0};
    if (arms->len == 0) {
        empty_body = rf_ctx_snippet(ctx, rf_mk_sp(open_brace_pos, span.hi - 1));
        if (rf_trim_start(empty_body).len != 0) original = rf_ctx_snippet(ctx, span);
    } else {
        Span span_after_cond = rf_mk_sp(cond->span.hi, span.hi);
        RfResult rewritten = rewrite_match_arms(ctx, arms, shape, span_after_cond, open_brace_pos);
        if (!rewritten.ok) return rf_err(rewritten.err);
        arms_str = rewritten.v;
    }
    StrView outer_indent = rf_indent_to_string(shape.indent, config);
    Str out = STR_INIT;
    RustFormatMatch m;
    m.condition = nn(cond_str);
    m.arms = nn(arms_str);
    m.attrs = inner_attrs.len == 0 ? sv_make(NULL, 0) : nn(inner_attrs_str);
    m.outer_indent = nn(outer_indent);
    m.inner_indent = nn(nested_indent_str);
    m.empty_body = empty_body;
    m.original = original;
    m.condition_width = cond_shape.width;
    m.empty = arms->len == 0;
    m.postfix = match_kind == MatchKind_Postfix;
    rust_format_spell_match(&out, m);
    return rf_ok(rf_take_str(&out));
}

static StrView arm_comma(const RfConfig *config, const Expr *body, bool is_last) {
    (void)is_last;
    bool plain_block = body->kind == RUST_AST_EXPR_Block && body->block->rules == BlockCheckMode_Default;
    return sv_from_cstr(rust_format_match_comma(rf_config_match_block_trailing_comma(config), plain_block));
}

typedef struct {
    const RfCtx *ctx;
    const ArmVec *arms;
    const Span *arm_spans;
    RfShape arm_shape;
} MatchArmsEnv;

static uint32_t match_arm_lo(void *env, size_t i) {
    MatchArmsEnv *e = env;
    return e->arm_spans[i].lo;
}

static uint32_t match_arm_hi(void *env, size_t i) {
    MatchArmsEnv *e = env;
    return e->arm_spans[i].hi;
}

static RfResult match_arm_item(void *env, size_t i) {
    MatchArmsEnv *e = env;
    return rewrite_match_arm(e->ctx, &e->arms->items[i], e->arm_shape, i + 1 == e->arms->len);
}

/// Collect a byte position of the beginning `|` for each arm, if available.
static RfResult rewrite_match_arms(const RfCtx *ctx, const ArmVec *arms, RfShape shape, Span span,
                                   uint32_t open_brace_pos) {
    // match_arm_indent = true
    RfShape arm_shape =
        rf_shape_with_max_width(rf_shape_block_indent(shape, rf_config_tab_spaces(ctx->config)), ctx->config);

    ARRAY(Span) arm_spans = {NULL, 0, 0};
    for (size_t i = 0; i < arms->len; i++) {
        const Arm *arm = &arms->items[i];
        Span range = rf_spanned_arm(arm);
        uint32_t lo = rust_format_match_arm_lo(rf_ctx_snippet(ctx, arm->pat->span), range.lo,
                                               rf_spanned_pat(arm->pat).lo);
        rf_push(&arm_spans, rf_mk_sp(lo, range.hi));
    }
    MatchArmsEnv env = {ctx, arms, arm_spans.items, arm_shape};
    RfListItemVec arms_vec = rf_itemize_list(ctx->snippet_provider, arms->len, SV_LIT("}"), SV_LIT("|"),
                                             match_arm_lo, match_arm_hi, match_arm_item, &env, open_brace_pos,
                                             span.hi, false);
    // We will add/remove commas inside `arm.rewrite()`, and hence no separator here.
    RfListFormatting fmt = rf_list_formatting_new(arm_shape, ctx->config);
    fmt.separator = SV_LIT("");
    fmt.preserve_newline = true;

    return rf_write_list(&arms_vec, &fmt);
}

typedef struct {
    bool extend;
    const Expr *body;
} FlattenedArm;

static FlattenedArm flatten_arm_body(const RfCtx *ctx, const Expr *body, RfOptShape opt_shape);

static RfResult rewrite_match_arm(const RfCtx *ctx, const Arm *arm, RfShape shape, bool is_last) {
    const RfConfig *config = ctx->config;
    Span missing_span;
    StrView attrs_str = sv_make("", 0);
    if (arm->attrs.len != 0) {
        if (rf_contains_skip(ctx, &arm->attrs)) {
            if (!arm->body) return rf_err_unknown();
            const Expr *body = flatten_arm_body(ctx, arm->body, rf_none_shape()).body;
            // `arm.span()` does not include trailing comma, add it manually.
            return rf_ok(rf_concat(rf_ctx_snippet(ctx, rf_spanned_arm(arm)), arm_comma(config, body, is_last)));
        }
        missing_span = rf_mk_sp(arm->attrs.items[arm->attrs.len - 1].span.hi, arm->pat->span.lo);
        RfResult a = rf_rewrite_attrs(ctx, &arm->attrs, shape);
        if (!a.ok) return rf_err(a.err);
        attrs_str = a.v;
    } else {
        Span s = rf_spanned_arm(arm);
        missing_span = rf_mk_sp(s.lo, s.lo);
    }

    // Leading pipe offset
    // 2 = `| `
    // match_arm_leading_pipes = Never
    // non-default config: match_arm_leading_pipes
    size_t pipe_offset = 0;
    StrView pipe_str = SV_LIT("");

    // Patterns
    if (!arm->body) return rf_err_unknown();
    const Expr *body = arm->body;
    bool labeled_block = body->kind == RUST_AST_EXPR_Block && body->has_label;
    size_t overhead = rust_format_match_pattern_overhead(labeled_block, labeled_block ? body->label.ident.name.len : 0);
    RfOptShape pat_shape_o = rf_shape_sub_width(shape, overhead);
    if (pat_shape_o.has) pat_shape_o = rf_shape_offset_left(pat_shape_o.v, pipe_offset);
    if (!pat_shape_o.has) return rf_err(rf_error_exceeds(shape.width, arm->span));
    RfResult pats_r = rf_rewrite_pat(ctx, arm->pat, pat_shape_o.v);
    if (!pats_r.ok) return rf_err(pats_r.err);
    StrView pats_str = pats_r.v;

    // Guard
    bool block_like_pat = rf_trimmed_last_line_width(pats_str) <= rf_config_tab_spaces(config);
    bool new_line_guard = rf_contains_char(pats_str, '\n') && !block_like_pat;
    RfResult guard_r = rewrite_guard(ctx, arm->guard, shape, rf_trimmed_last_line_width(pats_str), new_line_guard);
    if (!guard_r.ok) return rf_err(guard_r.err);
    StrView guard_str = guard_r.v;

    StrView rhs = rf_concat3(pipe_str, pats_str, guard_str);
    RfResult lhs_r = rf_combine_strs_with_missing_comments(ctx, attrs_str, rhs, missing_span, shape, false);
    if (!lhs_r.ok) return rf_err(lhs_r.err);
    StrView lhs_str = lhs_r.v;

    Span arrow_span = rf_mk_sp(arm->pat->span.hi, rf_spanned_expr(body).lo);
    return rewrite_match_body(ctx, body, lhs_str, shape, rf_contains_char(guard_str, '\n'), arrow_span, is_last);
}

static bool stmt_is_expr_mac(const Stmt *stmt) {
    if (stmt->kind == RUST_AST_STMT_Expr) {
        if (stmt->expr->kind == RUST_AST_EXPR_MacCall) return true;
    }
    return false;
}

static const Block *block_can_be_flattened(const RfCtx *ctx, const Expr *expr) {
    if (expr->kind == RUST_AST_EXPR_Block) {
        const Block *block = expr->block;
        if (!expr->has_label && !rf_is_unsafe_block(block) && !rf_ctx_inside_macro(ctx) &&
            rf_is_simple_block(ctx, block, &expr->attrs) && !stmt_is_expr_mac(block->stmts.items[0])) {
            return block;
        }
    }
    return NULL;
}

typedef struct {
    const RfCtx *rewrite;
    RfOptShape shape;
} FlattenEnv;

static RustFormatMatchBlock flatten_inspect_block(const void *data, const void *expr) {
    const FlattenEnv *c = data;
    const Expr *node = expr;
    const Block *block = block_can_be_flattened(c->rewrite, node);
    const Expr *inner = block ? rf_stmt_expr(block->stmts.items[0]) : NULL;
    RustFormatMatchBlock r = {inner, block != NULL, inner && inner->kind == RUST_AST_EXPR_Block,
                              inner && inner->attrs.len != 0};
    return r;
}

static RustFormatExprView flatten_inspect_expr(const void *opaque) {
    const Expr *expr = opaque;
    RustFormatExprView v = {expr->lhs, NULL, NULL, (RustAstExprKind)expr->kind, false};
    return v;
}

static bool flatten_multiline_cond(const void *data, const void *expr) {
    const FlattenEnv *c = data;
    RfOpt cond = rf_rewrite_cond(c->rewrite, (const Expr *)expr, c->shape.v);
    return cond.has && rf_contains_char(cond.v, '\n');
}

// (extend, body)
// @extend: true if the arm body can be put next to `=>`
// @body: flattened body, if the body is block with a single expression
static FlattenedArm flatten_arm_body(const RfCtx *ctx, const Expr *body, RfOptShape opt_shape) {
    FlattenEnv state = {ctx, opt_shape};
    bool extend;
    const void *flattened = rust_format_match_flatten(body, opt_shape.has, rf_config_force_multiline_blocks(ctx->config),
                                                      flatten_inspect_block, flatten_inspect_expr,
                                                      flatten_multiline_cond, &state, &extend);
    FlattenedArm r = {extend, (const Expr *)flattened};
    return r;
}

static StrView spell_arm(RustFormatMatchArm arm) {
    Str out = STR_INIT;
    rust_format_spell_match_arm(&out, arm);
    return rf_take_str(&out);
}

static size_t arrow_search(StrView snippet) {
    RfOptSize pos = rf_find_last_uncommented(snippet, SV_LIT("=>"));
    return pos.has ? pos.v : SV_NPOS;
}

typedef struct {
    const RfCtx *rewrite;
    const Expr *body;
    RfResult original, next;
} MatchBodyCtx;

static bool match_body_rewrite(void *data, RustFormatShape c_shape, bool next, StrView *out) {
    MatchBodyCtx *c = data;
    RfShape inner = match_shape(c_shape);
    RfResult *result = next ? &c->next : &c->original;
    *result = nop_block_collapse(rf_format_expr(c->body, RF_EXPR_TYPE_STATEMENT, c->rewrite, inner), inner.width);
    if (!result->ok) return false;
    *out = nn(result->v);
    return true;
}

static bool match_body_prefer(StrView original, StrView next) {
    return rf_prefer_next_line(original, next, RF_RHS_TACTICS_DEFAULT);
}

static RfResult rewrite_match_body(const RfCtx *ctx, const Expr *body_in, StrView pats_str, RfShape shape,
                                   bool has_guard, Span arrow_span, bool is_last) {
    const RfConfig *config = ctx->config;
    FlattenedArm flat =
        flatten_arm_body(ctx, body_in, rf_shape_offset_left(shape, rf_extra_offset(pats_str, shape) + 4));
    bool extend = flat.extend;
    const Expr *body = flat.body;
    bool is_block = false;
    bool is_empty_blk = false;
    if (body->kind == RUST_AST_EXPR_Block) {
        is_block = true;
        is_empty_blk = rf_is_empty_block(ctx, body->block, &body->attrs);
    }

    StrView comma = arm_comma(config, body, is_last);

    RfIndent next_line_indent = (!is_block || is_empty_blk) ? rf_indent_block_indent(shape.indent, config)
                                                            : shape.indent;
    bool forbid_same_line = !rust_format_match_inline_allowed(nn(pats_str), has_guard, is_empty_blk,
                                                              body->attrs.len != 0);

    // Look for comments between `=>` and the start of the body.
    StrView comment = {NULL, 0};
    if (!rust_format_match_arrow_comment(rf_ctx_snippet(ctx, arrow_span),
                                         rf_config_style_edition(config) <= RF_STYLE_2021, arrow_search, &comment)) {
        rf_panic("called `Option::unwrap()` on a `None` value (match arm `=>`)", arrow_span.lo);
    }
    StrView arrow_comment = sv_make("", 0);
    if (comment.len) {
        RfResult c = rf_rewrite_comment(comment, false, shape, config);
        if (!c.ok) return rf_err(c.err);
        arrow_comment = c.v;
    }

    MatchBodyCtx state;
    state.rewrite = ctx;
    state.body = body;
    state.original = rf_err_unknown();
    state.next = rf_err_unknown();
    RustFormatShape input = match_layout(shape);
    RustFormatIndent next_indent = {next_line_indent.block_indent, next_line_indent.alignment};
    StrView text = {NULL, 0};
    uint8_t status = rust_format_match_rewrite_body(input, next_indent, rf_config_max_width(config), nn(pats_str),
                                                    comma.len, forbid_same_line || arrow_comment.len != 0, is_block,
                                                    extend, match_body_rewrite, match_body_prefer, &state, &text);
    if (status == RUST_ARM_FAILED) return state.next;
    StrView selected = text;
    RustFormatMatchArm arm;
    if (status == RUST_ARM_NEXT) {
        // combine_next_line_body
        StrView inner = rf_indent_to_string_with_newline(next_line_indent, config);
        StrView outer = rf_indent_to_string_with_newline(shape.indent, config);
        bool wrap = !is_block && rf_config_match_arm_blocks(config) && !rf_ctx_inside_macro(ctx);
        bool semicolon = wrap && rf_config_style_edition(config) > RF_STYLE_2021 && rf_semicolon_for_expr(ctx, body);
        arm.pattern = nn(pats_str);
        arm.body = nn(selected);
        arm.comment = nn(arrow_comment);
        arm.outer_indent = nn(outer);
        arm.inner_indent = nn(inner);
        arm.comma = nn(comma);
        arm.inline_body = false;
        arm.block = is_block;
        arm.wrap = wrap;
        arm.forbid_inline = forbid_same_line;
        arm.semicolon = semicolon;
        arm.trailing_block_comma = rf_config_match_block_trailing_comma(config);
        return rf_ok(spell_arm(arm));
    }
    // combine_orig_body
    arm.pattern = nn(pats_str);
    arm.body = nn(selected);
    arm.comment = sv_make(NULL, 0);
    arm.outer_indent = sv_make(NULL, 0);
    arm.inner_indent = sv_make(NULL, 0);
    arm.comma = nn(comma);
    arm.inline_body = true;
    arm.block = is_block;
    arm.wrap = false;
    arm.forbid_inline = false;
    arm.semicolon = false;
    arm.trailing_block_comma = false;
    return rf_ok(spell_arm(arm));
}

typedef struct {
    const RfCtx *rewrite;
    const Expr *condition;
    RfResult result;
} GuardCtx;

static bool guard_rewrite(void *data, RustFormatShape next, StrView *out) {
    GuardCtx *c = data;
    c->result = rf_rewrite_expr(c->rewrite, c->condition, match_shape(next));
    if (!c->result.ok) return false;
    *out = nn(c->result.v);
    return true;
}

// The `if ...` guard on a match arm.
static RfResult rewrite_guard(const RfCtx *ctx, const Guard *guard, RfShape shape,
                              // The amount of space used up on this line for the pattern in
                              // the arm (excludes offset).
                              size_t pattern_width, bool multiline_pattern) {
    const RfConfig *config = ctx->config;
    if (!guard) return rf_ok(SV_LIT(""));
    GuardCtx state;
    state.rewrite = ctx;
    state.condition = guard->cond;
    state.result = rf_err_unknown();
    RustFormatShape source = match_layout(shape);
    RustFormatIndent indent = {0, 0};
    StrView text = {NULL, 0};
    uint8_t status = rust_format_rewrite_guard(source, pattern_width, multiline_pattern, rf_config_tab_spaces(config),
                                               rf_config_max_width(config), guard_rewrite, &state, &text, &indent);
    switch (status) {
    case RUST_GUARD_INLINE: return rf_ok(rf_concat(SV_LIT(" if "), state.result.v));
    case RUST_GUARD_INDENTED:
        return rf_ok(rf_concat3(rf_indent_to_string_with_newline(rf_indent_new(indent.block, indent.alignment), config),
                                SV_LIT("if "), state.result.v));
    case RUST_GUARD_WIDTH: return rf_err(rf_error_exceeds(shape.width, guard->cond->span));
    default: return state.result;
    }
}

static RfResult nop_block_collapse(RfResult block_str, size_t budget) {
    if (!block_str.ok) return block_str;
    switch (rust_format_match_collapse(block_str.v, budget)) {
    case RUST_MATCH_BLOCK_COLLAPSE: return rf_ok(SV_LIT("{}"));
    case RUST_MATCH_BLOCK_INVALID: rf_panic("called `Option::unwrap()` on a `None` value (nop_block_collapse)", 0);
    default: return block_str;
    }
}
