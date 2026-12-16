// rust_format_expr.c -- rustfmt's expr.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_comment_scan.h"
#include "rust_format_expr_core.h"
#include "rust_parse_operator.h"

// ---------------------------------------------------------------------------
// Local helpers.

static const StrView NULL_SV = {NULL, 0};  // std::string_view{} / StrView{}

/// A non-NULL view (std::string::data() is never NULL; the cores test .ptr).
static StrView nn(StrView s) { return s.ptr ? s : sv_make("", 0); }

static RustFormatShape expr_layout(RfShape shape) {
    RustFormatShape l = {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    return l;
}

static RfShape expr_shape(RustFormatShape layout) {
    RfShape s = {layout.width, rf_indent_new(layout.indent.block, layout.indent.alignment), layout.offset};
    return s;
}

static void append_expr_text(void *data, StrView text) { rf_buf_push((RfBuf *)data, text); }

static void append_expr_indent(RfBuf *b, RustFormatIndent indent, const RfConfig *config) {
    rf_buf_push(b, rf_indent_to_string_with_newline(rf_indent_new(indent.block, indent.alignment), config));
}

static StrView render_block(StrView prefix, StrView label, StrView body, bool spaced) {
    RfBuf result = RF_BUF_INIT;
    rust_format_expr_emit_block(nn(prefix), nn(label), body, spaced, append_expr_text, &result);
    return rf_buf_view(&result);
}

static RustFormatExprInfo expr_info(const void *expression) {
    const Expr *expr = expression;
    const void *rhs = expr->kind == RUST_AST_EXPR_Repeat ? (const void *)expr->anon_const.value
                                                         : (const void *)expr->rhs;
    bool short_path = expr->kind == RUST_AST_EXPR_Path && !expr->qself && expr->path->segments.len <= 1;
    bool ends_in_dot = expr->kind == RUST_AST_EXPR_Lit && expr->lit.kind == RUST_LIT_Float &&
                       rust_format_float_ends_in_dot(nn(expr->lit.symbol), nn(expr->lit.suffix));
    RustFormatExprInfo info = {(RustAstExprKind)expr->kind, expr->lhs, rhs, short_path, expr->attrs.len != 0,
                               ends_in_dot};
    return info;
}

static const Label *label_of(const Expr *e) { return e->has_label ? &e->label : NULL; }

static RfRwNodeVec items_of(const ExprPtrVec *exprs) {
    RfRwNodeVec v = {NULL, 0, 0};
    for (size_t i = 0; i < exprs->len; i++) rf_push(&v, rf_rw_expr(exprs->items[i]));
    return v;
}

static RustFormatRhsTactic rhs_tactic(RfRhsTactics t) {
    switch (t) {
    case RF_RHS_TACTICS_FORCE_NEXT_LINE_WITHOUT_INDENT: return RUST_FORMAT_RHS_FORCE_NEXT;
    case RF_RHS_TACTICS_ALLOW_OVERFLOW: return RUST_FORMAT_RHS_ALLOW_OVERFLOW;
    default: return RUST_FORMAT_RHS_DEFAULT;
    }
}

static RfOptSeparatorTactic some_sep_tactic(RfSeparatorTactic t) {
    RfOptSeparatorTactic r = {true, t};
    return r;
}

static RfOptSeparatorTactic none_sep_tactic(void) {
    RfOptSeparatorTactic r = {false, RF_SEP_TACTIC_NEVER};
    return r;
}

// Forward declarations of file-local functions.
static RfOpt rewrite_empty_block(const RfCtx *ctx, const Block *block, const AttrVec *attrs, const Label *label,
                                 StrView prefix, RfShape shape);
static RfResult block_prefix(const RfCtx *ctx, const Block *block, RfShape shape);
static RfResult rewrite_single_line_block(const RfCtx *ctx, StrView prefix, const Block *block, const AttrVec *attrs,
                                          const Label *label, RfShape shape);
static RfResult rewrite_block(const Block *block, const AttrVec *attrs, const Label *label, const RfCtx *ctx,
                              RfShape shape);
static RfResult rewrite_block_inner(const Block *block, const AttrVec *attrs, const Label *label,
                                    bool allow_single_line, const RfCtx *ctx, RfShape shape);
static StrView rewrite_label(const RfCtx *ctx, const Label *opt_label);
static RfOpt extract_comment(Span span, const RfCtx *ctx, RfShape shape);
static bool block_has_statements(const Block *block);
static RfOptSeparatorTactic choose_separator_tactic(const RfCtx *ctx, Span span, bool singleton);
static RfResult rewrite_index(const Expr *expr, const Expr *index, const RfCtx *ctx, RfShape shape);
static RfResult rewrite_struct_lit(const RfCtx *ctx, const Expr *expr, RfShape shape);
static RfResult rewrite_let(const RfCtx *ctx, RfShape shape, const Pat *pat, const Expr *expr);
static RfResult rewrite_assignment(const RfCtx *ctx, const Expr *lhs, const Expr *rhs, const Span *op_span,
                                   RfShape shape);
static RfResult rewrite_expr_addrof(const RfCtx *ctx, BorrowKind borrow_kind, Mutability mutability,
                                    const Expr *expr, RfShape shape);

// ===========================================================================
// impl Rewrite for ast::Expr

RfResult rf_rewrite_expr(const RfCtx *ctx, const Expr *x, RfShape shape) {
    return rf_format_expr(x, RF_EXPR_TYPE_SUB_EXPRESSION, ctx, shape);
}

bool rf_lit_ends_in_dot(const Lit *lit, const RfCtx *ctx) {
    (void)ctx;
    switch (lit->kind) {
    case RUST_LIT_Float: return rf_float_lit_ends_in_dot(lit->symbol, lit->suffix);
    default: return false;
    }
}

// float_literal_trailing_zero = Preserve (the default); `suffix` empty = None.
bool rf_float_lit_ends_in_dot(StrView symbol, StrView suffix) {
    // non-default config: float_literal_trailing_zero
    return rust_format_float_ends_in_dot(nn(symbol), nn(suffix));
}

// ---------------------------------------------------------------------------
// ControlFlow (internal)

// Abstraction over control flow expressions
typedef struct {
    const Expr *cond;
    const Block *block;
    const Expr *else_block;
    const Label *label;
    const Pat *pat;
    StrView keyword;
    StrView matcher;
    StrView connector;
    bool allow_single_line;
    // HACK: `true` if this is an `if` expression in an `else if`.
    bool nested_if;
    bool is_loop;
    Span span;
} ControlFlow;
RF_OPT_TYPE(OptControlFlow, ControlFlow);

typedef struct {
    StrView text;
    size_t used_width;
} CondResult;
RF_RESULT_TYPE(CondResultR, CondResult);

static CondResultR cond_err(RfRewriteError e) {
    CondResultR r;
    r.ok = false;
    r.v.text = sv_make("", 0);
    r.v.used_width = 0;
    r.err = e;
    return r;
}

static CondResultR cond_ok(StrView text, size_t used_width) {
    CondResultR r;
    r.ok = true;
    r.v.text = text;
    r.v.used_width = used_width;
    r.err = rf_error_unknown();
    return r;
}

static RfResult control_flow_rewrite(const ControlFlow *cf, const RfCtx *ctx, RfShape shape);

typedef struct {
    const Pat *pat;
    const Expr *cond;
} PatsAndCond;

static PatsAndCond extract_pats_and_cond(const Expr *expr) {
    PatsAndCond r;
    if (expr->kind == RUST_AST_EXPR_Let) {
        r.pat = expr->pat;
        r.cond = expr->lhs;
        return r;
    }
    r.pat = NULL;
    r.cond = expr;
    return r;
}

static StrView choose_matcher(const Pat *pat) { return pat ? SV_LIT("let") : SV_LIT(""); }

static ControlFlow control_flow_new_if(const Expr *cond, const Pat *pat, const Block *block, const Expr *else_block,
                                       bool allow_single_line, bool nested_if, Span span) {
    ControlFlow cf;
    cf.cond = cond;
    cf.block = block;
    cf.else_block = else_block;
    cf.label = NULL;
    cf.pat = pat;
    cf.keyword = SV_LIT("if");
    cf.matcher = choose_matcher(pat);
    cf.connector = SV_LIT(" =");
    cf.allow_single_line = allow_single_line;
    cf.nested_if = nested_if;
    cf.is_loop = false;
    cf.span = span;
    return cf;
}

static ControlFlow control_flow_new_loop(const Block *block, const Label *label, Span span) {
    ControlFlow cf;
    cf.cond = NULL;
    cf.block = block;
    cf.else_block = NULL;
    cf.label = label;
    cf.pat = NULL;
    cf.keyword = SV_LIT("loop");
    cf.matcher = SV_LIT("");
    cf.connector = SV_LIT("");
    cf.allow_single_line = false;
    cf.nested_if = false;
    cf.is_loop = true;
    cf.span = span;
    return cf;
}

static ControlFlow control_flow_new_while(const Pat *pat, const Expr *cond, const Block *block, const Label *label,
                                          Span span) {
    ControlFlow cf;
    cf.cond = cond;
    cf.block = block;
    cf.else_block = NULL;
    cf.label = label;
    cf.pat = pat;
    cf.keyword = SV_LIT("while");
    cf.matcher = choose_matcher(pat);
    cf.connector = SV_LIT(" =");
    cf.allow_single_line = false;
    cf.nested_if = false;
    cf.is_loop = true;
    cf.span = span;
    return cf;
}

static ControlFlow control_flow_new_for(const Pat *pat, const Expr *cond, const Block *block, const Label *label,
                                        Span span, ForLoopKind kind) {
    ControlFlow cf;
    cf.cond = cond;
    cf.block = block;
    cf.else_block = NULL;
    cf.label = label;
    cf.pat = pat;
    cf.keyword = kind == ForLoopKind_For ? SV_LIT("for") : SV_LIT("for await");
    cf.matcher = SV_LIT("");
    cf.connector = SV_LIT(" in");
    cf.allow_single_line = false;
    cf.nested_if = false;
    cf.is_loop = true;
    cf.span = span;
    return cf;
}

// FIXME: Refactor this.
static OptControlFlow to_control_flow(const Expr *expr, RfExprType expr_type) {
    OptControlFlow r;
    r.has = true;
    switch (expr->kind) {
    case RUST_AST_EXPR_If: {
        PatsAndCond pc = extract_pats_and_cond(expr->lhs);
        r.v = control_flow_new_if(pc.cond, pc.pat, expr->block, expr->rhs, expr_type == RF_EXPR_TYPE_SUB_EXPRESSION,
                                  false, expr->span);
        return r;
    }
    case RUST_AST_EXPR_ForLoop:
        r.v = control_flow_new_for(expr->pat, expr->lhs, expr->block, label_of(expr), expr->span, expr->for_kind);
        return r;
    case RUST_AST_EXPR_Loop: r.v = control_flow_new_loop(expr->block, label_of(expr), expr->span); return r;
    case RUST_AST_EXPR_While: {
        PatsAndCond pc = extract_pats_and_cond(expr->lhs);
        r.v = control_flow_new_while(pc.pat, pc.cond, expr->block, label_of(expr), expr->span);
        return r;
    }
    default:
        r.has = false;
        r.v = control_flow_new_loop(NULL, NULL, expr->span);
        return r;
    }
}

typedef struct {
    const RfCtx *ctx;
    const RfStmtW *then_stmt;
    const RfStmtW *else_stmt;
    RfBuf output;
} Branches;

static bool branches_rewrite(void *data, bool else_branch, size_t budget, StrView *out) {
    Branches *state = data;
    const RfStmtW *stmt = else_branch ? state->else_stmt : state->then_stmt;
    RfResult result = rf_rewrite_stmtw(state->ctx, stmt, rf_shape_legacy(budget, rf_indent_empty()));
    if (!result.ok) return false;
    *out = nn(result.v);
    return true;
}

static void branches_emit(void *data, StrView text) { append_expr_text(&((Branches *)data)->output, text); }

static RfOpt control_flow_rewrite_single_line(const ControlFlow *cf, StrView pat_expr_str, const RfCtx *ctx,
                                              size_t width) {
    if (!cf->allow_single_line) rf_panic("assertion failed: self.allow_single_line", 0);
    if (!cf->else_block || cf->else_block->kind != RUST_AST_EXPR_Block) return rf_none();
    RfOptStmtW if_expr = rf_stmtw_from_simple_block(ctx, cf->block, NULL);
    RfOptStmtW else_expr = rf_stmtw_from_simple_block(ctx, cf->else_block->block, NULL);
    if (!if_expr.has || !else_expr.has) return rf_none();

    Branches branches;
    branches.ctx = ctx;
    branches.then_stmt = &if_expr.v;
    branches.else_stmt = &else_expr.v;
    RfBuf empty = RF_BUF_INIT;
    branches.output = empty;
    bool ok = rust_format_expr_compact_if(nn(cf->keyword), nn(pat_expr_str), width, branches_rewrite, branches_emit,
                                          &branches);
    if (!ok) return rf_none();
    return rf_some(rf_buf_view(&branches.output));
}

static RfResult control_flow_rewrite_pat_expr(const ControlFlow *cf, const RfCtx *ctx, const Expr *expr,
                                              RfShape shape, size_t offset) {
    RustFormatShape layout = expr_layout(shape);
    if (!rust_format_expr_condition_shape(&layout, offset, 0))
        return rf_err(rf_error_exceeds(shape.width, expr->span));
    RfShape cond_shape = expr_shape(layout);
    if (cf->pat) {
        StrView matcher_s = cf->matcher.len == 0 ? cf->matcher : rf_concat(cf->matcher, SV_LIT(" "));
        if (!rust_format_expr_condition_shape(&layout, matcher_s.len, cf->connector.len))
            return rf_err(rf_error_exceeds(cond_shape.width, cf->pat->span));
        RfResult pat_r = rf_rewrite_pat(ctx, cf->pat, expr_shape(layout));
        if (!pat_r.ok) return rf_err(pat_r.err);
        StrView pat_string = pat_r.v;
        uint32_t comments_lo =
            rf_sp_span_after(ctx->snippet_provider, span_with_lo(cf->span, cf->pat->span.hi), rf_trim(cf->connector));
        Span comments_span = rf_mk_sp(comments_lo, expr->span.lo);
        RfRwNode node = rf_rw_expr(expr);
        RfRhsAssignKind kind = rf_rhs_of_expr(expr);
        return rf_rewrite_assign_rhs_with_comments(ctx, rf_concat3(matcher_s, pat_string, cf->connector), &node,
                                                   cond_shape, &kind, RF_RHS_TACTICS_DEFAULT, comments_span, true);
    }

    RfResult expr_rw = rf_rewrite_expr(ctx, expr, cond_shape);
    // The expression may (partially) fit on the current line.
    // We do not allow splitting between `if` and condition.
    if (sv_eq(cf->keyword, SV_LIT("if")) || expr_rw.ok) return expr_rw;

    // The expression won't fit on the current line, jump to next.
    RfShape nested_shape = expr_shape(rust_format_expr_condition_retry(
        expr_layout(shape), rf_config_max_width(ctx->config), rf_config_tab_spaces(ctx->config)));
    StrView nested_indent_str = rf_indent_to_string_with_newline(nested_shape.indent, ctx->config);
    RfResult r = rf_rewrite_expr(ctx, expr, nested_shape);
    if (!r.ok) return rf_err(r.err);
    return rf_ok(rf_concat(nested_indent_str, r.v));
}

static CondResultR control_flow_rewrite_cond(const ControlFlow *cf, const RfCtx *ctx, RfShape shape,
                                             StrView alt_block_sep) {
    RustFormatShape layout = expr_layout(shape);
    if (!rust_format_expr_control_header(&layout, rf_config_max_width(ctx->config), cf->nested_if))
        return cond_err(rf_error_exceeds(layout.width, cf->span));
    RfShape constr_shape = expr_shape(layout);

    StrView label_string = rewrite_label(ctx, cf->label);
    // 1 = space after keyword.
    size_t offset = cf->keyword.len + label_string.len + 1;

    StrView pat_expr_string = sv_make("", 0);
    if (cf->cond) {
        RfResult r = control_flow_rewrite_pat_expr(cf, ctx, cf->cond, constr_shape, offset);
        if (!r.ok) return cond_err(r.err);
        pat_expr_string = r.v;
    }

    bool force_newline_brace =
        rust_format_expr_break_before_brace(nn(pat_expr_string), rf_config_max_width(ctx->config),
                                            rf_shape_used_width(shape), rf_shape_used_width(constr_shape), offset);

    // Try to format if-else on single line.
    if (cf->allow_single_line && rf_config_single_line_if_else_max_width(ctx->config) > 0) {
        RfOpt trial = control_flow_rewrite_single_line(cf, pat_expr_string, ctx, shape.width);

        if (trial.has) {
            if (trial.v.len <= rf_config_single_line_if_else_max_width(ctx->config)) {
                return cond_ok(trial.v, 0);
            }
        }
    }

    Span cond_span = cf->cond ? cf->cond->span : rf_mk_sp(cf->block->span.lo, cf->block->span.lo);

    // `for event in event`
    // Do not include label in the span.
    uint32_t lo = cf->label ? cf->label->ident.span.hi : cf->span.lo;
    uint32_t between_hi;
    if (!cf->pat) {
        between_hi = cond_span.lo;
    } else if (cf->matcher.len == 0) {
        between_hi = cf->pat->span.lo;
    } else {
        between_hi = rf_sp_span_before(ctx->snippet_provider, cf->span, rf_trim(cf->matcher));
    }
    Span between_kwd_cond = rf_mk_sp(
        rf_sp_span_after(ctx->snippet_provider, rf_mk_sp(lo, cf->span.hi), rf_trim(cf->keyword)), between_hi);

    RfOpt between_kwd_cond_comment = extract_comment(between_kwd_cond, ctx, shape);

    RfOpt after_cond_comment = extract_comment(rf_mk_sp(cond_span.hi, cf->block->span.lo), ctx, shape);

    RfBuf result = RF_BUF_INIT;
    size_t used_width = rust_format_expr_emit_condition(
        nn(label_string), nn(cf->keyword), nn(pat_expr_string),
        between_kwd_cond_comment.has ? nn(between_kwd_cond_comment.v) : NULL_SV,
        after_cond_comment.has ? nn(after_cond_comment.v) : NULL_SV, nn(alt_block_sep), cf->cond != NULL,
        force_newline_brace, append_expr_text, &result);
    return cond_ok(rf_buf_view(&result), used_width);
}

typedef struct {
    const ControlFlow *flow;
    const RfCtx *ctx;
    RfBuf output;
    RfRewriteError error;
} ControlBody;

static bool control_body_body(void *data, RustFormatShape layout, StrView *out) {
    ControlBody *state = data;
    RfShape inner = expr_shape(layout);
    RfCtx *m = rf_ctx_mut(state->ctx);
    bool old_if = m->is_if_else_block;
    bool old_loop = m->is_loop_block;
    m->is_if_else_block = state->flow->else_block != NULL;
    m->is_loop_block = state->flow->is_loop;
    RfResult result =
        rf_rewrite_block_with_visitor(state->ctx, SV_LIT(""), state->flow->block, NULL, NULL, inner, true);
    m->is_loop_block = old_loop;
    m->is_if_else_block = old_if;
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static bool control_body_alternative(void *data, RustFormatShape layout, StrView *out) {
    ControlBody *state = data;
    RfShape inner = expr_shape(layout);
    const Expr *branch = state->flow->else_block;
    RfResult result;
    if (branch->kind == RUST_AST_EXPR_If) {
        PatsAndCond pc = extract_pats_and_cond(branch->lhs);
        ControlFlow cf = control_flow_new_if(pc.cond, pc.pat, branch->block, branch->rhs, false, true,
                                             rf_mk_sp(branch->span.lo, state->flow->span.hi));
        result = control_flow_rewrite(&cf, state->ctx, inner);
    } else {
        result = rf_format_expr(branch, RF_EXPR_TYPE_STATEMENT, state->ctx, inner);
    }
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static StrView control_body_else_keyword(void *data, RustFormatShape layout) {
    ControlBody *state = data;
    RfShape inner = expr_shape(layout);
    const Expr *branch = state->flow->else_block;
    return nn(rf_rewrite_else_kw_with_comments(false, branch->kind != RUST_AST_EXPR_If, state->ctx,
                                               span_between(state->flow->block->span, branch->span), inner));
}

static void control_body_emit(void *data, StrView text) { append_expr_text(&((ControlBody *)data)->output, text); }

// impl Rewrite for ControlFlow
static RfResult control_flow_rewrite(const ControlFlow *cf, const RfCtx *ctx, RfShape shape) {
    StrView alt_block_sep = rf_indent_to_string_with_newline(shape.indent, ctx->config);
    CondResultR cond_r = control_flow_rewrite_cond(cf, ctx, shape, alt_block_sep);
    if (!cond_r.ok) return rf_err(cond_r.err);
    ControlBody control;
    control.flow = cf;
    control.ctx = ctx;
    RfBuf empty = RF_BUF_INIT;
    control.output = empty;
    control.error = rf_error_unknown();
    static const RustFormatControlBodyOps ops = {
        control_body_body, control_body_alternative, control_body_else_keyword, control_body_emit,
    };
    RustFormatShape layout = expr_layout(shape);
    if (!rust_format_expr_control_body(nn(cond_r.v.text), cond_r.v.used_width, layout,
                                       rf_config_max_width(ctx->config), cf->nested_if, cf->else_block != NULL,
                                       cf->else_block && cf->else_block->kind == RUST_AST_EXPR_If, &ops, &control))
        return rf_err(control.error);
    return rf_ok(rf_buf_view(&control.output));
}

// ---------------------------------------------------------------------------
// format_expr

typedef struct {
    const RfCtx *ctx;
    const Expr *expr;
    RfBuf output;
    RfRewriteError error;
} PrefixedBlock;

static bool prefixed_block_rewrite(void *data, StrView text, RustFormatShape layout, bool compact, StrView *out) {
    PrefixedBlock *state = data;
    RfShape inner = expr_shape(layout);
    RfResult result = compact
        ? rewrite_single_line_block(state->ctx, text, state->expr->block, &state->expr->attrs, NULL, inner)
        : rewrite_block(state->expr->block, &state->expr->attrs, NULL, state->ctx, inner);
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static void prefixed_block_emit(void *data, StrView text) {
    append_expr_text(&((PrefixedBlock *)data)->output, text);
}

static RfResult rewrite_prefixed_block(const RfCtx *ctx, const Expr *expr, StrView prefix, RustFormatBlockPrefix kind,
                                       RfShape shape) {
    PrefixedBlock adapter;
    adapter.ctx = ctx;
    adapter.expr = expr;
    RfBuf empty = RF_BUF_INIT;
    adapter.output = empty;
    adapter.error = rf_error_unknown();
    bool ok = rust_format_expr_prefixed_block(nn(prefix), kind, expr_layout(shape), prefixed_block_rewrite,
                                              prefixed_block_emit, &adapter);
    if (!ok) return rf_err(adapter.error);
    return rf_ok(rf_buf_view(&adapter.output));
}

typedef struct {
    const Expr *expr;
    RfExprType expr_type;
    const RfCtx *ctx;
    RfShape shape;
} ExprRewrite;

static RfResult er_array(const ExprRewrite *rw) {
    RfRwNodeVec items = items_of(&rw->expr->exprs);
    RfOptDelimiter no_delim = {false, RF_DELIM_PARENTHESIS};
    return rf_rewrite_array(SV_LIT(""), &items, rw->expr->span, rw->ctx, rw->shape,
                            choose_separator_tactic(rw->ctx, rw->expr->span, false), no_delim);
}

static RfResult er_lit(const ExprRewrite *rw) {
    const Expr *expr = rw->expr;
    RfResult r = rf_rewrite_literal(rw->ctx, &expr->lit, expr->span, rw->shape);
    if (r.ok) return r;
    if (expr->lit.kind == RUST_LIT_StrRaw) {
        StrView text = rust_format_expr_raw_literal(nn(rf_ctx_snippet(rw->ctx, expr->span)));
        return rf_ok(sv_make(text.ptr ? text.ptr : "", text.len));
    }
    return rf_err_unknown();
}

static RfResult er_call(const ExprRewrite *rw) {
    const Expr *callee = rw->expr->lhs;
    Span inner_span = rf_mk_sp(callee->span.hi, rw->expr->span.hi);
    RfResult callee_r = rf_rewrite_expr(rw->ctx, callee, rw->shape);
    if (!callee_r.ok) return rf_err(callee_r.err);
    return rf_rewrite_call(rw->ctx, callee_r.v, &rw->expr->exprs, inner_span, rw->shape);
}

static RfResult er_move(const ExprRewrite *rw) {
    Span inner_span = rf_mk_sp(rw->expr->kw_span.hi, rw->expr->span.hi);
    Expr *one[1];
    one[0] = rw->expr->lhs;
    ExprPtrVec args;
    args.items = one;
    args.len = 1;
    args.cap = 1;
    return rf_rewrite_call(rw->ctx, SV_LIT("move"), &args, inner_span, rw->shape);
}

static RfResult er_paren(const ExprRewrite *rw) {
    return rf_rewrite_paren(rw->ctx, rw->expr->lhs, rw->shape, rw->expr->span);
}

static RfResult er_binary(const ExprRewrite *rw) {
    const Expr *expr = rw->expr;
    // FIXME: format comments between operands and operator
    RfResult r = rf_rewrite_all_pairs(expr, rw->shape, rw->ctx);
    if (r.ok) return r;
    StrView infix = rf_concat3(SV_LIT(" "), rf_ctx_snippet(rw->ctx, expr->op_span), SV_LIT(" "));
    // binop_separator = Front
    RfRwNode lhs = rf_rw_expr(expr->lhs);
    RfRwNode rhs = rf_rw_expr(expr->rhs);
    return rf_rewrite_pair(&lhs, &rhs, rf_pair_parts_infix(infix), rw->ctx, rw->shape, RF_SEP_PLACE_FRONT);
}

static RfResult er_unary(const ExprRewrite *rw) {
    // rewrite_unary_op: for some reason, an UnOp is not spanned like BinOp!
    RfRwNode operand = rf_rw_expr(rw->expr->lhs);
    return rf_rewrite_unary_prefix(rw->ctx, sv_from_cstr(rust_format_unary_operator((RustAstUnOp)rw->expr->unop)),
                                   &operand, rw->shape);
}

static RfResult er_struct(const ExprRewrite *rw) { return rewrite_struct_lit(rw->ctx, rw->expr, rw->shape); }

static RfResult er_tup(const ExprRewrite *rw) {
    RfRwNodeVec items = items_of(&rw->expr->exprs);
    return rf_rewrite_tuple(rw->ctx, &items, rw->expr->span, rw->shape, rw->expr->exprs.len == 1);
}

static RfResult er_let(const ExprRewrite *rw) { return rewrite_let(rw->ctx, rw->shape, rw->expr->pat, rw->expr->lhs); }

static RfResult er_control(const ExprRewrite *rw) {
    OptControlFlow cf = to_control_flow(rw->expr, rw->expr_type);
    if (!cf.has) return rf_err_unknown();
    return control_flow_rewrite(&cf.v, rw->ctx, rw->shape);
}

typedef struct {
    const ExprRewrite *rewrite;
    const Expr *value;
    RfBuf output;
    RfRewriteError error;
} ConstOperand;

static bool const_operand_rewrite(void *data, bool preserve_inner_attrs, StrView *out) {
    ConstOperand *state = data;
    const ExprRewrite *rw = state->rewrite;
    // The const node owns the inner attributes of its block.
    RfResult result = preserve_inner_attrs
        ? rewrite_block(state->value->block, &rw->expr->attrs, label_of(state->value), rw->ctx, rw->shape)
        : rf_rewrite_anon_const(rw->ctx, &rw->expr->anon_const, rw->shape);
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static void const_operand_emit(void *data, StrView text) { append_expr_text(&((ConstOperand *)data)->output, text); }

static RfResult er_const_block(const ExprRewrite *rw) {
    const Expr *value = rw->expr->anon_const.value;
    ConstOperand operand;
    operand.rewrite = rw;
    operand.value = value;
    RfBuf empty = RF_BUF_INIT;
    operand.output = empty;
    operand.error = rf_error_unknown();
    static const RustFormatConstBlockOps ops = {const_operand_rewrite, const_operand_emit};
    if (!rust_format_expr_const_block(value && value->kind == RUST_AST_EXPR_Block, &ops, &operand))
        return rf_err(operand.error);
    return rf_ok(rf_buf_view(&operand.output));
}

typedef struct {
    const ExprRewrite *rewrite;
    const Block *block;
    const Label *label;
    RfResult result;
} BlockOperand;

static bool block_operand_general(void *data) {
    BlockOperand *state = data;
    const ExprRewrite *rw = state->rewrite;
    state->result = rewrite_block(state->block, &rw->expr->attrs, state->label, rw->ctx, rw->shape);
    return state->result.ok;
}

static bool block_operand_empty(void *data) {
    BlockOperand *state = data;
    const ExprRewrite *rw = state->rewrite;
    RfOpt result = rewrite_empty_block(rw->ctx, state->block, &rw->expr->attrs, state->label, SV_LIT(""), rw->shape);
    if (!result.has) return false;
    state->result = rf_ok(result.v);
    return true;
}

static bool block_operand_multiline(void *data) {
    BlockOperand *state = data;
    const ExprRewrite *rw = state->rewrite;
    RfResult prefix = block_prefix(rw->ctx, state->block, rw->shape);
    if (!prefix.ok) {
        state->result = prefix;
        return false;
    }
    state->result = rf_rewrite_block_with_visitor(rw->ctx, prefix.v, state->block, &rw->expr->attrs, state->label,
                                                  rw->shape, true);
    return state->result.ok;
}

static RfResult er_block(const ExprRewrite *rw) {
    BlockOperand operand;
    operand.rewrite = rw;
    operand.block = rw->expr->block;
    operand.label = label_of(rw->expr);
    operand.result = rf_err_unknown();
    static const RustFormatBlockExprOps ops = {block_operand_general, block_operand_empty, block_operand_multiline};
    rust_format_expr_block(rw->expr_type == RF_EXPR_TYPE_STATEMENT, rf_is_unsafe_block(operand.block), &ops,
                           &operand);
    return operand.result;
}

static RfResult er_match(const ExprRewrite *rw) {
    const Expr *e = rw->expr;
    return rf_rewrite_match(rw->ctx, e->lhs, &e->arms, rw->shape, e->span, &e->attrs, e->match_kind);
}

static RfResult er_path(const ExprRewrite *rw) {
    return rf_rewrite_path(rw->ctx, RF_PATH_CTX_EXPR, rw->expr->qself, rw->expr->path, rw->shape);
}

static RfResult er_assign(const ExprRewrite *rw) {
    return rewrite_assignment(rw->ctx, rw->expr->lhs, rw->expr->rhs, NULL, rw->shape);
}

static RfResult er_assign_op(const ExprRewrite *rw) {
    return rewrite_assignment(rw->ctx, rw->expr->lhs, rw->expr->rhs, &rw->expr->op_span, rw->shape);
}

static RfResult er_jump(const ExprRewrite *rw, StrView label, const Expr *operand) {
    RfBuf prefix = RF_BUF_INIT;
    rust_format_expr_jump_prefix((RustAstExprKind)rw->expr->kind, label, operand != NULL, append_expr_text, &prefix);
    if (!operand) return rf_ok(rf_buf_view(&prefix));
    RfRwNode node = rf_rw_expr(operand);
    return rf_rewrite_unary_prefix(rw->ctx, rf_buf_view(&prefix), &node, rw->shape);
}

static StrView er_jump_label(const ExprRewrite *rw) {
    // Use source spelling to preserve the raw identifier prefix.
    return rw->expr->has_label ? nn(rf_ctx_snippet(rw->ctx, rw->expr->label.ident.span)) : NULL_SV;
}

static RfResult er_continue(const ExprRewrite *rw) { return er_jump(rw, er_jump_label(rw), NULL); }

static RfResult er_break(const ExprRewrite *rw) { return er_jump(rw, er_jump_label(rw), rw->expr->lhs); }

static RfResult er_yield(const ExprRewrite *rw) {
    if (rw->expr->yield_kind == YieldKind_Postfix) return rf_rewrite_chain(rw->expr, rw->ctx, rw->shape);
    return er_jump(rw, NULL_SV, rw->expr->lhs);
}

static RfResult er_closure(const ExprRewrite *rw) {
    return rf_rewrite_closure(rw->expr->closure, rw->expr->span, rw->ctx, rw->shape);
}

static RfResult er_chain(const ExprRewrite *rw) { return rf_rewrite_chain(rw->expr, rw->ctx, rw->shape); }

static RfResult er_mac_call(const ExprRewrite *rw) {
    const Expr *expr = rw->expr;
    RfResult r = rf_rewrite_macro(expr->mac, rw->ctx, rw->shape, RF_MACRO_POS_EXPRESSION, expr->span);
    if (r.ok) return r;
    return rf_max_width_error(
        rf_wrap_str(rf_ctx_snippet(rw->ctx, expr->span), rf_config_max_width(rw->ctx->config), rw->shape),
        rw->shape.width, expr->span);
}

static RfResult er_ret(const ExprRewrite *rw) { return er_jump(rw, NULL_SV, rw->expr->lhs); }

static RfResult er_become(const ExprRewrite *rw) { return er_jump(rw, NULL_SV, rw->expr->lhs); }

static RfResult er_yeet(const ExprRewrite *rw) { return er_jump(rw, NULL_SV, rw->expr->lhs); }

static RfResult er_addr_of(const ExprRewrite *rw) {
    return rewrite_expr_addrof(rw->ctx, rw->expr->borrow, rw->expr->mutbl, rw->expr->lhs, rw->shape);
}

static RfResult er_cast(const ExprRewrite *rw) {
    RfRwNode lhs = rf_rw_expr(rw->expr->lhs);
    RfRwNode rhs = rf_rw_ty(rw->expr->ty);
    return rf_rewrite_pair(&lhs, &rhs, rf_pair_parts_infix(SV_LIT(" as ")), rw->ctx, rw->shape, RF_SEP_PLACE_FRONT);
}

static RfResult er_index(const ExprRewrite *rw) { return rewrite_index(rw->expr->lhs, rw->expr->rhs, rw->ctx, rw->shape); }

static RfResult er_repeat(const ExprRewrite *rw) {
    RfRwNode lhs = rf_rw_expr(rw->expr->lhs);
    RfRwNode rhs = rf_rw_expr(rw->expr->anon_const.value);
    return rf_rewrite_pair(&lhs, &rhs, rf_pair_parts(SV_LIT("["), SV_LIT("; "), SV_LIT("]")), rw->ctx, rw->shape,
                           RF_SEP_PLACE_BACK);
}

static RfResult er_range(const ExprRewrite *rw) {
    const Expr *lhs = rw->expr->lhs;
    const Expr *rhs = rw->expr->rhs;
    StrView separator =
        sv_from_cstr(rust_format_expr_range_separator(lhs, rhs, rw->expr->limits != RUST_RANGE_HalfOpen, expr_info));
    if (lhs && rhs) {
        RfRwNode l = rf_rw_expr(lhs);
        RfRwNode r = rf_rw_expr(rhs);
        return rf_rewrite_pair(&l, &r, rf_pair_parts_infix(separator), rw->ctx, rw->shape, RF_SEP_PLACE_FRONT);
    }
    if (rhs) {
        RfRwNode r = rf_rw_expr(rhs);
        return rf_rewrite_unary_prefix(rw->ctx, separator, &r, rw->shape);
    }
    if (lhs) {
        RfRwNode l = rf_rw_expr(lhs);
        return rf_rewrite_unary_suffix(rw->ctx, separator, &l, rw->shape);
    }
    return rf_ok(separator);
}

static RfResult er_inline_asm(const ExprRewrite *rw) { return rf_ok(rf_ctx_snippet(rw->ctx, rw->expr->span)); }

static RfResult er_try_block(const ExprRewrite *rw) {
    const Expr *expr = rw->expr;
    if (!expr->ty) return rewrite_prefixed_block(rw->ctx, expr, SV_LIT("try "), RUST_FORMAT_PREFIX_TRY, rw->shape);
    RustFormatShape layout = expr_layout(rw->shape);
    if (!rust_format_expr_typed_try_shape(&layout)) return rf_err(rf_error_exceeds(rw->shape.width, expr->span));
    RfResult ty_r = rf_rewrite_ty(rw->ctx, expr->ty, expr_shape(layout));
    if (!ty_r.ok) return rf_err(ty_r.err);
    StrView keyword = rust_format_expr_typed_try_keyword();
    StrView prefix = rf_concat3(keyword, ty_r.v, SV_LIT(" "));
    return rewrite_prefixed_block(rw->ctx, expr, prefix, RUST_FORMAT_PREFIX_TYPED_TRY, rw->shape);
}

static RfResult er_gen(const ExprRewrite *rw) {
    const Expr *expr = rw->expr;
    StrView mover = expr->capture == CaptureBy_Value ? SV_LIT("move ") : SV_LIT("");
    const char *keyword = rust_format_gen_keyword((RustFormatGenKind)expr->gen_kind);
    StrView prefix = rf_concat3(sv_from_cstr(keyword), SV_LIT(" "), mover);
    return rewrite_prefixed_block(rw->ctx, expr, prefix, RUST_FORMAT_PREFIX_GENERATOR, rw->shape);
}

static RfResult format_expr_kind(const Expr *expr, RfExprType expr_type, const RfCtx *ctx, RfShape shape) {
    ExprRewrite rw = {expr, expr_type, ctx, shape};
    switch (rust_format_expr_route((RustAstExprKind)expr->kind)) {
    case RUST_FORMAT_ROUTE_Array: return er_array(&rw);
    case RUST_FORMAT_ROUTE_Lit: return er_lit(&rw);
    case RUST_FORMAT_ROUTE_Call: return er_call(&rw);
    case RUST_FORMAT_ROUTE_Move: return er_move(&rw);
    case RUST_FORMAT_ROUTE_Paren: return er_paren(&rw);
    case RUST_FORMAT_ROUTE_Binary: return er_binary(&rw);
    case RUST_FORMAT_ROUTE_Unary: return er_unary(&rw);
    case RUST_FORMAT_ROUTE_Struct: return er_struct(&rw);
    case RUST_FORMAT_ROUTE_Tup: return er_tup(&rw);
    case RUST_FORMAT_ROUTE_Let: return er_let(&rw);
    case RUST_FORMAT_ROUTE_ControlFlow: return er_control(&rw);
    case RUST_FORMAT_ROUTE_ConstBlock: return er_const_block(&rw);
    case RUST_FORMAT_ROUTE_Block: return er_block(&rw);
    case RUST_FORMAT_ROUTE_Match: return er_match(&rw);
    case RUST_FORMAT_ROUTE_Path: return er_path(&rw);
    case RUST_FORMAT_ROUTE_Assign: return er_assign(&rw);
    case RUST_FORMAT_ROUTE_AssignOp: return er_assign_op(&rw);
    case RUST_FORMAT_ROUTE_Continue: return er_continue(&rw);
    case RUST_FORMAT_ROUTE_Break: return er_break(&rw);
    case RUST_FORMAT_ROUTE_Yield: return er_yield(&rw);
    case RUST_FORMAT_ROUTE_Closure: return er_closure(&rw);
    case RUST_FORMAT_ROUTE_Chain: return er_chain(&rw);
    case RUST_FORMAT_ROUTE_MacCall: return er_mac_call(&rw);
    case RUST_FORMAT_ROUTE_Ret: return er_ret(&rw);
    case RUST_FORMAT_ROUTE_Become: return er_become(&rw);
    case RUST_FORMAT_ROUTE_Yeet: return er_yeet(&rw);
    case RUST_FORMAT_ROUTE_AddrOf: return er_addr_of(&rw);
    case RUST_FORMAT_ROUTE_Cast: return er_cast(&rw);
    case RUST_FORMAT_ROUTE_Index: return er_index(&rw);
    case RUST_FORMAT_ROUTE_Repeat: return er_repeat(&rw);
    case RUST_FORMAT_ROUTE_Range: return er_range(&rw);
    case RUST_FORMAT_ROUTE_InlineAsm: return er_inline_asm(&rw);
    case RUST_FORMAT_ROUTE_TryBlock: return er_try_block(&rw);
    case RUST_FORMAT_ROUTE_Gen: return er_gen(&rw);
    case RUST_FORMAT_ROUTE_Underscore: return rf_ok(SV_LIT("_"));
    case RUST_FORMAT_ROUTE_Unsupported:
        // These don't normally occur in the AST because macros aren't expanded. However,
        // rustfmt tries to parse macro arguments when formatting macros, so it's not totally
        // impossible for rustfmt to come across one of these nodes when formatting a file.
        // Also, rustfmt might get passed the output from `-Zunpretty=expanded`.
        return rf_err_unknown();
    case RUST_FORMAT_ROUTE_Err: return rf_err_unknown();
    default: return rf_err_unknown();  // out of range: the C++ table read past its end
    }
}

typedef struct {
    const Expr *node;
    RfExprType type;
    const RfCtx *ctx;
    StrView output;
    StrView attrs;
    uint32_t attrs_end;
    RfRewriteError error;
} Expression;

static bool expression_store(Expression *e, RfResult result, StrView *target) {
    if (!result.ok) {
        e->error = result.err;
        return false;
    }
    *target = result.v;
    return true;
}

static bool expression_skip(void *data) {
    const Expression *state = data;
    return rf_contains_skip(state->ctx, &state->node->attrs);
}

static bool expression_semicolon(void *data) {
    const Expression *state = data;
    return rf_semicolon_for_expr(state->ctx, state->node);
}

static void expression_original(void *data) {
    Expression *state = data;
    state->output = rf_ctx_snippet(state->ctx, rf_spanned_expr(state->node));
}

static bool expression_rewrite(void *data, RustFormatShape layout) {
    Expression *state = data;
    return expression_store(state, format_expr_kind(state->node, state->type, state->ctx, expr_shape(layout)),
                            &state->output);
}

static void expression_recover_comments(void *data) {
    Expression *state = data;
    state->output = rf_recover_comment_removed(state->output, state->node->span, state->ctx);
}

static bool expression_attributes(void *data, RustFormatShape layout) {
    Expression *state = data;
    AttrVec attrs = rf_outer_attributes(&state->node->attrs);
    if (attrs.len != 0) state->attrs_end = attrs.items[attrs.len - 1].span.hi;
    return expression_store(state, rf_rewrite_attrs(state->ctx, &attrs, expr_shape(layout)), &state->attrs);
}

static bool expression_join(void *data, RustFormatShape layout) {
    Expression *state = data;
    Span gap = rf_mk_sp(state->attrs_end, state->node->span.lo);
    return expression_store(state,
                            rf_combine_strs_with_missing_comments(state->ctx, state->attrs, state->output, gap,
                                                                  expr_shape(layout), false),
                            &state->output);
}

static void expression_exceeds(void *data, size_t width) {
    Expression *state = data;
    state->error = rf_error_exceeds(width, state->node->span);
}

static RfResult format_expr_inner(const Expr *expr, RfExprType expr_type, const RfCtx *ctx, RfShape shape) {
    Expression expression;
    expression.node = expr;
    expression.type = expr_type;
    expression.ctx = ctx;
    expression.output = sv_make("", 0);
    expression.attrs = sv_make("", 0);
    expression.attrs_end = expr->span.lo;
    expression.error = rf_error_unknown();
    static const RustFormatExpressionOps ops = {
        expression_skip,    expression_semicolon,  expression_original, expression_rewrite,
        expression_recover_comments, expression_attributes, expression_join,     expression_exceeds,
    };
    if (!rust_format_expr_run(expr_layout(shape), expr_type == RF_EXPR_TYPE_STATEMENT, &ops, &expression))
        return rf_err(expression.error);
    return rf_ok(expression.output);
}

RfResult rf_format_expr(const Expr *expr, RfExprType expr_type, const RfCtx *ctx, RfShape shape) {
    rf_depth_enter(ctx->state);
    RfResult r = format_expr_inner(expr, expr_type, ctx, shape);
    rf_depth_leave(ctx->state);
    return r;
}

RfResult rf_rewrite_array(StrView name, const RfRwNodeVec *exprs, Span span, const RfCtx *ctx, RfShape shape,
                          RfOptSeparatorTactic force_separator_tactic, RfOptDelimiter delim_token) {
    return rf_rewrite_with_square_brackets(ctx, name, exprs, shape, span, force_separator_tactic, delim_token);
}

static RfOpt rewrite_empty_block(const RfCtx *ctx, const Block *block, const AttrVec *attrs, const Label *label,
                                 StrView prefix, RfShape shape) {
    if (block_has_statements(block)) return rf_none();

    StrView label_str = rewrite_label(ctx, label);
    if (attrs && rf_inner_attributes(attrs).len != 0) return rf_none();

    bool has_comment = rf_block_contains_comment(ctx, block);
    StrView comment = NULL_SV;
    switch (rust_format_expr_empty_block(nn(rf_ctx_snippet(ctx, block->span)), shape.width, has_comment,
                                         block->stmts.len != 0, &comment)) {
    case RUST_FORMAT_BLOCK_EMPTY: return rf_some(render_block(prefix, label_str, NULL_SV, false));
    case RUST_FORMAT_BLOCK_COMMENT: return rf_some(render_block(prefix, label_str, comment, true));
    case RUST_FORMAT_BLOCK_MULTILINE: break;
    }

    return rf_none();
}

static RfResult block_prefix(const RfCtx *ctx, const Block *block, RfShape shape) {
    if (block->rules != BlockCheckMode_Unsafe) return rf_ok(SV_LIT(""));
    StrView snippet = rf_ctx_snippet(ctx, block->span);
    RfOptSize open_pos = rf_find_uncommented(snippet, SV_LIT("{"));
    if (!open_pos.has) return rf_err_unknown();
    RustFormatShape layout = expr_layout(shape);
    StrView comment = NULL_SV;
    StrView rewritten_comment = sv_make("", 0);
    switch (rust_format_expr_unsafe_prefix(nn(snippet), open_pos.v, &layout, &comment)) {
    case RUST_FORMAT_UNSAFE_BAD_OFFSET:
        rf_panic("block_prefix: slice index starts at 6 but ends before it", block->span.lo);
    case RUST_FORMAT_UNSAFE_EXCEEDS: return rf_err(rf_error_exceeds(shape.width, block->span));
    case RUST_FORMAT_UNSAFE_COMMENT: {
        RfShape inner = expr_shape(layout);
        RfResult text = rf_rewrite_comment(nn(comment), true, inner, ctx->config);
        if (!text.ok) return rf_err(text.err);
        rewritten_comment = text.v;
        break;
    }
    case RUST_FORMAT_UNSAFE_PLAIN: break;
    }
    RfBuf result = RF_BUF_INIT;
    rust_format_expr_emit_unsafe_prefix(nn(rewritten_comment), comment.len != 0, append_expr_text, &result);
    return rf_ok(rf_buf_view(&result));
}

static RfResult rewrite_single_line_block(const RfCtx *ctx, StrView prefix, const Block *block, const AttrVec *attrs,
                                          const Label *label, RfShape shape) {
    RfOptStmtW block_expr = rf_stmtw_from_simple_block(ctx, block, attrs);
    if (block_expr.has) {
        RustFormatShape layout = expr_layout(shape);
        if (!rust_format_expr_single_block_shape(nn(prefix), &layout))
            return rf_err(rf_error_exceeds(shape.width, rf_spanned_stmtw(&block_expr.v)));
        RfShape shape_for_expr = {layout.width, shape.indent, layout.offset};
        RfResult expr_r = rf_rewrite_stmtw(ctx, &block_expr.v, shape_for_expr);
        if (!expr_r.ok) return rf_err(expr_r.err);
        StrView expr_str = expr_r.v;
        StrView label_str = rewrite_label(ctx, label);
        if (rust_format_expr_single_block_fits(nn(prefix), nn(label_str), nn(expr_str), shape.width))
            return rf_ok(render_block(prefix, label_str, nn(expr_str), true));
    }
    return rf_err_unknown();
}

RfResult rf_rewrite_block_with_visitor(const RfCtx *ctx, StrView prefix, const Block *block, const AttrVec *attrs,
                                       const Label *label, RfShape shape, bool has_braces) {
    RfOpt rw_str = rewrite_empty_block(ctx, block, attrs, label, prefix, shape);
    if (rw_str.has) return rf_ok(rw_str.v);

    RfVisitor visitor = rf_visitor_from_context(ctx);
    visitor.block_indent = shape.indent;
    visitor.is_if_else_block = rf_ctx_is_if_else_block(ctx);
    visitor.is_loop_block = rf_ctx_is_loop_block(ctx);
    if (block->rules == BlockCheckMode_Unsafe || label != NULL) {
        StrView snippet = rf_ctx_snippet(ctx, block->span);
        RfOptSize open_pos = rf_find_uncommented(snippet, SV_LIT("{"));
        if (!open_pos.has) {
            rf_visitor_drop(&visitor);
            return rf_err_unknown();
        }
        visitor.last_pos = block->span.lo + (uint32_t)open_pos.v;
    } else {
        visitor.last_pos = block->span.lo;
    }

    AttrVec inner_attrs;
    const AttrVec *inner_attrs_p = NULL;
    if (attrs) {
        inner_attrs = rf_inner_attributes(attrs);
        inner_attrs_p = &inner_attrs;
    }
    StrView label_str = rewrite_label(ctx, label);
    rf_visitor_visit_block(&visitor, block, inner_attrs_p, has_braces);
    // context.skipped_range.append(visitor.get_context().skipped_range)
    if (visitor.skipped_range && ctx->skipped_range && visitor.skipped_range != ctx->skipped_range) {
        for (size_t i = 0; i < visitor.skipped_range->len; i++)
            rf_push(ctx->skipped_range, visitor.skipped_range->items[i]);
        visitor.skipped_range->len = 0;
    }
    StrView result = rf_concat3(prefix, label_str, rf_buf_view(&visitor.buffer));
    rf_visitor_drop(&visitor);
    return rf_ok(result);
}

// impl Rewrite for ast::Block
RfResult rf_rewrite_block(const RfCtx *ctx, const Block *x, RfShape shape) {
    return rewrite_block(x, NULL, NULL, ctx, shape);
}

static RfResult rewrite_block(const Block *block, const AttrVec *attrs, const Label *label, const RfCtx *ctx,
                              RfShape shape) {
    return rewrite_block_inner(block, attrs, label, true, ctx, shape);
}

static RfResult rewrite_block_inner(const Block *block, const AttrVec *attrs, const Label *label,
                                    bool allow_single_line, const RfCtx *ctx, RfShape shape) {
    RfResult prefix_r = block_prefix(ctx, block, shape);
    if (!prefix_r.ok) return rf_err(prefix_r.err);
    StrView prefix = prefix_r.v;

    // shape.width is used only for the single line case: either the empty block `{}`,
    // or an unsafe expression `unsafe { e }`.
    RfOpt rw_str = rewrite_empty_block(ctx, block, attrs, label, prefix, shape);
    if (rw_str.has) return rf_ok(rw_str.v);

    RfResult result_r = rf_rewrite_block_with_visitor(ctx, prefix, block, attrs, label, shape, true);
    if (!result_r.ok) return rf_err(result_r.err);
    StrView result_str = result_r.v;
    if (rust_format_expr_try_single_block(nn(result_str), allow_single_line)) {
        RfResult rw = rewrite_single_line_block(ctx, prefix, block, attrs, label, shape);
        if (rw.ok) return rw;
    }
    return rf_ok(result_str);
}

/// Rewrite the divergent block of a `let-else` statement.
RfResult rf_rewrite_let_else_block(const Block *block, bool allow_single_line, const RfCtx *ctx, RfShape shape) {
    return rewrite_block_inner(block, NULL, NULL, allow_single_line, ctx, shape);
}

// Rewrite condition if the given expression has one.
RfOpt rf_rewrite_cond(const RfCtx *ctx, const Expr *expr, RfShape shape) {
    if (expr->kind == RUST_AST_EXPR_Match && expr->match_kind == MatchKind_Prefix) {
        // `match `cond` {`
        RfOptShape cond_shape = rf_shape_offset_left(shape, 8);
        if (!cond_shape.has) return rf_none();
        return rf_opt(rf_rewrite_expr(ctx, expr->lhs, cond_shape.v));
    }
    OptControlFlow control_flow = to_control_flow(expr, RF_EXPR_TYPE_SUB_EXPRESSION);
    if (!control_flow.has) return rf_none();
    StrView alt_block_sep =
        rf_concat(SV_LIT("\n"), rf_indent_to_string(rf_indent_block_only(shape.indent), ctx->config));
    CondResultR r = control_flow_rewrite_cond(&control_flow.v, ctx, shape, alt_block_sep);
    if (!r.ok) return rf_none();
    return rf_some(r.v.text);
}

/// Rewrite the `else` keyword with surrounding comments.
///
/// force_newline_else: whether or not to rewrite the `else` keyword on a newline.
/// is_last: true if this is an `else` and `false` if this is an `else if` block.
/// span: Span between the end of the last expression and the start of the else block,
///       which contains the `else` keyword
StrView rf_rewrite_else_kw_with_comments(bool force_newline_else, bool is_last, const RfCtx *ctx, Span span,
                                         RfShape shape) {
    (void)is_last;
    uint32_t else_kw_lo = rf_sp_span_before(ctx->snippet_provider, span, SV_LIT("else"));
    Span before_else_kw = rf_mk_sp(span.lo, else_kw_lo);
    RfOpt before_else_kw_comment = extract_comment(before_else_kw, ctx, shape);

    uint32_t else_kw_hi = rf_sp_span_after(ctx->snippet_provider, span, SV_LIT("else"));
    Span after_else_kw = rf_mk_sp(else_kw_hi, span.hi);
    RfOpt after_else_kw_comment = extract_comment(after_else_kw, ctx, shape);

    StrView newline_sep = rf_indent_to_string_with_newline(shape.indent, ctx->config);
    RfBuf result = RF_BUF_INIT;
    rust_format_expr_emit_else(before_else_kw_comment.has ? nn(before_else_kw_comment.v) : NULL_SV,
                               after_else_kw_comment.has ? nn(after_else_kw_comment.v) : NULL_SV, nn(newline_sep),
                               force_newline_else, append_expr_text, &result);
    return rf_buf_view(&result);
}

static StrView rewrite_label(const RfCtx *ctx, const Label *opt_label) {
    if (opt_label) return rf_concat(rf_ctx_snippet(ctx, opt_label->ident.span), SV_LIT(": "));
    return sv_make("", 0);
}

static RfOpt extract_comment(Span span, const RfCtx *ctx, RfShape shape) {
    RfResult r = rf_rewrite_missing_comment(span, shape, ctx);
    if (r.ok && r.v.len != 0) {
        StrView indent = rf_indent_to_string_with_newline(shape.indent, ctx->config);
        return rf_some(rf_concat3(indent, r.v, indent));
    }
    return rf_none();
}

bool rf_block_contains_comment(const RfCtx *ctx, const Block *block) {
    return rf_contains_comment(rf_ctx_snippet(ctx, block->span));
}

// Checks that a block contains no statements, an expression and no comments or
// attributes.
// FIXME: incorrectly returns false when comment is contained completely within
// the expression.
bool rf_is_simple_block(const RfCtx *ctx, const Block *block, const AttrVec *attrs) {
    return block->stmts.len == 1 && rf_stmt_is_expr(block->stmts.items[0]) && !rf_block_contains_comment(ctx, block) &&
           (!attrs || attrs->len == 0);
}

/// Checks whether a block contains at most one statement or expression, and no
/// comments or attributes.
bool rf_is_simple_block_stmt(const RfCtx *ctx, const Block *block, const AttrVec *attrs) {
    return block->stmts.len <= 1 && !rf_block_contains_comment(ctx, block) && (!attrs || attrs->len == 0);
}

static bool block_has_statements(const Block *block) {
    for (size_t i = 0; i < block->stmts.len; i++)
        if (block->stmts.items[i]->kind != RUST_AST_STMT_Empty) return true;
    return false;
}

/// Checks whether a block contains no statements, expressions, comments, or
/// inner attributes.
bool rf_is_empty_block(const RfCtx *ctx, const Block *block, const AttrVec *attrs) {
    return !block_has_statements(block) && !rf_block_contains_comment(ctx, block) &&
           (!attrs || rf_inner_attributes(attrs).len == 0);
}

bool rf_stmt_is_expr(const Stmt *stmt) { return stmt->kind == RUST_AST_STMT_Expr; }

bool rf_is_unsafe_block(const Block *block) { return block->rules == BlockCheckMode_Unsafe; }

RfResult rf_rewrite_literal(const RfCtx *ctx, const Lit *lit, Span span, RfShape shape) {
    StrView literal = rf_ctx_snippet(ctx, span);
    if (lit->kind == RUST_LIT_Str &&
        rust_format_expr_keep_string(nn(literal), rf_config_style_edition(ctx->config) >= RF_STYLE_2024)) {
        return rf_ok(literal);
    }
    return rf_max_width_error(rf_wrap_str(literal, rf_config_max_width(ctx->config), shape), shape.width, span);
}

static RfOptSeparatorTactic choose_separator_tactic(const RfCtx *ctx, Span span, bool singleton) {
    bool in_macro = rf_ctx_inside_macro(ctx);
    switch (rust_format_expr_comma(in_macro, in_macro && rf_span_ends_with_comma(ctx, span), singleton)) {
    case RUST_FORMAT_COMMA_ALWAYS: return some_sep_tactic(RF_SEP_TACTIC_ALWAYS);
    case RUST_FORMAT_COMMA_NEVER: return some_sep_tactic(RF_SEP_TACTIC_NEVER);
    case RUST_FORMAT_COMMA_DEFAULT: return none_sep_tactic();
    }
    return none_sep_tactic();
}

RfResult rf_rewrite_call(const RfCtx *ctx, StrView callee, const ExprPtrVec *args, Span span, RfShape shape) {
    RfRwNodeVec items = items_of(args);
    return rf_rewrite_with_parens(ctx, callee, &items, shape, span, rf_config_fn_call_width(ctx->config),
                                  choose_separator_tactic(ctx, span, false));
}

bool rf_is_simple_expr(const Expr *expr) { return rust_format_expr_simple(expr, expr_info); }

bool rf_is_every_expr_simple(const RfRwNodeVec *lists) {
    for (size_t i = 0; i < lists->len; i++)
        if (!rf_overflowable_is_simple(&lists->items[i])) return false;
    return true;
}

bool rf_can_be_overflowed_expr(const RfCtx *ctx, const Expr *expr, size_t args_len) {
    return rust_format_expr_overflow(expr, expr_info, rf_ctx_use_block_indent(ctx) && args_len == 1,
                                     rf_config_combine_control_expr(ctx->config),
                                     rf_config_overflow_delimited_expr(ctx->config));
}

bool rf_is_nested_call(const Expr *expr) { return rust_format_expr_nested_call(expr, expr_info); }

/// Examines the trailing comma so a macro rewrite can preserve its original separator.
bool rf_span_ends_with_comma(const RfCtx *ctx, Span span) {
    StrView snippet = rf_ctx_snippet(ctx, span);
    bool trailing = false;
    switch (rust_format_expr_trailing_comma(nn(snippet), &trailing)) {
    case RUST_SCAN_DONE: return trailing;
    case RUST_SCAN_BAD_DEPTH: rf_panic("comment.rs: CharClasses BlockComment(0)", 0);
    case RUST_SCAN_BAD_OPEN: rf_panic("comment.rs: CharClasses BlockCommentOpening", 0);
    default: rf_panic("comment.rs: CharClasses BlockCommentClosing", 0);
    }
}

typedef struct {
    const RfCtx *ctx;
    RfBuf output;
    RfRewriteError error;
} Paren;

static RustFormatParenExpr paren_inspect(const void *expression) {
    const Expr *expr = expression;
    RustFormatParenExpr r = {{expr->span.lo, expr->span.hi},
                             expr->kind == RUST_AST_EXPR_Paren ? (const void *)expr->lhs : NULL,
                             rf_spanned_expr(expr).lo};
    return r;
}

static bool paren_rewrite(void *data, RustFormatParenPart part, const void *expression, RustFormatSourceRange range,
                          RustFormatShape input, StrView *out) {
    Paren *state = data;
    RfShape inner = expr_shape(input);
    RfResult result = part == RUST_FORMAT_PAREN_EXPRESSION
        ? rf_rewrite_expr(state->ctx, (const Expr *)expression, inner)
        : rf_rewrite_missing_comment(rf_mk_sp(range.lo, range.hi), inner, state->ctx);
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static void paren_emit(void *data, StrView text) { rf_buf_push(&((Paren *)data)->output, text); }

static void paren_indent(void *data, RustFormatIndent indent) {
    Paren *state = data;
    append_expr_indent(&state->output, indent, state->ctx->config);
}

static void paren_exceeds(void *data, size_t width, RustFormatSourceRange range) {
    ((Paren *)data)->error = rf_error_exceeds(width, rf_mk_sp(range.lo, range.hi));
}

RfResult rf_rewrite_paren(const RfCtx *ctx, const Expr *subexpr, RfShape shape, Span span) {
    Paren paren;
    paren.ctx = ctx;
    RfBuf empty = RF_BUF_INIT;
    paren.output = empty;
    paren.error = rf_error_unknown();
    static const RustFormatParenOps ops = {paren_inspect, paren_rewrite, paren_emit, paren_indent, paren_exceeds};
    RustFormatSourceRange range = {span.lo, span.hi};
    if (!rust_format_expr_paren(subexpr, range, expr_layout(shape), rf_config_max_width(ctx->config),
                                rf_config_tab_spaces(ctx->config), rf_config_remove_nested_parens(ctx->config), &ops,
                                &paren))
        return rf_err(paren.error);
    return rf_ok(rf_buf_view(&paren.output));
}

typedef struct {
    const RfCtx *ctx;
    const Expr *base;
    const Expr *index;
    RfBuf output;
    RfRewriteError error;
} Index;

static bool index_rewrite(void *data, RustFormatIndexPart part, RustFormatShape input, StrView *out) {
    Index *state = data;
    RfShape inner = expr_shape(input);
    const Expr *target = part == RUST_FORMAT_INDEX_BASE ? state->base : state->index;
    RfResult result = rf_rewrite_expr(state->ctx, target, inner);
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static void index_emit(void *data, StrView text) { rf_buf_push(&((Index *)data)->output, text); }

static void index_indent(void *data, RustFormatIndent indent) {
    Index *state = data;
    append_expr_indent(&state->output, indent, state->ctx->config);
}

static void index_exceeds(void *data, size_t width) {
    Index *state = data;
    state->error = rf_error_exceeds(width, rf_spanned_expr(state->index));
}

static RfResult rewrite_index(const Expr *expr, const Expr *index, const RfCtx *ctx, RfShape shape) {
    Index adapter;
    adapter.ctx = ctx;
    adapter.base = expr;
    adapter.index = index;
    RfBuf empty = RF_BUF_INIT;
    adapter.output = empty;
    adapter.error = rf_error_unknown();
    static const RustFormatIndexOps ops = {index_rewrite, index_emit, index_indent, index_exceeds};
    if (!rust_format_expr_index(expr_layout(shape), rf_config_max_width(ctx->config),
                                rf_config_tab_spaces(ctx->config), &ops, &adapter))
        return rf_err(adapter.error);
    return rf_ok(rf_buf_view(&adapter.output));
}

typedef enum { SLF_REGULAR, SLF_BASE, SLF_REST } StructLitFieldKind;
typedef struct {
    StructLitFieldKind kind;
    const ExprField *field;  // Regular
    const Expr *base;        // Base
    Span rest_span;          // Rest
} StructLitField;
typedef ARRAY(StructLitField) StructLitFieldVec;

typedef struct {
    const RfCtx *ctx;
    const StructLitFieldVec *field_iter;
    const ExprFieldVec *fields;
    Span span;
    RfShape v_shape;
} StructLitEnv;

static uint32_t struct_lit_lo(void *env, size_t i) {
    StructLitEnv *e = env;
    const StructLitField *item = &e->field_iter->items[i];
    switch (item->kind) {
    case SLF_REGULAR: return rf_spanned_expr_field(item->field).lo;
    case SLF_BASE: {
        uint32_t last_field_hi = e->fields->len == 0 ? e->span.lo : e->fields->items[e->fields->len - 1].span.hi;
        StrView snippet = rf_ctx_snippet(e->ctx, rf_mk_sp(last_field_hi, item->base->span.lo));
        RfOptSize pos = rf_find_uncommented(snippet, SV_LIT(".."));
        if (!pos.has) rf_panic("called `Option::unwrap()` on a `None` value (struct base `..`)", last_field_hi);
        return last_field_hi + (uint32_t)pos.v;
    }
    case SLF_REST: return item->rest_span.lo;
    }
    return 0;
}

static uint32_t struct_lit_hi(void *env, size_t i) {
    StructLitEnv *e = env;
    const StructLitField *item = &e->field_iter->items[i];
    switch (item->kind) {
    case SLF_REGULAR: return rf_spanned_expr_field(item->field).hi;
    case SLF_BASE: return item->base->span.hi;
    case SLF_REST: return item->rest_span.hi;
    }
    return 0;
}

static RfResult struct_lit_item(void *env, size_t i) {
    StructLitEnv *e = env;
    const StructLitField *item = &e->field_iter->items[i];
    if (item->kind == SLF_REST) return rf_ok(SV_LIT(".."));
    bool update = item->kind == SLF_BASE;
    RustFormatShape layout = expr_layout(e->v_shape);
    if (!rust_format_struct_field_shape(&layout, update)) return rf_err(rf_error_exceeds(e->v_shape.width, e->span));
    RfShape field_shape = {layout.width, e->v_shape.indent, layout.offset};
    if (!update) return rf_rewrite_field(e->ctx, item->field, field_shape, 0);
    RfResult result = rf_rewrite_expr(e->ctx, item->base, field_shape);
    if (!result.ok) return rf_err(result.err);
    return rf_ok(rf_concat(SV_LIT(".."), result.v));
}

static RfResult rewrite_struct_lit(const RfCtx *ctx, const Expr *expr, RfShape shape) {
    const Path *path = expr->path;
    const QSelf *qself = expr->qself;
    const ExprFieldVec *fields = &expr->struct_fields;
    const AttrVec *attrs = &expr->attrs;
    Span span = expr->span;

    // 2 = " {".len()
    RfOptShape path_shape = rf_shape_sub_width(shape, 2);
    if (!path_shape.has) return rf_err(rf_error_exceeds(shape.width, span));
    RfResult path_r = rf_rewrite_path(ctx, RF_PATH_CTX_EXPR, qself, path, path_shape.v);
    if (!path_r.ok) return rf_err(path_r.err);
    StrView path_str = path_r.v;

    const bool has_base = expr->rest == StructRestKind_Base;
    const bool has_rest = expr->rest == StructRestKind_Rest;
    const char *suffix = rust_format_struct_empty_suffix(fields->len, has_base, has_rest);
    if (suffix) return rf_ok(rf_concat(path_str, sv_from_cstr(suffix)));

    // Foo { a: Foo } - indent is +3, width is -5.
    RfStructLitShape shapes = rf_struct_lit_shape(shape, ctx, path_str.len + 3, 2);
    if (!shapes.has) return rf_err(rf_error_exceeds(shape.width, span));
    RfOptShape h_shape = shapes.h_shape;
    RfShape v_shape = shapes.v_shape;

    size_t one_line_width = h_shape.has ? h_shape.v.width : 0;
    uint32_t body_lo = rf_sp_span_after(ctx->snippet_provider, span, SV_LIT("{"));
    // non-default config: struct_field_align_threshold > 0 (rewrite_with_alignment)
    StructLitFieldVec field_iter = {NULL, 0, 0};
    for (size_t i = 0; i < fields->len; i++) {
        StructLitField it = {SLF_REGULAR, &fields->items[i], NULL, {0, 0}};
        rf_push(&field_iter, it);
    }
    if (has_base) {
        StructLitField it = {SLF_BASE, NULL, expr->rhs, {0, 0}};
        rf_push(&field_iter, it);
    } else if (has_rest) {
        StructLitField it = {SLF_REST, NULL, NULL, expr->rest_span};
        rf_push(&field_iter, it);
    }

    StructLitEnv env = {ctx, &field_iter, fields, span, v_shape};
    RfListItemVec item_vec = rf_itemize_list(ctx->snippet_provider, field_iter.len, SV_LIT("}"), SV_LIT(","),
                                             struct_lit_lo, struct_lit_hi, struct_lit_item, &env, body_lo, span.hi,
                                             false);

    RfDefinitiveListTactic tactic = rf_struct_lit_tactic(h_shape, ctx, &item_vec);
    RfShape nested_shape = rf_shape_for_tactic(tactic, h_shape, v_shape);

    bool ends_with_comma = rf_span_ends_with_comma(ctx, span);
    bool trailing = rust_format_struct_trailing_comma(rf_ctx_inside_macro(ctx), ends_with_comma, has_base || has_rest,
                                                      rf_ctx_use_block_indent(ctx));
    RfListFormatting fmt = rf_struct_lit_formatting(nested_shape, tactic, ctx, !trailing);

    RfResult fields_r = rf_write_list(&item_vec, &fmt);
    if (!fields_r.ok) return rf_err(fields_r.err);

    RfResult wrapped = rf_wrap_struct_field(ctx, attrs, fields_r.v, shape, v_shape, one_line_width);
    if (!wrapped.ok) return rf_err(wrapped.err);
    return rf_ok(rf_concat4(path_str, SV_LIT(" {"), wrapped.v, SV_LIT("}")));

    // FIXME if context.config.indent_style() == Visual, but we run out
    // of space, we should fall back to BlockIndent.
}

typedef struct {
    const RfConfig *config;
    RfBuf output;
} Wrap;

static void wrap_emit(void *data, StrView text) { append_expr_text(&((Wrap *)data)->output, text); }

static void wrap_indent(void *data, RustFormatIndent indent) {
    Wrap *state = data;
    append_expr_indent(&state->output, indent, state->config);
}

RfResult rf_wrap_struct_field(const RfCtx *ctx, const AttrVec *attrs, StrView fields_str, RfShape shape,
                              RfShape nested_shape, size_t one_line_width) {
    AttrVec inner_attrs = rf_inner_attributes(attrs);
    StrView attr_text = sv_make("", 0);
    if (inner_attrs.len != 0) {
        RfResult rewritten = rf_rewrite_attrs(ctx, &inner_attrs, shape);
        if (!rewritten.ok) return rf_err(rewritten.err);
        attr_text = rewritten.v;
    }
    Wrap wrap;
    wrap.config = ctx->config;
    RfBuf empty = RF_BUF_INIT;
    wrap.output = empty;
    RustFormatIndent outer = {shape.indent.block_indent, shape.indent.alignment};
    RustFormatIndent inner = {nested_shape.indent.block_indent, nested_shape.indent.alignment};
    rust_format_struct_wrap(nn(fields_str), nn(attr_text), inner_attrs.len != 0,
                            rf_config_struct_lit_single_line(ctx->config), one_line_width, outer, inner, wrap_emit,
                            wrap_indent, &wrap);
    return rf_ok(rf_buf_view(&wrap.output));
}

StrView rf_struct_lit_field_separator(const RfConfig *config) { return rf_colon_spaces(config); }

typedef struct {
    const RfCtx *ctx;
    const Expr *value;
    RfBuf output;
    RfRewriteError error;
} Field;

static bool field_rewrite(void *data, RustFormatShape layout, StrView *out) {
    Field *state = data;
    RfShape inner = expr_shape(layout);
    RfResult result = rf_rewrite_expr(state->ctx, state->value, inner);
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static void field_emit(void *data, StrView text) { append_expr_text(&((Field *)data)->output, text); }

static void field_indent(void *data, RustFormatIndent indent) {
    Field *state = data;
    append_expr_indent(&state->output, indent, state->ctx->config);
}

RfResult rf_rewrite_field(const RfCtx *ctx, const ExprField *field, RfShape shape, size_t prefix_max_width) {
    const RfConfig *config = ctx->config;
    if (rf_contains_skip(ctx, &field->attrs)) return rf_ok(rf_ctx_snippet(ctx, rf_spanned_expr_field(field)));
    RfResult attrs_r = rf_rewrite_attrs(ctx, &field->attrs, shape);
    if (!attrs_r.ok) return rf_err(attrs_r.err);
    Field adapter;
    adapter.ctx = ctx;
    adapter.value = field->expr;
    RfBuf empty = RF_BUF_INIT;
    adapter.output = empty;
    adapter.error = rf_error_exceeds(shape.width, field->span);
    static const RustFormatFieldOps ops = {field_rewrite, field_emit, field_indent};
    if (!rust_format_struct_field(nn(rf_ctx_snippet(ctx, field->ident.span)), nn(attrs_r.v),
                                  nn(rf_struct_lit_field_separator(config)), field->is_shorthand, prefix_max_width,
                                  expr_layout(shape), rf_config_max_width(config), rf_config_tab_spaces(config), &ops,
                                  &adapter))
        return rf_err(adapter.error);
    return rf_ok(rf_buf_view(&adapter.output));
}

// impl Rewrite for ast::ExprField (vertical.rs's AlignedItem::rewrite_aligned_item with no alignment).
RfResult rf_rewrite_expr_field(const RfCtx *ctx, const ExprField *x, RfShape shape) {
    return rf_rewrite_field(ctx, x, shape, 0);
}

static RfResult rewrite_let(const RfCtx *ctx, RfShape shape, const Pat *pat, const Expr *expr) {
    RfBuf result = rf_buf_from(SV_LIT("let "));

    // TODO(ytmimi) comments could appear between `let` and the `pat`

    // 4 = "let ".len()
    RfOptShape pat_shape = rf_shape_offset_left(shape, 4);
    if (!pat_shape.has) return rf_err(rf_error_exceeds(shape.width, pat->span));
    // style_edition 2027: pat_shape.sub_width(2) -- never taken.
    RfResult pat_r = rf_rewrite_pat(ctx, pat, pat_shape.v);
    if (!pat_r.ok) return rf_err(pat_r.err);
    rf_buf_push(&result, pat_r.v);

    // TODO(ytmimi) comments could appear between `pat` and `=`
    rf_buf_push(&result, SV_LIT(" ="));

    uint32_t comments_lo = rf_sp_span_after(ctx->snippet_provider, span_with_lo(expr->span, pat->span.hi), SV_LIT("="));
    Span comments_span = rf_mk_sp(comments_lo, expr->span.lo);
    RfRwNode node = rf_rw_expr(expr);
    RfRhsAssignKind kind = rf_rhs_of_expr(expr);
    return rf_rewrite_assign_rhs_with_comments(ctx, rf_buf_view(&result), &node, shape, &kind, RF_RHS_TACTICS_DEFAULT,
                                               comments_span, true);
}

RfResult rf_rewrite_tuple(const RfCtx *ctx, const RfRwNodeVec *items, Span span, RfShape shape,
                          bool is_singleton_tuple) {
    // use_block_indent() is always true (indent_style = Block):
    // non-default config: rewrite_tuple_in_visual_indent_style
    // We use the same rule as function calls for rewriting tuples.
    return rf_rewrite_with_parens(ctx, SV_LIT(""), items, shape, span, rf_config_fn_call_width(ctx->config),
                                  choose_separator_tactic(ctx, span, is_singleton_tuple));
}

typedef struct {
    const RfCtx *ctx;
    const RfRwNode *operand;
    RfBuf output;
    RfRewriteError error;
} Unary;

static bool unary_rewrite(void *data, RustFormatShape layout, StrView *out) {
    Unary *state = data;
    RfShape inner = expr_shape(layout);
    RfResult result = rf_rewrite_rw(state->ctx, state->operand, inner);
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static void unary_emit(void *data, StrView part) { rf_buf_push(&((Unary *)data)->output, part); }

static RfResult rewrite_unary(const RfCtx *ctx, StrView text, const RfRwNode *operand, RfShape shape, bool prefix) {
    Unary unary;
    unary.ctx = ctx;
    unary.operand = operand;
    RfBuf empty = RF_BUF_INIT;
    unary.output = empty;
    unary.error = rf_error_exceeds(shape.width, rf_spanned_rw(operand));
    bool ok = rust_format_expr_unary(nn(text), prefix, expr_layout(shape), unary_rewrite, unary_emit, &unary);
    if (!ok) return rf_err(unary.error);
    return rf_ok(rf_buf_view(&unary.output));
}

RfResult rf_rewrite_unary_prefix(const RfCtx *ctx, StrView prefix, const RfRwNode *rewrite, RfShape shape) {
    return rewrite_unary(ctx, prefix, rewrite, shape, true);
}

RfResult rf_rewrite_unary_suffix(const RfCtx *ctx, StrView suffix, const RfRwNode *rewrite, RfShape shape) {
    return rewrite_unary(ctx, suffix, rewrite, shape, false);
}

static RfResult rewrite_assignment(const RfCtx *ctx, const Expr *lhs, const Expr *rhs, const Span *op_span,
                                   RfShape shape) {
    StrView operator_str = op_span ? rf_ctx_snippet(ctx, *op_span) : SV_LIT("=");

    // 1 = space between lhs and operator.
    RfOptShape lhs_shape = rf_shape_sub_width(shape, operator_str.len + 1);
    if (!lhs_shape.has) return rf_err(rf_error_exceeds(shape.width, rf_spanned_expr(lhs)));
    RfResult l = rf_rewrite_expr(ctx, lhs, lhs_shape.v);
    if (!l.ok) return rf_err(l.err);
    StrView lhs_str = rf_concat3(l.v, SV_LIT(" "), operator_str);

    RfRwNode node = rf_rw_expr(rhs);
    RfRhsAssignKind kind = rf_rhs_of_expr(rhs);
    return rf_rewrite_assign_rhs(ctx, lhs_str, &node, &kind, shape);
}

// The left hand side must contain everything up to, and including, the
// assignment operator.
RfResult rf_rewrite_assign_rhs(const RfCtx *ctx, StrView lhs, const RfRwNode *ex, const RfRhsAssignKind *rhs_kind,
                               RfShape shape) {
    return rf_rewrite_assign_rhs_with(ctx, lhs, ex, shape, rhs_kind, RF_RHS_TACTICS_DEFAULT);
}

typedef struct {
    const RfCtx *ctx;
    const RfRwNode *expr;
    RfBuf output;
    RfRewriteError error;
} Assignment;

static bool assignment_rewrite(void *data, RustFormatShape input, bool first, StrView *out) {
    Assignment *state = data;
    (void)first;
    RfShape inner = expr_shape(input);
    RfResult result = rf_rewrite_rw(state->ctx, state->expr, inner);
    if (!result.ok) {
        state->error = result.err;
        return false;
    }
    *out = nn(result.v);
    return true;
}

static bool assignment_fits(void *data, StrView text, RustFormatShape input) {
    const Assignment *state = data;
    RfShape inner = expr_shape(input);
    return rf_filtered_str_fits(text, rf_config_max_width(state->ctx->config), inner);
}

static void assignment_emit(void *data, StrView text) { rf_buf_push(&((Assignment *)data)->output, text); }

static void assignment_indent(void *data, RustFormatIndent indent) {
    Assignment *state = data;
    append_expr_indent(&state->output, indent, state->ctx->config);
}

static void assignment_unknown(void *data) { ((Assignment *)data)->error = rf_error_unknown(); }

RfResult rf_rewrite_assign_rhs_expr(const RfCtx *ctx, StrView lhs, const RfRwNode *ex, RfShape shape,
                                    const RfRhsAssignKind *rhs_kind, RfRhsTactics rhs_tactics) {
    (void)rhs_kind;
    bool has_rhs_comment = false;
    RfOptSize offset = rf_find_last_uncommented(lhs, SV_LIT("="));
    if (offset.has) {
        has_rhs_comment = rf_trim_end(lhs).len > offset.v + 1;
    }
    Assignment assignment;
    assignment.ctx = ctx;
    assignment.expr = ex;
    RfBuf empty = RF_BUF_INIT;
    assignment.output = empty;
    assignment.error = rf_error_unknown();
    static const RustFormatRhsOps ops = {assignment_rewrite, assignment_fits, assignment_emit, assignment_indent,
                                         assignment_unknown};
    if (!rust_format_expr_rhs(nn(lhs), expr_layout(shape), rf_config_max_width(ctx->config),
                              rf_config_tab_spaces(ctx->config), RF_INFINITE_SHAPE_WIDTH, rhs_tactic(rhs_tactics),
                              has_rhs_comment, &ops, &assignment))
        return rf_err(assignment.error);
    return rf_ok(rf_buf_view(&assignment.output));
}

RfResult rf_rewrite_assign_rhs_with(const RfCtx *ctx, StrView lhs, const RfRwNode *ex, RfShape shape,
                                    const RfRhsAssignKind *rhs_kind, RfRhsTactics rhs_tactics) {
    RfResult rhs = rf_rewrite_assign_rhs_expr(ctx, lhs, ex, shape, rhs_kind, rhs_tactics);
    if (!rhs.ok) return rf_err(rhs.err);
    return rf_ok(rf_concat(lhs, rhs.v));
}

RfResult rf_rewrite_assign_rhs_with_comments(const RfCtx *ctx, StrView lhs, const RfRwNode *ex, RfShape shape,
                                             const RfRhsAssignKind *rhs_kind, RfRhsTactics rhs_tactics,
                                             Span between_span, bool allow_extend) {
    bool has_comment = rf_contains_comment(rf_ctx_snippet(ctx, between_span));
    if (has_comment) {
        RfOptShape s = rf_shape_block_left(shape, rf_config_tab_spaces(ctx->config));
        if (!s.has) return rf_err(rf_error_exceeds(shape.width, span_with_hi(between_span, rf_spanned_rw(ex).hi)));
        shape = s.v;
    }
    RfResult rhs = rf_rewrite_assign_rhs_expr(ctx, lhs, ex, shape, rhs_kind, rhs_tactics);
    if (!rhs.ok) return rf_err(rhs.err);
    if (has_comment) {
        StrView r = rf_trim_start(rhs.v);
        return rf_combine_strs_with_missing_comments(ctx, lhs, r, between_span, shape, allow_extend);
    }
    return rf_ok(rf_concat(lhs, rhs.v));
}

bool rf_prefer_next_line(StrView orig_rhs, StrView next_line_rhs, RfRhsTactics rhs_tactics) {
    return rust_format_prefer_next_rhs(nn(orig_rhs), nn(next_line_rhs), rhs_tactic(rhs_tactics));
}

static RfResult rewrite_expr_addrof(const RfCtx *ctx, BorrowKind borrow_kind, Mutability mutability,
                                    const Expr *expr, RfShape shape) {
    const char *operator_str =
        rust_format_borrow_operator((RustFormatBorrowKind)borrow_kind, mutability == Mutability_Mut);
    RfRwNode node = rf_rw_expr(expr);
    return rf_rewrite_unary_prefix(ctx, sv_from_cstr(operator_str), &node, shape);
}

bool rf_is_method_call(const Expr *expr) {
    switch (expr->kind) {
    case RUST_AST_EXPR_MethodCall: return true;
    case RUST_AST_EXPR_AddrOf:
    case RUST_AST_EXPR_Cast:
    case RUST_AST_EXPR_Try:
    case RUST_AST_EXPR_Unary: return rf_is_method_call(expr->lhs);
    default: return false;
    }
}
