// rust_format_matches.cpp -- rustfmt's matches.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//! Format match expression.
#include "rust_format_internal.h"
#include "rust_format_match_core.h"

#include <algorithm>

namespace rustfmt {

#define MATCH_TRY(var, e)                             \
    auto var##_res_ = (e);                            \
    if (!var##_res_) return Err(var##_res_.error());  \
    auto var = std::move(*var##_res_)
#define MATCH_SHAPE(var, e, width_, span_)                                 \
    std::optional<Shape> var##_opt_ = (e);                                 \
    if (!var##_opt_) return Err(RewriteError::exceeds((width_), (span_))); \
    Shape var = *var##_opt_

namespace {

StrView match_text(std::string_view text) { return sv_make(text.data(), text.size()); }

std::string take_match_text(Str& out) {
    std::string text(out.ptr ? out.ptr : "", out.len);
    str_free(&out);
    return text;
}

RewriteResult rewrite_match_arms(const RewriteContext& ctx, const std::vector<rust::Arm>& arms, Shape shape,
                                 Span span, uint32_t open_brace_pos);
RewriteResult rewrite_match_arm(const RewriteContext& ctx, const rust::Arm* arm, Shape shape, bool is_last);
RewriteResult rewrite_match_body(const RewriteContext& ctx, const rust::Expr* body, std::string_view pats_str,
                                 Shape shape, bool has_guard, Span arrow_span, bool is_last);
RewriteResult rewrite_guard(const RewriteContext& ctx, const rust::Guard* guard, Shape shape, size_t pattern_width,
                            bool multiline_pattern);
RewriteResult nop_block_collapse(RewriteResult block_str, size_t budget);
}  // namespace

RewriteResult rewrite_match(const RewriteContext& ctx, const rust::Expr* cond, const std::vector<rust::Arm>& arms,
                            Shape shape, Span span, const rust::AttrVec& attrs, rust::MatchKind match_kind) {
    const Config& config = *ctx.config;
    RustFormatShape c_shape{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    if (!rust_format_match_condition_shape(&c_shape, config.max_width())) {
        return Err(RewriteError::exceeds(c_shape.width, span));
    }
    Shape cond_shape{c_shape.width, Indent(c_shape.indent.block, c_shape.indent.alignment), c_shape.offset};
    MATCH_TRY(cond_str, rewrite_result(ctx, cond, cond_shape));

    // match_arm_indent = true
    Indent nested_indent = shape.indent.block_indent_(config);
    std::string nested_indent_str = nested_indent.to_string(config);

    // Inner attributes.
    rust::AttrVec inner_attrs = inner_attributes(attrs);
    std::string inner_attrs_str;
    if (!inner_attrs.empty()) {
        Shape s = config.style_edition() <= StyleEdition::E2021 ? shape : shape.block_indent(config.tab_spaces());
        MATCH_TRY(r, rewrite_attrs(ctx, inner_attrs, s));
        inner_attrs_str = std::move(r);
    }

    uint32_t open_brace_pos;
    if (inner_attrs.empty()) {
        uint32_t hi = arms.empty() ? span.hi : spanned(&arms[0]).lo;
        open_brace_pos = ctx.snippet_provider->span_after(mk_sp(cond->span.hi, hi), "{");
    } else {
        open_brace_pos = inner_attrs.back().span.hi;
    }

    std::string arms_str;
    std::string_view empty_body, original;
    if (arms.empty()) {
        empty_body = ctx.snippet(mk_sp(open_brace_pos, span.hi - 1));
        if (!trim_start(empty_body).empty()) original = ctx.snippet(span);
    } else {
        Span span_after_cond = mk_sp(cond->span.hi, span.hi);
        MATCH_TRY(rewritten, rewrite_match_arms(ctx, arms, shape, span_after_cond, open_brace_pos));
        arms_str = std::move(rewritten);
    }
    std::string outer_indent = shape.indent.to_string(config);
    Str out = STR_INIT;
    rust_format_spell_match(&out, {match_text(cond_str), match_text(arms_str),
        inner_attrs.empty() ? StrView{} : match_text(inner_attrs_str), match_text(outer_indent),
        match_text(nested_indent_str), match_text(empty_body), match_text(original), cond_shape.width,
        arms.empty(), match_kind == rust::MatchKind::Postfix});
    return take_match_text(out);
}

namespace {

const char* arm_comma(const Config& config, const rust::Expr* body, bool is_last) {
    (void)is_last;
    bool plain_block = body->kind == rust::ExprKind::Block && body->block->rules == rust::BlockCheckMode::Default;
    return rust_format_match_comma(config.match_block_trailing_comma(), plain_block);
}

/// Collect a byte position of the beginning `|` for each arm, if available.
RewriteResult rewrite_match_arms(const RewriteContext& ctx, const std::vector<rust::Arm>& arms, Shape shape,
                                 Span span, uint32_t open_brace_pos) {
    // match_arm_indent = true
    Shape arm_shape = shape.block_indent(ctx.config->tab_spaces()).with_max_width(*ctx.config);

    std::vector<Span> arm_spans;
    arm_spans.reserve(arms.size());
    for (const rust::Arm& arm : arms) {
        Span range = spanned(&arm);
        uint32_t lo = rust_format_match_arm_lo(match_text(ctx.snippet(arm.pat->span)), range.lo, spanned(arm.pat).lo);
        arm_spans.push_back(mk_sp(lo, range.hi));
    }
    std::vector<ListItem> arms_vec = itemize_list(
        *ctx.snippet_provider, arms.size(), "}", "|", [&](size_t i) { return arm_spans[i].lo; },
        [&](size_t i) { return arm_spans[i].hi; },
        [&](size_t i) { return rewrite_match_arm(ctx, &arms[i], arm_shape, i + 1 == arms.size()); },
        open_brace_pos, span.hi, false);
    // We will add/remove commas inside `arm.rewrite()`, and hence no separator here.
    ListFormatting fmt = ListFormatting(arm_shape, *ctx.config).separator("").preserve_newline(true);

    return write_list(arms_vec, fmt);
}

std::pair<bool, const rust::Expr*> flatten_arm_body(const RewriteContext& ctx, const rust::Expr* body,
                                                    std::optional<Shape> opt_shape);

RewriteResult rewrite_match_arm(const RewriteContext& ctx, const rust::Arm* arm, Shape shape, bool is_last) {
    const Config& config = *ctx.config;
    Span missing_span;
    std::string attrs_str;
    if (!arm->attrs.empty()) {
        if (contains_skip(ctx, arm->attrs)) {
            if (!arm->body) return Err(RewriteError::unknown());
            const rust::Expr* body = flatten_arm_body(ctx, arm->body, std::nullopt).second;
            // `arm.span()` does not include trailing comma, add it manually.
            return std::string(ctx.snippet(spanned(arm))) + arm_comma(config, body, is_last);
        }
        missing_span = mk_sp(arm->attrs.back().span.hi, arm->pat->span.lo);
        MATCH_TRY(a, rewrite_attrs(ctx, arm->attrs, shape));
        attrs_str = std::move(a);
    } else {
        Span s = spanned(arm);
        missing_span = mk_sp(s.lo, s.lo);
    }

    // Leading pipe offset
    // 2 = `| `
    // match_arm_leading_pipes = Never
    // non-default config: match_arm_leading_pipes
    size_t pipe_offset = 0;
    std::string_view pipe_str = "";

    // Patterns
    if (!arm->body) return Err(RewriteError::unknown());
    const rust::Expr* body = arm->body;
    bool labeled_block = body->kind == rust::ExprKind::Block && body->has_label;
    size_t overhead = rust_format_match_pattern_overhead(labeled_block,
                                                         labeled_block ? body->label.ident.name.size() : 0);
    std::optional<Shape> pat_shape_o = shape.sub_width(overhead);
    if (pat_shape_o) pat_shape_o = pat_shape_o->offset_left(pipe_offset);
    if (!pat_shape_o) return Err(RewriteError::exceeds(shape.width, arm->span));
    MATCH_TRY(pats_str, rewrite_result(ctx, arm->pat, *pat_shape_o));

    // Guard
    bool block_like_pat = trimmed_last_line_width(pats_str) <= config.tab_spaces();
    bool new_line_guard = contains(pats_str, '\n') && !block_like_pat;
    MATCH_TRY(guard_str, rewrite_guard(ctx, arm->guard, shape, trimmed_last_line_width(pats_str), new_line_guard));

    std::string rhs = std::string(pipe_str) + pats_str + guard_str;
    MATCH_TRY(lhs_str, combine_strs_with_missing_comments(ctx, attrs_str, rhs, missing_span, shape, false));

    Span arrow_span = mk_sp(arm->pat->span.hi, spanned(body).lo);
    return rewrite_match_body(ctx, body, lhs_str, shape, contains(guard_str, '\n'), arrow_span, is_last);
}

bool stmt_is_expr_mac(const rust::Stmt* stmt) {
    if (stmt->kind == rust::StmtKind::Expr) {
        if (stmt->expr->kind == rust::ExprKind::MacCall) return true;
    }
    return false;
}

const rust::Block* block_can_be_flattened(const RewriteContext& ctx, const rust::Expr* expr) {
    if (expr->kind == rust::ExprKind::Block) {
        const rust::Block* block = expr->block;
        if (!expr->has_label && !is_unsafe_block(block) && !ctx.inside_macro() &&
            is_simple_block(ctx, block, &expr->attrs) && !stmt_is_expr_mac(block->stmts[0])) {
            return block;
        }
    }
    return nullptr;
}

// (extend, body)
// @extend: true if the arm body can be put next to `=>`
// @body: flattened body, if the body is block with a single expression
std::pair<bool, const rust::Expr*> flatten_arm_body(const RewriteContext& ctx, const rust::Expr* body,
                                                    std::optional<Shape> opt_shape) {
    struct Context {
        const RewriteContext& rewrite;
        std::optional<Shape> shape;
    } state{ctx, opt_shape};
    bool extend;
    const void* flattened = rust_format_match_flatten(
        body, opt_shape.has_value(), ctx.config->force_multiline_blocks(),
        [](const void* data, const void* expr) {
            const auto& c = *static_cast<const Context*>(data);
            const auto* node = static_cast<const rust::Expr*>(expr);
            const rust::Block* block = block_can_be_flattened(c.rewrite, node);
            const rust::Expr* inner = block ? stmt_expr(block->stmts[0]) : nullptr;
            return RustFormatMatchBlock{inner, block != nullptr, inner && inner->kind == rust::ExprKind::Block,
                                        inner && !inner->attrs.empty()};
        },
        [](const void* opaque) {
            const auto& expr = *static_cast<const rust::Expr*>(opaque);
            return RustFormatExprView{expr.lhs, nullptr, nullptr, static_cast<RustAstExprKind>(expr.kind), false};
        },
        [](const void* data, const void* expr) {
            const auto& c = *static_cast<const Context*>(data);
            Opt cond = rewrite_cond(c.rewrite, static_cast<const rust::Expr*>(expr), *c.shape);
            return cond && contains(*cond, '\n');
        }, &state, &extend);
    return {extend, static_cast<const rust::Expr*>(flattened)};
}

RewriteResult rewrite_match_body(const RewriteContext& ctx, const rust::Expr* body_in, std::string_view pats_str,
                                 Shape shape, bool has_guard, Span arrow_span, bool is_last) {
    const Config& config = *ctx.config;
    auto [extend, body] = flatten_arm_body(ctx, body_in, shape.offset_left_opt(extra_offset(pats_str, shape) + 4));
    bool is_block = false;
    bool is_empty_blk = false;
    if (body->kind == rust::ExprKind::Block) {
        is_block = true;
        is_empty_blk = is_empty_block(ctx, body->block, &body->attrs);
    }

    std::string_view comma = arm_comma(config, body, is_last);
    auto view = [](std::string_view text) { return sv_make(text.data(), text.size()); };
    auto spell_arm = [](RustFormatMatchArm arm) -> RewriteResult {
        Str out = STR_INIT;
        rust_format_spell_match_arm(&out, arm);
        std::string text(out.ptr, out.len);
        str_free(&out);
        return text;
    };
    auto combine_orig_body = [&](std::string_view body_str) {
        return spell_arm({view(pats_str), view(body_str), {}, {}, {}, view(comma),
                          true, is_block, false, false, false, false});
    };

    Indent next_line_indent = (!is_block || is_empty_blk) ? shape.indent.block_indent_(config) : shape.indent;
    bool forbid_same_line = !rust_format_match_inline_allowed(view(pats_str), has_guard, is_empty_blk,
                                                               !body->attrs.empty());

    // Look for comments between `=>` and the start of the body.
    StrView comment;
    if (!rust_format_match_arrow_comment(match_text(ctx.snippet(arrow_span)),
        config.style_edition() <= StyleEdition::E2021, [](StrView snippet) {
            return find_last_uncommented({snippet.ptr, snippet.len}, "=>").value_or(SV_NPOS);
        }, &comment)) {
        panic("called `Option::unwrap()` on a `None` value (match arm `=>`)", arrow_span.lo);
    }
    std::string arrow_comment;
    if (comment.len) {
        MATCH_TRY(c, rewrite_comment({comment.ptr, comment.len}, false, shape, config));
        arrow_comment = std::move(c);
    }

    auto combine_next_line_body = [&](std::string_view body_str) {
        std::string inner = next_line_indent.to_string_with_newline(config);
        std::string outer = shape.indent.to_string_with_newline(config);
        bool wrap = !is_block && config.match_arm_blocks() && !ctx.inside_macro();
        bool semicolon = wrap && config.style_edition() > StyleEdition::E2021 && semicolon_for_expr(ctx, body);
        return spell_arm({view(pats_str), view(body_str), view(arrow_comment), view(outer), view(inner), view(comma),
                          false, is_block, wrap, forbid_same_line, semicolon, config.match_block_trailing_comma()});
    };

    struct Context {
        const RewriteContext& rewrite;
        const rust::Expr* body;
        RewriteResult original, next;
    } state{ctx, body, Err(RewriteError::unknown()), Err(RewriteError::unknown())};
    RustFormatShape input{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatIndent next_indent{next_line_indent.block_indent, next_line_indent.alignment};
    StrView text;
    uint8_t status = rust_format_match_rewrite_body(
        input, next_indent, config.max_width(), view(pats_str), comma.size(),
        forbid_same_line || !arrow_comment.empty(), is_block, extend,
        [](void* data, RustFormatShape c_shape, bool next, StrView* out) {
            auto& c = *static_cast<Context*>(data);
            Shape inner{c_shape.width, Indent(c_shape.indent.block, c_shape.indent.alignment), c_shape.offset};
            RewriteResult& result = next ? c.next : c.original;
            result = nop_block_collapse(format_expr(c.body, ExprType::Statement, c.rewrite, inner), inner.width);
            if (!result) return false;
            *out = sv_make(result->data(), result->size());
            return true;
        },
        [](StrView original, StrView next) {
            return prefer_next_line({original.ptr, original.len}, {next.ptr, next.len}, RhsTactics::Default);
        }, &state, &text);
    if (status == RUST_ARM_FAILED) return std::move(state.next);
    std::string_view selected(text.ptr, text.len);
    return status == RUST_ARM_NEXT ? combine_next_line_body(selected) : combine_orig_body(selected);
}

// The `if ...` guard on a match arm.
RewriteResult rewrite_guard(const RewriteContext& ctx, const rust::Guard* guard, Shape shape,
                            // The amount of space used up on this line for the pattern in
                            // the arm (excludes offset).
                            size_t pattern_width, bool multiline_pattern) {
    const Config& config = *ctx.config;
    if (!guard) return std::string();
    struct Context {
        const RewriteContext& rewrite;
        const rust::Expr* condition;
        RewriteResult result;
    } state{ctx, guard->cond, Err(RewriteError::unknown())};
    RustFormatShape source{shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatIndent indent;
    StrView text;
    uint8_t status = rust_format_rewrite_guard(source, pattern_width, multiline_pattern, config.tab_spaces(),
        config.max_width(), [](void* data, RustFormatShape next, StrView* out) {
            auto& c = *static_cast<Context*>(data);
            Shape inner{next.width, Indent(next.indent.block, next.indent.alignment), next.offset};
            c.result = rewrite_result(c.rewrite, c.condition, inner);
            if (!c.result) return false;
            *out = sv_make(c.result->data(), c.result->size());
            return true;
        }, &state, &text, &indent);
    switch (status) {
    case RUST_GUARD_INLINE: return " if " + *state.result;
    case RUST_GUARD_INDENTED:
        return Indent(indent.block, indent.alignment).to_string_with_newline(config) + "if " + *state.result;
    case RUST_GUARD_WIDTH: return Err(RewriteError::exceeds(shape.width, guard->cond->span));
    default: return std::move(state.result);
    }
}

RewriteResult nop_block_collapse(RewriteResult block_str, size_t budget) {
    if (!block_str) return block_str;
    switch (rust_format_match_collapse(sv_make(block_str->data(), block_str->size()), budget)) {
    case RUST_MATCH_BLOCK_COLLAPSE: return std::string("{}");
    case RUST_MATCH_BLOCK_INVALID: panic("called `Option::unwrap()` on a `None` value (nop_block_collapse)");
    default: return block_str;
    }
}

}  // namespace

#undef MATCH_TRY
#undef MATCH_SHAPE

}  // namespace rustfmt
