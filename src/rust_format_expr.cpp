// rust_format_expr.cpp -- rustfmt's expr.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_comment_scan.h"
#include "rust_format_expr_core.h"

#include <algorithm>

namespace rustfmt {

// `let x = e?;` for RewriteResult / Expected<T>.
#define EXPR_TRY(var, e)                                  \
    auto var##_res_ = (e);                                \
    if (!var##_res_) return Err(var##_res_.error());      \
    auto var = std::move(*var##_res_)
// `let s = shape.offset_left(n, span)?;` for the optional<Shape> forms.
#define EXPR_SHAPE(var, e, width_, span_)                                  \
    std::optional<Shape> var##_opt_ = (e);                                 \
    if (!var##_opt_) return Err(RewriteError::exceeds((width_), (span_))); \
    Shape var = *var##_opt_

namespace {

static_assert(static_cast<int>(RhsTactics::Default) == RUST_FORMAT_RHS_DEFAULT);
static_assert(static_cast<int>(RhsTactics::ForceNextLineWithoutIndent) == RUST_FORMAT_RHS_FORCE_NEXT);
static_assert(static_cast<int>(RhsTactics::AllowOverflow) == RUST_FORMAT_RHS_ALLOW_OVERFLOW);

StrView expr_text(std::string_view text) { return sv_make(text.data(), text.size()); }

RustFormatShape expr_layout(Shape shape) {
    return {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
}

Shape expr_shape(RustFormatShape layout) {
    return {layout.width, Indent(layout.indent.block, layout.indent.alignment), layout.offset};
}

void append_expr_text(void* data, StrView text) {
    static_cast<std::string*>(data)->append(text.ptr ? text.ptr : "", text.len);
}

std::string render_block(std::string_view prefix, std::string_view label, StrView body, bool spaced) {
    std::string result;
    rust_format_expr_emit_block(expr_text(prefix), expr_text(label), body, spaced,
                               append_expr_text, &result);
    return result;
}

RustFormatExprInfo expr_info(const void* expression) {
    const auto& expr = *static_cast<const rust::Expr*>(expression);
    const void* rhs = expr.kind == rust::ExprKind::Repeat ? expr.anon_const.value : expr.rhs;
    bool short_path = expr.kind == rust::ExprKind::Path && !expr.qself && expr.path->segments.size() <= 1;
    bool ends_in_dot = expr.kind == rust::ExprKind::Lit && expr.lit.kind == rust::LitKind::Float &&
                       rust_format_float_ends_in_dot(expr_text(expr.lit.symbol), expr_text(expr.lit.suffix));
    return {static_cast<RustAstExprKind>(expr.kind), expr.lhs, rhs, short_path, !expr.attrs.empty(), ends_in_dot};
}

const rust::Label* label_of(const rust::Expr* e) { return e->has_label ? &e->label : nullptr; }

std::vector<OverflowableItem> items_of(const std::vector<rust::Expr*>& exprs) {
    std::vector<OverflowableItem> v;
    v.reserve(exprs.size());
    for (const rust::Expr* e : exprs) v.push_back(RwNode::of(e));
    return v;
}

static_assert(static_cast<int>(rust::BorrowKind::Ref) == RUST_FORMAT_BORROW_REF);
static_assert(static_cast<int>(rust::BorrowKind::Raw) == RUST_FORMAT_BORROW_RAW);
static_assert(static_cast<int>(rust::BorrowKind::Pin) == RUST_FORMAT_BORROW_PIN);
static_assert(static_cast<int>(rust::GenBlockKind::Async) == RUST_FORMAT_GEN_ASYNC);
static_assert(static_cast<int>(rust::GenBlockKind::Gen) == RUST_FORMAT_GEN_GEN);
static_assert(static_cast<int>(rust::GenBlockKind::AsyncGen) == RUST_FORMAT_GEN_ASYNC_GEN);

}  // namespace

// Forward declarations of file-local functions.
static Opt rewrite_empty_block(const RewriteContext& ctx, const rust::Block* block, const rust::AttrVec* attrs,
                               const rust::Label* label, std::string_view prefix, Shape shape);
static RewriteResult block_prefix(const RewriteContext& ctx, const rust::Block* block, Shape shape);
static RewriteResult rewrite_single_line_block(const RewriteContext& ctx, std::string_view prefix,
                                               const rust::Block* block, const rust::AttrVec* attrs,
                                               const rust::Label* label, Shape shape);
static RewriteResult rewrite_block(const rust::Block* block, const rust::AttrVec* attrs, const rust::Label* label,
                                   const RewriteContext& ctx, Shape shape);
static RewriteResult rewrite_block_inner(const rust::Block* block, const rust::AttrVec* attrs,
                                         const rust::Label* label, bool allow_single_line,
                                         const RewriteContext& ctx, Shape shape);
static std::string rewrite_label(const RewriteContext& ctx, const rust::Label* opt_label);
static Opt extract_comment(Span span, const RewriteContext& ctx, Shape shape);
static bool block_has_statements(const rust::Block* block);
static std::optional<SeparatorTactic> choose_separator_tactic(const RewriteContext& ctx, Span span,
                                                                bool singleton = false);
static RewriteResult rewrite_index(const rust::Expr* expr, const rust::Expr* index, const RewriteContext& ctx,
                                   Shape shape);
static RewriteResult rewrite_struct_lit(const RewriteContext& ctx, const rust::Expr* expr, Shape shape);
static RewriteResult rewrite_let(const RewriteContext& ctx, Shape shape, const rust::Pat* pat,
                                 const rust::Expr* expr);
static RewriteResult rewrite_assignment(const RewriteContext& ctx, const rust::Expr* lhs, const rust::Expr* rhs,
                                        const Span* op_span, Shape shape);
static RewriteResult rewrite_expr_addrof(const RewriteContext& ctx, rust::BorrowKind borrow_kind,
                                         rust::Mutability mutability, const rust::Expr* expr, Shape shape);

// ===========================================================================
// impl Rewrite for ast::Expr

RewriteResult rewrite_result(const RewriteContext& ctx, const rust::Expr* x, Shape shape) {
    return format_expr(x, ExprType::SubExpression, ctx, shape);
}

bool lit_ends_in_dot(const rust::Lit& lit, const RewriteContext& ctx) {
    (void)ctx;
    switch (lit.kind) {
    case rust::LitKind::Float: return float_lit_ends_in_dot(lit.symbol, lit.suffix);
    default: return false;
    }
}

// float_literal_trailing_zero = Preserve (the default); `suffix` empty = None.
bool float_lit_ends_in_dot(std::string_view symbol, std::string_view suffix) {
    // non-default config: float_literal_trailing_zero
    return rust_format_float_ends_in_dot(expr_text(symbol), expr_text(suffix));
}

// ---------------------------------------------------------------------------
// ControlFlow (internal)

namespace {

// Abstraction over control flow expressions
struct ControlFlow {
    const rust::Expr* cond = nullptr;
    const rust::Block* block = nullptr;
    const rust::Expr* else_block = nullptr;
    const rust::Label* label = nullptr;
    const rust::Pat* pat = nullptr;
    std::string_view keyword;
    std::string_view matcher;
    std::string_view connector;
    bool allow_single_line = false;
    // HACK: `true` if this is an `if` expression in an `else if`.
    bool nested_if = false;
    bool is_loop = false;
    Span span;

    static ControlFlow new_if(const rust::Expr* cond, const rust::Pat* pat, const rust::Block* block,
                              const rust::Expr* else_block, bool allow_single_line, bool nested_if, Span span);
    static ControlFlow new_loop(const rust::Block* block, const rust::Label* label, Span span);
    static ControlFlow new_while(const rust::Pat* pat, const rust::Expr* cond, const rust::Block* block,
                                 const rust::Label* label, Span span);
    static ControlFlow new_for(const rust::Pat* pat, const rust::Expr* cond, const rust::Block* block,
                               const rust::Label* label, Span span, rust::ForLoopKind kind);

    Opt rewrite_single_line(std::string_view pat_expr_str, const RewriteContext& ctx, size_t width) const;
    RewriteResult rewrite_pat_expr(const RewriteContext& ctx, const rust::Expr* expr, Shape shape,
                                   size_t offset) const;
    Expected<std::pair<std::string, size_t>> rewrite_cond(const RewriteContext& ctx, Shape shape,
                                                          std::string_view alt_block_sep) const;
    RewriteResult rewrite_result(const RewriteContext& ctx, Shape shape) const;
};

std::pair<const rust::Pat*, const rust::Expr*> extract_pats_and_cond(const rust::Expr* expr) {
    if (expr->kind == rust::ExprKind::Let) return {expr->pat, expr->lhs};
    return {nullptr, expr};
}

// FIXME: Refactor this.
std::optional<ControlFlow> to_control_flow(const rust::Expr* expr, ExprType expr_type) {
    switch (expr->kind) {
    case rust::ExprKind::If: {
        auto [pat, cond] = extract_pats_and_cond(expr->lhs);
        return ControlFlow::new_if(cond, pat, expr->block, expr->rhs, expr_type == ExprType::SubExpression, false,
                                   expr->span);
    }
    case rust::ExprKind::ForLoop:
        return ControlFlow::new_for(expr->pat, expr->lhs, expr->block, label_of(expr), expr->span, expr->for_kind);
    case rust::ExprKind::Loop: return ControlFlow::new_loop(expr->block, label_of(expr), expr->span);
    case rust::ExprKind::While: {
        auto [pat, cond] = extract_pats_and_cond(expr->lhs);
        return ControlFlow::new_while(pat, cond, expr->block, label_of(expr), expr->span);
    }
    default: return std::nullopt;
    }
}

std::string_view choose_matcher(const rust::Pat* pat) { return pat ? "let" : ""; }

ControlFlow ControlFlow::new_if(const rust::Expr* cond, const rust::Pat* pat, const rust::Block* block,
                                const rust::Expr* else_block, bool allow_single_line, bool nested_if, Span span) {
    ControlFlow cf;
    cf.cond = cond;
    cf.block = block;
    cf.else_block = else_block;
    cf.label = nullptr;
    cf.pat = pat;
    cf.keyword = "if";
    cf.matcher = choose_matcher(pat);
    cf.connector = " =";
    cf.allow_single_line = allow_single_line;
    cf.nested_if = nested_if;
    cf.is_loop = false;
    cf.span = span;
    return cf;
}

ControlFlow ControlFlow::new_loop(const rust::Block* block, const rust::Label* label, Span span) {
    ControlFlow cf;
    cf.cond = nullptr;
    cf.block = block;
    cf.else_block = nullptr;
    cf.label = label;
    cf.pat = nullptr;
    cf.keyword = "loop";
    cf.matcher = "";
    cf.connector = "";
    cf.allow_single_line = false;
    cf.nested_if = false;
    cf.is_loop = true;
    cf.span = span;
    return cf;
}

ControlFlow ControlFlow::new_while(const rust::Pat* pat, const rust::Expr* cond, const rust::Block* block,
                                   const rust::Label* label, Span span) {
    ControlFlow cf;
    cf.cond = cond;
    cf.block = block;
    cf.else_block = nullptr;
    cf.label = label;
    cf.pat = pat;
    cf.keyword = "while";
    cf.matcher = choose_matcher(pat);
    cf.connector = " =";
    cf.allow_single_line = false;
    cf.nested_if = false;
    cf.is_loop = true;
    cf.span = span;
    return cf;
}

ControlFlow ControlFlow::new_for(const rust::Pat* pat, const rust::Expr* cond, const rust::Block* block,
                                 const rust::Label* label, Span span, rust::ForLoopKind kind) {
    ControlFlow cf;
    cf.cond = cond;
    cf.block = block;
    cf.else_block = nullptr;
    cf.label = label;
    cf.pat = pat;
    cf.keyword = kind == rust::ForLoopKind::For ? "for" : "for await";
    cf.matcher = "";
    cf.connector = " in";
    cf.allow_single_line = false;
    cf.nested_if = false;
    cf.is_loop = true;
    cf.span = span;
    return cf;
}

Opt ControlFlow::rewrite_single_line(std::string_view pat_expr_str, const RewriteContext& ctx, size_t width) const {
    if (!allow_single_line) panic("assertion failed: self.allow_single_line");
    if (!else_block || else_block->kind != rust::ExprKind::Block) return std::nullopt;
    std::optional<StmtW> if_expr = StmtW::from_simple_block(ctx, block, nullptr);
    std::optional<StmtW> else_expr = StmtW::from_simple_block(ctx, else_block->block, nullptr);
    if (!if_expr || !else_expr) return std::nullopt;

    struct Branches {
        const RewriteContext& ctx;
        const StmtW& then_stmt;
        const StmtW& else_stmt;
        std::string then_text;
        std::string else_text;
        std::string output;
    };
    Branches branches{ctx, *if_expr, *else_expr, {}, {}, {}};
    bool ok = rust_format_expr_compact_if(
        expr_text(keyword), expr_text(pat_expr_str), width,
        [](void* data, bool else_branch, size_t budget, StrView* out) {
            auto& state = *static_cast<Branches*>(data);
            const StmtW& stmt = else_branch ? state.else_stmt : state.then_stmt;
            RewriteResult result = rustfmt::rewrite_result(state.ctx, stmt, Shape::legacy(budget, Indent::empty()));
            if (!result) return false;
            std::string& text = else_branch ? state.else_text : state.then_text;
            text = std::move(*result);
            *out = expr_text(text);
            return true;
        },
        [](void* data, StrView text) { append_expr_text(&static_cast<Branches*>(data)->output, text); }, &branches);
    if (!ok) return std::nullopt;
    return std::move(branches.output);
}

RewriteResult ControlFlow::rewrite_pat_expr(const RewriteContext& ctx, const rust::Expr* expr, Shape shape,
                                            size_t offset) const {
    RustFormatShape layout = expr_layout(shape);
    if (!rust_format_expr_condition_shape(&layout, offset, 0))
        return Err(RewriteError::exceeds(shape.width, expr->span));
    Shape cond_shape = expr_shape(layout);
    if (pat) {
        std::string matcher_s = matcher.empty() ? std::string(matcher) : std::string(matcher) + " ";
        if (!rust_format_expr_condition_shape(&layout, matcher_s.size(), connector.size()))
            return Err(RewriteError::exceeds(cond_shape.width, pat->span));
        EXPR_TRY(pat_string, rustfmt::rewrite_result(ctx, pat, expr_shape(layout)));
        uint32_t comments_lo = ctx.snippet_provider->span_after(span.with_lo(pat->span.hi), trim(connector));
        Span comments_span = mk_sp(comments_lo, expr->span.lo);
        return rewrite_assign_rhs_with_comments(ctx, matcher_s + pat_string + std::string(connector),
                                                RwNode::of(expr), cond_shape, RhsAssignKind::of_expr(expr),
                                                RhsTactics::Default, comments_span, true);
    }

    RewriteResult expr_rw = rustfmt::rewrite_result(ctx, expr, cond_shape);
    // The expression may (partially) fit on the current line.
    // We do not allow splitting between `if` and condition.
    if (keyword == "if" || expr_rw.ok()) return expr_rw;

    // The expression won't fit on the current line, jump to next.
    Shape nested_shape = expr_shape(rust_format_expr_condition_retry(expr_layout(shape), ctx.config->max_width(),
                                                                     ctx.config->tab_spaces()));
    std::string nested_indent_str = nested_shape.indent.to_string_with_newline(*ctx.config);
    EXPR_TRY(r, rustfmt::rewrite_result(ctx, expr, nested_shape));
    return nested_indent_str + r;
}

Expected<std::pair<std::string, size_t>> ControlFlow::rewrite_cond(const RewriteContext& ctx, Shape shape,
                                                                   std::string_view alt_block_sep) const {
    RustFormatShape layout = expr_layout(shape);
    if (!rust_format_expr_control_header(&layout, ctx.config->max_width(), nested_if))
        return RewriteError::exceeds(layout.width, span);
    Shape constr_shape = expr_shape(layout);

    std::string label_string = rewrite_label(ctx, label);
    // 1 = space after keyword.
    size_t offset = keyword.size() + label_string.size() + 1;

    std::string pat_expr_string;
    if (cond) {
        RewriteResult r = rewrite_pat_expr(ctx, cond, constr_shape, offset);
        if (!r) return r.error();
        pat_expr_string = std::move(*r);
    }

    bool force_newline_brace = rust_format_expr_break_before_brace(
        expr_text(pat_expr_string), ctx.config->max_width(), shape.used_width(), constr_shape.used_width(), offset);

    // Try to format if-else on single line.
    if (allow_single_line && ctx.config->single_line_if_else_max_width() > 0) {
        Opt trial = rewrite_single_line(pat_expr_string, ctx, shape.width);

        if (trial) {
            if (trial->size() <= ctx.config->single_line_if_else_max_width()) {
                return std::make_pair(std::move(*trial), size_t(0));
            }
        }
    }

    Span cond_span = cond ? cond->span : mk_sp(block->span.lo, block->span.lo);

    // `for event in event`
    // Do not include label in the span.
    uint32_t lo = label ? label->ident.span.hi : span.lo;
    uint32_t between_hi;
    if (!pat) {
        between_hi = cond_span.lo;
    } else if (matcher.empty()) {
        between_hi = pat->span.lo;
    } else {
        between_hi = ctx.snippet_provider->span_before(span, trim(matcher));
    }
    Span between_kwd_cond = mk_sp(ctx.snippet_provider->span_after(mk_sp(lo, span.hi), trim(keyword)), between_hi);

    Opt between_kwd_cond_comment = extract_comment(between_kwd_cond, ctx, shape);

    Opt after_cond_comment = extract_comment(mk_sp(cond_span.hi, block->span.lo), ctx, shape);

    std::string result;
    size_t used_width = rust_format_expr_emit_condition(
        expr_text(label_string), expr_text(keyword), expr_text(pat_expr_string),
        between_kwd_cond_comment ? expr_text(*between_kwd_cond_comment) : StrView{},
        after_cond_comment ? expr_text(*after_cond_comment) : StrView{}, expr_text(alt_block_sep),
        cond != nullptr, force_newline_brace, append_expr_text, &result);
    return std::make_pair(std::move(result), used_width);
}

// impl Rewrite for ControlFlow
RewriteResult ControlFlow::rewrite_result(const RewriteContext& ctx, Shape shape) const {
    std::string alt_block_sep = shape.indent.to_string_with_newline(*ctx.config);
    Expected<std::pair<std::string, size_t>> cond_r = rewrite_cond(ctx, shape, alt_block_sep);
    if (!cond_r) return Err(cond_r.error());
    struct ControlBody {
        const ControlFlow& flow;
        const RewriteContext& ctx;
        std::string body;
        std::string alternative;
        std::string keyword;
        std::string output;
        RewriteError error;
    };
    ControlBody control{*this, ctx, {}, {}, {}, {}, {}};
    static constexpr RustFormatControlBodyOps ops{
        [](void* data, RustFormatShape layout, StrView* out) {
            auto& state = *static_cast<ControlBody*>(data);
            Shape inner = expr_shape(layout);
            bool old_if = state.ctx.is_if_else_block_;
            bool old_loop = state.ctx.is_loop_block_;
            state.ctx.is_if_else_block_ = state.flow.else_block != nullptr;
            state.ctx.is_loop_block_ = state.flow.is_loop;
            RewriteResult result = rewrite_block_with_visitor(state.ctx, "", state.flow.block,
                                                              nullptr, nullptr, inner, true);
            state.ctx.is_loop_block_ = old_loop;
            state.ctx.is_if_else_block_ = old_if;
            if (!result) {
                state.error = result.error();
                return false;
            }
            state.body = std::move(*result);
            *out = expr_text(state.body);
            return true;
        },
        [](void* data, RustFormatShape layout, StrView* out) {
            auto& state = *static_cast<ControlBody*>(data);
            Shape inner = expr_shape(layout);
            const auto* branch = state.flow.else_block;
            RewriteResult result(std::string{});
            if (branch->kind == rust::ExprKind::If) {
                auto [pats, cond2] = extract_pats_and_cond(branch->lhs);
                result = ControlFlow::new_if(cond2, pats, branch->block, branch->rhs, false, true,
                                             mk_sp(branch->span.lo, state.flow.span.hi)).rewrite_result(state.ctx, inner);
            } else {
                result = format_expr(branch, ExprType::Statement, state.ctx, inner);
            }
            if (!result) {
                state.error = result.error();
                return false;
            }
            state.alternative = std::move(*result);
            *out = expr_text(state.alternative);
            return true;
        },
        [](void* data, RustFormatShape layout) {
            auto& state = *static_cast<ControlBody*>(data);
            Shape inner = expr_shape(layout);
            const auto* branch = state.flow.else_block;
            state.keyword = rewrite_else_kw_with_comments(false, branch->kind != rust::ExprKind::If, state.ctx,
                                                            state.flow.block->span.between(branch->span), inner);
            return expr_text(state.keyword);
        },
        [](void* data, StrView text) { append_expr_text(&static_cast<ControlBody*>(data)->output, text); },
    };
    RustFormatShape layout = expr_layout(shape);
    if (!rust_format_expr_control_body(expr_text(cond_r->first), cond_r->second, layout, ctx.config->max_width(),
                                        nested_if, else_block != nullptr,
                                        else_block && else_block->kind == rust::ExprKind::If, &ops, &control))
        return Err(control.error);
    return std::move(control.output);
}

}  // namespace

// ---------------------------------------------------------------------------
// format_expr

static RewriteResult rewrite_prefixed_block(const RewriteContext& ctx, const rust::Expr* expr,
                                            std::string_view prefix, RustFormatBlockPrefix kind, Shape shape) {
    struct PrefixedBlock {
        const RewriteContext& ctx;
        const rust::Expr& expr;
        std::string body;
        std::string output;
        RewriteError error;
    };
    PrefixedBlock adapter{ctx, *expr, {}, {}, {}};
    bool ok = rust_format_expr_prefixed_block(
        expr_text(prefix), kind, expr_layout(shape),
        [](void* data, StrView text, RustFormatShape layout, bool compact, StrView* out) {
            auto& state = *static_cast<PrefixedBlock*>(data);
            Shape inner = expr_shape(layout);
            RewriteResult result = compact
                ? rewrite_single_line_block(state.ctx, {text.ptr, text.len}, state.expr.block,
                                            &state.expr.attrs, nullptr, inner)
                : rewrite_block(state.expr.block, &state.expr.attrs, nullptr, state.ctx, inner);
            if (!result) {
                state.error = result.error();
                return false;
            }
            state.body = std::move(*result);
            *out = expr_text(state.body);
            return true;
        },
        [](void* data, StrView text) { append_expr_text(&static_cast<PrefixedBlock*>(data)->output, text); },
        &adapter);
    if (!ok) return Err(adapter.error);
    return std::move(adapter.output);
}

struct ExprRewrite {
    const rust::Expr* expr;
    ExprType expr_type;
    const RewriteContext& ctx;
    Shape shape;

    RewriteResult Array() const {
        return rewrite_array("", items_of(expr->exprs), expr->span, ctx, shape,
                             choose_separator_tactic(ctx, expr->span), std::nullopt);
    }

    RewriteResult Lit() const {
        RewriteResult rw = rewrite_literal(ctx, expr->lit, expr->span, shape);
        if (rw) return rw;
        if (expr->lit.kind == rust::LitKind::StrRaw) {
            StrView text = rust_format_expr_raw_literal(expr_text(ctx.snippet(expr->span)));
            return std::string(text.ptr ? text.ptr : "", text.len);
        }
        return Err(RewriteError::unknown());
    }

    RewriteResult Call() const {
        const rust::Expr* callee = expr->lhs;
        Span inner_span = mk_sp(callee->span.hi, expr->span.hi);
        EXPR_TRY(callee_str, rustfmt::rewrite_result(ctx, callee, shape));
        return rewrite_call(ctx, callee_str, expr->exprs, inner_span, shape);
    }

    RewriteResult Move() const {
        Span inner_span = mk_sp(expr->kw_span.hi, expr->span.hi);
        std::vector<rust::Expr*> args{expr->lhs};
        return rewrite_call(ctx, "move", args, inner_span, shape);
    }

    RewriteResult Paren() const {
        return rewrite_paren(ctx, expr->lhs, shape, expr->span);
    }

    RewriteResult Binary() const {
        // FIXME: format comments between operands and operator
        RewriteResult rw = rewrite_all_pairs(expr, shape, ctx);
        if (rw) return rw;
        std::string infix = " " + std::string(ctx.snippet(expr->op_span)) + " ";
        // binop_separator = Front
        return rewrite_pair(RwNode::of(expr->lhs), RwNode::of(expr->rhs), PairParts::infix_(infix), ctx, shape,
                            SeparatorPlace::Front);
    }

    RewriteResult Unary() const {
        // rewrite_unary_op: for some reason, an UnOp is not spanned like BinOp!
        return rewrite_unary_prefix(ctx, rust_format_unary_operator(static_cast<RustAstUnOp>(expr->unop)), RwNode::of(expr->lhs), shape);
    }

    RewriteResult Struct() const {
        return rewrite_struct_lit(ctx, expr, shape);
    }

    RewriteResult Tup() const {
        return rewrite_tuple(ctx, items_of(expr->exprs), expr->span, shape, expr->exprs.size() == 1);
    }

    RewriteResult Let() const {
        return rewrite_let(ctx, shape, expr->pat, expr->lhs);
    }

    RewriteResult Control() const {
        std::optional<ControlFlow> cf = to_control_flow(expr, expr_type);
        if (!cf) return Err(RewriteError::unknown());
        return cf->rewrite_result(ctx, shape);
    }

    RewriteResult ConstBlock() const {
        struct ConstOperand {
            const ExprRewrite& rewrite;
            const rust::Expr* value;
            std::string body;
            std::string output;
            RewriteError error;
        };
        const rust::Expr* value = expr->anon_const.value;
        ConstOperand operand{*this, value, {}, {}, {}};
        static constexpr RustFormatConstBlockOps ops{
            [](void* data, bool preserve_inner_attrs, StrView* out) {
                auto& state = *static_cast<ConstOperand*>(data);
                const auto& rw = state.rewrite;
                // The const node owns the inner attributes of its block.
                RewriteResult result = preserve_inner_attrs
                    ? rewrite_block(state.value->block, &rw.expr->attrs, label_of(state.value), rw.ctx, rw.shape)
                    : rustfmt::rewrite_result(rw.ctx, &rw.expr->anon_const, rw.shape);
                if (!result) {
                    state.error = result.error();
                    return false;
                }
                state.body = std::move(*result);
                *out = expr_text(state.body);
                return true;
            },
            [](void* data, StrView text) { append_expr_text(&static_cast<ConstOperand*>(data)->output, text); },
        };
        if (!rust_format_expr_const_block(value && value->kind == rust::ExprKind::Block, &ops, &operand))
            return Err(operand.error);
        return std::move(operand.output);
    }

    RewriteResult Block() const {
        struct BlockOperand {
            const ExprRewrite& rewrite;
            const rust::Block* block;
            const rust::Label* label;
            RewriteResult result;
        };
        BlockOperand operand{*this, expr->block, label_of(expr), Err(RewriteError::unknown())};
        static constexpr RustFormatBlockExprOps ops{
            [](void* data) {
                auto& state = *static_cast<BlockOperand*>(data);
                const auto& rw = state.rewrite;
                state.result = rewrite_block(state.block, &rw.expr->attrs, state.label, rw.ctx, rw.shape);
                return state.result.ok();
            },
            [](void* data) {
                auto& state = *static_cast<BlockOperand*>(data);
                const auto& rw = state.rewrite;
                Opt result = rewrite_empty_block(rw.ctx, state.block, &rw.expr->attrs, state.label, "", rw.shape);
                if (!result) return false;
                state.result = std::move(*result);
                return true;
            },
            [](void* data) {
                auto& state = *static_cast<BlockOperand*>(data);
                const auto& rw = state.rewrite;
                RewriteResult prefix = block_prefix(rw.ctx, state.block, rw.shape);
                if (!prefix) {
                    state.result = std::move(prefix);
                    return false;
                }
                state.result = rewrite_block_with_visitor(rw.ctx, *prefix, state.block, &rw.expr->attrs,
                                                          state.label, rw.shape, true);
                return state.result.ok();
            },
        };
        rust_format_expr_block(expr_type == ExprType::Statement, is_unsafe_block(operand.block), &ops, &operand);
        return std::move(operand.result);
    }

    RewriteResult Match() const {
        return rewrite_match(ctx, expr->lhs, expr->arms, shape, expr->span, expr->attrs, expr->match_kind);
    }

    RewriteResult Path() const {
        return rewrite_path(ctx, PathContext::Expr, expr->qself, expr->path, shape);
    }

    RewriteResult Assign() const {
        return rewrite_assignment(ctx, expr->lhs, expr->rhs, nullptr, shape);
    }

    RewriteResult AssignOp() const {
        return rewrite_assignment(ctx, expr->lhs, expr->rhs, &expr->op_span, shape);
    }

    RewriteResult jump(std::string_view label, const rust::Expr* operand) const {
        std::string prefix;
        rust_format_expr_jump_prefix(static_cast<RustAstExprKind>(expr->kind), expr_text(label), operand != nullptr,
                                     append_expr_text, &prefix);
        if (!operand) return prefix;
        return rewrite_unary_prefix(ctx, prefix, RwNode::of(operand), shape);
    }

    std::string_view jump_label() const {
        // Use source spelling to preserve the raw identifier prefix.
        return expr->has_label ? ctx.snippet(expr->label.ident.span) : std::string_view{};
    }

    RewriteResult Continue() const { return jump(jump_label(), nullptr); }

    RewriteResult Break() const { return jump(jump_label(), expr->lhs); }

    RewriteResult Yield() const {
        if (expr->yield_kind == rust::YieldKind::Postfix) return rewrite_chain(expr, ctx, shape);
        return jump({}, expr->lhs);
    }

    RewriteResult Closure() const {
        return rewrite_closure(expr->closure, expr->span, ctx, shape);
    }

    RewriteResult Chain() const {
        return rewrite_chain(expr, ctx, shape);
    }

    RewriteResult MacCall() const {
        RewriteResult rw = rewrite_macro(expr->mac, ctx, shape, MacroPosition::Expression, expr->span);
        if (rw) return rw;
        return max_width_error(wrap_str(std::string(ctx.snippet(expr->span)), ctx.config->max_width(), shape),
                               shape.width, expr->span);
    }

    RewriteResult Ret() const { return jump({}, expr->lhs); }

    RewriteResult Become() const { return jump({}, expr->lhs); }

    RewriteResult Yeet() const { return jump({}, expr->lhs); }

    RewriteResult AddrOf() const {
        return rewrite_expr_addrof(ctx, expr->borrow, expr->mutbl, expr->lhs, shape);
    }

    RewriteResult Cast() const {
        return rewrite_pair(RwNode::of(expr->lhs), RwNode::of(expr->ty), PairParts::infix_(" as "), ctx, shape,
                            SeparatorPlace::Front);
    }

    RewriteResult Index() const {
        return rewrite_index(expr->lhs, expr->rhs, ctx, shape);
    }

    RewriteResult Repeat() const {
        return rewrite_pair(RwNode::of(expr->lhs), RwNode::of(expr->anon_const.value), PairParts{"[", "; ", "]"},
                            ctx, shape, SeparatorPlace::Back);
    }

    RewriteResult Range() const {
        const rust::Expr* lhs = expr->lhs;
        const rust::Expr* rhs = expr->rhs;
        std::string_view separator = rust_format_expr_range_separator(
            lhs, rhs, expr->limits != rust::RangeLimits::HalfOpen, expr_info);
        if (lhs && rhs)
            return rewrite_pair(RwNode::of(lhs), RwNode::of(rhs), PairParts::infix_(separator), ctx, shape,
                                SeparatorPlace::Front);
        if (rhs) return rewrite_unary_prefix(ctx, separator, RwNode::of(rhs), shape);
        if (lhs) return rewrite_unary_suffix(ctx, separator, RwNode::of(lhs), shape);
        return std::string(separator);
    }

    RewriteResult InlineAsm() const {
        return std::string(ctx.snippet(expr->span));
    }

    RewriteResult TryBlock() const {
        if (!expr->ty) return rewrite_prefixed_block(ctx, expr, "try ", RUST_FORMAT_PREFIX_TRY, shape);
        RustFormatShape layout = expr_layout(shape);
        if (!rust_format_expr_typed_try_shape(&layout)) return Err(RewriteError::exceeds(shape.width, expr->span));
        EXPR_TRY(ty_str, rustfmt::rewrite_result(ctx, expr->ty, expr_shape(layout)));
        StrView keyword = rust_format_expr_typed_try_keyword();
        std::string prefix = std::string(keyword.ptr, keyword.len) + ty_str + " ";
        return rewrite_prefixed_block(ctx, expr, prefix, RUST_FORMAT_PREFIX_TYPED_TRY, shape);
    }

    RewriteResult Gen() const {
        const char* mover = expr->capture == rust::CaptureBy::Value ? "move " : "";
        const char* keyword = rust_format_gen_keyword(static_cast<RustFormatGenKind>(expr->gen_kind));
        std::string prefix = std::string(keyword) + " " + mover;
        return rewrite_prefixed_block(ctx, expr, prefix, RUST_FORMAT_PREFIX_GENERATOR, shape);
    }

    RewriteResult Underscore() const {
        return std::string("_");
    }

    RewriteResult Unsupported() const {
        // These don't normally occur in the AST because macros aren't expanded. However,
        // rustfmt tries to parse macro arguments when formatting macros, so it's not totally
        // impossible for rustfmt to come across one of these nodes when formatting a file.
        // Also, rustfmt might get passed the output from `-Zunpretty=expanded`.
        return Err(RewriteError::unknown());
    }

    RewriteResult Invalid() const {
        return Err(RewriteError::unknown());
    }

};

static RewriteResult format_expr_kind(const rust::Expr* expr, ExprType expr_type, const RewriteContext& ctx,
                                      Shape shape) {
    static constexpr RewriteResult (ExprRewrite::*handlers[])() const = {
        &ExprRewrite::Array,
        &ExprRewrite::Lit,
        &ExprRewrite::Call,
        &ExprRewrite::Move,
        &ExprRewrite::Paren,
        &ExprRewrite::Binary,
        &ExprRewrite::Unary,
        &ExprRewrite::Struct,
        &ExprRewrite::Tup,
        &ExprRewrite::Let,
        &ExprRewrite::Control,
        &ExprRewrite::ConstBlock,
        &ExprRewrite::Block,
        &ExprRewrite::Match,
        &ExprRewrite::Path,
        &ExprRewrite::Assign,
        &ExprRewrite::AssignOp,
        &ExprRewrite::Continue,
        &ExprRewrite::Break,
        &ExprRewrite::Yield,
        &ExprRewrite::Closure,
        &ExprRewrite::Chain,
        &ExprRewrite::MacCall,
        &ExprRewrite::Ret,
        &ExprRewrite::Become,
        &ExprRewrite::Yeet,
        &ExprRewrite::AddrOf,
        &ExprRewrite::Cast,
        &ExprRewrite::Index,
        &ExprRewrite::Repeat,
        &ExprRewrite::Range,
        &ExprRewrite::InlineAsm,
        &ExprRewrite::TryBlock,
        &ExprRewrite::Gen,
        &ExprRewrite::Underscore,
        &ExprRewrite::Unsupported,
        &ExprRewrite::Invalid,
    };
    static_assert(sizeof(handlers) / sizeof(handlers[0]) == RUST_FORMAT_ROUTE_COUNT);
    ExprRewrite rewrite{expr, expr_type, ctx, shape};
    return (rewrite.*handlers[rust_format_expr_route(static_cast<RustAstExprKind>(expr->kind))])();
}

RewriteResult format_expr(const rust::Expr* expr, ExprType expr_type, const RewriteContext& ctx, Shape shape) {
    DepthGuard g(*ctx.state);
    struct Expression {
        const rust::Expr& node;
        ExprType type;
        const RewriteContext& ctx;
        std::string output;
        std::string attrs;
        uint32_t attrs_end;
        RewriteError error;

        bool store(RewriteResult result, std::string& target) {
            if (!result) {
                error = result.error();
                return false;
            }
            target = std::move(*result);
            return true;
        }
    };
    Expression expression{*expr, expr_type, ctx, {}, {}, expr->span.lo, {}};
    static constexpr RustFormatExpressionOps ops{
        [](void* data) {
            const auto& state = *static_cast<Expression*>(data);
            return contains_skip(state.ctx, state.node.attrs);
        },
        [](void* data) {
            const auto& state = *static_cast<Expression*>(data);
            return semicolon_for_expr(state.ctx, &state.node);
        },
        [](void* data) {
            auto& state = *static_cast<Expression*>(data);
            state.output = state.ctx.snippet(spanned(&state.node));
        },
        [](void* data, RustFormatShape layout) {
            auto& state = *static_cast<Expression*>(data);
            return state.store(format_expr_kind(&state.node, state.type, state.ctx, expr_shape(layout)), state.output);
        },
        [](void* data) {
            auto& state = *static_cast<Expression*>(data);
            state.output = recover_comment_removed(std::move(state.output), state.node.span, state.ctx);
        },
        [](void* data, RustFormatShape layout) {
            auto& state = *static_cast<Expression*>(data);
            rust::AttrVec attrs = outer_attributes(state.node.attrs);
            if (!attrs.empty()) state.attrs_end = attrs.back().span.hi;
            return state.store(rewrite_attrs(state.ctx, attrs, expr_shape(layout)), state.attrs);
        },
        [](void* data, RustFormatShape layout) {
            auto& state = *static_cast<Expression*>(data);
            Span gap = mk_sp(state.attrs_end, state.node.span.lo);
            return state.store(combine_strs_with_missing_comments(state.ctx, state.attrs, state.output,
                                                                   gap, expr_shape(layout), false), state.output);
        },
        [](void* data, size_t width) {
            auto& state = *static_cast<Expression*>(data);
            state.error = RewriteError::exceeds(width, state.node.span);
        },
    };
    if (!rust_format_expr_run(expr_layout(shape), expr_type == ExprType::Statement, &ops, &expression))
        return Err(expression.error);
    return std::move(expression.output);
}

RewriteResult rewrite_array(std::string_view name, const std::vector<OverflowableItem>& exprs, Span span,
                            const RewriteContext& ctx, Shape shape,
                            std::optional<SeparatorTactic> force_separator_tactic,
                            std::optional<Delimiter> delim_token) {
    return rewrite_with_square_brackets(ctx, name, exprs, shape, span, force_separator_tactic, delim_token);
}

static Opt rewrite_empty_block(const RewriteContext& ctx, const rust::Block* block, const rust::AttrVec* attrs,
                               const rust::Label* label, std::string_view prefix, Shape shape) {
    if (block_has_statements(block)) return std::nullopt;

    std::string label_str = rewrite_label(ctx, label);
    if (attrs && !inner_attributes(*attrs).empty()) return std::nullopt;

    bool has_comment = block_contains_comment(ctx, block);
    StrView comment{};
    switch (rust_format_expr_empty_block(expr_text(ctx.snippet(block->span)), shape.width, has_comment,
                                         !block->stmts.empty(), &comment)) {
    case RUST_FORMAT_BLOCK_EMPTY: return render_block(prefix, label_str, {}, false);
    case RUST_FORMAT_BLOCK_COMMENT: return render_block(prefix, label_str, comment, true);
    case RUST_FORMAT_BLOCK_MULTILINE: break;
    }

    return std::nullopt;
}

static RewriteResult block_prefix(const RewriteContext& ctx, const rust::Block* block, Shape shape) {
    if (block->rules != rust::BlockCheckMode::Unsafe) return std::string();
    std::string_view snippet = ctx.snippet(block->span);
    std::optional<size_t> open_pos = find_uncommented(snippet, "{");
    if (!open_pos) return Err(RewriteError::unknown());
    RustFormatShape layout{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    StrView comment{};
    std::string rewritten_comment;
    switch (rust_format_expr_unsafe_prefix(expr_text(snippet), *open_pos, &layout, &comment)) {
    case RUST_FORMAT_UNSAFE_BAD_OFFSET:
        panic("block_prefix: slice index starts at 6 but ends before it", block->span.lo);
    case RUST_FORMAT_UNSAFE_EXCEEDS: return Err(RewriteError::exceeds(shape.width, block->span));
    case RUST_FORMAT_UNSAFE_COMMENT: {
        Shape inner{layout.width, Indent(layout.indent.block, layout.indent.alignment), layout.offset};
        EXPR_TRY(text, rewrite_comment({comment.ptr, comment.len}, true, inner, *ctx.config));
        rewritten_comment = std::move(text);
        break;
    }
    case RUST_FORMAT_UNSAFE_PLAIN: break;
    }
    std::string result;
    rust_format_expr_emit_unsafe_prefix(expr_text(rewritten_comment), comment.len != 0, append_expr_text, &result);
    return result;
}

static RewriteResult rewrite_single_line_block(const RewriteContext& ctx, std::string_view prefix,
                                               const rust::Block* block, const rust::AttrVec* attrs,
                                               const rust::Label* label, Shape shape) {
    if (std::optional<StmtW> block_expr = StmtW::from_simple_block(ctx, block, attrs)) {
        RustFormatShape layout{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
        if (!rust_format_expr_single_block_shape(expr_text(prefix), &layout))
            return Err(RewriteError::exceeds(shape.width, spanned(*block_expr)));
        Shape expr_shape{layout.width, shape.indent, layout.offset};
        EXPR_TRY(expr_str, rustfmt::rewrite_result(ctx, *block_expr, expr_shape));
        std::string label_str = rewrite_label(ctx, label);
        if (rust_format_expr_single_block_fits(expr_text(prefix), expr_text(label_str), expr_text(expr_str),
                                               shape.width))
            return render_block(prefix, label_str, expr_text(expr_str), true);
    }
    return Err(RewriteError::unknown());
}

RewriteResult rewrite_block_with_visitor(const RewriteContext& ctx, std::string_view prefix, const rust::Block* block,
                                         const rust::AttrVec* attrs, const rust::Label* label, Shape shape,
                                         bool has_braces) {
    if (Opt rw_str = rewrite_empty_block(ctx, block, attrs, label, prefix, shape)) return std::move(*rw_str);

    FmtVisitor visitor = FmtVisitor::from_context(ctx);
    visitor.block_indent = shape.indent;
    visitor.is_if_else_block = ctx.is_if_else_block();
    visitor.is_loop_block = ctx.is_loop_block();
    if (block->rules == rust::BlockCheckMode::Unsafe || label != nullptr) {
        std::string_view snippet = ctx.snippet(block->span);
        std::optional<size_t> open_pos = find_uncommented(snippet, "{");
        if (!open_pos) return Err(RewriteError::unknown());
        visitor.last_pos = block->span.lo + static_cast<uint32_t>(*open_pos);
    } else {
        visitor.last_pos = block->span.lo;
    }

    std::optional<rust::AttrVec> inner_attrs;
    if (attrs) inner_attrs = inner_attributes(*attrs);
    std::string label_str = rewrite_label(ctx, label);
    visitor.visit_block(block, inner_attrs ? &*inner_attrs : nullptr, has_braces);
    // context.skipped_range.append(visitor.get_context().skipped_range)
    if (visitor.skipped_range && ctx.skipped_range && visitor.skipped_range != ctx.skipped_range) {
        ctx.skipped_range->insert(ctx.skipped_range->end(), visitor.skipped_range->begin(),
                                  visitor.skipped_range->end());
        visitor.skipped_range->clear();
    }
    return std::string(prefix) + label_str + visitor.buffer;
}

// impl Rewrite for ast::Block
RewriteResult rewrite_result(const RewriteContext& ctx, const rust::Block* x, Shape shape) {
    return rewrite_block(x, nullptr, nullptr, ctx, shape);
}

static RewriteResult rewrite_block(const rust::Block* block, const rust::AttrVec* attrs, const rust::Label* label,
                                   const RewriteContext& ctx, Shape shape) {
    return rewrite_block_inner(block, attrs, label, true, ctx, shape);
}

static RewriteResult rewrite_block_inner(const rust::Block* block, const rust::AttrVec* attrs,
                                         const rust::Label* label, bool allow_single_line,
                                         const RewriteContext& ctx, Shape shape) {
    EXPR_TRY(prefix, block_prefix(ctx, block, shape));

    // shape.width is used only for the single line case: either the empty block `{}`,
    // or an unsafe expression `unsafe { e }`.
    if (Opt rw_str = rewrite_empty_block(ctx, block, attrs, label, prefix, shape)) return std::move(*rw_str);

    EXPR_TRY(result_str, rewrite_block_with_visitor(ctx, prefix, block, attrs, label, shape, true));
    if (rust_format_expr_try_single_block(expr_text(result_str), allow_single_line)) {
        RewriteResult rw = rewrite_single_line_block(ctx, prefix, block, attrs, label, shape);
        if (rw) return rw;
    }
    return result_str;
}

/// Rewrite the divergent block of a `let-else` statement.
RewriteResult rewrite_let_else_block(const rust::Block* block, bool allow_single_line, const RewriteContext& ctx,
                                     Shape shape) {
    return rewrite_block_inner(block, nullptr, nullptr, allow_single_line, ctx, shape);
}

// Rewrite condition if the given expression has one.
Opt rewrite_cond(const RewriteContext& ctx, const rust::Expr* expr, Shape shape) {
    if (expr->kind == rust::ExprKind::Match && expr->match_kind == rust::MatchKind::Prefix) {
        // `match `cond` {`
        std::optional<Shape> cond_shape = shape.offset_left_opt(8);
        if (!cond_shape) return std::nullopt;
        return rustfmt::rewrite_result(ctx, expr->lhs, *cond_shape).opt();
    }
    std::optional<ControlFlow> control_flow = to_control_flow(expr, ExprType::SubExpression);
    if (!control_flow) return std::nullopt;
    std::string alt_block_sep = "\n" + shape.indent.block_only().to_string(*ctx.config);
    Expected<std::pair<std::string, size_t>> r = control_flow->rewrite_cond(ctx, shape, alt_block_sep);
    if (!r) return std::nullopt;
    return std::move(r->first);
}

/// Rewrite the `else` keyword with surrounding comments.
///
/// force_newline_else: whether or not to rewrite the `else` keyword on a newline.
/// is_last: true if this is an `else` and `false` if this is an `else if` block.
/// span: Span between the end of the last expression and the start of the else block,
///       which contains the `else` keyword
std::string rewrite_else_kw_with_comments(bool force_newline_else, bool is_last, const RewriteContext& ctx,
                                          Span span, Shape shape) {
    (void)is_last;
    uint32_t else_kw_lo = ctx.snippet_provider->span_before(span, "else");
    Span before_else_kw = mk_sp(span.lo, else_kw_lo);
    Opt before_else_kw_comment = extract_comment(before_else_kw, ctx, shape);

    uint32_t else_kw_hi = ctx.snippet_provider->span_after(span, "else");
    Span after_else_kw = mk_sp(else_kw_hi, span.hi);
    Opt after_else_kw_comment = extract_comment(after_else_kw, ctx, shape);

    std::string newline_sep = shape.indent.to_string_with_newline(*ctx.config);
    std::string result;
    rust_format_expr_emit_else(before_else_kw_comment ? expr_text(*before_else_kw_comment) : StrView{},
                               after_else_kw_comment ? expr_text(*after_else_kw_comment) : StrView{},
                               expr_text(newline_sep), force_newline_else, append_expr_text, &result);
    return result;
}

static std::string rewrite_label(const RewriteContext& ctx, const rust::Label* opt_label) {
    if (opt_label) return std::string(ctx.snippet(opt_label->ident.span)) + ": ";
    return std::string();
}

static Opt extract_comment(Span span, const RewriteContext& ctx, Shape shape) {
    RewriteResult r = rewrite_missing_comment(span, shape, ctx);
    if (r && !r->empty()) {
        std::string indent = shape.indent.to_string_with_newline(*ctx.config);
        return indent + *r + indent;
    }
    return std::nullopt;
}

bool block_contains_comment(const RewriteContext& ctx, const rust::Block* block) {
    return contains_comment(ctx.snippet(block->span));
}

// Checks that a block contains no statements, an expression and no comments or
// attributes.
// FIXME: incorrectly returns false when comment is contained completely within
// the expression.
bool is_simple_block(const RewriteContext& ctx, const rust::Block* block, const rust::AttrVec* attrs) {
    return block->stmts.size() == 1 && stmt_is_expr(block->stmts[0]) && !block_contains_comment(ctx, block) &&
           (!attrs || attrs->empty());
}

/// Checks whether a block contains at most one statement or expression, and no
/// comments or attributes.
bool is_simple_block_stmt(const RewriteContext& ctx, const rust::Block* block, const rust::AttrVec* attrs) {
    return block->stmts.size() <= 1 && !block_contains_comment(ctx, block) && (!attrs || attrs->empty());
}

static bool block_has_statements(const rust::Block* block) {
    for (const rust::Stmt* stmt : block->stmts)
        if (stmt->kind != rust::StmtKind::Empty) return true;
    return false;
}

/// Checks whether a block contains no statements, expressions, comments, or
/// inner attributes.
bool is_empty_block(const RewriteContext& ctx, const rust::Block* block, const rust::AttrVec* attrs) {
    return !block_has_statements(block) && !block_contains_comment(ctx, block) &&
           (!attrs || inner_attributes(*attrs).empty());
}

bool stmt_is_expr(const rust::Stmt* stmt) { return stmt->kind == rust::StmtKind::Expr; }

bool is_unsafe_block(const rust::Block* block) { return block->rules == rust::BlockCheckMode::Unsafe; }

RewriteResult rewrite_literal(const RewriteContext& ctx, const rust::Lit& lit, Span span, Shape shape) {
    std::string_view literal = ctx.snippet(span);
    if (lit.kind == rust::LitKind::Str &&
        rust_format_expr_keep_string(expr_text(literal), ctx.config->style_edition() >= StyleEdition::E2024)) {
        return std::string(literal);
    }
    return max_width_error(wrap_str(std::string(literal), ctx.config->max_width(), shape), shape.width, span);
}

static std::optional<SeparatorTactic> choose_separator_tactic(const RewriteContext& ctx, Span span, bool singleton) {
    bool in_macro = ctx.inside_macro();
    switch (rust_format_expr_comma(in_macro, in_macro && span_ends_with_comma(ctx, span), singleton)) {
    case RUST_FORMAT_COMMA_ALWAYS: return SeparatorTactic::Always;
    case RUST_FORMAT_COMMA_NEVER: return SeparatorTactic::Never;
    case RUST_FORMAT_COMMA_DEFAULT: return std::nullopt;
    }
    return std::nullopt;
}

RewriteResult rewrite_call(const RewriteContext& ctx, std::string_view callee, const std::vector<rust::Expr*>& args,
                           Span span, Shape shape) {
    return rewrite_with_parens(ctx, callee, items_of(args), shape, span, ctx.config->fn_call_width(),
                               choose_separator_tactic(ctx, span));
}

bool is_simple_expr(const rust::Expr* expr) {
    return rust_format_expr_simple(expr, expr_info);
}

bool is_every_expr_simple(const std::vector<OverflowableItem>& lists) {
    for (const OverflowableItem& it : lists)
        if (!overflowable_is_simple(it)) return false;
    return true;
}

bool can_be_overflowed_expr(const RewriteContext& ctx, const rust::Expr* expr, size_t args_len) {
    return rust_format_expr_overflow(expr, expr_info, ctx.use_block_indent() && args_len == 1,
                                     ctx.config->combine_control_expr(), ctx.config->overflow_delimited_expr());
}

bool is_nested_call(const rust::Expr* expr) {
    return rust_format_expr_nested_call(expr, expr_info);
}

/// Examines the trailing comma so a macro rewrite can preserve its original separator.
bool span_ends_with_comma(const RewriteContext& ctx, Span span) {
    std::string_view snippet = ctx.snippet(span);
    bool trailing;
    switch (rust_format_expr_trailing_comma(sv_make(snippet.data(), snippet.size()), &trailing)) {
    case RUST_SCAN_DONE: return trailing;
    case RUST_SCAN_BAD_DEPTH: panic("comment.rs: CharClasses BlockComment(0)");
    case RUST_SCAN_BAD_OPEN: panic("comment.rs: CharClasses BlockCommentOpening");
    default: panic("comment.rs: CharClasses BlockCommentClosing");
    }
}

RewriteResult rewrite_paren(const RewriteContext& ctx, const rust::Expr* subexpr, Shape shape, Span span) {
    struct Paren {
        const RewriteContext& ctx;
        std::string parts[3];
        std::string output;
        RewriteError error;
    };
    Paren paren{ctx, {}, {}, {}};
    static constexpr RustFormatParenOps ops{
        [](const void* expression) {
            const auto* expr = static_cast<const rust::Expr*>(expression);
            return RustFormatParenExpr{{expr->span.lo, expr->span.hi},
                                       expr->kind == rust::ExprKind::Paren ? expr->lhs : nullptr, spanned(expr).lo};
        },
        [](void* data, RustFormatParenPart part, const void* expression, RustFormatSourceRange range,
           RustFormatShape input, StrView* out) {
            auto& state = *static_cast<Paren*>(data);
            Shape inner{input.width, Indent(input.indent.block, input.indent.alignment), input.offset};
            RewriteResult result = part == RUST_FORMAT_PAREN_EXPRESSION
                ? rustfmt::rewrite_result(state.ctx, static_cast<const rust::Expr*>(expression), inner)
                : rewrite_missing_comment(mk_sp(range.lo, range.hi), inner, state.ctx);
            if (!result) {
                state.error = result.error();
                return false;
            }
            std::string& text = state.parts[part];
            text = std::move(*result);
            *out = sv_make(text.data(), text.size());
            return true;
        },
        [](void* data, StrView text) { static_cast<Paren*>(data)->output.append(text.ptr, text.len); },
        [](void* data, RustFormatIndent indent) {
            auto& state = *static_cast<Paren*>(data);
            state.output += Indent(indent.block, indent.alignment).to_string_with_newline(*state.ctx.config);
        },
        [](void* data, size_t width, RustFormatSourceRange range) {
            static_cast<Paren*>(data)->error = RewriteError::exceeds(width, mk_sp(range.lo, range.hi));
        },
    };
    RustFormatShape input{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_expr_paren(subexpr, {span.lo, span.hi}, input, ctx.config->max_width(),
                                ctx.config->tab_spaces(), ctx.config->remove_nested_parens(), &ops, &paren))
        return Err(paren.error);
    return std::move(paren.output);
}

static RewriteResult rewrite_index(const rust::Expr* expr, const rust::Expr* index, const RewriteContext& ctx,
                                   Shape shape) {
    struct Index {
        const RewriteContext& ctx;
        const rust::Expr* base;
        const rust::Expr* index;
        std::string parts[3];
        std::string output;
        RewriteError error;
    };
    Index adapter{ctx, expr, index, {}, {}, {}};
    static constexpr RustFormatIndexOps ops{
        [](void* data, RustFormatIndexPart part, RustFormatShape input, StrView* out) {
            auto& state = *static_cast<Index*>(data);
            Shape inner{input.width, Indent(input.indent.block, input.indent.alignment), input.offset};
            const rust::Expr* target = part == RUST_FORMAT_INDEX_BASE ? state.base : state.index;
            RewriteResult result = rustfmt::rewrite_result(state.ctx, target, inner);
            if (!result) {
                state.error = result.error();
                return false;
            }
            std::string& text = state.parts[part];
            text = std::move(*result);
            *out = sv_make(text.data(), text.size());
            return true;
        },
        [](void* data, StrView text) { static_cast<Index*>(data)->output.append(text.ptr, text.len); },
        [](void* data, RustFormatIndent indent) {
            auto& state = *static_cast<Index*>(data);
            state.output += Indent(indent.block, indent.alignment).to_string_with_newline(*state.ctx.config);
        },
        [](void* data, size_t width) {
            auto& state = *static_cast<Index*>(data);
            state.error = RewriteError::exceeds(width, spanned(state.index));
        },
    };
    RustFormatShape input{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_expr_index(input, ctx.config->max_width(), ctx.config->tab_spaces(), &ops, &adapter))
        return Err(adapter.error);
    return std::move(adapter.output);
}

namespace {
struct StructLitField {
    enum Kind : uint8_t { Regular, Base, Rest } kind = Regular;
    const rust::ExprField* field = nullptr;  // Regular
    const rust::Expr* base = nullptr;        // Base
    Span rest_span;                          // Rest
};
}  // namespace

static RewriteResult rewrite_struct_lit(const RewriteContext& ctx, const rust::Expr* expr, Shape shape) {
    const rust::Path* path = expr->path;
    const rust::QSelf* qself = expr->qself;
    const std::vector<rust::ExprField>& fields = expr->struct_fields;
    const rust::AttrVec& attrs = expr->attrs;
    Span span = expr->span;

    // 2 = " {".len()
    EXPR_SHAPE(path_shape, shape.sub_width(2), shape.width, span);
    EXPR_TRY(path_str, rewrite_path(ctx, PathContext::Expr, qself, path, path_shape));

    const bool has_base = expr->rest == rust::StructRestKind::Base;
    const bool has_rest = expr->rest == rust::StructRestKind::Rest;
    if (const char* suffix = rust_format_struct_empty_suffix(fields.size(), has_base, has_rest))
        return path_str + suffix;

    // Foo { a: Foo } - indent is +3, width is -5.
    auto shapes = struct_lit_shape(shape, ctx, path_str.size() + 3, 2);
    if (!shapes) return Err(RewriteError::exceeds(shape.width, span));
    std::optional<Shape> h_shape = shapes->first;
    Shape v_shape = shapes->second;

    size_t one_line_width = h_shape ? h_shape->width : 0;
    uint32_t body_lo = ctx.snippet_provider->span_after(span, "{");
    // non-default config: struct_field_align_threshold > 0 (rewrite_with_alignment)
    std::vector<StructLitField> field_iter;
    for (const rust::ExprField& f : fields) {
        StructLitField it;
        it.kind = StructLitField::Regular;
        it.field = &f;
        field_iter.push_back(it);
    }
    if (has_base) {
        StructLitField it;
        it.kind = StructLitField::Base;
        it.base = expr->rhs;
        field_iter.push_back(it);
    } else if (has_rest) {
        StructLitField it;
        it.kind = StructLitField::Rest;
        it.rest_span = expr->rest_span;
        field_iter.push_back(it);
    }

    auto span_lo = [&](size_t i) -> uint32_t {
        const StructLitField& item = field_iter[i];
        switch (item.kind) {
        case StructLitField::Regular: return spanned(item.field).lo;
        case StructLitField::Base: {
            uint32_t last_field_hi = fields.empty() ? span.lo : fields.back().span.hi;
            std::string_view snippet = ctx.snippet(mk_sp(last_field_hi, item.base->span.lo));
            std::optional<size_t> pos = find_uncommented(snippet, "..");
            if (!pos) panic("called `Option::unwrap()` on a `None` value (struct base `..`)", last_field_hi);
            return last_field_hi + static_cast<uint32_t>(*pos);
        }
        case StructLitField::Rest: return item.rest_span.lo;
        }
        return 0;
    };
    auto span_hi = [&](size_t i) -> uint32_t {
        const StructLitField& item = field_iter[i];
        switch (item.kind) {
        case StructLitField::Regular: return spanned(item.field).hi;
        case StructLitField::Base: return item.base->span.hi;
        case StructLitField::Rest: return item.rest_span.hi;
        }
        return 0;
    };
    auto rewrite = [&](size_t i) -> RewriteResult {
        const StructLitField& item = field_iter[i];
        if (item.kind == StructLitField::Rest) return std::string("..");
        bool update = item.kind == StructLitField::Base;
        RustFormatShape layout{v_shape.width, {v_shape.indent.block_indent, v_shape.indent.alignment}, v_shape.offset};
        if (!rust_format_struct_field_shape(&layout, update))
            return Err(RewriteError::exceeds(v_shape.width, span));
        Shape field_shape{layout.width, v_shape.indent, layout.offset};
        if (!update) return rewrite_field(ctx, item.field, field_shape, 0);
        EXPR_TRY(result, rustfmt::rewrite_result(ctx, item.base, field_shape));
        return ".." + result;
    };

    std::vector<ListItem> item_vec =
        itemize_list(*ctx.snippet_provider, field_iter.size(), "}", ",", span_lo, span_hi, rewrite, body_lo, span.hi,
                     false);

    DefinitiveListTactic tactic = struct_lit_tactic(h_shape, ctx, item_vec);
    Shape nested_shape = shape_for_tactic(tactic, h_shape, v_shape);

    bool ends_with_comma = span_ends_with_comma(ctx, span);
    bool trailing = rust_format_struct_trailing_comma(ctx.inside_macro(), ends_with_comma, has_base || has_rest,
                                                     ctx.use_block_indent());
    ListFormatting fmt = struct_lit_formatting(nested_shape, tactic, ctx, !trailing);

    EXPR_TRY(fields_str, write_list(item_vec, fmt));

    EXPR_TRY(wrapped, wrap_struct_field(ctx, attrs, fields_str, shape, v_shape, one_line_width));
    return path_str + " {" + wrapped + "}";

    // FIXME if context.config.indent_style() == Visual, but we run out
    // of space, we should fall back to BlockIndent.
}

RewriteResult wrap_struct_field(const RewriteContext& ctx, const rust::AttrVec& attrs, std::string_view fields_str,
                                Shape shape, Shape nested_shape, size_t one_line_width) {
    rust::AttrVec inner_attrs = inner_attributes(attrs);
    std::string attr_text;
    if (!inner_attrs.empty()) {
        EXPR_TRY(rewritten, rewrite_attrs(ctx, inner_attrs, shape));
        attr_text = std::move(rewritten);
    }
    struct Wrap {
        const Config& config;
        std::string output;
    };
    Wrap wrap{*ctx.config, {}};
    rust_format_struct_wrap(expr_text(fields_str), expr_text(attr_text), !inner_attrs.empty(),
                            ctx.config->struct_lit_single_line(), one_line_width,
                            {shape.indent.block_indent, shape.indent.alignment},
                            {nested_shape.indent.block_indent, nested_shape.indent.alignment},
                            [](void* data, StrView text) { append_expr_text(&static_cast<Wrap*>(data)->output, text); },
                            [](void* data, RustFormatIndent indent) {
                                auto& state = *static_cast<Wrap*>(data);
                                state.output += Indent(indent.block, indent.alignment)
                                                    .to_string_with_newline(state.config);
                            }, &wrap);
    return std::move(wrap.output);
}

const char* struct_lit_field_separator(const Config& config) { return colon_spaces(config); }

RewriteResult rewrite_field(const RewriteContext& ctx, const rust::ExprField* field, Shape shape,
                            size_t prefix_max_width) {
    const Config& config = *ctx.config;
    if (contains_skip(ctx, field->attrs)) return std::string(ctx.snippet(spanned(field)));
    EXPR_TRY(attrs_str, rewrite_attrs(ctx, field->attrs, shape));
    struct Field {
        const RewriteContext& ctx;
        const rust::Expr* value;
        std::string body;
        std::string output;
        RewriteError error;
    };
    Field adapter{ctx, field->expr, {}, {}, RewriteError::exceeds(shape.width, field->span)};
    static constexpr RustFormatFieldOps ops{
        [](void* data, RustFormatShape layout, StrView* out) {
            auto& state = *static_cast<Field*>(data);
            Shape inner{layout.width, Indent(layout.indent.block, layout.indent.alignment), layout.offset};
            RewriteResult result = rustfmt::rewrite_result(state.ctx, state.value, inner);
            if (!result) {
                state.error = result.error();
                return false;
            }
            state.body = std::move(*result);
            *out = expr_text(state.body);
            return true;
        },
        [](void* data, StrView text) { append_expr_text(&static_cast<Field*>(data)->output, text); },
        [](void* data, RustFormatIndent indent) {
            auto& state = *static_cast<Field*>(data);
            state.output += Indent(indent.block, indent.alignment).to_string_with_newline(*state.ctx.config);
        },
    };
    RustFormatShape layout{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_struct_field(expr_text(ctx.snippet(field->ident.span)), expr_text(attrs_str),
                                  expr_text(struct_lit_field_separator(config)), field->is_shorthand,
                                  prefix_max_width, layout, config.max_width(), config.tab_spaces(), &ops, &adapter))
        return Err(adapter.error);
    return std::move(adapter.output);
}

// impl Rewrite for ast::ExprField (vertical.rs's AlignedItem::rewrite_aligned_item with no alignment).
RewriteResult rewrite_result(const RewriteContext& ctx, const rust::ExprField* x, Shape shape) {
    return rewrite_field(ctx, x, shape, 0);
}

static RewriteResult rewrite_let(const RewriteContext& ctx, Shape shape, const rust::Pat* pat,
                                 const rust::Expr* expr) {
    std::string result = "let ";

    // TODO(ytmimi) comments could appear between `let` and the `pat`

    // 4 = "let ".len()
    EXPR_SHAPE(pat_shape, shape.offset_left(4), shape.width, pat->span);
    // style_edition 2027: pat_shape.sub_width(2) -- never taken.
    EXPR_TRY(pat_str, rustfmt::rewrite_result(ctx, pat, pat_shape));
    result += pat_str;

    // TODO(ytmimi) comments could appear between `pat` and `=`
    result += " =";

    uint32_t comments_lo = ctx.snippet_provider->span_after(expr->span.with_lo(pat->span.hi), "=");
    Span comments_span = mk_sp(comments_lo, expr->span.lo);
    return rewrite_assign_rhs_with_comments(ctx, std::move(result), RwNode::of(expr), shape,
                                            RhsAssignKind::of_expr(expr), RhsTactics::Default, comments_span, true);
}

RewriteResult rewrite_tuple(const RewriteContext& ctx, const std::vector<OverflowableItem>& items, Span span,
                            Shape shape, bool is_singleton_tuple) {
    // use_block_indent() is always true (indent_style = Block):
    // non-default config: rewrite_tuple_in_visual_indent_style
    // We use the same rule as function calls for rewriting tuples.
    return rewrite_with_parens(ctx, "", items, shape, span, ctx.config->fn_call_width(),
                               choose_separator_tactic(ctx, span, is_singleton_tuple));
}

static RewriteResult rewrite_unary(const RewriteContext& ctx, std::string_view text, const RwNode& operand,
                                   Shape shape, bool prefix) {
    struct Unary {
        const RewriteContext& ctx;
        const RwNode& operand;
        std::string body;
        std::string output;
        RewriteError error;
    };
    Unary unary{ctx, operand, {}, {}, RewriteError::exceeds(shape.width, spanned(operand))};
    RustFormatShape input{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    bool ok = rust_format_expr_unary(
        sv_make(text.data(), text.size()), prefix, input,
        [](void* data, RustFormatShape layout, StrView* out) {
            auto& state = *static_cast<Unary*>(data);
            Shape inner{layout.width, Indent(layout.indent.block, layout.indent.alignment), layout.offset};
            RewriteResult result = rustfmt::rewrite_result(state.ctx, state.operand, inner);
            if (!result) {
                state.error = result.error();
                return false;
            }
            state.body = std::move(*result);
            *out = sv_make(state.body.data(), state.body.size());
            return true;
        },
        [](void* data, StrView part) { static_cast<Unary*>(data)->output.append(part.ptr ? part.ptr : "", part.len); },
        &unary);
    if (!ok) return Err(unary.error);
    return std::move(unary.output);
}

RewriteResult rewrite_unary_prefix(const RewriteContext& ctx, std::string_view prefix, const RwNode& rewrite,
                                   Shape shape) {
    return rewrite_unary(ctx, prefix, rewrite, shape, true);
}

RewriteResult rewrite_unary_suffix(const RewriteContext& ctx, std::string_view suffix, const RwNode& rewrite,
                                   Shape shape) {
    return rewrite_unary(ctx, suffix, rewrite, shape, false);
}

static RewriteResult rewrite_assignment(const RewriteContext& ctx, const rust::Expr* lhs, const rust::Expr* rhs,
                                        const Span* op_span, Shape shape) {
    std::string_view operator_str = op_span ? ctx.snippet(*op_span) : std::string_view("=");

    // 1 = space between lhs and operator.
    EXPR_SHAPE(lhs_shape, shape.sub_width(operator_str.size() + 1), shape.width, spanned(lhs));
    EXPR_TRY(l, rustfmt::rewrite_result(ctx, lhs, lhs_shape));
    std::string lhs_str = l + " " + std::string(operator_str);

    return rewrite_assign_rhs(ctx, std::move(lhs_str), RwNode::of(rhs), RhsAssignKind::of_expr(rhs), shape);
}

// The left hand side must contain everything up to, and including, the
// assignment operator.
RewriteResult rewrite_assign_rhs(const RewriteContext& ctx, std::string lhs, const RwNode& ex,
                                 const RhsAssignKind& rhs_kind, Shape shape) {
    return rewrite_assign_rhs_with(ctx, std::move(lhs), ex, shape, rhs_kind, RhsTactics::Default);
}

RewriteResult rewrite_assign_rhs_expr(const RewriteContext& ctx, std::string_view lhs, const RwNode& ex, Shape shape,
                                      const RhsAssignKind& rhs_kind, RhsTactics rhs_tactics) {
    (void)rhs_kind;
    bool has_rhs_comment = false;
    if (std::optional<size_t> offset = find_last_uncommented(lhs, "=")) {
        has_rhs_comment = trim_end(lhs).size() > *offset + 1;
    }
    struct Assignment {
        const RewriteContext& ctx;
        const RwNode& expr;
        std::string original;
        std::string retry;
        std::string output;
        RewriteError error;
    };
    Assignment assignment{ctx, ex, {}, {}, {}, {}};
    static constexpr RustFormatRhsOps ops{
        [](void* data, RustFormatShape input, bool first, StrView* out) {
            auto& state = *static_cast<Assignment*>(data);
            Shape inner{input.width, Indent(input.indent.block, input.indent.alignment), input.offset};
            RewriteResult result = rustfmt::rewrite_result(state.ctx, state.expr, inner);
            if (!result) {
                state.error = result.error();
                return false;
            }
            std::string& text = first ? state.original : state.retry;
            text = std::move(*result);
            *out = sv_make(text.data(), text.size());
            return true;
        },
        [](void* data, StrView text, RustFormatShape input) {
            const auto& state = *static_cast<Assignment*>(data);
            Shape inner{input.width, Indent(input.indent.block, input.indent.alignment), input.offset};
            return filtered_str_fits({text.ptr, text.len}, state.ctx.config->max_width(), inner);
        },
        [](void* data, StrView text) { static_cast<Assignment*>(data)->output.append(text.ptr, text.len); },
        [](void* data, RustFormatIndent indent) {
            auto& state = *static_cast<Assignment*>(data);
            state.output += Indent(indent.block, indent.alignment).to_string_with_newline(*state.ctx.config);
        },
        [](void* data) { static_cast<Assignment*>(data)->error = RewriteError::unknown(); },
    };
    RustFormatShape input{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_expr_rhs(sv_make(lhs.data(), lhs.size()), input, ctx.config->max_width(),
                              ctx.config->tab_spaces(), INFINITE_SHAPE_WIDTH,
                              static_cast<RustFormatRhsTactic>(rhs_tactics), has_rhs_comment, &ops, &assignment))
        return Err(assignment.error);
    return std::move(assignment.output);
}

RewriteResult rewrite_assign_rhs_with(const RewriteContext& ctx, std::string lhs, const RwNode& ex, Shape shape,
                                      const RhsAssignKind& rhs_kind, RhsTactics rhs_tactics) {
    EXPR_TRY(rhs, rewrite_assign_rhs_expr(ctx, lhs, ex, shape, rhs_kind, rhs_tactics));
    return lhs + rhs;
}

RewriteResult rewrite_assign_rhs_with_comments(const RewriteContext& ctx, std::string lhs, const RwNode& ex,
                                               Shape shape, const RhsAssignKind& rhs_kind, RhsTactics rhs_tactics,
                                               Span between_span, bool allow_extend) {
    bool has_comment = contains_comment(ctx.snippet(between_span));
    if (has_comment) {
        EXPR_SHAPE(s, shape.block_left(ctx.config->tab_spaces()), shape.width,
                   between_span.with_hi(spanned(ex).hi));
        shape = s;
    }
    EXPR_TRY(rhs, rewrite_assign_rhs_expr(ctx, lhs, ex, shape, rhs_kind, rhs_tactics));
    if (has_comment) {
        std::string_view r = trim_start(rhs);
        return combine_strs_with_missing_comments(ctx, lhs, r, between_span, shape, allow_extend);
    }
    return lhs + rhs;
}

bool prefer_next_line(std::string_view orig_rhs, std::string_view next_line_rhs, RhsTactics rhs_tactics) {
    return rust_format_prefer_next_rhs(sv_make(orig_rhs.data(), orig_rhs.size()),
                                       sv_make(next_line_rhs.data(), next_line_rhs.size()),
                                       static_cast<RustFormatRhsTactic>(rhs_tactics));
}

static RewriteResult rewrite_expr_addrof(const RewriteContext& ctx, rust::BorrowKind borrow_kind,
                                         rust::Mutability mutability, const rust::Expr* expr, Shape shape) {
    const char* operator_str = rust_format_borrow_operator(static_cast<RustFormatBorrowKind>(borrow_kind),
                                                         mutability == rust::Mutability::Mut);
    return rewrite_unary_prefix(ctx, operator_str, RwNode::of(expr), shape);
}

bool is_method_call(const rust::Expr* expr) {
    using K = rust::ExprKind;
    switch (expr->kind) {
    case K::MethodCall: return true;
    case K::AddrOf:
    case K::Cast:
    case K::Try:
    case K::Unary: return is_method_call(expr->lhs);
    default: return false;
    }
}

#undef EXPR_TRY
#undef EXPR_SHAPE

}  // namespace rustfmt
