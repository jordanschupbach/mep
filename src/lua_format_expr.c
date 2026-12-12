// mep's Lua formatter, continued (see lua_format.c): expressions, function
// calls and bodies, and table constructors -- StyLua 2.3.1's expression.rs,
// functions.rs and table.rs layout rules, ported to mep's CST.
#include <ctype.h>
#include <string.h>

#include "lua_format_internal.h"

typedef enum ECtx { ECTX_STANDARD, ECTX_PREFIX, ECTX_BINARY_LHS, ECTX_BINARY_LHS_EXPONENT, ECTX_UNARY_OR_BINARY } ECtx;
typedef enum NextNode { NEXT_OBSCURE, NEXT_NONE } NextNode;

static LfTokens one(const LfCtx *ctx, LfToken t) { return toks1(ctx, t); }
// StyLua's spaces(0) for SpaceAfterFunctionNames::Never
static LfToken empty_ws(const LfCtx *ctx) { return lf_spaces(ctx, 0); }

static LfExpr *new_expr(const LfCtx *ctx) { return lf_new(ctx, sizeof(LfExpr)); }

static int prec(const LfTokenRef *op) {
    const StrView s = op->tok.text;
    if (sv_eq_cstr(s, "^")) return 12;
    if (sv_eq_cstr(s, "%") || sv_eq_cstr(s, "/") || sv_eq_cstr(s, "*") || sv_eq_cstr(s, "//")) return 10;
    if (sv_eq_cstr(s, "-") || sv_eq_cstr(s, "+")) return 9;
    if (sv_eq_cstr(s, "..")) return 8;
    if (sv_eq_cstr(s, "<<") || sv_eq_cstr(s, ">>")) return 7;
    if (sv_eq_cstr(s, "&")) return 6;
    if (sv_eq_cstr(s, "~")) return 5;
    if (sv_eq_cstr(s, "|")) return 4;
    if (sv_eq_cstr(s, ">") || sv_eq_cstr(s, ">=") || sv_eq_cstr(s, "<") || sv_eq_cstr(s, "<=") ||
        sv_eq_cstr(s, "~=") || sv_eq_cstr(s, "=="))
        return 3;
    if (sv_eq_cstr(s, "and")) return 2;
    if (sv_eq_cstr(s, "or")) return 1;
    return 0;
}

static bool right_assoc(const LfTokenRef *op) {
    return sv_eq_cstr(op->tok.text, "^") || sv_eq_cstr(op->tok.text, "..");
}

typedef struct LhsRange {
    bool has;
    LfRange range;
    size_t original_additional_indent_level;
} LhsRange;

static const LhsRange kNoLhsRange = {false, {0, 0}, 0};

static const LfExpr *format_expr_internal(const LfCtx *ctx, const LfExpr *e, ECtx ec, LfShape shape);
static const LfExpr *format_hanging_expr_r(const LfCtx *ctx, const LfExpr *e, LfShape shape, ECtx ec,
                                           const LhsRange *lhs_range);
static LfSuffix format_suffix(const LfCtx *ctx, const LfSuffix *s, LfShape shape, NextNode next);
static LfFunctionArgs format_function_args(const LfCtx *ctx, const LfFunctionArgs *a, LfShape shape, NextNode next);
static const LfAnonFn *format_anonymous_function(const LfCtx *ctx, const LfAnonFn *f, LfShape shape);

static const char *arena_cstr(const LfCtx *ctx, const char *a, StrView b, const char *c) {
    Str s = STR_INIT;
    str_append_cstr(&s, a);
    str_append(&s, b);
    str_append_cstr(&s, c);
    char *p = arena_strndup(lf_arena(ctx), s.ptr ? s.ptr : "", s.len);
    str_free(&s);
    return p;
}

static LfTokenRef format_binop(const LfCtx *ctx, const LfTokenRef *op, LfShape shape) {
    if (sv_eq_cstr(op->tok.text, ">>")) {
        LfTokenRef r = format_token_ref(ctx, op, shape);
        toks_push(ctx, &r.leading, lf_spaces(ctx, 1));
        toks_push(ctx, &r.trailing, lf_spaces(ctx, 1));
        return r;
    }
    return fmt_symbol(ctx, op, arena_cstr(ctx, " ", op->tok.text, " "), shape);
}

static LfTokenRef format_unop(const LfCtx *ctx, const LfTokenRef *op, LfShape shape) {
    return fmt_symbol(ctx, op, sv_eq_cstr(op->tok.text, "not") ? "not " : arena_cstr(ctx, "", op->tok.text, ""), shape);
}

static bool check_excess_parentheses(const LfExpr *inner, ECtx ec) {
    switch (inner->kind) {
    case LF_EK_PAREN:
        return true;
    case LF_EK_UNARY:
        if (ec == ECTX_BINARY_LHS_EXPONENT) return false;
        if (ec == ECTX_BINARY_LHS && sv_eq_cstr(inner->tok.tok.text, "not")) return false;
        return check_excess_parentheses(inner->rhs, ec);
    case LF_EK_BINARY:
    case LF_EK_CALL:
        return false;
    case LF_EK_SYMBOL:
        return !sv_eq_cstr(inner->tok.tok.text, "...");
    default:
        return true;
    }
}

static void contained_span_comments(const LfCtx *ctx, const LfSpan *c, LfShape shape, LfTokens *lead_out,
                                    LfTokens *trail_out) {
    LfTokBuf lead = {NULL, 0, 0}, trail = {NULL, 0, 0};
    for (size_t i = 0; i < c->open.leading.len; i++)
        if (lf_token_is_comment(&c->open.leading.items[i])) {
            tb_push(ctx, &lead, indent_trivia(ctx, shape));
            tb_push(ctx, &lead, c->open.leading.items[i]);
            tb_push(ctx, &lead, newline_tok());
        }
    for (size_t i = 0; i < c->close.trailing.len; i++)
        if (lf_token_is_comment(&c->close.trailing.items[i])) {
            tb_push(ctx, &trail, lf_spaces(ctx, 1));
            tb_push(ctx, &trail, c->close.trailing.items[i]);
        }
    *lead_out = tb_done(&lead);
    *trail_out = tb_done(&trail);
}

static bool is_brackets_string(const LfExpr *e) {
    if (e->kind == LF_EK_STRING) return e->tok.tok.quote == '[';
    if (e->kind == LF_EK_PAREN) return is_brackets_string(e->rhs);
    return false;
}

static bool is_string(const LfExpr *e) {
    if (e->kind == LF_EK_STRING) return true;
    if (e->kind == LF_EK_PAREN) return is_string(e->rhs);
    return false;
}

static const LfExpr *format_expr_internal(const LfCtx *ctx, const LfExpr *e, ECtx ec, LfShape shape) {
    lf_spend_work(ctx);
    LfExpr *r = new_expr(ctx);
    r->kind = e->kind;
    switch (e->kind) {
    case LF_EK_FUNCTION:
        r->func = format_anonymous_function(ctx, e->func, shape);
        return r;
    case LF_EK_CALL:
        r->call = format_function_call(ctx, e->call, shape);
        return r;
    case LF_EK_NUMBER:
    case LF_EK_STRING:
    case LF_EK_SYMBOL:
        r->tok = format_token_ref(ctx, &e->tok, shape);
        return r;
    case LF_EK_TABLE:
        r->table = format_table_constructor(ctx, e->table, shape);
        return r;
    case LF_EK_VAR:
        r->var = format_var(ctx, e->var, shape);
        return r;
    case LF_EK_PAREN: {
        const bool keep = ec == ECTX_PREFIX;
        const bool use_inner = check_excess_parentheses(e->rhs, ec);
        if (use_inner && !keep) {
            LfTokens lead, trail;
            contained_span_comments(ctx, &e->contained, shape, &lead, &trail);
            return upd_trail(ctx, LF_N_EXPR,
                             upd_lead(ctx, LF_N_EXPR, format_expression(ctx, e->rhs, shape), ft_append(lead)),
                             ft_append(trail));
        }
        r->contained = format_contained_span(ctx, &e->contained, shape);
        r->rhs = format_expression(ctx, e->rhs, shape_add(shape, 1));
        return r;
    }
    case LF_EK_UNARY: {
        r->tok = format_unop(ctx, &e->tok, shape);
        const LfShape sh = shape_add(shape, lf_len(LF_N_TOKREF, &r->tok, true, false));
        const LfExpr *inner = format_expr_internal(ctx, e->rhs, ECTX_UNARY_OR_BINARY, sh);
        if (sv_eq_cstr(r->tok.tok.text, "-")) {
            bool need = false;
            if (inner->kind == LF_EK_UNARY && sv_eq_cstr(inner->tok.tok.text, "-")) need = true;
            if (inner->kind == LF_EK_PAREN && inner->rhs->kind == LF_EK_UNARY &&
                sv_eq_cstr(inner->rhs->tok.tok.text, "-"))
                need = true;
            if (need) {
                LfTokens comments;
                const LfExpr *ne = take_trailing_comments(ctx, LF_N_EXPR, inner, &comments);
                LfExpr *p = new_expr(ctx);
                p->kind = LF_EK_PAREN;
                p->contained.open = lf_sym(ctx, "(");
                p->contained.close = lf_sym(ctx, ")");
                toks_append(ctx, &p->contained.close.trailing, comments);
                p->rhs = ne;
                inner = p;
            }
        }
        r->rhs = inner;
        return r;
    }
    case LF_EK_BINARY: {
        const ECtx lc = sv_eq_cstr(e->tok.tok.text, "^") ? ECTX_BINARY_LHS_EXPONENT : ECTX_BINARY_LHS;
        r->lhs = format_expr_internal(ctx, e->lhs, lc, shape);
        r->tok = format_binop(ctx, &e->tok, shape);
        const LfShape sh = shape_add(shape_take_last(shape, lf_node_lines(ctx, LF_N_EXPR, r->lhs, false, false)),
                                     lf_len(LF_N_TOKREF, &r->tok, false, false));
        r->rhs = format_expr_internal(ctx, e->rhs, ECTX_UNARY_OR_BINARY, sh);
        return r;
    }
    }
    return r;
}

static void process_dot_name(const LfCtx *ctx, const LfTokenRef *dot, const LfTokenRef *name, LfShape shape,
                             LfTokenRef *out_dot, LfTokenRef *out_name) {
    const LfTokenRef fd = format_token_ref(ctx, dot, shape);
    LfTokens dot_comments, name_comments;
    LfTokenRef d = *(const LfTokenRef *)take_trailing_comments(ctx, LF_N_TOKREF, &fd, &dot_comments);
    const LfTokenRef fnm = format_token_ref(ctx, name, shape);
    const LfTokenRef n = *(const LfTokenRef *)take_leading_comments(ctx, LF_N_TOKREF, &fnm, &name_comments);
    toks_append(ctx, &dot_comments, name_comments);
    if (dot_comments.len) {
        toks_append(ctx, &d.leading, dot_comments);
        d = prepend_newline_indent_tok(ctx, &d, shape);
    }
    *out_dot = d;
    *out_name = n;
}

static LfIndex format_index(const LfCtx *ctx, const LfIndex *i, LfShape shape) {
    LfIndex r;
    memset(&r, 0, sizeof r);
    r.is_dot = i->is_dot;
    if (i->is_dot) {
        process_dot_name(ctx, &i->dot, &i->name, shape, &r.dot, &r.name);
        return r;
    }
    if (has_trailing_comments(LF_N_TOKREF, &i->brackets.open, LF_CS_ALL) || contains_comments(LF_N_EXPR, i->expr) ||
        has_leading_comments(LF_N_TOKREF, &i->brackets.close, LF_CS_ALL)) {
        const LfShape indent_shape = shape_inc_additional(shape_reset(shape));
        r.brackets.open = fmt_symbol(ctx, &i->brackets.open, "[", shape);
        toks_push(ctx, &r.brackets.open.trailing, newline_tok());
        toks_push(ctx, &r.brackets.open.trailing, indent_trivia(ctx, indent_shape));
        r.brackets.close = format_end_token(ctx, &i->brackets.close, LF_END_INDENT_COMMENTS, shape);
        toks_push(ctx, &r.brackets.close.leading, indent_trivia(ctx, shape));
        r.expr = upd_trail(ctx, LF_N_EXPR, format_expression(ctx, i->expr, indent_shape),
                           ft_append(one(ctx, newline_tok())));
    } else if (is_brackets_string(i->expr)) {
        r.brackets = format_contained_span(ctx, &i->brackets, shape);
        r.expr = upd_trail(ctx, LF_N_EXPR,
                           upd_lead(ctx, LF_N_EXPR, format_expression(ctx, i->expr, shape_add(shape, 2)),
                                    ft_append(one(ctx, lf_spaces(ctx, 1)))),
                           ft_append(one(ctx, lf_spaces(ctx, 1))));
    } else {
        r.brackets = format_contained_span(ctx, &i->brackets, shape);
        r.expr = format_expression(ctx, i->expr, shape_add(shape, 1));
    }
    return r;
}

static LfPrefix format_prefix(const LfCtx *ctx, const LfPrefix *p, LfShape shape) {
    LfPrefix r;
    memset(&r, 0, sizeof r);
    r.is_name = p->is_name;
    if (p->is_name) {
        r.name = format_token_ref(ctx, &p->name, shape);
        return r;
    }
    const LfExpr *single = format_expr_internal(ctx, p->expr, ECTX_PREFIX, shape);
    if (shape_over(shape_take_first(shape, lf_node_lines(ctx, LF_N_EXPR, single, true, true))) && !is_string(p->expr)) {
        r.expr = format_hanging_expr_r(ctx, p->expr, shape, ECTX_PREFIX, &kNoLhsRange);
    } else {
        r.expr = single;
    }
    return r;
}

// ---- hanging -------------------------------------------------------------------

static LfTokenRef hang_binop(const LfCtx *ctx, const LfTokenRef *binop, LfShape shape, const LfExpr *rhs) {
    LfTokBuf lead = {NULL, 0, 0};
    for (size_t i = 0; i < binop->leading.len; i++)
        if (lf_token_is_comment(&binop->leading.items[i])) {
            tb_push(ctx, &lead, newline_tok());
            tb_push(ctx, &lead, indent_trivia(ctx, shape));
            tb_push(ctx, &lead, binop->leading.items[i]);
        }
    for (size_t i = 0; i < binop->trailing.len; i++)
        if (lf_token_is_comment(&binop->trailing.items[i])) {
            tb_push(ctx, &lead, lf_spaces(ctx, 1));
            tb_push(ctx, &lead, binop->trailing.items[i]);
        }
    const LfTokens rc = leading_comments(ctx, LF_N_EXPR, rhs);
    for (size_t i = 0; i < rc.len; i++) {
        tb_push(ctx, &lead, newline_tok());
        tb_push(ctx, &lead, indent_trivia(ctx, shape));
        tb_push(ctx, &lead, rc.items[i]);
    }
    tb_push(ctx, &lead, newline_tok());
    tb_push(ctx, &lead, indent_trivia(ctx, shape));
    LfTokenRef r = *binop;
    r.leading = tb_done(&lead);
    r.trailing = one(ctx, lf_spaces(ctx, 1));
    return r;
}

static size_t binop_expression_length(const LfExpr *e, const LfTokenRef *top) {
    if (e->kind == LF_EK_BINARY) {
        if (prec(&e->tok) >= prec(top) && right_assoc(&e->tok) == right_assoc(top)) {
            if (right_assoc(&e->tok))
                return binop_expression_length(e->rhs, top) + lf_len(LF_N_TOKREF, &e->tok, true, true) + 2 +
                       lf_len(LF_N_EXPR, e->lhs, true, true);
            return binop_expression_length(e->lhs, top) + lf_len(LF_N_TOKREF, &e->tok, true, true) + 2 +
                   lf_len(LF_N_EXPR, e->rhs, true, true);
        }
        return 0;
    }
    return lf_len(LF_N_EXPR, e, true, true);
}

static bool binop_expression_contains_comments(const LfExpr *e, const LfTokenRef *top) {
    if (e->kind != LF_EK_BINARY || prec(&e->tok) != prec(top)) return false;
    return token_contains_comments(&e->tok) || has_leading_comments(LF_N_EXPR, e->rhs, LF_CS_ALL) ||
           has_trailing_comments(LF_N_EXPR, e->lhs, LF_CS_ALL) || binop_expression_contains_comments(e->lhs, top) ||
           binop_expression_contains_comments(e->rhs, top);
}

static LhsRange leftmost_range_find(const LfExpr *e, size_t level) {
    if (e->kind == LF_EK_BINARY) return leftmost_range_find(e->lhs, level);
    LhsRange r;
    r.has = true;
    r.range = lf_range(LF_N_EXPR, e);
    r.original_additional_indent_level = level;
    return r;
}

static LfShape required_shape(const LhsRange *lr, LfShape shape, LfRange item) {
    if (lr->range.first >= item.first && lr->range.second <= item.second)
        return shape_with_indent(shape, shape_with_additional(shape, lr->original_additional_indent_level).indent);
    return shape;
}

static bool is_hang_binop_over_width(LfShape shape, const LfExpr *e, const LfTokenRef *top, const LhsRange *lhs_range) {
    if (lhs_range->has) shape = required_shape(lhs_range, shape, lf_range(LF_N_EXPR, e));
    return shape_over(shape_add(shape, binop_expression_length(e, top)));
}

static int binop_precedence_level(const LfExpr *e) { return e->kind == LF_EK_BINARY ? prec(&e->tok) : 0; }

static bool did_hang_expression(const LfExpr *e) {
    if (e->kind != LF_EK_BINARY) return false;
    for (size_t i = 0; i < e->tok.leading.len; i++)
        if (trivia_is_newline(&e->tok.leading.items[i])) return true;
    return false;
}

static const LfExpr *hang_binop_expression(const LfCtx *ctx, const LfExpr *e, const LfTokenRef *top_binop,
                                           LfShape shape, const LhsRange *lhs_range, ECtx ec) {
    if (e->kind != LF_EK_BINARY) return format_hanging_expr_r(ctx, e, shape, ec, lhs_range);
    const LfTokenRef *binop = &e->tok;
    const bool same_op_level = prec(binop) == prec(top_binop) && right_assoc(binop) == right_assoc(top_binop);
    const bool right = right_assoc(binop);
    const LfShape test_shape = same_op_level ? shape : shape_inc_additional(shape);
    const bool over = is_hang_binop_over_width(test_shape, e, binop, lhs_range);
    const bool should_hang = same_op_level || over || binop_expression_contains_comments(e, binop);
    if (should_hang) shape = test_shape;
    LfTokenRef new_binop = format_binop(ctx, binop, shape);
    if (should_hang) new_binop = hang_binop(ctx, binop, shape, e->rhs);
    LfExpr *r = new_expr(ctx);
    r->kind = LF_EK_BINARY;
    if (should_hang) {
        const LfShape lhs_shape = shape;
        const LfShape rhs_shape = shape_add(shape_add(shape_reset(shape), lf_len(LF_N_TOKREF, &new_binop, true, true)), 1);
        const LfExpr *lhs, *rhs;
        if (!right) {
            lhs = hang_binop_expression(ctx, e->lhs, same_op_level ? top_binop : binop, lhs_shape, lhs_range, ec);
            rhs = contains_comments(LF_N_EXPR, e->rhs)
                      ? hang_binop_expression(ctx, e->rhs, binop, shape, lhs_range, ec)
                      : format_expr_internal(ctx, e->rhs, ECTX_UNARY_OR_BINARY, rhs_shape);
        } else {
            if (contains_comments(LF_N_EXPR, e->lhs)) {
                lhs = hang_binop_expression(ctx, e->lhs, binop, shape, lhs_range, ec);
            } else {
                const ECtx c = sv_eq_cstr(binop->tok.text, "^") ? ECTX_BINARY_LHS_EXPONENT : ECTX_BINARY_LHS;
                lhs = format_expr_internal(ctx, e->lhs, c, lhs_shape);
            }
            rhs = hang_binop_expression(ctx, e->rhs, same_op_level ? top_binop : binop, rhs_shape, lhs_range, ec);
        }
        r->lhs = lhs;
        r->rhs = upd_lead(ctx, LF_N_EXPR, rhs, ft_replace(kNoToks));
    } else {
        if (contains_comments(LF_N_EXPR, e->lhs)) {
            r->lhs = hang_binop_expression(ctx, e->lhs, binop, shape, lhs_range, ec);
        } else {
            const ECtx c = sv_eq_cstr(binop->tok.text, "^") ? ECTX_BINARY_LHS_EXPONENT : ECTX_BINARY_LHS;
            r->lhs = format_expr_internal(ctx, e->lhs, c, shape);
        }
        if (contains_comments(LF_N_EXPR, e->rhs)) {
            r->rhs = hang_binop_expression(ctx, e->rhs, binop, shape, lhs_range, ec);
        } else {
            r->rhs = format_expr_internal(ctx, e->rhs, ECTX_UNARY_OR_BINARY, shape);
        }
    }
    r->tok = new_binop;
    return r;
}

static const LfExpr *format_hanging_expr_r(const LfCtx *ctx, const LfExpr *e, LfShape shape, ECtx ec,
                                           const LhsRange *lhs_range) {
    lf_spend_work(ctx);
    const LfRange expression_range = lf_range(LF_N_EXPR, e);
    switch (e->kind) {
    case LF_EK_PAREN: {
        const LfShape lhs_shape = lhs_range->has ? required_shape(lhs_range, shape, expression_range) : shape;
        const bool keep = ec == ECTX_PREFIX;
        const bool use_inner = check_excess_parentheses(e->rhs, ec);
        if (use_inner && !keep) {
            LfTokens lead, trail;
            contained_span_comments(ctx, &e->contained, shape, &lead, &trail);
            return upd_trail(ctx, LF_N_EXPR,
                             upd_lead(ctx, LF_N_EXPR, format_hanging_expr_r(ctx, e->rhs, lhs_shape, ec, lhs_range),
                                      ft_append(lead)),
                             ft_append(trail));
        }
        LfSpan contained = format_contained_span(ctx, &e->contained, lhs_shape);
        const LfExpr *formatted = format_expression(ctx, e->rhs, shape_add(lhs_shape, 1));
        const size_t str_len = lf_len(LF_N_EXPR, formatted, false, false);
        if (!contains_comments(LF_N_EXPR, e->rhs) && !shape_over(shape_add(lhs_shape, 2 + str_len))) {
            LfExpr *r = new_expr(ctx);
            r->kind = LF_EK_PAREN;
            r->contained = contained;
            r->rhs = formatted;
            return r;
        }
        const LfShape expression_shape = shape_inc_additional(shape_reset(lhs_shape));
        toks_push(ctx, &contained.open.trailing, newline_tok());
        toks_push(ctx, &contained.open.trailing, indent_trivia(ctx, expression_shape));
        toks_push(ctx, &contained.close.leading, newline_tok());
        toks_push(ctx, &contained.close.leading, indent_trivia(ctx, lhs_shape));
        LfExpr *r = new_expr(ctx);
        r->kind = LF_EK_PAREN;
        r->contained = contained;
        r->rhs = format_hanging_expr_r(ctx, e->rhs, expression_shape, ECTX_STANDARD, &kNoLhsRange);
        return r;
    }
    case LF_EK_UNARY: {
        LfExpr *r = new_expr(ctx);
        r->kind = LF_EK_UNARY;
        r->tok = format_unop(ctx, &e->tok, shape);
        const LfShape sh = shape_add(shape, lf_len(LF_N_TOKREF, &r->tok, true, false));
        r->rhs = format_hanging_expr_r(ctx, e->rhs, sh, ECTX_UNARY_OR_BINARY, lhs_range);
        return r;
    }
    case LF_EK_BINARY: {
        const LfExpr *lhs = hang_binop_expression(ctx, e->lhs, &e->tok, shape, lhs_range, ECTX_UNARY_OR_BINARY);
        const LfShape current_shape =
            shape_add(shape_take_last(shape, lf_node_lines(ctx, LF_N_EXPR, lhs, false, false)), 1);
        LfTokenRef new_binop = format_binop(ctx, &e->tok, current_shape);
        const LfShape singleline_shape =
            shape_add(shape_add(current_shape, lf_len(LF_N_TOKREF, &e->tok, true, true)), 1);
        const LfExpr *new_rhs =
            hang_binop_expression(ctx, e->rhs, &e->tok, singleline_shape, &kNoLhsRange, ECTX_STANDARD);
        if ((did_hang_expression(lhs) && binop_precedence_level(lhs) >= prec(&e->tok)) ||
            (did_hang_expression(new_rhs) && binop_precedence_level(new_rhs) >= prec(&e->tok)) ||
            token_contains_comments(&e->tok) || has_trailing_comments(LF_N_EXPR, lhs, LF_CS_ALL) ||
            shape_over(shape_add(shape_take_last(shape, lf_node_lines(ctx, LF_N_EXPR, lhs, false, false)),
                                 lf_len(LF_N_TOKREF, &e->tok, false, false) + lf_len(LF_N_EXPR, e->rhs, false, false)))) {
            const LfShape hanging_shape =
                shape_add(shape_add(shape_reset(shape), lf_len(LF_N_TOKREF, &e->tok, true, true)), 1);
            new_binop = hang_binop(ctx, &e->tok, shape, e->rhs);
            new_rhs = upd_lead(ctx, LF_N_EXPR,
                               hang_binop_expression(ctx, e->rhs, &e->tok, hanging_shape, &kNoLhsRange, ECTX_STANDARD),
                               ft_replace(kNoToks));
        }
        LfExpr *r = new_expr(ctx);
        r->kind = LF_EK_BINARY;
        r->lhs = lhs;
        r->tok = new_binop;
        r->rhs = new_rhs;
        return r;
    }
    default: {
        const LfShape value_shape = lhs_range->has ? required_shape(lhs_range, shape, expression_range) : shape;
        return format_expr_internal(ctx, e, ec, value_shape);
    }
    }
}

const LfExpr *format_expression(const LfCtx *ctx, const LfExpr *e, LfShape shape) {
    return format_expr_internal(ctx, e, ECTX_STANDARD, shape);
}

const LfExpr *hang_expression(const LfCtx *ctx, const LfExpr *e, LfShape shape, size_t hang_level) {
    const size_t original = shape.indent.additional;
    if (hang_level != LF_NO_HANG) shape = shape_with_indent(shape, shape_add_indent_level(shape, hang_level).indent);
    LhsRange lhs_range = kNoLhsRange;
    if (hang_level != LF_NO_HANG) lhs_range = leftmost_range_find(e, original);
    return format_hanging_expr_r(ctx, e, shape, ECTX_STANDARD, &lhs_range);
}

const LfExpr *hang_expression_trailing_newline(const LfCtx *ctx, const LfExpr *e, LfShape shape, size_t hang_level) {
    return upd_trail(ctx, LF_N_EXPR, hang_expression(ctx, e, shape, hang_level), ft_append(one(ctx, newline_tok())));
}

const LfVar *format_var(const LfCtx *ctx, const LfVar *v, LfShape shape) {
    LfVar *r = lf_new(ctx, sizeof *r);
    r->is_name = v->is_name;
    if (v->is_name) {
        r->name = format_token_ref(ctx, &v->name, shape);
    } else {
        r->expr = format_function_call(ctx, v->expr, shape);
    }
    return r;
}

// ---- functions.rs -------------------------------------------------------------------

static const LfAnonFn *format_anonymous_function(const LfCtx *ctx, const LfAnonFn *f, LfShape shape) {
    LfAnonFn *r = lf_new(ctx, sizeof *r);
    r->function_token = fmt_symbol(ctx, &f->function_token, "function", shape);
    toks_push(ctx, &r->function_token.trailing, empty_ws(ctx));
    r->body = format_function_body(ctx, f->body, shape_add(shape, 8));
    return r;
}

static LfFunctionArgs args_with_lead(const LfCtx *ctx, LfFunctionArgs a) {
    return *(const LfFunctionArgs *)upd_lead(ctx, LF_N_ARGS, &a, ft_append(one(ctx, empty_ws(ctx))));
}

static LfSuffix format_call(const LfCtx *ctx, const LfSuffix *s, LfShape shape, NextNode next) {
    LfSuffix r;
    memset(&r, 0, sizeof r);
    r.kind = s->kind;
    if (s->kind == LF_SUFFIX_ANON) {
        r.args = args_with_lead(ctx, format_function_args(ctx, &s->args, shape, next));
        return r;
    }
    LfTokenRef colon, name;
    process_dot_name(ctx, &s->colon, &s->method_name, shape, &colon, &name);
    const LfShape sh =
        shape_add(shape, lf_len(LF_N_TOKREF, &colon, false, false) + lf_len(LF_N_TOKREF, &name, false, false));
    r.colon = colon;
    r.method_name = name;
    r.args = args_with_lead(ctx, format_function_args(ctx, &s->args, sh, next));
    return r;
}

static LfSuffix format_suffix(const LfCtx *ctx, const LfSuffix *s, LfShape shape, NextNode next) {
    if (lf_suffix_is_call(s)) return format_call(ctx, s, shape, next);
    LfSuffix r;
    memset(&r, 0, sizeof r);
    r.kind = LF_SUFFIX_INDEX;
    r.index = format_index(ctx, &s->index, shape);
    return r;
}

static bool is_complex_arg(const LfCtx *ctx, const LfExpr *e) {
    const StrView s = lf_scratch_print(ctx, LF_N_EXPR, e, false, false);
    size_t a = 0, b = s.len;
    while (a < b && isspace((unsigned char)s.ptr[a])) a++;
    while (b > a && isspace((unsigned char)s.ptr[b - 1])) b--;
    return memchr(s.ptr + a, '\n', b - a) != NULL;
}

static bool function_trivia_contains_comments(const LfToken *t) {
    return t->type == LF_TT_SINGLE_LINE_COMMENT || (t->type == LF_TT_MULTI_LINE_COMMENT && lf_lines(t->text).count > 1);
}

static bool any_function_trivia_comment(LfTokens v) {
    for (size_t i = 0; i < v.len; i++)
        if (function_trivia_contains_comments(&v.items[i])) return true;
    return false;
}

static bool function_args_contains_comments(const LfSpan *parens, const LfList *args) {
    if (has_trailing_comments(LF_N_TOKREF, &parens->open, LF_CS_SINGLE) ||
        has_leading_comments(LF_N_TOKREF, &parens->close, LF_CS_SINGLE))
        return true;
    for (size_t i = 0; i < args->len; i++) {
        const LfPair *pr = &args->pairs[i];
        if (any_function_trivia_comment(lead_trivia(LF_N_EXPR, pr->value))) return true;
        if (any_function_trivia_comment(trail_trivia(LF_N_EXPR, pr->value))) return true;
        if (pr->has_punct) {
            if (any_function_trivia_comment(pr->punct.leading)) return true;
            if (any_function_trivia_comment(pr->punct.trailing)) return true;
        }
    }
    return false;
}

static bool should_collapse_function_body(const LfFunctionBody *b) {
    bool require_multiline = false;
    for (size_t i = 0; i < b->parens.close.trailing.len; i++)
        require_multiline = require_multiline || lf_token_is_comment(&b->parens.close.trailing.items[i]);
    for (size_t i = 0; i < b->end_token.leading.len; i++)
        require_multiline = require_multiline || lf_token_is_comment(&b->end_token.leading.items[i]);
    require_multiline = require_multiline || contains_comments(LF_N_BLOCK, &b->block);
    return !require_multiline && is_block_empty(&b->block);
}

typedef enum ArgState { ARG_NONE, ARG_SEEN_MULTILINE, ARG_SEEN_NON_MULTILINE_AFTER_MULTILINE } ArgState;

static bool function_args_multiline_heuristic(const LfCtx *ctx, const LfList *args, LfShape shape) {
    if (args->len == 0) return false;
    if (shape.simple_heuristics) return false;
    LfShape singleline = shape_add(shape, 1);
    ArgState state = ARG_NONE;
    for (size_t i = 0; i < args->len; i++) {
        const LfPair *pr = &args->pairs[i];
        const LfExpr *argument = format_expression(ctx, pr->value, shape_infinite(shape_simple(shape)));
        if (argument->kind == LF_EK_FUNCTION) {
            const bool expanded = !should_collapse_function_body(argument->func->body);
            if (expanded) {
                if (state == ARG_SEEN_NON_MULTILINE_AFTER_MULTILINE) return true;
                if (state == ARG_NONE) state = ARG_SEEN_MULTILINE;
                singleline = shape_take_first(singleline, lf_node_lines(ctx, LF_N_EXPR, argument, false, false));
                if (shape_over(singleline)) return true;
                singleline = shape_add(shape_reset(singleline), 3);
            } else {
                singleline = shape_add(singleline, lf_len(LF_N_EXPR, argument, false, false));
            }
        } else if (argument->kind == LF_EK_TABLE) {
            bool expanded = false;
            const LfTokens ot = argument->table->braces.open.trailing;
            for (size_t k = 0; k < ot.len; k++) expanded = expanded || trivia_is_newline(&ot.items[k]);
            if (expanded) {
                if (state == ARG_SEEN_NON_MULTILINE_AFTER_MULTILINE) return true;
                singleline = shape_take_first(singleline, lf_node_lines(ctx, LF_N_TABLE, argument->table, false, false));
                if (shape_over(singleline)) return true;
                if (state == ARG_NONE) state = ARG_SEEN_MULTILINE;
                singleline = shape_add(shape_reset(singleline), 1);
            } else {
                singleline = shape_add(singleline, lf_len(LF_N_EXPR, argument, false, false));
            }
        } else {
            if (state == ARG_SEEN_MULTILINE) state = ARG_SEEN_NON_MULTILINE_AFTER_MULTILINE;
            if (argument->kind != LF_EK_PAREN && argument->kind != LF_EK_UNARY && argument->kind != LF_EK_BINARY) {
                if (is_complex_arg(ctx, argument) && args->len > 1) return true;
            }
            const LfLines ls = lf_node_lines(ctx, LF_N_EXPR, argument, false, false);
            if (shape_over(shape_take_first(singleline, ls))) return true;
            singleline = shape_take_last(singleline, ls);
        }
        if (shape_over(singleline)) return true;
        if (pr->has_punct) {
            size_t extra = 0;
            for (size_t k = 0; k < pr->punct.trailing.len; k++)
                if (lf_token_is_comment(&pr->punct.trailing.items[k]))
                    extra += lf_token_text_len(&pr->punct.trailing.items[k]);
            singleline = shape_add(singleline, 2 + extra);
        }
    }
    return shape_over(shape_add(singleline, 1));
}

static const LfExpr *format_argument_multiline(const LfCtx *ctx, const LfExpr *arg, LfShape shape) {
    const LfExpr *inf = format_expression(ctx, arg, shape_infinite(shape));
    if (expr_has_inline_comments(arg) || shape_over(shape_add(shape, lf_len(LF_N_EXPR, inf, true, true)))) {
        if (can_hang_expression(arg)) return hang_expression(ctx, arg, shape, 1);
        return format_expression(ctx, arg, shape);
    }
    return inf;
}

static const void *fmt_argument_multiline_fn(const LfCtx *ctx, const void *v, LfShape s) {
    return format_argument_multiline(ctx, v, s);
}
static const void *fmt_expr_fn(const LfCtx *ctx, const void *v, LfShape s) { return format_expression(ctx, v, s); }

static LfFunctionArgs wrap_in_parens(const LfCtx *ctx, const LfExpr *e, LfShape shape) {
    const LfExpr *ne = format_expression(ctx, e, shape_add(shape, 1));
    LfTokens comments;
    const LfExpr *stripped = take_trailing_comments(ctx, LF_N_EXPR, ne, &comments);
    LfFunctionArgs r;
    memset(&r, 0, sizeof r);
    r.kind = LF_ARGS_PARENS;
    r.parens.open = lf_sym(ctx, "(");
    r.parens.close = lf_sym(ctx, ")");
    toks_append(ctx, &r.parens.close.trailing, comments);
    list_push(ctx, &r.args, stripped, NULL);
    return r;
}

static LfFunctionArgs format_function_args(const LfCtx *ctx, const LfFunctionArgs *a, LfShape shape, NextNode next) {
    (void)next;
    if (a->kind == LF_ARGS_STRING) {
        LfExpr *e = new_expr(ctx);
        e->kind = LF_EK_STRING;
        e->tok = a->str;
        return wrap_in_parens(ctx, e, shape);
    }
    if (a->kind == LF_ARGS_TABLE) {
        LfExpr *e = new_expr(ctx);
        e->kind = LF_EK_TABLE;
        e->table = a->table;
        return wrap_in_parens(ctx, e, shape);
    }
    const LfList *args = &a->args;
    const bool force = function_args_contains_comments(&a->parens, args);
    const bool multiline = force || function_args_multiline_heuristic(ctx, args, shape);
    const bool hug = multiline && !force && args->len == 1 && ((const LfExpr *)args->pairs[0].value)->kind == LF_EK_TABLE;
    LfFunctionArgs r;
    memset(&r, 0, sizeof r);
    r.kind = LF_ARGS_PARENS;
    if (multiline && !hug) {
        format_contained_punctuated_multiline(ctx, &a->parens, args, LF_N_EXPR, fmt_argument_multiline_fn, shape,
                                              &r.parens, &r.args);
        return r;
    }
    const size_t inc = hug ? 2 : 1;
    LfTokenRef open = format_token_ref(ctx, &a->parens.open, shape);
    if (has_trailing_comments(LF_N_TOKREF, &open, LF_CS_ALL) && args->len) toks_push(ctx, &open.trailing, lf_spaces(ctx, 1));
    const LfTokenRef close = format_token_ref(ctx, &a->parens.close, shape);
    LfList out = format_punctuated(ctx, args, LF_N_EXPR, shape_add(shape, inc), fmt_expr_fn);
    for (size_t i = 0; i < out.len; i++) {
        const LfTokenRef *t = lf_first_tok(LF_N_EXPR, out.pairs[i].value);
        if (t) {
            size_t k = 0;
            while (k < t->leading.len && trivia_is_whitespace(&t->leading.items[k])) k++;
            LfTokens rest = {t->leading.len - k ? t->leading.items + k : NULL, t->leading.len - k};
            out.pairs[i].value = upd_lead(ctx, LF_N_EXPR, out.pairs[i].value, ft_replace(rest));
        }
    }
    r.parens.open = open;
    r.parens.close = close;
    r.args = out;
    return r;
}

static LfTokenRef format_parameter(const LfCtx *ctx, const LfTokenRef *p, LfShape shape) {
    if (lf_token_is_symbol(&p->tok, "...")) return fmt_symbol(ctx, p, "...", shape);
    return format_token_ref(ctx, p, shape);
}

static const void *fmt_parameter_fn(const LfCtx *ctx, const void *v, LfShape s) {
    LfTokenRef *r = lf_new(ctx, sizeof *r);
    *r = format_parameter(ctx, v, s);
    return r;
}

static LfList format_singleline_parameters(const LfCtx *ctx, const LfFunctionBody *b, LfShape shape) {
    LfList out = {NULL, 0, 0};
    for (size_t i = 0; i < b->params.len; i++) {
        const LfPair *pr = &b->params.pairs[i];
        LfTokenRef *p = lf_new(ctx, sizeof *p);
        *p = format_parameter(ctx, pr->value, shape);
        if (pr->has_punct) {
            const LfTokenRef punct = fmt_symbol(ctx, &pr->punct, ", ", shape);
            list_push(ctx, &out, p, &punct);
        } else {
            list_push(ctx, &out, p, NULL);
        }
    }
    return out;
}

static bool should_parameters_format_multiline(const LfCtx *ctx, const LfFunctionBody *b, LfShape shape,
                                               bool should_collapse) {
    if (b->params.len == 0) return false;
    const LfList params = format_singleline_parameters(ctx, b, shape);
    size_t len = lf_len(LF_N_LIST_TOKREF, &params, false, false) + 2;
    if (should_collapse) len += 4;
    return shape_over(shape_add(shape, len));
}

static bool should_inline_prefix(const LfCtx *ctx, const LfPrefix *p) {
    const StrView s = lf_scratch_print(ctx, LF_N_PREFIX, p, true, true);
    return (s.len && isupper((unsigned char)s.ptr[0])) || s.len <= ctx->cfg.indent_width;
}

static bool suffix_contains_comments(const LfSuffix *s) {
    if (s->kind == LF_SUFFIX_INDEX && s->index.is_dot)
        return has_trailing_comments(LF_N_TOKREF, &s->index.dot, LF_CS_ALL) ||
               has_leading_comments(LF_N_TOKREF, &s->index.name, LF_CS_ALL);
    if (s->kind == LF_SUFFIX_METHOD) return has_trailing_comments(LF_N_TOKREF, &s->colon, LF_CS_SINGLE);
    return false;
}

const LfFunctionBody *format_function_body(const LfCtx *ctx, const LfFunctionBody *b, LfShape shape) {
    const bool should_collapse = should_collapse_function_body(b);
    bool contains = false;
    for (size_t i = 0; i < b->params.len; i++) {
        const LfPair *pr = &b->params.pairs[i];
        contains = contains || (pr->has_punct && token_contains_comments(&pr->punct)) ||
                   token_contains_comments(pr->value);
    }
    const bool multiline_params = contains || should_parameters_format_multiline(ctx, b, shape, should_collapse);
    const bool singleline_function = !multiline_params && should_collapse;
    LfFunctionBody *r = lf_new(ctx, sizeof *r);
    if (multiline_params) {
        format_contained_punctuated_multiline(ctx, &b->parens, &b->params, LF_N_TOKREF, fmt_parameter_fn, shape,
                                              &r->parens, &r->params);
    } else {
        r->parens = format_contained_span(ctx, &b->parens, shape);
        r->params = format_singleline_parameters(ctx, b, shape);
    }
    if (!singleline_function) r->block = format_block(ctx, &b->block, shape_inc_block(shape_reset(shape)));
    toks_push(ctx, &r->parens.close.trailing, singleline_function ? lf_spaces(ctx, 1) : newline_tok());
    r->end_token = format_end_token(ctx, &b->end_token, LF_END_INDENT_COMMENTS, shape);
    if (!singleline_function) toks_push(ctx, &r->end_token.leading, indent_trivia(ctx, shape));
    return r;
}

static bool is_call_like(const LfFunctionCall *c, size_t i) {
    const LfSuffix *s = &c->suffixes[i];
    return s->kind == LF_SUFFIX_METHOD ||
           (s->kind == LF_SUFFIX_INDEX && i + 1 < c->nsuffixes && c->suffixes[i + 1].kind == LF_SUFFIX_ANON);
}

const LfFunctionCall *format_function_call(const LfCtx *ctx, const LfFunctionCall *c, LfShape shape) {
    const LfPrefix formatted_prefix = format_prefix(ctx, &c->prefix, shape);
    bool must_hang = has_trailing_comments(LF_N_PREFIX, &c->prefix, LF_CS_SINGLE);
    if (!must_hang) {
        for (size_t i = 0; i < c->nsuffixes; i++) {
            const LfSuffix *s = &c->suffixes[i];
            must_hang = has_leading_comments(LF_N_SUFFIX, s, LF_CS_ALL) || suffix_contains_comments(s) ||
                        (i + 1 < c->nsuffixes && has_trailing_comments(LF_N_SUFFIX, s, LF_CS_ALL));
            if (must_hang) break;
        }
    }
    bool keep_first_call_inlined = false;
    bool should_hang = false;
    {
        int call_count = 0;
        for (size_t i = 0; i < c->nsuffixes; i++) {
            if (is_call_like(c, i)) {
                call_count++;
                if (call_count > 1) break;
            }
        }
        if (call_count > 1) {
            LfFunctionCall prelim;
            prelim.prefix = formatted_prefix;
            prelim.nsuffixes = c->nsuffixes;
            prelim.suffixes = arena_alloc(lf_arena(ctx), xmul(c->nsuffixes, sizeof(LfSuffix)));
            for (size_t i = 0; i < c->nsuffixes; i++)
                prelim.suffixes[i] = format_suffix(ctx, &c->suffixes[i], shape, NEXT_NONE);
            keep_first_call_inlined =
                should_inline_prefix(ctx, &c->prefix) &&
                !test_over_budget(ctx,
                                  shape_take_last(shape, lf_node_lines(ctx, LF_N_PREFIX, &formatted_prefix, true, false)),
                                  LF_N_SUFFIX, &prelim.suffixes[0]);
            if (shape_over(shape_take_first(shape, lf_node_lines(ctx, LF_N_CALL, &prelim, true, true)))) {
                should_hang = true;
            } else {
                size_t idx_or_method = 0;
                for (size_t i = 0; i < c->nsuffixes; i++)
                    if (c->suffixes[i].kind == LF_SUFFIX_INDEX || c->suffixes[i].kind == LF_SUFFIX_METHOD) idx_or_method++;
                if (keep_first_call_inlined && idx_or_method == 2) {
                    should_hang = false;
                } else {
                    bool contains_newline = false;
                    for (size_t idx = 0; idx < prelim.nsuffixes; idx++) {
                        bool remaining_call = false;
                        for (size_t k = idx + 1; k < prelim.nsuffixes; k++)
                            remaining_call = remaining_call || lf_suffix_is_call(&prelim.suffixes[k]);
                        if (remaining_call && lf_suffix_is_call(&prelim.suffixes[idx])) {
                            const StrView sv = lf_scratch_print(ctx, LF_N_SUFFIX, &prelim.suffixes[idx], true, true);
                            if (sv_find_char(sv, '\n', 0) != SV_NPOS) {
                                contains_newline = true;
                                break;
                            }
                        }
                    }
                    should_hang = contains_newline;
                }
            }
        }
    }
    LfShape sh = shape_take_last(shape, lf_node_lines(ctx, LF_N_PREFIX, &formatted_prefix, true, false));
    LfFunctionCall *out = lf_new(ctx, sizeof *out);
    out->prefix = formatted_prefix;
    out->suffixes = c->nsuffixes ? arena_alloc(lf_arena(ctx), xmul(c->nsuffixes, sizeof(LfSuffix))) : NULL;
    bool previous_was_index = true;
    for (size_t idx = 0; idx < c->nsuffixes; idx++) {
        const LfSuffix *s = &c->suffixes[idx];
        const bool will_hang =
            must_hang || (should_hang && is_call_like(c, idx) && !(keep_first_call_inlined && idx == 0));
        LfShape current = sh;
        if (will_hang || (should_hang && previous_was_index && s->kind == LF_SUFFIX_ANON &&
                          !(keep_first_call_inlined && idx == 1))) {
            sh = shape_reset(sh);
            current = shape_inc_additional(sh);
        }
        const bool ambiguous = idx + 1 < c->nsuffixes && (c->suffixes[idx + 1].kind == LF_SUFFIX_INDEX ||
                                                          c->suffixes[idx + 1].kind == LF_SUFFIX_METHOD);
        LfSuffix f = format_suffix(ctx, s, current, ambiguous ? NEXT_OBSCURE : NEXT_NONE);
        if (will_hang && !(previous_was_index && f.kind == LF_SUFFIX_ANON))
            f = *(const LfSuffix *)prepend_newline_indent(ctx, LF_N_SUFFIX, &f, current);
        previous_was_index = f.kind == LF_SUFFIX_INDEX;
        sh = shape_take_last(sh, lf_node_lines(ctx, LF_N_SUFFIX, &f, false, false));
        out->suffixes[out->nsuffixes++] = f;
    }
    return out;
}

// ---- table.rs -----------------------------------------------------------------------

typedef enum TableType { TABLE_MULTI_LINE, TABLE_SINGLE_LINE, TABLE_EMPTY } TableType;

static const LfExpr *format_field_expression_value(const LfCtx *ctx, const LfExpr *e, LfShape shape) {
    const LfFT trailing = ft_replace(trailing_comments_search(ctx, LF_N_EXPR, e, LF_CS_MULTILINE));
    if (can_hang_expression(e)) {
        if (expr_has_inline_comments(e)) return upd_trail(ctx, LF_N_EXPR, hang_expression(ctx, e, shape, 1), trailing);
        const LfExpr *single = upd_trail(ctx, LF_N_EXPR, format_expression(ctx, e, shape), trailing);
        const LfExpr *hanging = upd_trail(ctx, LF_N_EXPR, hang_expression(ctx, e, shape, 1), trailing);
        if (test_over_budget(ctx, shape, LF_N_EXPR, single) ||
            lf_node_lines(ctx, LF_N_EXPR, hanging, false, false).count <
                lf_node_lines(ctx, LF_N_EXPR, single, false, false).count)
            return hanging;
        return single;
    }
    return upd_trail(ctx, LF_N_EXPR, format_expression(ctx, e, shape), trailing);
}

// handle_field_key_equals_comments: the key's new leading trivia, and a plain ` = `.
static LfTokens field_key_equals_comments(const LfCtx *ctx, LfTokens key_leading, LfTokens key_trailing,
                                          const LfTokenRef *equal, LfShape shape, LfTokenRef *eq_out) {
    LfTokBuf out = {NULL, 0, 0};
    tb_append(ctx, &out, key_leading);
    const LfTokens *parts[3] = {&key_trailing, &equal->leading, &equal->trailing};
    for (size_t p = 0; p < 3; p++)
        for (size_t i = 0; i < parts[p]->len; i++)
            if (lf_token_is_comment(&parts[p]->items[i])) {
                tb_push(ctx, &out, indent_trivia(ctx, shape));
                tb_push(ctx, &out, parts[p]->items[i]);
                tb_push(ctx, &out, newline_tok());
            }
    LfTokenRef eq = lf_sym(ctx, "=");
    eq.leading = one(ctx, lf_spaces(ctx, 1));
    eq.trailing = one(ctx, lf_spaces(ctx, 1));
    *eq_out = eq;
    return tb_done(&out);
}

static const LfField *format_field(const LfCtx *ctx, const LfField *field, TableType tt, LfShape shape,
                                   LfTokens *trailing_out) {
    if (should_format_node_skip(ctx, lead_trivia(LF_N_FIELD, field))) {
        *trailing_out = kNoToks;
        return field;
    }
    const LfFT leading =
        tt == TABLE_MULTI_LINE ? ft_append(toks1(ctx, indent_trivia(ctx, shape))) : ft_no_change();
    LfField *r = lf_new(ctx, sizeof *r);
    r->kind = field->kind;
    LfTokens trailing_trivia = kNoToks;
    switch (field->kind) {
    case LF_FIELD_EXPR_KEY: {
        trailing_trivia = trailing_comments_search(ctx, LF_N_EXPR, field->value, LF_CS_SINGLE);
        LfSpan brackets = format_contained_span(ctx, &field->brackets, shape);
        const bool space_brackets = is_brackets_string(field->key);
        const LfExpr *key;
        if (space_brackets) {
            key = upd_trail(ctx, LF_N_EXPR,
                            upd_lead(ctx, LF_N_EXPR, format_expression(ctx, field->key, shape_add(shape, 2)),
                                     ft_append(one(ctx, lf_spaces(ctx, 1)))),
                            ft_append(one(ctx, lf_spaces(ctx, 1))));
        } else {
            key = format_expression(ctx, field->key, shape_add(shape, 1));
        }
        LfTokenRef equal;
        const LfTokens klead =
            field_key_equals_comments(ctx, brackets.open.leading, brackets.close.trailing, &field->equal, shape, &equal);
        brackets.open.leading = klead;
        brackets.close.trailing = kNoToks;
        apply_ft(ctx, &brackets.open.leading, leading);
        const LfExpr *value;
        if (has_leading_comments(LF_N_EXPR, field->value, LF_CS_SINGLE)) {
            LfTokenRef eq;
            const LfExpr *v;
            hang_at_equals_due_to_comments(ctx, &equal, field->value, shape, &eq, &v);
            equal = eq;
            value = upd_trail(ctx, LF_N_EXPR, v,
                              ft_replace(trailing_comments_search(ctx, LF_N_EXPR, field->value, LF_CS_MULTILINE)));
        } else {
            const LfShape sh = shape_add(shape_take_last(shape, lf_node_lines(ctx, LF_N_EXPR, key, false, false)),
                                         2 + 3 + (space_brackets ? 2 : 0));
            value = format_field_expression_value(ctx, field->value, sh);
        }
        r->brackets = brackets;
        r->key = key;
        r->equal = equal;
        r->value = value;
        break;
    }
    case LF_FIELD_NAME_KEY: {
        trailing_trivia = trailing_comments_search(ctx, LF_N_EXPR, field->value, LF_CS_SINGLE);
        LfTokenRef key = format_token_ref(ctx, &field->name, shape);
        LfTokenRef equal;
        const LfTokens klead = field_key_equals_comments(ctx, key.leading, key.trailing, &field->equal, shape, &equal);
        key.leading = klead;
        key.trailing = kNoToks;
        apply_ft(ctx, &key.leading, leading);
        const LfExpr *value;
        if (has_leading_comments(LF_N_EXPR, field->value, LF_CS_SINGLE)) {
            LfTokenRef eq;
            const LfExpr *v;
            hang_at_equals_due_to_comments(ctx, &equal, field->value, shape, &eq, &v);
            equal = eq;
            value = upd_trail(ctx, LF_N_EXPR, v,
                              ft_replace(trailing_comments_search(ctx, LF_N_EXPR, field->value, LF_CS_MULTILINE)));
        } else {
            const LfShape sh = shape_add(shape, lf_len(LF_N_TOKREF, &key, true, true) + 3);
            value = format_field_expression_value(ctx, field->value, sh);
        }
        r->name = key;
        r->equal = equal;
        r->value = value;
        break;
    }
    case LF_FIELD_NO_KEY: {
        trailing_trivia = trailing_comments_search(ctx, LF_N_EXPR, field->value, LF_CS_SINGLE);
        if (tt == TABLE_MULTI_LINE) {
            r->value = upd_lead(ctx, LF_N_EXPR, format_field_expression_value(ctx, field->value, shape), leading);
        } else {
            r->value = format_expression(ctx, field->value, shape);
        }
        break;
    }
    }
    *trailing_out = trailing_trivia;
    return r;
}

static LfSpan create_table_braces(const LfCtx *ctx, const LfTokenRef *open, const LfTokenRef *close, TableType tt,
                                  LfShape shape) {
    LfSpan r;
    memset(&r, 0, sizeof r);
    switch (tt) {
    case TABLE_MULTI_LINE:
        r.open = fmt_symbol(ctx, open, "{", shape);
        toks_push(ctx, &r.open.trailing, newline_tok());
        r.close = format_end_token(ctx, close, LF_END_INDENT_COMMENTS, shape);
        toks_push(ctx, &r.close.leading, indent_trivia(ctx, shape));
        return r;
    case TABLE_SINGLE_LINE:
        r.open = fmt_symbol(ctx, open, "{ ", shape);
        r.close = fmt_symbol(ctx, close, " }", shape);
        return r;
    case TABLE_EMPTY: {
        r.open = fmt_symbol(ctx, open, "{", shape);
        r.close = fmt_symbol(ctx, close, "}", shape);
        LfTokBuf a = {NULL, 0, 0}, b = {NULL, 0, 0};
        for (size_t i = 0; i < r.open.trailing.len; i++)
            if (!trivia_is_newline(&r.open.trailing.items[i])) tb_push(ctx, &a, r.open.trailing.items[i]);
        for (size_t i = 0; i < r.close.leading.len; i++)
            if (!trivia_is_newline(&r.close.leading.items[i])) tb_push(ctx, &b, r.close.leading.items[i]);
        r.open.trailing = tb_done(&a);
        r.close.leading = tb_done(&b);
        return r;
    }
    }
    return r;
}

static bool expression_is_multiline_function(const LfExpr *e) {
    return e->kind == LF_EK_FUNCTION && !should_collapse_function_body(e->func->body);
}

static bool table_fields_contain_comments(const LfTable *t) {
    for (size_t i = 0; i < t->fields.len; i++) {
        const LfPair *pr = &t->fields.pairs[i];
        if (contains_comments(LF_N_FIELD, pr->value)) return true;
        if (pr->has_punct && token_contains_comments(&pr->punct)) return true;
    }
    return false;
}

static bool should_expand(const LfTable *t) {
    bool comments = false;
    for (size_t i = 0; i < t->braces.open.trailing.len; i++)
        comments = comments || lf_token_is_comment(&t->braces.open.trailing.items[i]);
    for (size_t i = 0; i < t->braces.close.leading.len; i++)
        comments = comments || lf_token_is_comment(&t->braces.close.leading.items[i]);
    if (comments || table_fields_contain_comments(t)) return true;
    for (size_t i = 0; i < t->fields.len; i++) {
        const LfField *f = t->fields.pairs[i].value;
        if (f->kind == LF_FIELD_EXPR_KEY &&
            (expression_is_multiline_function(f->key) || expression_is_multiline_function(f->value)))
            return true;
        if (f->kind != LF_FIELD_EXPR_KEY && expression_is_multiline_function(f->value)) return true;
    }
    return false;
}

const LfTable *format_table_constructor(const LfCtx *ctx_in, const LfTable *t, LfShape shape) {
    const LfTokenRef *open = &t->braces.open;
    const LfTokenRef *close = &t->braces.close;
    TableType tt;
    if (t->fields.len) {
        bool nl = false;
        for (size_t i = 0; i < open->trailing.len; i++) nl = nl || trivia_is_newline(&open->trailing.items[i]);
        if (nl) {
            tt = TABLE_MULTI_LINE;
        } else {
            const size_t r0 = open->leading.len ? open->leading.items[open->leading.len - 1].end : open->tok.end;
            const size_t r1 = close->tok.start;
            const LfPair *last = &t->fields.pairs[t->fields.len - 1];
            bool a = false, b = false;
            for (size_t i = 0; i < open->trailing.len; i++) a = a || trivia_is_whitespace(&open->trailing.items[i]);
            if (last->has_punct) {
                for (size_t i = 0; i < last->punct.trailing.len; i++)
                    b = b || trivia_is_whitespace(&last->punct.trailing.items[i]);
            } else {
                const LfTokens tr = trail_trivia(LF_N_FIELD, last->value);
                for (size_t i = 0; i < tr.len; i++) b = b || trivia_is_whitespace(&tr.items[i]);
            }
            const size_t additional = (a && b) ? 0 : (a || b) ? 1 : 2;
            const LfShape singleline = shape_add(shape_add(shape_add(shape, r1 - r0), additional), 1);
            tt = shape_over(singleline) ? TABLE_MULTI_LINE : (should_expand(t) ? TABLE_MULTI_LINE : TABLE_SINGLE_LINE);
        }
    } else {
        tt = should_expand(t) ? TABLE_MULTI_LINE : TABLE_EMPTY;
    }
    LfTable *r = lf_new(ctx_in, sizeof *r);
    r->braces = create_table_braces(ctx_in, open, close, tt, shape);
    if (tt == TABLE_EMPTY) return r;
    if (tt == TABLE_SINGLE_LINE) {
        LfShape sh = shape_add(shape, 2);
        for (size_t i = 0; i < t->fields.len; i++) {
            const LfPair *pr = &t->fields.pairs[i];
            LfTokens trailing;
            const LfField *f = format_field(ctx_in, pr->value, tt, sh, &trailing);
            if (i + 1 < t->fields.len) {
                sh = shape_add(sh, lf_len(LF_N_FIELD, f, false, false) + 2);
                const LfTokenRef punct = pr->has_punct ? fmt_symbol(ctx_in, &pr->punct, ", ", sh) : lf_sym(ctx_in, ", ");
                list_push(ctx_in, &r->fields, f, &punct);
            } else {
                list_push(ctx_in, &r->fields, f, NULL);
            }
        }
        return r;
    }
    LfShape sh = shape_inc_additional(shape_reset(shape));
    LfCtx ctx = *ctx_in;
    for (size_t i = 0; i < t->fields.len; i++) {
        const LfPair *pr = &t->fields.pairs[i];
        ctx = check_toggle_formatting(&ctx, lead_trivia(LF_N_FIELD, pr->value));
        sh = shape_add(shape_reset(sh), 1);
        LfTokens trailing;
        const LfField *f = format_field(&ctx, pr->value, tt, sh, &trailing);
        bool all_ws = true;
        for (size_t k = 0; k < trailing.len; k++) all_ws = all_ws && trivia_is_whitespace(&trailing.items[k]);
        LfTokBuf tr = {NULL, 0, 0};
        if (!all_ws) {
            for (size_t k = 0; k < trailing.len; k++) {
                if (trivia_is_whitespace(&trailing.items[k])) continue;
                const LfFormattedToken ft = format_token(&ctx, &trailing.items[k], LF_FTT_TRAILING, sh);
                tb_append(&ctx, &tr, trivia_to_vec(&ctx, &ft));
            }
        }
        tb_push(&ctx, &tr, newline_tok());
        LfTokenRef sym = pr->has_punct ? fmt_symbol(&ctx, &pr->punct, ",", sh) : lf_sym(&ctx, ",");
        toks_append(&ctx, &sym.trailing, tb_done(&tr));
        list_push(&ctx, &r->fields, f, &sym);
    }
    return r;
}
