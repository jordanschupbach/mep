// rust_format_items.c -- rustfmt's items.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// mep's AST flattens rustc's ItemKind payloads into Item: an AssocItem or
// ForeignItem is an Item with ctx = Trait/Impl/Foreign, and FnSig /
// StaticParts / StructParts / TyAliasRewriteInfo are built from the Item.
// FmtVisitor methods of items.rs are free functions taking RfVisitor *.
#include <string.h>

#include "rust_format_internal.h"

// ---------------------------------------------------------------------------
// `?` helpers.

/// `let dst = expr?;` for an RfShapeResult in a function returning RfResult.
#define TRY_SHAPE(dst, expr)                         \
    do {                                             \
        RfShapeResult try_s_ = (expr);               \
        if (!try_s_.ok) return rf_err(try_s_.err);   \
        (dst) = try_s_.v;                            \
    } while (0)
/// `let dst = expr?;` for an RfOptShape in a function returning RfOpt.
#define TRY_OPT_SHAPE(dst, expr)               \
    do {                                       \
        RfOptShape try_os_ = (expr);           \
        if (!try_os_.has) return rf_none();    \
        (dst) = try_os_.v;                     \
    } while (0)
/// `let dst = expr.ok()?;` for an RfResult in a function returning RfOpt.
#define TRY_OPT_RES(dst, expr)                 \
    do {                                       \
        RfResult try_or_ = (expr);             \
        if (!try_or_.ok) return rf_none();     \
        (dst) = try_or_.v;                     \
    } while (0)

// config: brace_style = SameLineWhere (the default); the other values are
// kept as an enum so the branches read like rustfmt.
typedef enum { BRACE_ALWAYS_NEXT_LINE, BRACE_PREFER_SAME_LINE, BRACE_SAME_LINE_WHERE } BraceStyle;
static BraceStyle brace_style(const RfConfig *config) {
    (void)config;
    return BRACE_SAME_LINE_WHERE;
}
static RfSeparatorTactic trailing_comma(const RfConfig *config) {
    (void)config;
    return RF_SEP_TACTIC_VERTICAL;
}

// The Result<Shape, ExceedsMaxWidthError> forms of the Shape methods.
static RfShapeResult sub_width_r(RfShape s, size_t delta, Span span) {
    RfOptShape r = rf_shape_sub_width(s, delta);
    if (!r.has) return rf_shape_err(rf_error_exceeds(s.width, span));
    return rf_shape_ok(r.v);
}
static RfShapeResult offset_left_r(RfShape s, size_t delta, Span span) {
    RfOptShape r = rf_shape_offset_left(s, delta);
    if (!r.has) return rf_shape_err(rf_error_exceeds(s.width, span));
    return rf_shape_ok(r.v);
}
static RfShapeResult block_left_r(RfShape s, size_t delta, Span span) {
    return sub_width_r(rf_shape_block_indent(s, delta), delta, span);
}

/// const DEFAULT_VISIBILITY (Inherited, DUMMY_SP).
static const Visibility k_default_visibility = {Visibility_Inherited, {0, 0}, NULL, false};

static size_t char_count(StrView s) {
    size_t n = 0;
    for (size_t i = 0; i < s.len; i++)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) n++;
    return n;
}

static size_t ws_len_at(StrView s, size_t at) {
    unsigned char c = (unsigned char)s.ptr[at];
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0x0B || c == 0x0C) return 1;
    if (c < 0x80) return 0;
    // Decode one UTF-8 char and test Unicode White_Space.
    uint32_t cp = 0;
    size_t len = 0;
    if ((c & 0xE0) == 0xC0) {
        cp = c & 0x1Fu;
        len = 2;
    } else if ((c & 0xF0) == 0xE0) {
        cp = c & 0x0Fu;
        len = 3;
    } else if ((c & 0xF8) == 0xF0) {
        cp = c & 0x07u;
        len = 4;
    } else {
        return 0;
    }
    if (at + len > s.len) return 0;
    for (size_t k = 1; k < len; k++) cp = (cp << 6) | ((unsigned char)s.ptr[at + k] & 0x3Fu);
    bool ws = cp == 0x85 || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 ||
              cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
    return ws ? len : 0;
}

/// str::split_whitespace().collect::<Vec<_>>().join(" ")
static StrView split_whitespace_join(StrView s) {
    RfBuf out = RF_BUF_INIT;
    size_t i = 0;
    bool first = true;
    while (i < s.len) {
        size_t w = ws_len_at(s, i);
        if (w) {
            i += w;
            continue;
        }
        size_t start = i;
        while (i < s.len && ws_len_at(s, i) == 0) i++;
        if (!first) rf_buf_push_char(&out, ' ');
        rf_buf_push(&out, sv_make(s.ptr + start, i - start));
        first = false;
    }
    return rf_buf_view(&out);
}

static RfRwNode bounds_node(const GenericBounds *b) {
    Span sp = {0, 0};
    if (b->len) sp = span_to(generic_bound_span(&b->items[0]), generic_bound_span(&b->items[b->len - 1]));
    return rf_rw_bounds(b, sp);
}

static StrView type_annotation_separator(const RfConfig *config) { return rf_colon_spaces(config); }

static inline StrView sv_last_line_of(const StrViewVec *v) { return v->items[v->len - 1]; }

// ---------------------------------------------------------------------------
// impl Rewrite for ast::Local

static bool same_line_else_kw_and_brace(StrView init_str, const RfCtx *ctx, Span else_kw_span, RfShape init_shape);
static bool allow_single_line_let_else_block(StrView result, const Block *block);

// Statements of the form
// let pat: ty = init; or let pat: ty = init else { .. };
static RfResult rewrite_local_inner(const RfCtx *ctx, const Local *local, RfShape shape) {
    const RfConfig *config = ctx->config;

    if (rf_contains_skip(ctx, &local->attrs)) return rf_err(rf_error_skip());

    // FIXME(super_let): Implement formatting
    if (local->is_super) return rf_err(rf_error_skip());

    StrView attrs_str;
    RF_TRY(attrs_str, rf_rewrite_attrs(ctx, &local->attrs, shape));
    RfBuf result = RF_BUF_INIT;
    if (attrs_str.len == 0) {
        rf_buf_push_cstr(&result, "let ");
    } else {
        StrView r;
        RF_TRY(r, rf_combine_strs_with_missing_comments(
                      ctx, attrs_str, SV_LIT("let "),
                      rf_mk_sp(local->attrs.items[local->attrs.len - 1].span.hi, local->span.lo), shape, false));
        result = rf_buf_from(r);
    }
    size_t let_kw_offset = result.len - 4;

    // 4 = "let ".len()
    RfShape pat_shape0;
    TRY_SHAPE(pat_shape0, offset_left_r(shape, 4, rf_spanned_local(local)));
    // 1 = ;
    RfShape pat_shape;
    TRY_SHAPE(pat_shape, sub_width_r(pat_shape0, 1, rf_spanned_local(local)));
    StrView pat_str;
    RF_TRY(pat_str, rf_rewrite_pat(ctx, local->pat, pat_shape));

    rf_buf_push(&result, pat_str);

    // String that is placed within the assignment pattern and expression.
    RfBuf infix = RF_BUF_INIT;
    {
        if (local->ty) {
            StrView separator = type_annotation_separator(config);
            RfShape base = rf_contains_char(pat_str, '\n') ? rf_shape_with_max_width(shape, config) : shape;
            RfShape ty_shape0;
            TRY_SHAPE(ty_shape0, offset_left_r(base, rf_last_line_width(rf_buf_view(&result)) + separator.len,
                                               rf_spanned_local(local)));
            // 2 = ` =`
            RfShape ty_shape;
            TRY_SHAPE(ty_shape, sub_width_r(ty_shape0, 2, rf_spanned_local(local)));

            StrView rewrite;
            RF_TRY(rewrite, rf_rewrite_ty(ctx, local->ty, ty_shape));

            rf_buf_push(&infix, separator);
            rf_buf_push(&infix, rewrite);
        }

        if (local->kind != LocalKind_Decl) rf_buf_push_cstr(&infix, " =");
    }

    rf_buf_push(&result, rf_buf_view(&infix));

    if (local->kind != LocalKind_Decl && local->init) {
        const Expr *init = local->init;
        const Block *else_block = local->kind == LocalKind_InitElse ? local->els : NULL;
        // 1 = trailing semicolon;
        RfShape nested_shape;
        TRY_SHAPE(nested_shape, sub_width_r(shape, 1, rf_spanned_local(local)));

        {
            RfRwNode node = rf_rw_expr(init);
            RfRhsAssignKind kind = rf_rhs_of_expr(init);
            StrView r;
            RF_TRY(r, rf_rewrite_assign_rhs(ctx, rf_buf_view(&result), &node, &kind, nested_shape));
            result = rf_buf_from(r);
        }

        if (else_block) {
            const Block *block = else_block;
            Span else_kw_span = span_between(init->span, block->span);
            // Strip attributes and comments to check if newline is needed before the else
            // keyword from the initializer part. (#5901)
            RfStyleEdition style_edition = rf_config_style_edition(config);
            StrView init_str = style_edition >= RF_STYLE_2024 ? sv_tail(rf_buf_view(&result), let_kw_offset)
                                                              : rf_buf_view(&result);
            bool force_newline_else = rf_contains_char(pat_str, '\n') ||
                                      !same_line_else_kw_and_brace(init_str, ctx, else_kw_span, nested_shape);
            StrView else_kw = rf_rewrite_else_kw_with_comments(force_newline_else, true, ctx, else_kw_span, shape);
            rf_buf_push(&result, else_kw);

            // At this point we've written `let {pat} = {expr} else' into the buffer, and we
            // want to calculate up front if there's room to write the divergent block on the
            // same line. The available space varies based on indentation so we clamp the width
            // on the smaller of `shape.width` and `single_line_let_else_max_width`.
            size_t lelse = rf_config_single_line_let_else_max_width(config);
            size_t max_width = shape.width < lelse ? shape.width : lelse;

            // If available_space hits zero we know for sure this will be a multi-lined block
            StrView assign_str_with_else_kw = style_edition >= RF_STYLE_2024
                                                  ? sv_tail(rf_buf_view(&result), let_kw_offset)
                                                  : rf_buf_view(&result);
            size_t available_space = rf_sat_sub(max_width, assign_str_with_else_kw.len);

            bool allow_single_line = !force_newline_else && available_space > 0 &&
                                     allow_single_line_let_else_block(assign_str_with_else_kw, block);

            StrView rw_else_block;
            RF_TRY(rw_else_block, rf_rewrite_let_else_block(block, allow_single_line, ctx, shape));

            bool single_line_else = !rf_contains_char(rw_else_block, '\n');
            // +1 for the trailing `;`
            bool else_block_exceeds_width = rw_else_block.len + 1 > available_space;

            if (allow_single_line && single_line_else && else_block_exceeds_width) {
                // writing this on one line would exceed the available width
                // so rewrite the else block over multiple lines.
                RF_TRY(rw_else_block, rf_rewrite_let_else_block(block, false, ctx, shape));
            }

            rf_buf_push(&result, rw_else_block);
        }
    }

    rf_buf_push_char(&result, ';');
    return rf_ok(rf_buf_view(&result));
}

RfResult rf_rewrite_local(const RfCtx *ctx, const Local *x, RfShape shape) {
    rf_depth_enter(ctx->state);
    RfResult r = rewrite_local_inner(ctx, x, shape);
    rf_depth_leave(ctx->state);
    return r;
}

/// When the initializer expression is multi-lined, then the else keyword and opening brace of the
/// block ( i.e. "else {") should be put on the same line as the end of the initializer expression
/// if all the following are true:
///
/// 1. The initializer expression ends with one or more closing parentheses, square brackets,
///    or braces
/// 2. There is nothing else on that line
/// 3. That line is not indented beyond the indent on the first line of the let keyword
static bool same_line_else_kw_and_brace(StrView init_str, const RfCtx *ctx, Span else_kw_span, RfShape init_shape) {
    if (!rf_contains_char(init_str, '\n')) {
        // initializer expression is single lined. The "else {" can only be placed on the same line
        // as the initializer expression if there is enough room for it.
        // 7 = ` else {`
        return rf_sat_sub(init_shape.width, init_str.len) >= 7;
    }

    // 1. The initializer expression ends with one or more `)`, `]`, `}`.
    if (init_str.len == 0) return false;
    char last = init_str.ptr[init_str.len - 1];
    if (last != ')' && last != ']' && last != '}') return false;

    // 2. There is nothing else on that line
    // For example, there are no comments
    StrView else_kw_snippet = rf_trim(rf_ctx_snippet(ctx, else_kw_span));
    if (!sv_eq_cstr(else_kw_snippet, "else")) return false;

    // 3. The last line of the initializer expression is not indented beyond the `let` keyword
    StrView indent = rf_indent_to_string(init_shape.indent, ctx->config);
    StrViewVec ls = rf_lines(init_str);
    if (ls.len == 0) rf_panic("initializer expression is multi-lined", 0);
    StrView l = sv_last_line_of(&ls);
    if (!rf_starts_with(l, indent)) return false;
    l = sv_tail(l, indent.len);
    // !l.starts_with(char::is_whitespace)
    return rf_trim_start(l).len == l.len;
}

static bool allow_single_line_let_else_block(StrView result, const Block *block) {
    if (rf_contains_char(result, '\n')) return false;
    if (block->stmts.len <= 1) return true;
    return false;
}

// ---------------------------------------------------------------------------
// FnSig

/// Represents a fn's signature.
typedef struct {
    const FnDecl *decl;
    const Generics *generics;
    Extern ext;
    CoroutineKind coroutine_kind;
    Constness constness;
    Defaultness defaultness;
    Safety safety;
    const Visibility *visibility;
} ItemFnSig;

/// FnSig::from_method_sig / FnSig::from_fn_kind (identical for mep's flattened Item).
static ItemFnSig fn_sig_from_item(const Item *fn_item) {
    ItemFnSig s;
    memset(&s, 0, sizeof s);
    s.safety = fn_item->sig.header.safety;
    s.coroutine_kind = fn_item->sig.header.coroutine_kind;
    s.constness = fn_item->sig.header.constness;
    s.defaultness = fn_item->defaultness;
    s.ext = fn_item->sig.header.ext;
    s.decl = fn_item->sig.decl;
    s.generics = &fn_item->generics;
    s.visibility = &fn_item->vis;
    return s;
}

static StrView fn_sig_to_str(const ItemFnSig *s, const RfCtx *ctx) {
    RfBuf result = RF_BUF_INIT;
    // Vis defaultness constness unsafety abi.
    rf_buf_push(&result, rf_format_visibility(ctx, s->visibility));
    rf_buf_push(&result, rf_format_defaultness(&s->defaultness));
    rf_buf_push(&result, rf_format_constness(&s->constness));
    rf_buf_push(&result, rf_format_coro(&s->coroutine_kind));
    rf_buf_push(&result, rf_format_safety(&s->safety));
    rf_buf_push(&result, rf_format_extern(ctx, &s->ext, rf_config_force_explicit_abi(ctx->config)));
    return rf_buf_view(&result);
}

/// Kind of spaces to put before `where`.
typedef enum {
    /// A single space.
    WCS_SPACE,
    /// A new line.
    WCS_NEWLINE,
    /// Nothing.
    WCS_NONE,
} WhereClauseSpace;

typedef struct {
    bool suppress_comma;  // Force no trailing comma
    WhereClauseSpace snuggle;
    bool allow_single_line;  // Try single line where-clause instead of vertical layout
    bool veto_single_line;   // Disallow a single-line where-clause.
} WhereClauseOption;

static WhereClauseOption wco_default(void) {
    WhereClauseOption o = {false, WCS_NEWLINE, false, false};
    return o;
}
static WhereClauseOption wco_new(bool suppress_comma, WhereClauseSpace snuggle) {
    WhereClauseOption o = wco_default();
    o.suppress_comma = suppress_comma;
    o.snuggle = snuggle;
    return o;
}
static WhereClauseOption wco_snuggled(StrView current) {
    WhereClauseOption o = wco_default();
    o.snuggle = rf_last_line_width(current) == 1 ? WCS_SPACE : WCS_NEWLINE;
    return o;
}

typedef enum { BRACE_POS_NONE, BRACE_POS_AUTO, BRACE_POS_FORCE_SAME_LINE } BracePos;

typedef struct {
    StrView prefix;
    Ident ident;
    const Visibility *vis;
    const VariantData *def;
    const Generics *generics;  // Option
    Span span;
} StructParts;

typedef struct {
    StrView prefix;
    Safety safety;
    const Visibility *vis;
    Ident ident;
    const Generics *generics;  // Option
    const Ty *ty;
    Mutability mutability;
    const Expr *expr_opt;
    bool has_defaultness;
    Defaultness defaultness;
    Span span;
} StaticParts;

typedef struct {
    const RfCtx *context;
    RfIndent indent;
    const Generics *generics;
    const WhereClause *after_where_clause;
    Ident ident;
    Span span;
} TyAliasRewriteInfo;

/// rewrite_fn_base's (result, ends_with_comment, force_new_line_for_brace).
typedef struct {
    StrView result;
    bool ends_with_comment;
    bool force_new_line_for_brace;
} FnBase;
RF_RESULT_TYPE(FnBaseResult, FnBase);

static RfResult rewrite_where_clause(const RfCtx *ctx, const WhereClause *where_clause, BraceStyle brace_style_,
                                     RfShape shape, bool on_new_line, StrView terminator, RfOptU32 span_end,
                                     uint32_t span_end_before_where, WhereClauseOption where_clause_option);
static RfResult rewrite_generics(const RfCtx *ctx, StrView ident, const Generics *generics, RfShape shape);
static RfOpt format_generics(const RfCtx *ctx, const Generics *generics, BraceStyle brace_style_, BracePos brace_pos,
                             RfIndent offset, Span span, size_t used_width);
static StrView format_header(const RfCtx *ctx, StrView item_name, Ident ident, const Visibility *vis,
                             RfIndent offset);
static FnBaseResult rewrite_fn_base(const RfCtx *ctx, RfIndent indent, Ident ident, const ItemFnSig *fn_sig,
                                    Span span, RfFnBraceStyle fn_brace_style);
static RfFnBraceStyle newline_for_brace(const RfConfig *config, const WhereClause *where_clause);
static RfOpt format_struct(const RfCtx *ctx, const StructParts *struct_parts, RfIndent offset,
                           RfOptSize one_line_width);
static void format_empty_struct_or_tuple(const RfCtx *ctx, Span span, RfIndent offset, RfBuf *result,
                                         StrView opener, StrView closer);
static RfResult rewrite_foreign_item(const RfCtx *ctx, const Item *item, RfShape shape);

// ---------------------------------------------------------------------------
// FmtVisitor methods (items.rs `impl FmtVisitor`)

// items.rs's private `Item` (only built from a foreign mod).
typedef struct {
    Safety safety;
    StrView abi;
    const ItemPtrVec *body;
    Span span;
} ForeignModItem;

// FmtVisitor::format_item
static void format_item(RfVisitor *v, const ForeignModItem *item) {
    rf_buf_push(&v->buffer, rf_format_safety(&item->safety));
    rf_buf_push(&v->buffer, item->abi);

    StrView snippet = rf_visitor_snippet(v, item->span);
    RfOptSize bp = rf_find_uncommented(snippet, SV_LIT("{"));
    if (!bp.has) rf_panic("format_item: no `{`", item->span.lo);
    size_t brace_pos = bp.v;

    rf_visitor_push_str(v, SV_LIT("{"));
    if (item->body->len != 0 || rf_contains_comment(sv_tail(snippet, brace_pos))) {
        // FIXME: this skips comments between the extern keyword and the opening
        // brace.
        v->last_pos = item->span.lo + (uint32_t)brace_pos + 1;
        v->block_indent = rf_indent_block_indent(v->block_indent, v->config);

        if (item->body->len != 0) {
            // format_body_element
            for (size_t i = 0; i < item->body->len; i++) rf_visitor_visit_foreign_item(v, item->body->items[i]);
        }

        rf_visitor_format_missing_no_indent(v, item->span.hi - 1);
        v->block_indent = rf_indent_block_unindent(v->block_indent, v->config);
        StrView indent_str = rf_indent_to_string(v->block_indent, v->config);
        rf_visitor_push_str(v, indent_str);
    }

    rf_visitor_push_str(v, SV_LIT("}"));
    v->last_pos = item->span.hi;
}

void rf_format_foreign_mod(RfVisitor *v, const Item *item) {
    // Item::from_foreign_mod
    ForeignModItem fm;
    fm.safety = item->safety;
    Extern ext;  // ast::Extern::from_abi(fm.abi, DUMMY_SP)
    memset(&ext, 0, sizeof ext);
    if (item->has_abi) {
        ext.kind = Extern_Explicit;
        ext.abi = item->abi;
    } else {
        ext.kind = Extern_Implicit;
    }
    RfCtx ctx = rf_visitor_get_context(v);
    fm.abi = rf_format_extern(&ctx, &ext, rf_config_force_explicit_abi(v->config));
    fm.body = &item->items;
    fm.span = item->span;
    format_item(v, &fm);
}

// FmtVisitor::format_foreign_item
void rf_visitor_visit_foreign_item(RfVisitor *v, const Item *item) {
    RfCtx ctx = rf_visitor_get_context(v);
    RfOpt rewrite = rf_opt(rewrite_foreign_item(&ctx, item, rf_visitor_shape(v)));
    uint32_t hi = item->span.hi;
    Span span = item->attrs.len == 0 ? item->span : rf_mk_sp(item->attrs.items[0].span.lo, hi);
    rf_visitor_push_rewrite(v, span, rewrite);
    v->last_pos = hi;
}

RfFnBeforeBlock rf_rewrite_fn_before_block(RfVisitor *v, RfIndent indent, const Item *fn_item, Span span) {
    RfFnBeforeBlock out;
    out.has = false;
    out.s = sv_make("", 0);
    out.brace_style = RF_FN_BRACE_NONE;

    RfCtx context = rf_visitor_get_context(v);
    ItemFnSig fn_sig = fn_sig_from_item(fn_item);

    RfFnBraceStyle fn_brace_style = newline_for_brace(v->config, &fn_sig.generics->where_clause);
    FnBaseResult r = rewrite_fn_base(&context, indent, fn_item->ident, &fn_sig, span, fn_brace_style);
    if (!r.ok) return out;
    StrView result = r.v.result;
    bool force_newline_brace = r.v.force_new_line_for_brace;

    // 2 = ` {`
    if (brace_style(v->config) == BRACE_ALWAYS_NEXT_LINE || force_newline_brace ||
        rf_last_line_width(result) + 2 > rf_visitor_shape(v).width) {
        fn_brace_style = RF_FN_BRACE_NEXT_LINE;
    }

    out.has = true;
    out.s = result;
    out.brace_style = fn_brace_style;
    return out;
}

RfResult rf_rewrite_required_fn(RfVisitor *v, RfIndent indent, const Item *fn_item, Span span_in) {
    // Drop semicolon or it will be interpreted as comment.
    Span span = rf_mk_sp(span_in.lo, span_in.hi - 1);
    RfCtx context = rf_visitor_get_context(v);

    ItemFnSig sig = fn_sig_from_item(fn_item);
    FnBaseResult base = rewrite_fn_base(&context, indent, fn_item->ident, &sig, span, RF_FN_BRACE_NONE);
    if (!base.ok) return rf_err(base.err);
    RfBuf result = rf_buf_from(base.v.result);
    bool ends_with_comment = base.v.ends_with_comment;

    // If `result` ends with a comment, then remember to add a newline
    if (ends_with_comment) rf_buf_push(&result, rf_indent_to_string_with_newline(indent, context.config));

    // Re-attach semicolon
    rf_buf_push_char(&result, ';');

    return rf_ok(rf_buf_view(&result));
}

RfOpt rf_single_line_fn(const RfVisitor *v, StrView fn_str, const Block *block, const AttrVec *inner_attrs) {
    if (rf_contains_char(fn_str, '\n') || (inner_attrs && inner_attrs->len != 0)) return rf_none();

    RfCtx context = rf_visitor_get_context(v);

    if (rf_config_empty_item_single_line(v->config) && rf_is_empty_block(&context, block, NULL) &&
        rf_indent_width(v->block_indent) + fn_str.len + 3 <= rf_config_max_width(v->config) &&
        !rf_last_line_contains_single_line_comment(fn_str)) {
        return rf_some(rf_concat(fn_str, SV_LIT(" {}")));
    }

    // non-default config: fn_single_line (false: the one-statement body form is never used).
    return rf_none();
}

static RfOpt rewrite_static(const RfCtx *ctx, const StaticParts *static_parts, RfIndent offset);

void rf_visit_static(RfVisitor *v, const Item *item) {
    // StaticParts::from_item / from_trait_item / from_impl_item
    StaticParts sp;
    memset(&sp, 0, sizeof sp);
    if (item->kind == RUST_AST_ITEM_Static) {
        sp.prefix = SV_LIT("static");
        sp.safety = item->safety;
        sp.mutability = item->mutbl;
        sp.generics = NULL;
    } else if (item->kind == RUST_AST_ITEM_Const) {
        sp.has_defaultness = true;
        sp.defaultness = item->defaultness;
        sp.prefix = item->type_const ? SV_LIT("type const") : SV_LIT("const");
        memset(&sp.safety, 0, sizeof sp.safety);
        sp.mutability = Mutability_Not;
        sp.generics = &item->generics;
    } else {
        rf_panic("visit_static: not a static or const item", item->span.lo);
    }
    sp.vis = &item->vis;
    sp.ident = item->ident;
    sp.ty = item->ty;
    sp.expr_opt = item->expr;
    sp.span = item->span;

    RfCtx ctx = rf_visitor_get_context(v);
    RfOpt rewrite = rewrite_static(&ctx, &sp, v->block_indent);
    rf_visitor_push_rewrite(v, sp.span, rewrite);
}

// StructParts::from_item
static StructParts struct_parts_from_item(const Item *item) {
    StructParts p;
    memset(&p, 0, sizeof p);
    if (item->kind == RUST_AST_ITEM_Struct)
        p.prefix = SV_LIT("struct ");
    else if (item->kind == RUST_AST_ITEM_Union)
        p.prefix = SV_LIT("union ");
    else
        rf_panic("StructParts::from_item: not a struct or union", item->span.lo);
    p.ident = item->ident;
    p.vis = &item->vis;
    p.def = &item->data;
    p.generics = &item->generics;
    p.span = item->span;
    return p;
}

void rf_visit_struct(RfVisitor *v, const Item *item) {
    StructParts struct_parts = struct_parts_from_item(item);
    bool is_tuple = struct_parts.def->kind == VariantData_Tuple;
    RfCtx ctx = rf_visitor_get_context(v);
    RfOptSize no_width = {false, 0};
    RfOpt rewrite = format_struct(&ctx, &struct_parts, v->block_indent, no_width);
    if (rewrite.has && is_tuple) rewrite.v = rf_concat(rewrite.v, SV_LIT(";"));
    rf_visitor_push_rewrite(v, struct_parts.span, rewrite);
}

static RfOpt format_variant_list(RfVisitor *v, const Item *enum_item, uint32_t body_lo, uint32_t body_hi);

void rf_visit_enum(RfVisitor *v, const Item *item) {
    Ident ident = item->ident;
    const Generics *generics = &item->generics;
    Span span = item->span;
    const VariantPtrVec *variants = &item->variants;

    RfCtx ctx1 = rf_visitor_get_context(v);
    StrView enum_header = format_header(&ctx1, SV_LIT("enum "), ident, &item->vis, v->block_indent);
    rf_visitor_push_str(v, enum_header);

    StrView enum_snippet = rf_visitor_snippet(v, span);
    RfOptSize bp = rf_find_uncommented(enum_snippet, SV_LIT("{"));
    if (!bp.has) rf_panic("visit_enum: no `{`", span.lo);
    uint32_t body_start = span.lo + (uint32_t)bp.v + 1;
    RfCtx ctx2 = rf_visitor_get_context(v);
    RfOpt generics_str = format_generics(&ctx2, generics, brace_style(v->config),
                                         variants->len == 0 ? BRACE_POS_FORCE_SAME_LINE : BRACE_POS_AUTO,
                                         v->block_indent,
                                         // make a span that starts right after `enum Foo`
                                         rf_mk_sp(ident.span.hi, body_start), rf_last_line_width(enum_header));
    if (!generics_str.has) rf_panic("visit_enum: format_generics failed", span.lo);
    rf_visitor_push_str(v, generics_str.v);

    v->last_pos = body_start;

    RfOpt rw = format_variant_list(v, item, body_start, span.hi);
    if (rw.has && variants->len == 0) {
        rf_visitor_push_str(v, rw.v);
    } else {
        rf_visitor_push_rewrite(v, rf_mk_sp(body_start, span.hi), rw);
        v->block_indent = rf_indent_block_unindent(v->block_indent, v->config);
    }
}

static RfOpt format_variant(const RfVisitor *v, const Variant *field, size_t one_line_width,
                            size_t pad_discrim_ident_to);

typedef struct {
    RfVisitor *v;
    const VariantPtrVec *variants;
    size_t one_line_width;
    size_t pad_discrim_ident_to;
} VariantListEnv;

static uint32_t variant_lo(void *env, size_t i) {
    VariantListEnv *e = env;
    const Variant *f = e->variants->items[i];
    return f->attrs.len != 0 ? f->attrs.items[0].span.lo : f->span.lo;
}
static uint32_t variant_hi(void *env, size_t i) {
    VariantListEnv *e = env;
    return e->variants->items[i]->span.hi;
}
static RfResult variant_item(void *env, size_t i) {
    VariantListEnv *e = env;
    return rf_unknown_error(format_variant(e->v, e->variants->items[i], e->one_line_width, e->pad_discrim_ident_to));
}

static RfListItemVec variant_itemize_list_with(VariantListEnv *env, size_t one_line_width, uint32_t body_lo,
                                               uint32_t body_hi) {
    env->one_line_width = one_line_width;
    return rf_itemize_list(env->v->snippet_provider, env->variants->len, SV_LIT("}"), SV_LIT(","), variant_lo,
                           variant_hi, variant_item, env, body_lo, body_hi, false);
}

// Format the body of an enum definition
static RfOpt format_variant_list(RfVisitor *v, const Item *enum_item, uint32_t body_lo, uint32_t body_hi) {
    const VariantPtrVec *variants = &enum_item->variants;
    if (variants->len == 0) {
        RfBuf buffer = RF_BUF_INIT;
        // 1 = "}"
        Span span = rf_mk_sp(body_lo, body_hi - 1);
        RfCtx ctx = rf_visitor_get_context(v);
        format_empty_struct_or_tuple(&ctx, span, v->block_indent, &buffer, SV_LIT(""), SV_LIT("}"));
        return rf_some(rf_buf_view(&buffer));
    }
    RfBuf result = RF_BUF_INIT;
    RfIndent original_offset = v->block_indent;
    v->block_indent = rf_indent_block_indent(v->block_indent, v->config);

    // If enum variants have discriminants, try to vertically align those,
    // provided the discrims are not shifted too much  to the right
    size_t align_threshold = rf_config_enum_discrim_align_threshold(v->config);
    RfSizeVec discr_ident_lens = {NULL, 0, 0};
    {
        RfCtx ctx = rf_visitor_get_context(v);
        for (size_t i = 0; i < variants->len; i++) {
            const Variant *var = variants->items[i];
            if (var->disr_expr) rf_push(&discr_ident_lens, rf_rewrite_ident(&ctx, &var->ident).len);
        }
    }
    // cut the list at the point of longest discrim shorter than the threshold
    // All of the discrims under the threshold will get padded, and all above - left as is.
    size_t pad_discrim_ident_to = 0;
    for (size_t i = 0; i < discr_ident_lens.len; i++) {
        size_t l = discr_ident_lens.items[i];
        if (l <= align_threshold && l > pad_discrim_ident_to) pad_discrim_ident_to = l;
    }

    VariantListEnv env = {v, variants, 0, pad_discrim_ident_to};
    RfListItemVec items =
        variant_itemize_list_with(&env, rf_config_struct_variant_width(v->config), body_lo, body_hi);

    // If one of the variants use multiple lines, use multi-lined formatting for all variants.
    bool has_multiline_variant = false, has_single_line_variant = false;
    for (size_t i = 0; i < items.len; i++) {
        if (rf_contains_char(rf_list_item_inner_as_ref(&items.items[i]), '\n'))
            has_multiline_variant = true;
        else
            has_single_line_variant = true;
    }
    if (has_multiline_variant && has_single_line_variant) items = variant_itemize_list_with(&env, 0, body_lo, body_hi);

    RfShape shape;
    TRY_OPT_SHAPE(shape, rf_shape_sub_width(rf_visitor_shape(v), 2));
    RfListFormatting fmt = rf_list_formatting_new(shape, v->config);
    fmt.trailing_separator = trailing_comma(v->config);
    fmt.preserve_newline = true;

    StrView list;
    TRY_OPT_RES(list, rf_write_list(&items, &fmt));
    rf_buf_push(&result, list);
    rf_buf_push(&result, rf_indent_to_string_with_newline(original_offset, v->config));
    rf_buf_push_char(&result, '}');
    return rf_some(rf_buf_view(&result));
}

static Span enum_variant_span(const Variant *variant, const RfCtx *ctx);

// Variant of an enum.
static RfOpt format_variant(const RfVisitor *v, const Variant *field, size_t one_line_width,
                            size_t pad_discrim_ident_to) {
    {
        RfCtx c = rf_visitor_get_context(v);
        if (rf_contains_skip(&c, &field->attrs)) {
            uint32_t lo = field->attrs.items[0].span.lo;
            Span span = rf_mk_sp(lo, field->span.hi);
            return rf_some(rf_visitor_snippet(v, span));
        }
    }

    RfCtx context = rf_visitor_get_context(v);
    RfShape shape = rf_visitor_shape(v);
    StrView attrs_str;
    if (rf_config_style_edition(context.config) >= RF_STYLE_2024) {
        TRY_OPT_RES(attrs_str, rf_rewrite_attrs(&context, &field->attrs, shape));
    } else {
        // StyleEdition::Edition20{15|18|21} formatting that was off by 1. See issue #5801
        RfShape s1;
        TRY_OPT_SHAPE(s1, rf_shape_sub_width(shape, 1));
        TRY_OPT_RES(attrs_str, rf_rewrite_attrs(&context, &field->attrs, s1));
    }
    // sub_width(1) to take the trailing comma into account
    TRY_OPT_SHAPE(shape, rf_shape_sub_width(shape, 1));

    uint32_t lo = field->attrs.len == 0 ? field->span.lo : field->attrs.items[field->attrs.len - 1].span.hi;
    Span span = rf_mk_sp(lo, field->span.lo);

    StrView variant_body = sv_make("", 0);
    switch (field->data.kind) {
    case VariantData_Tuple:
    case VariantData_Struct: {
        // StructParts::from_variant
        StructParts sp;
        memset(&sp, 0, sizeof sp);
        sp.prefix = SV_LIT("");
        sp.ident = field->ident;
        sp.vis = &k_default_visibility;
        sp.def = &field->data;
        sp.generics = NULL;
        sp.span = enum_variant_span(field, &context);
        RfOptSize w = {true, one_line_width};
        RF_TRY_OPT(variant_body, format_struct(&context, &sp, v->block_indent, w));
        break;
    }
    case VariantData_Unit: variant_body = rf_rewrite_ident(&context, &field->ident); break;
    default: break;
    }

    if (field->disr_expr) {
        // format!("{variant_body:pad_discrim_ident_to$} =")
        RfBuf lhs = rf_buf_from(variant_body);
        size_t n = char_count(variant_body);
        for (size_t k = n; k < pad_discrim_ident_to; k++) rf_buf_push_char(&lhs, ' ');
        rf_buf_push_cstr(&lhs, " =");
        const Expr *ex = field->disr_expr->value;
        RfRwNode node = rf_rw_expr(ex);
        RfRhsAssignKind kind = rf_rhs_of_expr(ex);
        TRY_OPT_RES(variant_body, rf_rewrite_assign_rhs_with(&context, rf_buf_view(&lhs), &node, shape, &kind,
                                                             RF_RHS_TACTICS_ALLOW_OVERFLOW));
    }

    return rf_opt(rf_combine_strs_with_missing_comments(&context, attrs_str, variant_body, span, shape, false));
}

// FmtVisitor::visit_impl_items
static void visit_impl_items(RfVisitor *v, const ItemPtrVec *items) {
    // non-default config: reorder_impl_items (false: items keep their order).
    for (size_t i = 0; i < items->len; i++) rf_visitor_visit_impl_item(v, items->items[i]);
}

// ---------------------------------------------------------------------------
// impl

RF_RESULT_TYPE(BoolResult, bool);

static RfResult format_impl_ref_and_type(const RfCtx *ctx, const Item *item, RfIndent offset);
static BoolResult is_impl_single_line(const RfCtx *ctx, const ItemPtrVec *items, StrView result,
                                      StrView where_clause_str, const Item *item);

static RfResult format_impl_inner(const RfCtx *ctx, const Item *item, RfIndent offset) {
    const RfConfig *config = ctx->config;
    const Generics *generics = &item->generics;
    const Ty *self_ty = item->ty;
    const ItemPtrVec *items = &item->items;

    RfBuf result = RF_BUF_INIT;
    StrView ref_and_type;
    RF_TRY(ref_and_type, format_impl_ref_and_type(ctx, item, offset));
    StrView sep = rf_indent_to_string_with_newline(offset, config);
    rf_buf_push(&result, ref_and_type);

    size_t where_budget = rf_contains_char(rf_buf_view(&result), '\n')
                              ? rf_config_max_width(config)
                              : rf_ctx_budget(ctx, rf_last_line_width(rf_buf_view(&result)));

    WhereClauseOption option = wco_snuggled(ref_and_type);
    StrView snippet = rf_ctx_snippet(ctx, item->span);
    RfOptSize op = rf_find_uncommented(snippet, SV_LIT("{"));
    if (!op.has) return rf_err_unknown();
    size_t open_pos = op.v + 1;
    if (!rf_contains_comment(sv_tail(snippet, open_pos)) && items->len == 0 &&
        generics->where_clause.predicates.len == 1 && !rf_contains_char(rf_buf_view(&result), '\n')) {
        option.suppress_comma = true;
        option.snuggle = WCS_SPACE;
        option.allow_single_line = true;
    }

    Span missing_span = rf_mk_sp(self_ty->span.hi, item->span.hi);
    RfOptU32 where_span_end = rf_sp_opt_span_before(ctx->snippet_provider, missing_span, SV_LIT("{"));
    StrView where_clause_str;
    RF_TRY(where_clause_str,
           rewrite_where_clause(ctx, &generics->where_clause, brace_style(config),
                                rf_shape_legacy(where_budget, rf_indent_block_only(offset)), false, SV_LIT("{"),
                                where_span_end, self_ty->span.hi, option));

    // If there is no where-clause, we may have missing comments between the trait name and
    // the opening brace.
    if (generics->where_clause.predicates.len == 0) {
        if (where_span_end.has) {
            RfResult mc = rf_recover_missing_comment_in_span(rf_mk_sp(self_ty->span.hi, where_span_end.v),
                                                             rf_shape_indented(offset, config), ctx,
                                                             rf_last_line_width(rf_buf_view(&result)));
            if (mc.ok && mc.v.len != 0) rf_buf_push(&result, mc.v);
        }
    }

    BoolResult single_line = is_impl_single_line(ctx, items, rf_buf_view(&result), where_clause_str, item);
    if (!single_line.ok) return rf_err(single_line.err);
    if (single_line.v) {
        rf_buf_push(&result, where_clause_str);
        if (rf_contains_char(where_clause_str, '\n')) {
            // If there is only one where-clause predicate
            // and the where-clause spans multiple lines,
            // then recover the suppressed comma in single line where-clause formatting
            if (generics->where_clause.predicates.len == 1) rf_buf_push_char(&result, ',');
        }
        if (rf_contains_char(where_clause_str, '\n') ||
            rf_last_line_contains_single_line_comment(rf_buf_view(&result))) {
            rf_buf_push(&result, sep);
            rf_buf_push_char(&result, '{');
            rf_buf_push(&result, sep);
            rf_buf_push_char(&result, '}');
        } else {
            rf_buf_push_cstr(&result, " {}");
        }
        return rf_ok(rf_buf_view(&result));
    }

    rf_buf_push(&result, where_clause_str);

    bool need_newline = rf_last_line_contains_single_line_comment(rf_buf_view(&result)) ||
                        rf_contains_char(rf_buf_view(&result), '\n');
    BraceStyle bs = brace_style(config);
    if (need_newline) {
        rf_buf_push(&result, sep);
    } else if (bs == BRACE_ALWAYS_NEXT_LINE) {
        rf_buf_push(&result, sep);
    } else if (bs == BRACE_PREFER_SAME_LINE) {
        rf_buf_push_char(&result, ' ');
    } else {  // SameLineWhere
        if (where_clause_str.len != 0)
            rf_buf_push(&result, sep);
        else
            rf_buf_push_char(&result, ' ');
    }

    rf_buf_push_char(&result, '{');
    // this is an impl body snippet(impl SampleImpl { /* here */ })
    uint32_t lo = self_ty->span.hi > generics->where_clause.span.hi ? self_ty->span.hi : generics->where_clause.span.hi;
    StrView snippet2 = rf_ctx_snippet(ctx, rf_mk_sp(lo, item->span.hi));
    RfOptSize op2 = rf_find_uncommented(snippet2, SV_LIT("{"));
    if (!op2.has) return rf_err_unknown();
    size_t open_pos2 = op2.v + 1;
    if (items->len != 0 || rf_contains_comment(sv_tail(snippet2, open_pos2))) {
        RfVisitor visitor = rf_visitor_from_context(ctx);
        RfIndent item_indent = rf_indent_block_indent(rf_indent_block_only(offset), config);
        visitor.block_indent = item_indent;
        visitor.last_pos = lo + (uint32_t)open_pos2;

        (void)rf_visitor_visit_attrs(&visitor, &item->attrs, AttrStyle_Inner);
        visit_impl_items(&visitor, items);

        rf_visitor_format_missing(&visitor, item->span.hi - 1);

        StrView inner_indent_str = rf_indent_to_string_with_newline(visitor.block_indent, config);
        StrView outer_indent_str = rf_indent_to_string_with_newline(rf_indent_block_only(offset), config);

        rf_buf_push(&result, inner_indent_str);
        rf_buf_push(&result, rf_trim(rf_buf_view(&visitor.buffer)));
        rf_buf_push(&result, outer_indent_str);
        rf_visitor_drop(&visitor);
    } else if (need_newline || !rf_config_empty_item_single_line(config)) {
        rf_buf_push(&result, sep);
    }

    rf_buf_push_char(&result, '}');

    return rf_ok(rf_buf_view(&result));
}

RfResult rf_format_impl(const RfCtx *ctx, const Item *item, RfIndent offset) {
    rf_depth_enter(ctx->state);
    RfResult r = format_impl_inner(ctx, item, offset);
    rf_depth_leave(ctx->state);
    return r;
}

static BoolResult is_impl_single_line(const RfCtx *ctx, const ItemPtrVec *items, StrView result,
                                      StrView where_clause_str, const Item *item) {
    BoolResult out;
    out.ok = false;
    out.v = false;
    out.err = rf_error_unknown();
    StrView snippet = rf_ctx_snippet(ctx, item->span);
    RfOptSize op = rf_find_uncommented(snippet, SV_LIT("{"));
    if (!op.has) return out;
    size_t open_pos = op.v + 1;

    out.ok = true;
    out.v = rf_config_empty_item_single_line(ctx->config) && items->len == 0 && !rf_contains_char(result, '\n') &&
            result.len + where_clause_str.len <= rf_config_max_width(ctx->config) &&
            !rf_contains_comment(sv_tail(snippet, open_pos));
    return out;
}

static RfShapeResult generics_shape_from_config(const RfConfig *config, RfShape shape, size_t offset, Span span);
static RfResult rewrite_trait_ref_offset(const RfCtx *ctx, const Path *trait_ref, RfIndent offset,
                                         StrView polarity_str, size_t result_len);

static RfResult format_impl_ref_and_type(const RfCtx *ctx, const Item *item, RfIndent offset) {
    const RfConfig *config = ctx->config;
    const Generics *generics = &item->generics;
    bool of_trait = item->of_trait;
    const Ty *self_ty = item->ty;
    Constness constness = item->constness;
    RfBuf result = RF_BUF_INIT;

    rf_buf_push(&result, rf_format_visibility(ctx, &item->vis));

    if (of_trait) {
        rf_buf_push(&result, rf_format_defaultness(&item->defaultness));
        rf_buf_push(&result, rf_format_safety(&item->safety));
    } else {
        rf_buf_push(&result, rf_format_constness(&constness));
    }

    RfShape shape;
    if (rf_config_style_edition(config) >= RF_STYLE_2024) {
        shape = rf_shape_indented(rf_indent_add_usize(offset, rf_last_line_width(rf_buf_view(&result))), config);
    } else {
        TRY_SHAPE(shape, generics_shape_from_config(
                             config,
                             rf_shape_indented(rf_indent_add_usize(offset, rf_last_line_width(rf_buf_view(&result))),
                                               config),
                             0, item->span));
    }
    StrView generics_str;
    RF_TRY(generics_str, rewrite_generics(ctx, SV_LIT("impl"), generics, shape));
    rf_buf_push(&result, generics_str);

    size_t trait_ref_overhead;
    if (of_trait) {
        rf_buf_push(&result, rf_format_constness_right(&constness));
        StrView polarity_str = item->negative ? SV_LIT("!") : SV_LIT("");
        size_t result_len = rf_last_line_width(rf_buf_view(&result));
        StrView tr;
        RF_TRY(tr, rewrite_trait_ref_offset(ctx, item->trait_ref, offset, polarity_str, result_len));
        rf_buf_push(&result, tr);
        trait_ref_overhead = 4;  // " for".len()
    } else {
        trait_ref_overhead = 0;
    }

    // Try to put the self type in a single line.
    size_t curly_brace_overhead;
    if (generics->where_clause.predicates.len == 0) {
        // If there is no where-clause adapt budget for type formatting to take space and curly
        // brace into account.
        curly_brace_overhead = brace_style(config) == BRACE_ALWAYS_NEXT_LINE ? 0 : 2;
    } else {
        curly_brace_overhead = 0;
    }
    size_t used_space = rf_last_line_width(rf_buf_view(&result)) + trait_ref_overhead + curly_brace_overhead;
    // 1 = space before the type.
    size_t budget = rf_ctx_budget(ctx, used_space + 1);
    RfOpt self_ty_str = rf_opt(rf_rewrite_ty(ctx, self_ty, rf_shape_legacy(budget, offset)));
    if (self_ty_str.has) {
        if (!rf_contains_char(self_ty_str.v, '\n')) {
            if (of_trait)
                rf_buf_push_cstr(&result, " for ");
            else
                rf_buf_push_char(&result, ' ');
            rf_buf_push(&result, self_ty_str.v);
            return rf_ok(rf_buf_view(&result));
        }
    }

    // Couldn't fit the self type on a single line, put it on a new line.
    rf_buf_push_char(&result, '\n');
    // Add indentation of one additional tab.
    RfIndent new_line_offset = rf_indent_block_indent(offset, config);
    rf_buf_push(&result, rf_indent_to_string(new_line_offset, config));
    if (of_trait) rf_buf_push_cstr(&result, "for ");
    size_t budget2 = rf_ctx_budget(ctx, rf_last_line_width(rf_buf_view(&result)));
    // non-default config: indent_style = Visual (type_offset = new_line_offset + trait_ref_overhead)
    RfIndent type_offset = new_line_offset;
    StrView ty_str;
    RF_TRY(ty_str, rf_rewrite_ty(ctx, self_ty, rf_shape_legacy(budget2, type_offset)));
    rf_buf_push(&result, ty_str);
    return rf_ok(rf_buf_view(&result));
}

// items.rs's rewrite_trait_ref (the 5-argument one; types.rs's is impl Rewrite for TraitRef).
static RfResult rewrite_trait_ref_offset(const RfCtx *ctx, const Path *trait_ref, RfIndent offset,
                                         StrView polarity_str, size_t result_len) {
    const RfConfig *config = ctx->config;
    // 1 = space between generics and trait_ref
    size_t used_space = 1 + polarity_str.len + result_len;
    RfShape shape = rf_shape_indented(rf_indent_add_usize(offset, used_space), config);
    RfResult trait_ref_str = rf_rewrite_trait_ref(ctx, trait_ref, shape);
    if (trait_ref_str.ok) {
        if (!rf_contains_char(trait_ref_str.v, '\n'))
            return rf_ok(rf_concat3(SV_LIT(" "), polarity_str, trait_ref_str.v));
    }
    // We could not make enough space for trait_ref, so put it on new line.
    RfIndent offset2 = rf_indent_block_indent(offset, config);
    RfShape shape2 = rf_shape_indented(offset2, config);
    StrView trait_ref_str2;
    RF_TRY(trait_ref_str2, rf_rewrite_trait_ref(ctx, trait_ref, shape2));
    return rf_ok(rf_concat3(rf_indent_to_string_with_newline(offset2, config), polarity_str, trait_ref_str2));
}

static Span enum_variant_span(const Variant *variant, const RfCtx *ctx) {
    if (variant->disr_expr) {
        Span span_before_consts = span_until(variant->span, variant->disr_expr->value->span);
        uint32_t hi = 0;
        switch (variant->data.kind) {
        case VariantData_Struct:
            hi = rf_sp_span_after_last(ctx->snippet_provider, span_before_consts, SV_LIT("}"));
            break;
        case VariantData_Tuple:
            hi = rf_sp_span_after_last(ctx->snippet_provider, span_before_consts, SV_LIT(")"));
            break;
        case VariantData_Unit: hi = variant->ident.span.hi; break;
        default: break;
        }
        return rf_mk_sp(span_before_consts.lo, hi);
    }
    return variant->span;
}

static RfOpt format_unit_struct(const RfCtx *ctx, const StructParts *p, RfIndent offset);
static RfOpt format_tuple_struct(const RfCtx *ctx, const StructParts *struct_parts, const FieldDefPtrVec *fields,
                                 RfIndent offset);
static RfOpt format_struct_struct(const RfCtx *ctx, const StructParts *struct_parts, const FieldDefPtrVec *fields,
                                  RfIndent offset, RfOptSize one_line_width);

static RfOpt format_struct(const RfCtx *ctx, const StructParts *struct_parts, RfIndent offset,
                           RfOptSize one_line_width) {
    switch (struct_parts->def->kind) {
    case VariantData_Unit: return format_unit_struct(ctx, struct_parts, offset);
    case VariantData_Tuple: return format_tuple_struct(ctx, struct_parts, &struct_parts->def->fields, offset);
    case VariantData_Struct:
        return format_struct_struct(ctx, struct_parts, &struct_parts->def->fields, offset, one_line_width);
    default: break;
    }
    return rf_none();
}

// ---------------------------------------------------------------------------
// trait

static RfResult format_trait_inner(const RfCtx *ctx, const Item *item, RfIndent offset) {
    const RfConfig *config = ctx->config;
    Ident ident = item->ident;
    const Generics *generics = &item->generics;
    const GenericBounds *bounds = &item->bounds;
    const ItemPtrVec *items = &item->items;

    RfBuf result = RF_BUF_INIT;
    {
        RfBuf header = RF_BUF_INIT;
        rf_buf_push(&header, rf_format_visibility(ctx, &item->vis));
        rf_buf_push(&header, rf_format_impl_restriction(ctx, &item->impl_restriction));
        rf_buf_push(&header, rf_format_constness(&item->constness));
        rf_buf_push(&header, rf_format_safety(&item->safety));
        rf_buf_push(&header, rf_format_auto(item->is_auto));
        rf_buf_push_cstr(&header, "trait ");
        rf_buf_push(&result, rf_buf_view(&header));
    }

    uint32_t body_lo = rf_sp_span_after(ctx->snippet_provider, item->span, SV_LIT("{"));

    RfShape shape;
    TRY_SHAPE(shape, offset_left_r(rf_shape_indented(offset, config), result.len, item->span));
    StrView generics_str;
    RF_TRY(generics_str, rewrite_generics(ctx, rf_rewrite_ident(ctx, &ident), generics, shape));
    rf_buf_push(&result, generics_str);

    // FIXME(#2055): rustfmt fails to format when there are comments between trait bounds.
    if (bounds->len != 0) {
        // Retrieve *unnormalized* ident (See #6069)
        StrView source_ident = rf_ctx_snippet(ctx, ident.span);
        uint32_t ident_hi = rf_sp_span_after(ctx->snippet_provider, item->span, source_ident);
        uint32_t bound_hi = generic_bound_span(&bounds->items[bounds->len - 1]).hi;
        StrView snippet = rf_ctx_snippet(ctx, rf_mk_sp(ident_hi, bound_hi));
        if (rf_contains_comment(snippet)) return rf_err_unknown();

        RfRwNode node = bounds_node(bounds);
        RfRhsAssignKind kind = rf_rhs_bounds();
        StrView r;
        RF_TRY(r, rf_rewrite_assign_rhs_with(ctx, rf_concat(rf_buf_view(&result), SV_LIT(":")), &node, shape, &kind,
                                             RF_RHS_TACTICS_FORCE_NEXT_LINE_WITHOUT_INDENT));
        result = rf_buf_from(r);
    }

    // Rewrite where-clause.
    if (generics->where_clause.predicates.len != 0) {
        bool where_on_new_line = rf_config_indent_style(config) != RF_INDENT_STYLE_BLOCK;

        size_t where_budget = rf_ctx_budget(ctx, rf_last_line_width(rf_buf_view(&result)));
        uint32_t pos_before_where = bounds->len == 0 ? generics->where_clause.span.lo
                                                     : generic_bound_span(&bounds->items[bounds->len - 1]).hi;
        WhereClauseOption option = wco_snuggled(generics_str);
        RfOptU32 no_end = {false, 0};
        StrView where_clause_str;
        RF_TRY(where_clause_str,
               rewrite_where_clause(ctx, &generics->where_clause, brace_style(config),
                                    rf_shape_legacy(where_budget, rf_indent_block_only(offset)), where_on_new_line,
                                    SV_LIT("{"), no_end, pos_before_where, option));

        // If the where-clause cannot fit on the same line,
        // put the where-clause on a new line
        if (!rf_contains_char(where_clause_str, '\n') &&
            rf_last_line_width(rf_buf_view(&result)) + where_clause_str.len + rf_indent_width(offset) >
                rf_config_comment_width(config)) {
            size_t width = offset.block_indent + rf_config_tab_spaces(config) - 1;
            RfIndent where_indent = rf_indent_new(0, width);
            rf_buf_push(&result, rf_indent_to_string_with_newline(where_indent, config));
        }
        rf_buf_push(&result, where_clause_str);
    } else {
        StrView item_snippet = rf_ctx_snippet(ctx, item->span);
        size_t lo = sv_find_char(item_snippet, '/', 0);
        if (lo != SV_NPOS) {
            // 1 = `{`
            uint32_t comment_hi = generics->params.len != 0 ? generics->span.lo - 1 : body_lo - 1;
            uint32_t comment_lo = item->span.lo + (uint32_t)lo;
            if (comment_lo < comment_hi) {
                RfResult mc = rf_recover_missing_comment_in_span(rf_mk_sp(comment_lo, comment_hi),
                                                                 rf_shape_indented(offset, config), ctx,
                                                                 rf_last_line_width(rf_buf_view(&result)));
                if (mc.ok && mc.v.len != 0) rf_buf_push(&result, mc.v);
            }
        }
    }

    Span block_span = rf_mk_sp(generics->where_clause.span.hi, item->span.hi);
    StrView snippet = rf_ctx_snippet(ctx, block_span);
    RfOptSize op = rf_find_uncommented(snippet, SV_LIT("{"));
    if (!op.has) return rf_err_unknown();
    size_t open_pos = op.v + 1;

    BraceStyle bs = brace_style(config);
    if (rf_last_line_contains_single_line_comment(rf_buf_view(&result)) ||
        rf_last_line_width(rf_buf_view(&result)) + 2 > rf_ctx_budget(ctx, rf_indent_width(offset))) {
        rf_buf_push(&result, rf_indent_to_string_with_newline(offset, config));
    } else if (rf_config_empty_item_single_line(config) && items->len == 0 &&
               !rf_contains_char(rf_buf_view(&result), '\n') && !rf_contains_comment(sv_tail(snippet, open_pos))) {
        rf_buf_push_cstr(&result, " {}");
        return rf_ok(rf_buf_view(&result));
    } else if (bs == BRACE_ALWAYS_NEXT_LINE) {
        rf_buf_push(&result, rf_indent_to_string_with_newline(offset, config));
    } else if (bs == BRACE_PREFER_SAME_LINE) {
        rf_buf_push_char(&result, ' ');
    } else {  // SameLineWhere
        if (rf_contains_char(rf_buf_view(&result), '\n') ||
            (generics->where_clause.predicates.len != 0 && items->len != 0)) {
            rf_buf_push(&result, rf_indent_to_string_with_newline(offset, config));
        } else {
            rf_buf_push_char(&result, ' ');
        }
    }
    rf_buf_push_char(&result, '{');

    StrView outer_indent_str = rf_indent_to_string_with_newline(rf_indent_block_only(offset), config);

    if (items->len != 0 || rf_contains_comment(sv_tail(snippet, open_pos))) {
        RfVisitor visitor = rf_visitor_from_context(ctx);
        visitor.block_indent = rf_indent_block_indent(rf_indent_block_only(offset), config);
        visitor.last_pos = block_span.lo + (uint32_t)open_pos;

        for (size_t i = 0; i < items->len; i++) rf_visitor_visit_trait_item(&visitor, items->items[i]);

        rf_visitor_format_missing(&visitor, item->span.hi - 1);

        StrView inner_indent_str = rf_indent_to_string_with_newline(visitor.block_indent, config);

        rf_buf_push(&result, inner_indent_str);
        rf_buf_push(&result, rf_trim(rf_buf_view(&visitor.buffer)));
        rf_buf_push(&result, outer_indent_str);
        rf_visitor_drop(&visitor);
    } else if (rf_contains_char(rf_buf_view(&result), '\n')) {
        rf_buf_push(&result, outer_indent_str);
    }

    rf_buf_push_char(&result, '}');
    return rf_ok(rf_buf_view(&result));
}

RfResult rf_format_trait(const RfCtx *ctx, const Item *item, RfIndent offset) {
    rf_depth_enter(ctx->state);
    RfResult r = format_trait_inner(ctx, item, offset);
    rf_depth_leave(ctx->state);
    return r;
}

// impl Rewrite for TraitAliasBounds
static RfResult rewrite_trait_alias_bounds(const RfCtx *ctx, const GenericBounds *generic_bounds,
                                           const Generics *generics, RfShape shape) {
    StrView generic_bounds_str;
    RF_TRY(generic_bounds_str, rf_rewrite_generic_bounds(ctx, generic_bounds, shape));

    WhereClauseOption option = wco_new(true, WCS_NONE);
    option.allow_single_line = true;

    RfOptU32 no_end = {false, 0};
    StrView where_str;
    RF_TRY(where_str, rewrite_where_clause(ctx, &generics->where_clause, brace_style(ctx->config), shape, false,
                                           SV_LIT(";"), no_end, generics->where_clause.span.lo, option));

    bool fits_single_line = !rf_contains_char(generic_bounds_str, '\n') && !rf_contains_char(where_str, '\n') &&
                            generic_bounds_str.len + where_str.len < shape.width;
    StrView space;
    if (generic_bounds_str.len == 0 || where_str.len == 0) {
        space = SV_LIT("");
    } else if (fits_single_line) {
        space = SV_LIT(" ");
    } else {
        space = rf_indent_to_string_with_newline(shape.indent, ctx->config);
    }

    return rf_ok(rf_concat3(generic_bounds_str, space, where_str));
}

typedef struct {
    const GenericBounds *gb;
    const Generics *gen;
} TraitAliasBoundsEnv;

static RfResult trait_alias_bounds_rw(void *env, const RfCtx *ctx, RfShape shape) {
    TraitAliasBoundsEnv *e = env;
    return rewrite_trait_alias_bounds(ctx, e->gb, e->gen, shape);
}

RfResult rf_format_trait_alias(const RfCtx *ctx, const Item *item, RfShape shape) {
    Span span = item->span;
    StrView alias = rf_rewrite_ident(ctx, &item->ident);
    // 6 = "trait ", 2 = " ="
    RfShape g_shape0;
    TRY_SHAPE(g_shape0, offset_left_r(shape, 6, span));
    RfShape g_shape;
    TRY_SHAPE(g_shape, sub_width_r(g_shape0, 2, span));
    StrView generics_str;
    RF_TRY(generics_str, rewrite_generics(ctx, alias, &item->generics, g_shape));
    StrView vis_str = rf_format_visibility(ctx, &item->vis);
    StrView constness = rf_format_constness(&item->constness);
    RfBuf lhs = RF_BUF_INIT;
    rf_buf_push(&lhs, vis_str);
    rf_buf_push(&lhs, constness);
    rf_buf_push_cstr(&lhs, "trait ");
    rf_buf_push(&lhs, generics_str);
    rf_buf_push_cstr(&lhs, " =");
    // 1 = ";"
    TraitAliasBoundsEnv *env = RF_NEW(TraitAliasBoundsEnv);
    env->gb = &item->bounds;
    env->gen = &item->generics;
    Span no_span = {0, 0};
    RfRwNode trait_alias_bounds = rf_rw_opaque(no_span, trait_alias_bounds_rw, env);
    RfShape rhs_shape;
    TRY_SHAPE(rhs_shape, sub_width_r(shape, 1, item->generics.span));
    RfRhsAssignKind kind = rf_rhs_bounds();
    StrView result;
    RF_TRY(result, rf_rewrite_assign_rhs(ctx, rf_buf_view(&lhs), &trait_alias_bounds, &kind, rhs_shape));
    return rf_ok(rf_concat(result, SV_LIT(";")));
}

// ---------------------------------------------------------------------------
// structs

static RfOpt format_unit_struct(const RfCtx *ctx, const StructParts *p, RfIndent offset) {
    StrView header_str = format_header(ctx, p->prefix, p->ident, p->vis, offset);
    StrView generics_str = sv_make("", 0);
    if (p->generics) {
        uint32_t hi = rf_sp_span_before_last(ctx->snippet_provider, p->span, SV_LIT(";"));
        RF_TRY_OPT(generics_str, format_generics(ctx, p->generics, brace_style(ctx->config), BRACE_POS_NONE, offset,
                                                 // make a span that starts right after `struct Foo`
                                                 rf_mk_sp(p->ident.span.hi, hi), rf_last_line_width(header_str)));
    }
    return rf_some(rf_concat3(header_str, generics_str, SV_LIT(";")));
}

static RfOpt rewrite_with_alignment(const FieldDefPtrVec *fields, const RfCtx *ctx, RfShape shape, Span span,
                                    size_t one_line_width);

static RfOpt format_struct_struct(const RfCtx *ctx, const StructParts *struct_parts, const FieldDefPtrVec *fields,
                                  RfIndent offset, RfOptSize one_line_width) {
    const RfConfig *config = ctx->config;
    RfBuf result = RF_BUF_INIT;
    Span span = struct_parts->span;

    StrView header_str = format_header(ctx, struct_parts->prefix, struct_parts->ident, struct_parts->vis, offset);
    rf_buf_push(&result, header_str);

    uint32_t header_hi = struct_parts->ident.span.hi;
    uint32_t body_lo;
    if (struct_parts->generics) {
        // Adjust the span to start at the end of the generic arguments before searching for the '{'
        Span span2 = span_with_lo(span, struct_parts->generics->where_clause.span.hi);
        body_lo = rf_sp_span_after(ctx->snippet_provider, span2, SV_LIT("{"));
    } else {
        body_lo = rf_sp_span_after(ctx->snippet_provider, span, SV_LIT("{"));
    }

    StrView generics_str;
    if (struct_parts->generics) {
        RF_TRY_OPT(generics_str,
                   format_generics(ctx, struct_parts->generics, brace_style(config),
                                   fields->len == 0 ? BRACE_POS_FORCE_SAME_LINE : BRACE_POS_AUTO, offset,
                                   // make a span that starts right after `struct Foo`
                                   rf_mk_sp(header_hi, body_lo), rf_last_line_width(rf_buf_view(&result))));
    } else {
        // 3 = ` {}`, 2 = ` {`.
        size_t overhead = fields->len == 0 ? 3 : 2;
        if ((brace_style(config) == BRACE_ALWAYS_NEXT_LINE && fields->len != 0) ||
            rf_config_max_width(config) < overhead + result.len) {
            generics_str = rf_concat3(SV_LIT("\n"), rf_indent_to_string(rf_indent_block_only(offset), config),
                                      SV_LIT("{"));
        } else {
            generics_str = SV_LIT(" {");
        }
    }
    // 1 = `}`
    size_t overhead = fields->len == 0 ? 1 : 0;
    size_t total_width = result.len + generics_str.len + overhead;
    if (generics_str.len != 0 && !rf_contains_char(generics_str, '\n') && total_width > rf_config_max_width(config)) {
        rf_buf_push_char(&result, '\n');
        rf_buf_push(&result, rf_indent_to_string(offset, config));
        rf_buf_push(&result, rf_trim_start(generics_str));
    } else {
        rf_buf_push(&result, generics_str);
    }

    if (fields->len == 0) {
        Span inner_span = rf_mk_sp(body_lo, span.hi - 1);
        format_empty_struct_or_tuple(ctx, inner_span, offset, &result, SV_LIT(""), SV_LIT("}"));
        return rf_some(rf_buf_view(&result));
    }

    // 3 = ` ` and ` }`
    size_t one_line_budget = rf_ctx_budget(ctx, result.len + 3 + rf_indent_width(offset));
    one_line_budget = one_line_width.has ? (one_line_width.v < one_line_budget ? one_line_width.v : one_line_budget)
                                         : 0;

    RfShape items_shape;
    TRY_OPT_SHAPE(items_shape,
                  rf_shape_sub_width(rf_shape_indented(rf_indent_block_indent(offset, config), config), 1));
    StrView items_str;
    RF_TRY_OPT(items_str,
               rewrite_with_alignment(fields, ctx, items_shape, rf_mk_sp(body_lo, span.hi), one_line_budget));

    if (!rf_contains_char(items_str, '\n') && !rf_contains_char(rf_buf_view(&result), '\n') &&
        items_str.len <= one_line_budget && !rf_last_line_contains_single_line_comment(items_str)) {
        rf_buf_push_cstr(&result, " ");
        rf_buf_push(&result, items_str);
        rf_buf_push_cstr(&result, " }");
        return rf_some(rf_buf_view(&result));
    }
    rf_buf_push_cstr(&result, "\n");
    rf_buf_push(&result, rf_indent_to_string(rf_indent_block_indent(offset, config), config));
    rf_buf_push(&result, items_str);
    rf_buf_push_cstr(&result, "\n");
    rf_buf_push(&result, rf_indent_to_string(offset, config));
    rf_buf_push_cstr(&result, "}");
    return rf_some(rf_buf_view(&result));
}

static uint32_t get_bytepos_after_visibility(const Visibility *vis, Span default_span) {
    if (vis->kind == Visibility_Restricted) return vis->span.hi;
    return default_span.lo;
}

// Format tuple or struct without any fields. We need to make sure that the comments
// inside the delimiters are preserved.
static void format_empty_struct_or_tuple(const RfCtx *ctx, Span span, RfIndent offset, RfBuf *result,
                                         StrView opener, StrView closer) {
    const RfConfig *config = ctx->config;
    // 3 = " {}" or "();"
    size_t used_width = rf_last_line_used_width(rf_buf_view(result), rf_indent_width(offset)) + 3;
    if (used_width > rf_config_max_width(config)) rf_buf_push(result, rf_indent_to_string_with_newline(offset, config));
    rf_buf_push(result, opener);

    // indented shape for proper indenting of multi-line comments
    RfShape shape = rf_shape_indented(rf_indent_block_indent(offset, config), config);
    RfResult r = rf_rewrite_missing_comment(span, shape, ctx);
    if (r.ok) {
        StrView s = r.v;
        if (s.len != 0) {
            bool is_multi_line = !rf_is_single_line(s);
            if (is_multi_line || rf_first_line_contains_single_line_comment(s)) {
                StrView nested_indent_str =
                    rf_indent_to_string_with_newline(rf_indent_block_indent(offset, config), config);
                rf_buf_push(result, nested_indent_str);
            }
            rf_buf_push(result, s);
            if (is_multi_line || rf_last_line_contains_single_line_comment(s)) {
                rf_buf_push(result, rf_indent_to_string_with_newline(offset, config));
            }
        }
    } else {
        rf_buf_push(result, rf_ctx_snippet(ctx, span));
    }
    rf_buf_push(result, closer);
}

static RfOpt format_tuple_struct(const RfCtx *ctx, const StructParts *struct_parts, const FieldDefPtrVec *fields,
                                 RfIndent offset) {
    const RfConfig *config = ctx->config;
    RfBuf result = RF_BUF_INIT;
    Span span = struct_parts->span;

    StrView header_str = format_header(ctx, struct_parts->prefix, struct_parts->ident, struct_parts->vis, offset);
    rf_buf_push(&result, header_str);

    uint32_t body_lo;
    if (fields->len == 0) {
        uint32_t lo = get_bytepos_after_visibility(struct_parts->vis, span);
        body_lo = rf_sp_span_after(ctx->snippet_provider, rf_mk_sp(lo, span.hi), SV_LIT("("));
    } else {
        body_lo = fields->items[0]->span.lo;
    }
    uint32_t body_hi;
    if (fields->len == 0) {
        body_hi = rf_sp_span_after(ctx->snippet_provider, rf_mk_sp(body_lo, span.hi), SV_LIT(")"));
    } else {
        // This is a dirty hack to work around a missing `)` from the span of the last field.
        Span last_arg_span = fields->items[fields->len - 1]->span;
        RfOptU32 h = rf_sp_opt_span_after(ctx->snippet_provider, rf_mk_sp(last_arg_span.hi, span.hi), SV_LIT(")"));
        body_hi = h.has ? h.v : last_arg_span.hi;
    }

    StrView where_clause_str = sv_make("", 0);
    if (struct_parts->generics) {
        const Generics *generics = struct_parts->generics;
        size_t budget = rf_ctx_budget(ctx, rf_last_line_width(header_str));
        RfShape shape = rf_shape_legacy(budget, offset);
        StrView generics_str;
        TRY_OPT_RES(generics_str, rewrite_generics(ctx, SV_LIT(""), generics, shape));
        rf_buf_push(&result, generics_str);

        size_t where_budget = rf_ctx_budget(ctx, rf_last_line_width(rf_buf_view(&result)));
        WhereClauseOption option = wco_new(true, WCS_NEWLINE);
        RfOptU32 no_end = {false, 0};
        TRY_OPT_RES(where_clause_str,
                    rewrite_where_clause(ctx, &generics->where_clause, brace_style(config),
                                         rf_shape_legacy(where_budget, rf_indent_block_only(offset)), false,
                                         SV_LIT(";"), no_end, body_hi, option));
    }

    if (fields->len == 0) {
        uint32_t body_hi2 = rf_sp_span_before(ctx->snippet_provider, rf_mk_sp(body_lo, span.hi), SV_LIT(")"));
        Span inner_span = rf_mk_sp(body_lo, body_hi2);
        format_empty_struct_or_tuple(ctx, inner_span, offset, &result, SV_LIT("("), SV_LIT(")"));
    } else {
        uint32_t lo = struct_parts->generics ? struct_parts->generics->span.hi : struct_parts->ident.span.hi;
        RfShape shape;
        TRY_OPT_SHAPE(shape, rf_shape_sub_width(rf_shape_indented(offset, config), 1));
        RfRwNodeVec items = {NULL, 0, 0};
        for (size_t i = 0; i < fields->len; i++) rf_push(&items, rf_rw_field_def(fields->items[i]));
        RfOptSeparatorTactic no_tactic = {false, RF_SEP_TACTIC_ALWAYS};
        StrView r;
        TRY_OPT_RES(r, rf_rewrite_with_parens(ctx, rf_buf_view(&result), &items, shape, rf_mk_sp(lo, span.hi),
                                              rf_config_fn_call_width(config), no_tactic));
        result = rf_buf_from(r);
    }

    if (where_clause_str.len != 0 && !rf_contains_char(where_clause_str, '\n') &&
        (rf_contains_char(rf_buf_view(&result), '\n') ||
         offset.block_indent + result.len + where_clause_str.len + 1 > rf_config_max_width(config))) {
        // We need to put the where-clause on a new line, but we didn't
        // know that earlier, so the where-clause will not be indented properly.
        rf_buf_push_char(&result, '\n');
        rf_buf_push(&result, rf_indent_to_string(rf_indent_add_usize(rf_indent_block_only(offset),
                                                                     rf_config_tab_spaces(config) - 1),
                                                 config));
    }
    rf_buf_push(&result, where_clause_str);

    return rf_some(rf_buf_view(&result));
}

// ---------------------------------------------------------------------------
// vertical.rs's rewrite_with_alignment for struct fields (AlignedItem for
// ast::FieldDef), at the default struct_field_align_threshold = 0: one group.

// AlignedItem::rewrite_prefix for ast::FieldDef
static RfResult field_rewrite_prefix(const RfCtx *ctx, const FieldDef *field, RfShape shape) {
    StrView attrs_str;
    RF_TRY(attrs_str, rf_rewrite_attrs(ctx, &field->attrs, shape));
    Span missing_span = field->attrs.len == 0
                            ? rf_mk_sp(field->span.lo, field->span.lo)
                            : rf_mk_sp(field->attrs.items[field->attrs.len - 1].span.hi, field->span.lo);
    bool attrs_extendable = !field->has_ident && rf_is_attributes_extendable(attrs_str);
    StrView field_str;
    RF_TRY(field_str, rf_rewrite_struct_field_prefix(ctx, field));
    return rf_combine_strs_with_missing_comments(ctx, attrs_str, field_str, missing_span, shape, attrs_extendable);
}

static void struct_field_prefix_max_min_width(const RfCtx *ctx, const FieldDefPtrVec *fields, RfShape shape,
                                              size_t *max_out, size_t *min_out) {
    size_t max_len = 0, min_len = SIZE_MAX;
    for (size_t i = 0; i < fields->len; i++) {
        RfResult r = field_rewrite_prefix(ctx, fields->items[i], shape);
        if (!r.ok) {
            *max_out = 0;
            *min_out = 0;
            return;
        }
        size_t len = rf_trimmed_last_line_width(r.v);
        if (len > max_len) max_len = len;
        if (len < min_len) min_len = len;
    }
    *max_out = max_len;
    *min_out = min_len;
}

typedef struct {
    const RfCtx *ctx;
    const FieldDefPtrVec *fields;
    RfShape item_shape;
    size_t field_prefix_max_width;
} AlignedFieldsEnv;

static uint32_t aligned_field_lo(void *env, size_t i) {
    AlignedFieldsEnv *e = env;
    return rf_spanned_field_def(e->fields->items[i]).lo;
}
static uint32_t aligned_field_hi(void *env, size_t i) {
    AlignedFieldsEnv *e = env;
    return rf_spanned_field_def(e->fields->items[i]).hi;
}
static RfResult aligned_field_item(void *env, size_t i) {
    AlignedFieldsEnv *e = env;
    return rf_rewrite_struct_field(e->ctx, e->fields->items[i], e->item_shape, e->field_prefix_max_width);
}

static RfOpt rewrite_aligned_items_inner(const RfCtx *ctx, const FieldDefPtrVec *fields, Span span, RfIndent offset,
                                         size_t one_line_width, bool force_trailing_separator) {
    const RfConfig *config = ctx->config;
    // 1 = ","
    RfShape item_shape;
    TRY_OPT_SHAPE(item_shape, rf_shape_sub_width(rf_shape_indented(offset, config), 1));
    size_t mm_max = 0, mm_min = 0;
    struct_field_prefix_max_min_width(ctx, fields, item_shape, &mm_max, &mm_min);
    size_t field_prefix_max_width = mm_max;
    size_t max_diff = rf_sat_sub(mm_max, mm_min);
    if (max_diff > rf_config_struct_field_align_threshold(config)) field_prefix_max_width = 0;

    AlignedFieldsEnv env = {ctx, fields, item_shape, field_prefix_max_width};
    RfListItemVec items = rf_itemize_list(ctx->snippet_provider, fields->len, SV_LIT("}"), SV_LIT(","),
                                          aligned_field_lo, aligned_field_hi, aligned_field_item, &env, span.lo,
                                          span.hi, false);

    RfDefinitiveListTactic tactic = rf_definitive_tactic(items.items, items.len, rf_lt(RF_LT_HORIZONTAL_VERTICAL),
                                                         RF_SEPARATOR_COMMA, one_line_width);

    if (rf_dlt_eq(tactic, rf_dlt(RF_DLT_HORIZONTAL))) {
        // since the items fits on a line, there is no need to align them
        for (size_t i = 0; i < fields->len && i < items.len; i++) {
            if (items.items[i].item.ok) items.items[i].item = rf_rewrite_struct_field(ctx, fields->items[i], item_shape, 0);
        }
    }

    RfSeparatorTactic separator_tactic = force_trailing_separator ? RF_SEP_TACTIC_ALWAYS : trailing_comma(config);

    RfListFormatting fmt = rf_list_formatting_new(item_shape, config);
    fmt.tactic = tactic;
    fmt.trailing_separator = separator_tactic;
    fmt.preserve_newline = true;
    return rf_opt(rf_write_list(&items, &fmt));
}

static RfOpt rewrite_with_alignment(const FieldDefPtrVec *fields, const RfCtx *ctx, RfShape shape, Span span,
                                    size_t one_line_width) {
    // non-default config: struct_field_align_threshold > 0 (group_aligned_items); the
    // default makes one group of every field.
    StrView spaces = SV_LIT("");
    // rest is empty: init_last_pos = span.hi(), the whole span.
    Span init_span = rf_mk_sp(span.lo, span.hi);
    // if another group follows, we must force a separator
    bool force_separator = false;

    StrView result;
    RF_TRY_OPT(result,
               rewrite_aligned_items_inner(ctx, fields, init_span, shape.indent, one_line_width, force_separator));
    return rf_some(rf_concat(result, spaces));
}

// ---------------------------------------------------------------------------
// type aliases

static RfResult rewrite_ty_alias(const TyAliasRewriteInfo *rw_info, const GenericBounds *generic_bounds_opt,
                                 const RfRwNode *rhs, uint32_t rhs_hi, const Visibility *vis);

// OpaqueType (impl Rewrite: rewrite() only, rewrite_result = rewrite().unknown_error())
typedef struct {
    const GenericBounds *bounds;
} OpaqueTypeEnv;

static RfResult opaque_type_rw(void *env, const RfCtx *ctx, RfShape shape) {
    OpaqueTypeEnv *e = env;
    RfOptShape s = rf_shape_offset_left(shape, 5);  // `impl `
    if (!s.has) return rf_err_unknown();
    RfOpt b = rf_opt(rf_rewrite_generic_bounds(ctx, e->bounds, s.v));
    if (!b.has) return rf_err_unknown();
    return rf_ok(rf_concat(SV_LIT("impl "), b.v));
}

static RfRwNode opaque_type_node(const GenericBounds *bounds) {
    OpaqueTypeEnv *env = RF_NEW(OpaqueTypeEnv);
    env->bounds = bounds;
    Span no_span = {0, 0};
    return rf_rw_opaque(no_span, opaque_type_rw, env);
}

RfResult rf_rewrite_type_alias(const Item *item, const RfCtx *ctx, RfIndent indent, RfItemVisitorKind visitor_kind,
                               Span span) {
    Defaultness defaultness = item->defaultness;
    const Generics *generics = &item->generics;
    const GenericBounds *bounds = &item->bounds;
    const Ty *ty = item->ty;
    RfRwNode ty_node = rf_rw_none();
    const RfRwNode *ty_opt = NULL;
    if (ty) {
        ty_node = rf_rw_ty(ty);
        ty_opt = &ty_node;
    }
    uint32_t rhs_hi = ty ? ty->span.hi : generics->where_clause.span.hi;
    TyAliasRewriteInfo rw_info = {ctx, indent, generics, &item->after_where_clause, item->ident, span};
    const GenericBounds *op_ty = rf_opaque_ty(ty);
    // Type Aliases are formatted slightly differently depending on the context
    // in which they appear, whether they are opaque, and whether they are associated.
    // https://rustc-dev-guide.rust-lang.org/opaque-types-type-alias-impl-trait.html
    // https://github.com/rust-dev-tools/fmt-rfcs/blob/master/guide/items.md#type-aliases
    if (visitor_kind != RF_IVK_ASSOC_IMPL_ITEM) {
        if (op_ty) {
            RfRwNode node = opaque_type_node(op_ty);
            return rewrite_ty_alias(&rw_info, bounds, &node, rhs_hi, &item->vis);
        }
        return rewrite_ty_alias(&rw_info, bounds, ty_opt, rhs_hi, &item->vis);
    }
    StrView result;
    if (op_ty) {
        RfRwNode node = opaque_type_node(op_ty);
        RF_TRY(result, rewrite_ty_alias(&rw_info, bounds, &node, rhs_hi, &k_default_visibility));
    } else {
        RF_TRY(result, rewrite_ty_alias(&rw_info, bounds, ty_opt, rhs_hi, &item->vis));
    }
    if (defaultness.kind == Defaultness_Default) return rf_ok(rf_concat(SV_LIT("default "), result));
    return rf_ok(result);
}

static RfResult rewrite_ty_alias(const TyAliasRewriteInfo *rw_info, const GenericBounds *generic_bounds_opt,
                                 const RfRwNode *rhs, uint32_t rhs_hi, const Visibility *vis) {
    const RfCtx *ctx = rw_info->context;
    const RfConfig *config = ctx->config;
    RfIndent indent = rw_info->indent;
    const Generics *generics = rw_info->generics;
    const WhereClause *after_where_clause = rw_info->after_where_clause;
    Span span = rw_info->span;

    RfBuf result = RF_BUF_INIT;
    rf_buf_push(&result, rf_format_visibility(ctx, vis));
    rf_buf_push_cstr(&result, "type ");
    StrView ident_str = rf_rewrite_ident(ctx, &rw_info->ident);

    if (generics->params.len == 0) {
        rf_buf_push(&result, ident_str);
    } else {
        // 2 = `= `
        RfShape g_shape0 = rf_shape_indented(indent, config);
        RfShape g_shape1;
        TRY_SHAPE(g_shape1, offset_left_r(g_shape0, result.len, span));
        RfShape g_shape;
        TRY_SHAPE(g_shape, sub_width_r(g_shape1, 2, span));
        StrView generics_str;
        RF_TRY(generics_str, rewrite_generics(ctx, ident_str, generics, g_shape));
        rf_buf_push(&result, generics_str);
    }

    if (generic_bounds_opt) {
        const GenericBounds *bounds = generic_bounds_opt;
        if (bounds->len != 0) {
            // 2 = `: `
            RfShape shape0 = rf_shape_indented(indent, config);
            RfShape shape;
            TRY_SHAPE(shape, offset_left_r(shape0, result.len + 2, span));
            StrView b;
            RF_TRY(b, rf_rewrite_generic_bounds(ctx, bounds, shape));
            rf_buf_push_cstr(&result, ": ");
            rf_buf_push(&result, b);
        }
    }

    size_t where_budget = rf_ctx_budget(ctx, rf_last_line_width(rf_buf_view(&result)));
    WhereClauseOption option = wco_snuggled(rf_buf_view(&result));
    if (!rhs) option.suppress_comma = true;
    RfOptU32 no_end = {false, 0};
    StrView before_where_clause_str;
    RF_TRY(before_where_clause_str,
           rewrite_where_clause(ctx, &generics->where_clause, brace_style(config),
                                rf_shape_legacy(where_budget, indent), false, SV_LIT("="), no_end, generics->span.hi,
                                option));
    rf_buf_push(&result, before_where_clause_str);

    if (rhs) {
        // If there are any where clauses, add a newline before the assignment.
        // If there is a before where clause, do not indent, but if there is
        // only an after where clause, additionally indent the type.
        if (generics->where_clause.predicates.len != 0) {
            rf_buf_push(&result, rf_indent_to_string_with_newline(indent, config));
        } else if (after_where_clause->predicates.len != 0) {
            rf_buf_push(&result, rf_indent_to_string_with_newline(rf_indent_block_indent(indent, config), config));
        } else {
            rf_buf_push_char(&result, ' ');
        }

        RfOptSpan comment_span = {false, {0, 0}};
        {
            RfOptU32 op_lo = rf_sp_opt_span_before(ctx->snippet_provider, span, SV_LIT("="));
            if (op_lo.has) {
                comment_span.has = true;
                comment_span.v = rf_mk_sp(generics->where_clause.span.hi, op_lo.v);
            }
        }

        StrView lhs = sv_make("", 0);
        bool done = false;
        if (comment_span.has) {
            RfOpt cs = rf_sp_span_to_snippet(ctx->snippet_provider, comment_span.v);
            if (!cs.has) return rf_err_unknown();
            if (rf_contains_comment(cs.v)) {
                RfShape comment_shape;
                if (generics->where_clause.predicates.len != 0) {
                    comment_shape = rf_shape_indented(indent, config);
                } else {
                    RfShape shape = rf_shape_indented(indent, config);
                    TRY_SHAPE(comment_shape, block_left_r(shape, rf_config_tab_spaces(config), span));
                }

                RF_TRY(lhs, rf_combine_strs_with_missing_comments(ctx, rf_trim_end(rf_buf_view(&result)),
                                                                  SV_LIT("="), comment_span.v, comment_shape, true));
                done = true;
            }
        }
        if (!done) lhs = rf_concat(rf_buf_view(&result), SV_LIT("="));

        // 1 = `;` unless there's a trailing where clause
        RfShape shape = rf_shape_indented(indent, config);
        if (after_where_clause->predicates.len == 0) {
            TRY_SHAPE(shape, sub_width_r(rf_shape_indented(indent, config), 1, span));
        }
        RfRhsAssignKind kind = rf_rhs_ty();
        StrView r;
        RF_TRY(r, rf_rewrite_assign_rhs(ctx, lhs, rhs, &kind, shape));
        result = rf_buf_from(r);
    }

    if (after_where_clause->predicates.len != 0) {
        WhereClauseOption option2 = wco_new(true, WCS_NEWLINE);
        StrView after_where_clause_str;
        RF_TRY(after_where_clause_str,
               rewrite_where_clause(ctx, after_where_clause, brace_style(config), rf_shape_indented(indent, config),
                                    false, SV_LIT(";"), no_end, rhs_hi, option2));
        rf_buf_push(&result, after_where_clause_str);
    }

    rf_buf_push_cstr(&result, ";");
    return rf_ok(rf_buf_view(&result));
}

// ---------------------------------------------------------------------------
// struct fields

static StrView type_annotation_spacing_before(const RfConfig *config) {
    return rf_config_space_before_colon(config) ? SV_LIT(" ") : SV_LIT("");
}
static StrView type_annotation_spacing_after(const RfConfig *config) {
    return rf_config_space_after_colon(config) ? SV_LIT(" ") : SV_LIT("");
}

RfResult rf_rewrite_struct_field_prefix(const RfCtx *ctx, const FieldDef *field) {
    StrView vis = rf_format_visibility(ctx, &field->vis);
    StrView safety = rf_format_safety(&field->safety);
    StrView spacing_first = type_annotation_spacing_before(ctx->config);
    if (field->has_ident) {
        RfBuf b = RF_BUF_INIT;
        rf_buf_push(&b, vis);
        rf_buf_push(&b, safety);
        rf_buf_push(&b, rf_rewrite_ident(ctx, &field->ident));
        rf_buf_push(&b, spacing_first);
        rf_buf_push_cstr(&b, ":");
        return rf_ok(rf_buf_view(&b));
    }
    return rf_ok(rf_concat(vis, safety));
}

RfResult rf_rewrite_field_def(const RfCtx *ctx, const FieldDef *x, RfShape shape) {
    return rf_rewrite_struct_field(ctx, x, shape, 0);
}

RfResult rf_rewrite_struct_field(const RfCtx *ctx, const FieldDef *field, RfShape shape, size_t lhs_max_width) {
    // FIXME(default_field_values): Implement formatting.
    if (field->default_) return rf_err_unknown();

    if (rf_contains_skip(ctx, &field->attrs)) return rf_ok(rf_ctx_snippet(ctx, rf_spanned_field_def(field)));

    StrView spacing_second = type_annotation_spacing_after(ctx->config);
    StrView prefix;
    RF_TRY(prefix, rf_rewrite_struct_field_prefix(ctx, field));

    StrView attrs_str;
    RF_TRY(attrs_str, rf_rewrite_attrs(ctx, &field->attrs, shape));
    bool attrs_extendable = !field->has_ident && rf_is_attributes_extendable(attrs_str);
    Span missing_span = field->attrs.len == 0
                            ? rf_mk_sp(field->span.lo, field->span.lo)
                            : rf_mk_sp(field->attrs.items[field->attrs.len - 1].span.hi, field->span.lo);
    RfBuf spacing = RF_BUF_INIT;
    if (field->has_ident) rf_buf_push(&spacing, spacing_second);
    // Try to put everything on a single line.
    StrView attr_prefix;
    RF_TRY(attr_prefix,
           rf_combine_strs_with_missing_comments(ctx, attrs_str, prefix, missing_span, shape, attrs_extendable));
    size_t overhead = rf_trimmed_last_line_width(attr_prefix);
    size_t lhs_offset = rf_sat_sub(lhs_max_width, overhead);
    for (size_t i = 0; i < lhs_offset; i++) rf_buf_push_char(&spacing, ' ');
    // In this extreme case we will be missing a space between an attribute and a field.
    if (prefix.len == 0 && attrs_str.len != 0 && attrs_extendable && spacing.len == 0) rf_buf_push_char(&spacing, ' ');

    RfOpt orig_ty = rf_none();
    {
        RfOptShape ty_shape = rf_shape_offset_left(shape, overhead + spacing.len);
        if (ty_shape.has) orig_ty = rf_opt(rf_rewrite_ty(ctx, field->ty, ty_shape.v));
    }

    if (orig_ty.has) {
        if (!rf_contains_char(orig_ty.v, '\n') && !rf_contains_comment(rf_ctx_snippet(ctx, missing_span)))
            return rf_ok(rf_concat3(attr_prefix, rf_buf_view(&spacing), orig_ty.v));
    }

    bool is_prefix_empty = prefix.len == 0;
    // We must use multiline. We are going to put attributes and a field on different lines.
    RfRwNode node = rf_rw_ty(field->ty);
    RfRhsAssignKind kind = rf_rhs_ty();
    StrView field_str;
    RF_TRY(field_str, rf_rewrite_assign_rhs(ctx, prefix, &node, &kind, shape));
    // Remove a leading white-space from `rewrite_assign_rhs()` when rewriting a tuple struct.
    StrView fs = is_prefix_empty ? rf_trim_start(field_str) : field_str;
    return rf_combine_strs_with_missing_comments(ctx, attrs_str, fs, missing_span, shape, false);
}

// ---------------------------------------------------------------------------
// statics / consts

static RfOpt rewrite_static(const RfCtx *ctx, const StaticParts *static_parts, RfIndent offset) {
    const RfConfig *config = ctx->config;
    // For now, if this static (or const) has generics, then bail.
    if (static_parts->generics) {
        const Generics *g = static_parts->generics;
        bool where_empty = !g->where_clause.has_where_token && g->where_clause.predicates.len == 0;
        if (g->params.len != 0 || !where_empty) return rf_none();
    }

    StrView colon = rf_colon_spaces(config);
    StrView prefix;
    {
        RfBuf b = RF_BUF_INIT;
        rf_buf_push(&b, rf_format_visibility(ctx, static_parts->vis));
        if (static_parts->has_defaultness) rf_buf_push(&b, rf_format_defaultness(&static_parts->defaultness));
        rf_buf_push(&b, rf_format_safety(&static_parts->safety));
        rf_buf_push(&b, static_parts->prefix);
        rf_buf_push_cstr(&b, " ");
        rf_buf_push(&b, rf_format_mutability(static_parts->mutability));
        rf_buf_push(&b, rf_rewrite_ident(ctx, &static_parts->ident));
        rf_buf_push(&b, colon);
        prefix = rf_buf_view(&b);
    }
    // 2 = " =".len()
    RfShape ty_shape;
    TRY_OPT_SHAPE(ty_shape, rf_shape_offset_left(rf_shape_indented(rf_indent_block_only(offset), config),
                                                 prefix.len + 2));
    StrView ty_str;
    RfOpt ts = rf_opt(rf_rewrite_ty(ctx, static_parts->ty, ty_shape));
    if (ts.has) {
        ty_str = ts.v;
    } else {
        if (prefix.len != 0 && prefix.ptr[prefix.len - 1] == ' ') prefix.len--;
        RfIndent nested_indent = rf_indent_block_indent(offset, config);
        RfShape nested_shape = rf_shape_indented(nested_indent, config);
        StrView t2;
        TRY_OPT_RES(t2, rf_rewrite_ty(ctx, static_parts->ty, nested_shape));
        ty_str = rf_concat(rf_indent_to_string_with_newline(nested_indent, config), t2);
    }

    if (static_parts->expr_opt) {
        const Expr *expr = static_parts->expr_opt;
        uint32_t comments_lo = rf_sp_span_after(ctx->snippet_provider, static_parts->span, SV_LIT("="));
        uint32_t expr_lo = expr->span.lo;
        Span comments_span = rf_mk_sp(comments_lo, expr_lo);

        StrView lhs = rf_concat3(prefix, ty_str, SV_LIT(" ="));

        // 1 = ;
        size_t remaining_width = rf_ctx_budget(ctx, offset.block_indent + 1);
        RfRwNode node = rf_rw_expr(expr);
        RfRhsAssignKind kind = rf_rhs_of_expr(expr);
        RfResult r = rf_rewrite_assign_rhs_with_comments(
            ctx, lhs, &node, rf_shape_legacy(remaining_width, rf_indent_block_only(offset)), &kind,
            RF_RHS_TACTICS_DEFAULT, comments_span, true);
        if (!r.ok) return rf_none();
        StrView s = rf_recover_comment_removed(r.v, static_parts->span, ctx);
        if (!rf_ends_with(s, SV_LIT(";"))) s = rf_concat(s, SV_LIT(";"));
        return rf_some(s);
    }
    return rf_some(rf_concat3(prefix, ty_str, SV_LIT(";")));
}

// ---------------------------------------------------------------------------
// impl Rewrite for ast::FnRetTy

RfResult rf_rewrite_fn_ret_ty(const RfCtx *ctx, const FnRetTy *x, RfShape shape) {
    if (fn_ret_ty_is_default(x)) return rf_ok(sv_make("", 0));
    const size_t arrow_width = 3;  // "-> ".len()
    if (rf_config_style_edition(ctx->config) <= RF_STYLE_2021 ||
        rf_config_indent_style(ctx->config) == RF_INDENT_STYLE_VISUAL) {
        RfOptSize inner_width = rf_checked_sub(shape.width, arrow_width);
        if (!inner_width.has) return rf_err(rf_error_exceeds(shape.width, rf_spanned_fn_ret_ty(x)));
        StrView r;
        RF_TRY(r, rf_rewrite_ty(ctx, x->ty,
                                rf_shape_legacy(inner_width.v, rf_indent_add_usize(shape.indent, arrow_width))));
        return rf_ok(rf_concat(SV_LIT("-> "), r));
    }

    RfShape shape2;
    TRY_SHAPE(shape2, offset_left_r(shape, arrow_width, rf_spanned_fn_ret_ty(x)));
    StrView s;
    RF_TRY(s, rf_rewrite_ty(ctx, x->ty, shape2));
    return rf_ok(rf_concat(SV_LIT("-> "), s));
}

// ---------------------------------------------------------------------------
// impl Rewrite for ast::Param

static bool is_empty_infer(const Ty *ty, Span pat_span) {
    if (ty->kind == RUST_AST_TY_Infer) return ty->span.hi == pat_span.hi;
    return false;
}

/// Recover any missing comments between the param and the type.
///
/// # Returns
///
/// A 2-len tuple with the comment before the colon in first position, and the comment after the
/// colon in second position.
static void get_missing_param_comments(const RfCtx *ctx, Span pat_span, Span ty_span, RfShape shape,
                                       StrView *before_out, StrView *after_out) {
    Span missing_comment_span = rf_mk_sp(pat_span.hi, ty_span.lo);

    Span span_before_colon;
    {
        uint32_t missing_comment_span_hi = rf_sp_span_before(ctx->snippet_provider, missing_comment_span, SV_LIT(":"));
        span_before_colon = rf_mk_sp(pat_span.hi, missing_comment_span_hi);
    }
    Span span_after_colon;
    {
        uint32_t missing_comment_span_lo = rf_sp_span_after(ctx->snippet_provider, missing_comment_span, SV_LIT(":"));
        span_after_colon = rf_mk_sp(missing_comment_span_lo, ty_span.lo);
    }

    StrView comment_before_colon = sv_make("", 0);
    {
        RfResult c = rf_rewrite_missing_comment(span_before_colon, shape, ctx);
        if (c.ok && c.v.len != 0) comment_before_colon = rf_concat(SV_LIT(" "), c.v);
    }
    StrView comment_after_colon = sv_make("", 0);
    {
        RfResult c = rf_rewrite_missing_comment(span_after_colon, shape, ctx);
        if (c.ok && c.v.len != 0) comment_after_colon = rf_concat(c.v, SV_LIT(" "));
    }
    *before_out = comment_before_colon;
    *after_out = comment_after_colon;
}

/// ast::ExplicitSelf (Param::to_self)
typedef enum { ES_VALUE, ES_REGION, ES_PINNED, ES_EXPLICIT } ExplicitSelfKind;
typedef struct {
    ExplicitSelfKind kind;
    Mutability mutbl;
    bool has_lifetime;
    Lifetime lifetime;
    const Ty *ty;  // Explicit
} ExplicitSelf;

static bool param_to_self(const Param *p, ExplicitSelf *es) {
    const Pat *pat = p->pat;
    if (!pat || pat->kind != RUST_AST_PAT_Ident || pat->by_ref || !sv_eq_cstr(pat->ident.name, "self")) return false;
    memset(es, 0, sizeof *es);
    es->kind = ES_VALUE;
    es->mutbl = Mutability_Not;
    const Ty *ty = p->ty;
    if (ty->kind == RUST_AST_TY_ImplicitSelf) {
        es->kind = ES_VALUE;
        es->mutbl = pat->mutbl;
    } else if ((ty->kind == RUST_AST_TY_Ref || ty->kind == RUST_AST_TY_PinnedRef) && ty->inner &&
               ty->inner->kind == RUST_AST_TY_ImplicitSelf) {
        es->kind = ty->kind == RUST_AST_TY_Ref ? ES_REGION : ES_PINNED;
        es->mutbl = ty->mutbl;
        es->has_lifetime = ty->has_lifetime;
        es->lifetime = ty->lifetime;
    } else {
        es->kind = ES_EXPLICIT;
        es->ty = ty;
        es->mutbl = pat->mutbl;
    }
    return true;
}

static RfResult rewrite_opt_lifetime(const RfCtx *ctx, bool has, const Lifetime *l) {
    if (!has) return rf_ok(sv_make("", 0));
    StrView result;
    RF_TRY(result, rf_rewrite_lifetime(ctx, l, rf_shape_legacy(rf_config_max_width(ctx->config), rf_indent_empty())));
    return rf_ok(rf_concat(result, SV_LIT(" ")));
}

static RfResult rewrite_explicit_self(const RfCtx *ctx, const ExplicitSelf *explicit_self, StrView param_attrs,
                                      Span span, RfShape shape, bool has_multiple_attr_lines) {
    StrView self_str = sv_make("", 0);
    switch (explicit_self->kind) {
    case ES_REGION: {
        StrView mut_str = rf_format_mutability(explicit_self->mutbl);
        StrView lifetime_str;
        RF_TRY(lifetime_str, rewrite_opt_lifetime(ctx, explicit_self->has_lifetime, &explicit_self->lifetime));
        self_str = rf_concat4(SV_LIT("&"), lifetime_str, mut_str, SV_LIT("self"));
        break;
    }
    case ES_PINNED: {
        StrView mut_str = explicit_self->mutbl == Mutability_Mut ? SV_LIT("mut") : SV_LIT("const");  // ptr_str
        StrView lifetime_str;
        RF_TRY(lifetime_str, rewrite_opt_lifetime(ctx, explicit_self->has_lifetime, &explicit_self->lifetime));
        self_str = rf_fmt("&" RF_SV_FMT "pin " RF_SV_FMT " self", RF_SV_ARG(lifetime_str), RF_SV_ARG(mut_str));
        break;
    }
    case ES_EXPLICIT: {
        StrView type_str;
        RF_TRY(type_str, rf_rewrite_ty(ctx, explicit_self->ty,
                                       rf_shape_legacy(rf_config_max_width(ctx->config), rf_indent_empty())));
        self_str = rf_concat3(rf_format_mutability(explicit_self->mutbl), SV_LIT("self: "), type_str);
        break;
    }
    case ES_VALUE: self_str = rf_concat(rf_format_mutability(explicit_self->mutbl), SV_LIT("self")); break;
    default: break;
    }
    return rf_combine_strs_with_missing_comments(ctx, param_attrs, self_str, span, shape, !has_multiple_attr_lines);
}

RfResult rf_rewrite_param(const RfCtx *ctx, const Param *self, RfShape shape) {
    StrView param_attrs_result;
    RF_TRY(param_attrs_result, rf_rewrite_attrs(ctx, &self->attrs, rf_shape_legacy(shape.width, shape.indent)));
    // N.B. Doc comments aren't typically valid syntax, but could appear
    // in the presence of certain macros - https://github.com/rust-lang/rustfmt/issues/4936
    Span span;
    bool has_multiple_attr_lines = false, has_doc_comments = false;
    if (self->attrs.len != 0) {
        span = rf_mk_sp(self->attrs.items[self->attrs.len - 1].span.hi, self->pat->span.lo);
        has_multiple_attr_lines = rf_contains_char(param_attrs_result, '\n');
        for (size_t i = 0; i < self->attrs.len; i++)
            if (self->attrs.items[i].is_doc_comment) has_doc_comments = true;
    } else {
        span = rf_mk_sp(self->span.lo, self->span.lo);
    }

    ExplicitSelf explicit_self;
    if (param_to_self(self, &explicit_self)) {
        return rewrite_explicit_self(ctx, &explicit_self, param_attrs_result, span, shape, has_multiple_attr_lines);
    }
    if (rf_is_named_param(self)) {
        StrView param_name;
        RF_TRY(param_name, rf_rewrite_pat(ctx, self->pat, rf_shape_legacy(shape.width, shape.indent)));
        StrView r0;
        RF_TRY(r0, rf_combine_strs_with_missing_comments(ctx, param_attrs_result, param_name, span, shape,
                                                         !has_multiple_attr_lines && !has_doc_comments));
        RfBuf result = rf_buf_from(r0);

        if (!is_empty_infer(self->ty, self->pat->span)) {
            StrView before_comment, after_comment;
            get_missing_param_comments(ctx, self->pat->span, self->ty->span, shape, &before_comment, &after_comment);
            rf_buf_push(&result, before_comment);
            rf_buf_push(&result, rf_colon_spaces(ctx->config));
            rf_buf_push(&result, after_comment);
            size_t overhead = rf_last_line_width(rf_buf_view(&result));
            RfOptSize max_width = rf_checked_sub(shape.width, overhead);
            if (!max_width.has) return rf_err(rf_error_exceeds(shape.width, rf_spanned_param(self)));
            RfResult ty_str = rf_rewrite_ty(ctx, self->ty, rf_shape_legacy(max_width.v, shape.indent));
            if (ty_str.ok) {
                rf_buf_push(&result, ty_str.v);
            } else {
                StrView prev_str =
                    param_attrs_result.len == 0
                        ? param_attrs_result
                        : rf_concat(param_attrs_result, rf_shape_to_string_with_newline(shape, ctx->config));

                StrView r1;
                RF_TRY(r1, rf_combine_strs_with_missing_comments(ctx, prev_str, param_name, span, shape,
                                                                 !has_multiple_attr_lines));
                result = rf_buf_from(r1);
                rf_buf_push(&result, before_comment);
                rf_buf_push(&result, rf_colon_spaces(ctx->config));
                rf_buf_push(&result, after_comment);
                size_t overhead2 = rf_last_line_width(rf_buf_view(&result));
                RfOptSize max_width2 = rf_checked_sub(shape.width, overhead2);
                if (!max_width2.has) return rf_err(rf_error_exceeds(shape.width, rf_spanned_param(self)));
                StrView ty_str2;
                RF_TRY(ty_str2, rf_rewrite_ty(ctx, self->ty, rf_shape_legacy(max_width2.v, shape.indent)));
                rf_buf_push(&result, ty_str2);
            }
        }

        return rf_ok(rf_buf_view(&result));
    }
    return rf_rewrite_ty(ctx, self->ty, shape);
}

uint32_t rf_span_lo_for_param(const Param *param) {
    if (param->attrs.len == 0) {
        if (rf_is_named_param(param)) return param->pat->span.lo;
        return param->ty->span.lo;
    }
    return param->attrs.items[0].span.lo;
}

uint32_t rf_span_hi_for_param(const RfCtx *ctx, const Param *param) {
    if (param->ty->kind == RUST_AST_TY_Infer) {
        if (sv_eq_cstr(rf_ctx_snippet(ctx, param->ty->span), "_")) return param->ty->span.hi;
        if (rf_is_named_param(param)) return param->pat->span.hi;
    }
    return param->ty->span.hi;
}

bool rf_is_named_param(const Param *param) { return !(param->pat && param->pat->kind == RUST_AST_PAT_Missing); }

// ---------------------------------------------------------------------------
// fn signatures

typedef struct {
    size_t one_line_budget;
    size_t multi_line_budget;
    RfIndent indent;
} ParamBudgets;

static ParamBudgets compute_budgets_for_params(const RfCtx *ctx, StrView result, RfIndent indent, size_t ret_str_len,
                                               RfFnBraceStyle fn_brace_style, bool force_vertical_layout);
static RfResult rewrite_params(const RfCtx *ctx, const ParamPtrVec *params, size_t one_line_budget,
                               size_t multi_line_budget, RfIndent indent, RfIndent param_indent, Span span,
                               bool variadic);

static FnBaseResult fn_base_err(RfRewriteError e) {
    FnBaseResult r;
    memset(&r, 0, sizeof r);
    r.ok = false;
    r.v.result = sv_make("", 0);
    r.err = e;
    return r;
}

/// `let dst = expr?;` for an RfResult in rewrite_fn_base.
#define TRY_FB(dst, expr)                                   \
    do {                                                    \
        RfResult try_fb_ = (expr);                          \
        if (!try_fb_.ok) return fn_base_err(try_fb_.err);   \
        (dst) = try_fb_.v;                                  \
    } while (0)

// Return type is (result, force_new_line_for_brace)
static FnBaseResult rewrite_fn_base(const RfCtx *ctx, RfIndent indent, Ident ident, const ItemFnSig *fn_sig,
                                    Span span, RfFnBraceStyle fn_brace_style) {
    const RfConfig *config = ctx->config;
    bool force_new_line_for_brace = false;

    const WhereClause *where_clause = &fn_sig->generics->where_clause;

    RfBuf result = RF_BUF_INIT;
    rf_buf_push(&result, fn_sig_to_str(fn_sig, ctx));

    // fn foo
    rf_buf_push_cstr(&result, "fn ");

    // Generics.
    size_t overhead = fn_brace_style == RF_FN_BRACE_SAME_LINE ? 4 /* `() {` */ : 2 /* `()` */;
    size_t used_width = rf_last_line_used_width(rf_buf_view(&result), rf_indent_width(indent));
    size_t one_line_budget0 = rf_ctx_budget(ctx, used_width + overhead);
    RfShape shape = {one_line_budget0, indent, used_width};
    const FnDecl *fd = fn_sig->decl;
    StrView generics_str;
    TRY_FB(generics_str, rewrite_generics(ctx, rf_rewrite_ident(ctx, &ident), fn_sig->generics, shape));
    rf_buf_push(&result, generics_str);

    // snuggle_angle_bracket (lines(generics_str).last().trim_start().len() == 1) is only read by
    // the non-default indent_style = Visual path; not computed.

    // Note that the width and indent don't really matter, we'll re-layout the
    // return type later anyway.
    StrView ret_str;
    TRY_FB(ret_str, rf_rewrite_fn_ret_ty(ctx, &fd->output, rf_shape_indented(indent, config)));

    bool multi_line_ret_str = rf_contains_char(ret_str, '\n');
    size_t ret_str_len = multi_line_ret_str ? 0 : ret_str.len;

    // Params.
    ParamBudgets budgets = compute_budgets_for_params(ctx, rf_buf_view(&result), indent, ret_str_len, fn_brace_style,
                                                      multi_line_ret_str);
    size_t one_line_budget = budgets.one_line_budget;
    size_t multi_line_budget = budgets.multi_line_budget;
    RfIndent param_indent = budgets.indent;

    rf_buf_push_char(&result, '(');
    // Check if vertical layout was forced.
    // non-default config: indent_style = Visual (a newline after `(` when one_line_budget == 0).

    uint32_t params_end;
    if (fd->inputs.len == 0) {
        params_end =
            rf_sp_span_after(ctx->snippet_provider, rf_mk_sp(fn_sig->generics->span.hi, span.hi), SV_LIT(")"));
    } else {
        Span last_span = rf_mk_sp(rf_spanned_param(fd->inputs.items[fd->inputs.len - 1]).hi, span.hi);
        params_end = rf_sp_span_after(ctx->snippet_provider, last_span, SV_LIT(")"));
    }
    Span params_span = rf_mk_sp(
        rf_sp_span_after(ctx->snippet_provider, rf_mk_sp(fn_sig->generics->span.hi, span.hi), SV_LIT("(")),
        params_end);
    StrView param_str;
    TRY_FB(param_str, rewrite_params(ctx, &fd->inputs, one_line_budget, multi_line_budget, indent, param_indent,
                                     params_span, fn_decl_c_variadic(fd)));

    bool put_params_in_block =
        (rf_contains_char(param_str, '\n') || param_str.len > one_line_budget) && fd->inputs.len != 0;

    bool params_last_line_contains_comment = false;
    bool no_params_and_over_max_width = false;

    if (put_params_in_block) {
        param_indent = rf_indent_block_indent(indent, config);
        rf_buf_push(&result, rf_indent_to_string_with_newline(param_indent, config));
        rf_buf_push(&result, param_str);
        rf_buf_push(&result, rf_indent_to_string_with_newline(indent, config));
        rf_buf_push_char(&result, ')');
    } else {
        rf_buf_push(&result, param_str);
        size_t used_width2 =
            rf_last_line_used_width(rf_buf_view(&result), rf_indent_width(indent)) + rf_first_line_width(ret_str);
        // Put the closing brace on the next line if it overflows the max width.
        // 1 = `)`
        bool closing_paren_overflow_max_width = fd->inputs.len == 0 && used_width2 + 1 > rf_config_max_width(config);
        // If the last line of params contains comment, we cannot put the closing paren
        // on the same line.
        {
            StrViewVec pl = rf_lines(param_str);
            params_last_line_contains_comment = pl.len != 0 && rf_contains(sv_last_line_of(&pl), SV_LIT("//"));
        }

        if (rf_config_style_edition(config) >= RF_STYLE_2024) {
            if (closing_paren_overflow_max_width) {
                rf_buf_push_char(&result, ')');
                rf_buf_push(&result, rf_indent_to_string_with_newline(indent, config));
                no_params_and_over_max_width = true;
            } else if (params_last_line_contains_comment) {
                rf_buf_push(&result, rf_indent_to_string_with_newline(indent, config));
                rf_buf_push_char(&result, ')');
                no_params_and_over_max_width = true;
            } else {
                rf_buf_push_char(&result, ')');
            }
        } else {
            if (closing_paren_overflow_max_width || params_last_line_contains_comment)
                rf_buf_push(&result, rf_indent_to_string_with_newline(indent, config));
            rf_buf_push_char(&result, ')');
        }
    }

    // Return type.
    if (!fn_ret_ty_is_default(&fd->output)) {
        bool ret_should_indent;
        if (put_params_in_block || fd->inputs.len == 0) {
            // If our params are block layout then we surely must have space.
            ret_should_indent = false;
        } else if (params_last_line_contains_comment) {
            ret_should_indent = false;
        } else if (rf_contains_char(rf_buf_view(&result), '\n') || multi_line_ret_str) {
            ret_should_indent = true;
        } else {
            // If the return type would push over the max width, then put the return type on
            // a new line. With the +1 for the signature length an additional space between
            // the closing parenthesis of the param and the arrow '->' is considered.
            size_t sig_length = result.len + rf_indent_width(indent) + ret_str_len + 1;

            // If there is no where-clause, take into account the space after the return type
            // and the brace.
            if (where_clause->predicates.len == 0) sig_length += 2;

            ret_should_indent = sig_length > rf_config_max_width(config);
        }
        RfShape ret_shape = {0, {0, 0}, 0};
        if (ret_should_indent) {
            if (rf_config_style_edition(config) <= RF_STYLE_2021 ||
                rf_config_indent_style(config) == RF_INDENT_STYLE_VISUAL) {
                RfIndent ind;
                if (param_str.len == 0) {
                    // Aligning with nonexistent params looks silly.
                    force_new_line_for_brace = true;
                    ind = rf_indent_add_usize(indent, 4);
                } else {
                    // FIXME: we might want to check that using the param indent
                    // doesn't blow our budget, and if it does, then fallback to
                    // the where-clause indent.
                    ind = param_indent;
                }

                rf_buf_push(&result, rf_indent_to_string_with_newline(ind, config));
                ret_shape = rf_shape_indented(ind, config);
            } else {
                RfShape rs = rf_shape_indented(indent, config);
                if (param_str.len == 0) {
                    // Aligning with nonexistent params looks silly.
                    force_new_line_for_brace = true;
                    // context.use_block_indent() is always true
                    RfOptShape o = rf_shape_offset_left(rs, 4);
                    if (o.has) rs = o.v;
                }

                rf_buf_push(&result, rf_indent_to_string_with_newline(rs.indent, config));
                ret_shape = rs;
            }
        } else {
            if (rf_config_style_edition(config) >= RF_STYLE_2024) {
                if (param_str.len != 0 || !no_params_and_over_max_width) rf_buf_push_char(&result, ' ');
            } else {
                rf_buf_push_char(&result, ' ');
            }

            RfShape rs = rf_shape_indented(indent, config);
            RfOptShape o = rf_shape_offset_left(rs, rf_last_line_width(rf_buf_view(&result)));
            ret_shape = o.has ? o.v : rs;
        }

        if (multi_line_ret_str || ret_should_indent) {
            // Now that we know the proper indent and width, we need to
            // re-layout the return type.
            StrView ret_str2;
            TRY_FB(ret_str2, rf_rewrite_fn_ret_ty(ctx, &fd->output, ret_shape));
            rf_buf_push(&result, ret_str2);
        } else {
            rf_buf_push(&result, ret_str);
        }

        // Comment between return type and the end of the decl.
        uint32_t snippet_lo = rf_spanned_fn_ret_ty(&fd->output).hi;
        if (where_clause->predicates.len == 0) {
            uint32_t snippet_hi = span.hi;
            StrView snippet = rf_ctx_snippet(ctx, rf_mk_sp(snippet_lo, snippet_hi));
            // Try to preserve the layout of the original snippet.
            bool original_starts_with_newline = false;
            {
                size_t i = 0;
                while (i < snippet.len && snippet.ptr[i] == ' ') i++;
                if (i < snippet.len) original_starts_with_newline = rf_starts_with_newline(sv_tail(snippet, i));
            }
            bool original_ends_with_newline = false;
            {
                size_t n = snippet.len;
                while (n > 0 && snippet.ptr[n - 1] == ' ') n--;
                if (n > 0) original_ends_with_newline = rf_ends_with(sv_tail(snippet, n - 1), SV_LIT("\n"));
            }
            snippet = rf_trim(snippet);
            if (snippet.len != 0) {
                rf_buf_push_char(&result, original_starts_with_newline ? '\n' : ' ');
                rf_buf_push(&result, snippet);
                if (original_ends_with_newline) force_new_line_for_brace = true;
            }
        }
    }

    uint32_t pos_before_where = fn_ret_ty_is_default(&fd->output) ? params_span.hi : fd->output.ty->span.hi;

    bool is_params_multi_lined = rf_contains_char(param_str, '\n');

    WhereClauseSpace space = put_params_in_block && ret_str.len == 0 ? WCS_SPACE : WCS_NEWLINE;
    WhereClauseOption option = wco_new(fn_brace_style == RF_FN_BRACE_NONE, space);
    if (is_params_multi_lined) option.veto_single_line = true;
    RfOptU32 span_end = {true, span.hi};
    StrView where_clause_str;
    TRY_FB(where_clause_str,
           rewrite_where_clause(ctx, where_clause, brace_style(config), rf_shape_indented(indent, config), true,
                                SV_LIT("{"), span_end, pos_before_where, option));
    // If there are neither where-clause nor return type, we may be missing comments between
    // params and `{`.
    if (where_clause_str.len == 0) {
        if (fn_ret_ty_is_default(&fd->output)) {
            Span ret_span = fd->output.span;
            RfResult mc = rf_recover_missing_comment_in_span(
                // from after the closing paren to right before block or semicolon
                rf_mk_sp(ret_span.lo, span.hi), shape, ctx, rf_last_line_width(rf_buf_view(&result)));
            if (mc.ok && mc.v.len != 0) {
                rf_buf_push(&result, mc.v);
                force_new_line_for_brace = true;
            }
        }
    }

    rf_buf_push(&result, where_clause_str);

    bool ends_with_comment = rf_last_line_contains_single_line_comment(rf_buf_view(&result));
    force_new_line_for_brace |= ends_with_comment;
    force_new_line_for_brace |=
        is_params_multi_lined && rf_config_where_single_line(config) && where_clause_str.len != 0;
    FnBaseResult out;
    out.ok = true;
    out.v.result = rf_buf_view(&result);
    out.v.ends_with_comment = ends_with_comment;
    out.v.force_new_line_for_brace = force_new_line_for_brace;
    out.err = rf_error_unknown();
    return out;
}

#undef TRY_FB

typedef struct {
    const RfCtx *ctx;
    const ParamPtrVec *params;
    size_t multi_line_budget;
    RfIndent param_indent;
} ParamsEnv;

static uint32_t params_lo(void *env, size_t i) {
    ParamsEnv *e = env;
    return rf_span_lo_for_param(e->params->items[i]);
}
static uint32_t params_hi(void *env, size_t i) {
    ParamsEnv *e = env;
    return e->params->items[i]->ty->span.hi;
}
static RfResult params_item(void *env, size_t i) {
    ParamsEnv *e = env;
    RfResult r = rf_rewrite_param(e->ctx, e->params->items[i], rf_shape_legacy(e->multi_line_budget, e->param_indent));
    if (r.ok) return r;
    return rf_ok(rf_ctx_snippet(e->ctx, rf_spanned_param(e->params->items[i])));
}

static RfResult rewrite_params(const RfCtx *ctx, const ParamPtrVec *params, size_t one_line_budget,
                               size_t multi_line_budget, RfIndent indent, RfIndent param_indent, Span span,
                               bool variadic) {
    const RfConfig *config = ctx->config;
    if (params->len == 0) {
        StrView comment = rf_trim(rf_ctx_snippet(ctx, rf_mk_sp(span.lo,
                                                               // to remove ')'
                                                               span.hi - 1)));
        return rf_ok(comment);
    }
    ParamsEnv env = {ctx, params, multi_line_budget, param_indent};
    RfListItemVec param_items = rf_itemize_list(ctx->snippet_provider, params->len, SV_LIT(")"), SV_LIT(","),
                                                params_lo, params_hi, params_item, &env, span.lo, span.hi, false);

    // fn_params_layout = Tall: to_list_tactic = HorizontalVertical
    RfDefinitiveListTactic tactic = rf_definitive_tactic(param_items.items, param_items.len,
                                                         rf_lt(RF_LT_HORIZONTAL_VERTICAL), RF_SEPARATOR_COMMA,
                                                         one_line_budget);
    size_t budget = rf_dlt_eq(tactic, rf_dlt(RF_DLT_HORIZONTAL)) ? one_line_budget : multi_line_budget;
    // non-default config: indent_style = Visual (indent = param_indent, no trailing separator)
    RfIndent indent2 = rf_indent_block_indent(indent, config);
    RfSeparatorTactic trailing_separator = variadic ? RF_SEP_TACTIC_NEVER : trailing_comma(config);
    RfListFormatting fmt = rf_list_formatting_new(rf_shape_legacy(budget, indent2), config);
    fmt.tactic = tactic;
    fmt.trailing_separator = trailing_separator;
    fmt.ends_with_newline = rf_dlt_ends_with_newline(tactic, rf_config_indent_style(config));
    fmt.preserve_newline = true;
    return rf_write_list(&param_items, &fmt);
}

static ParamBudgets compute_budgets_for_params(const RfCtx *ctx, StrView result, RfIndent indent, size_t ret_str_len,
                                               RfFnBraceStyle fn_brace_style, bool force_vertical_layout) {
    const RfConfig *config = ctx->config;
    // Try keeping everything on the same line.
    if (!rf_contains_char(result, '\n') && !force_vertical_layout) {
        // 2 = `()`, 3 = `() `, space is before ret_string.
        size_t overhead = ret_str_len == 0 ? 2 : 3;
        size_t used_space = rf_indent_width(indent) + result.len + ret_str_len + overhead;
        switch (fn_brace_style) {
        case RF_FN_BRACE_NONE: used_space += 1; break;       // 1 = `;`
        case RF_FN_BRACE_SAME_LINE: used_space += 2; break;  // 2 = `{}`
        case RF_FN_BRACE_NEXT_LINE: break;
        default: break;
        }
        size_t one_line_budget = rf_ctx_budget(ctx, used_space);

        if (one_line_budget > 0) {
            // non-default config: indent_style = Visual
            RfIndent ind = rf_indent_block_indent(indent, config);
            ParamBudgets b = {one_line_budget, rf_ctx_budget(ctx, rf_indent_width(ind) + 1), ind};
            return b;
        }
    }

    // Didn't work. we must force vertical layout and put params on a newline.
    RfIndent new_indent = rf_indent_block_indent(indent, config);
    // 1 = `,`
    size_t used_space = rf_indent_width(new_indent) + 1;
    ParamBudgets b = {0, rf_ctx_budget(ctx, used_space), new_indent};
    return b;
}

static RfFnBraceStyle newline_for_brace(const RfConfig *config, const WhereClause *where_clause) {
    size_t predicate_count = where_clause->predicates.len;

    if (rf_config_where_single_line(config) && predicate_count == 1) return RF_FN_BRACE_SAME_LINE;
    BraceStyle bs = brace_style(config);

    bool use_next_line = bs == BRACE_ALWAYS_NEXT_LINE || (bs == BRACE_SAME_LINE_WHERE && predicate_count > 0);
    return use_next_line ? RF_FN_BRACE_NEXT_LINE : RF_FN_BRACE_SAME_LINE;
}

static RfResult rewrite_generics(const RfCtx *ctx, StrView ident, const Generics *generics, RfShape shape) {
    // FIXME: convert bounds to where-clauses where they get too big or if
    // there is a where-clause at all.

    if (generics->params.len == 0) return rf_ok(ident);

    RfRwNodeVec params = {NULL, 0, 0};
    for (size_t i = 0; i < generics->params.len; i++) rf_push(&params, rf_rw_generic_param(generics->params.items[i]));
    return rf_rewrite_with_angle_brackets(ctx, ident, &params, shape, generics->span);
}

static RfShapeResult generics_shape_from_config(const RfConfig *config, RfShape shape, size_t offset, Span span) {
    (void)offset;  // non-default config: indent_style = Visual
    // 1 = ","
    return sub_width_r(
        rf_shape_with_max_width(rf_shape_block_indent(rf_shape_block(shape), rf_config_tab_spaces(config)), config), 1,
        span);
}

// ---------------------------------------------------------------------------
// where clauses

typedef struct {
    StrView keyword;
    bool allow_single_line;
} WhereKeyword;
RF_RESULT_TYPE(WhereKeywordResult, WhereKeyword);

static WhereKeywordResult rewrite_where_keyword(const RfCtx *ctx, const WherePredicatePtrVec *predicates,
                                                Span where_span, RfShape shape, uint32_t span_end_before_where,
                                                WhereClauseOption where_clause_option);
static RfResult rewrite_bounds_on_where_clause(const RfCtx *ctx, const WherePredicatePtrVec *predicates,
                                               RfShape shape, StrView terminator, RfOptU32 span_end,
                                               WhereClauseOption where_clause_option, bool force_single_line);

static RfResult rewrite_where_clause_rfc_style(const RfCtx *ctx, const WherePredicatePtrVec *predicates,
                                               Span where_span, RfShape shape, StrView terminator, RfOptU32 span_end,
                                               uint32_t span_end_before_where,
                                               WhereClauseOption where_clause_option) {
    const RfConfig *config = ctx->config;
    WhereKeywordResult kw =
        rewrite_where_keyword(ctx, predicates, where_span, shape, span_end_before_where, where_clause_option);
    if (!kw.ok) return rf_err(kw.err);
    StrView where_keyword = kw.v.keyword;
    bool allow_single_line = kw.v.allow_single_line;

    // 1 = `,`
    RfShape cs0;
    TRY_SHAPE(cs0, block_left_r(rf_shape_with_max_width(rf_shape_block(shape), config), rf_config_tab_spaces(config),
                                where_span));
    RfShape clause_shape;
    TRY_SHAPE(clause_shape, sub_width_r(cs0, 1, where_span));
    bool force_single_line =
        rf_config_where_single_line(config) && predicates->len == 1 && !where_clause_option.veto_single_line;

    StrView preds_str;
    RF_TRY(preds_str, rewrite_bounds_on_where_clause(ctx, predicates, clause_shape, terminator, span_end,
                                                     where_clause_option, force_single_line));

    // 6 = `where `
    StrView clause_sep;
    if ((allow_single_line && !rf_contains_char(preds_str, '\n') && 6 + preds_str.len <= shape.width) ||
        force_single_line) {
        clause_sep = SV_LIT(" ");
    } else {
        clause_sep = rf_indent_to_string_with_newline(clause_shape.indent, config);
    }

    return rf_ok(rf_concat3(where_keyword, clause_sep, preds_str));
}

static void missing_span_before_after_where(uint32_t before_item_span_end, const WherePredicatePtrVec *predicates,
                                            Span where_span, Span *before_out, Span *after_out);

static StrView comment_separator(StrView comment, RfShape s, const RfConfig *config) {
    if (comment.len == 0) return sv_make("", 0);
    return rf_indent_to_string_with_newline(s.indent, config);
}

static WhereKeywordResult where_keyword_err(RfRewriteError e) {
    WhereKeywordResult r;
    r.ok = false;
    r.v.keyword = sv_make("", 0);
    r.v.allow_single_line = false;
    r.err = e;
    return r;
}

/// Rewrite `where` and comment around it.
static WhereKeywordResult rewrite_where_keyword(const RfCtx *ctx, const WherePredicatePtrVec *predicates,
                                                Span where_span, RfShape shape, uint32_t span_end_before_where,
                                                WhereClauseOption where_clause_option) {
    const RfConfig *config = ctx->config;
    RfShape block_shape = rf_shape_with_max_width(rf_shape_block(shape), config);
    // 1 = `,`
    RfShapeResult cs0 = block_left_r(block_shape, rf_config_tab_spaces(config), where_span);
    if (!cs0.ok) return where_keyword_err(cs0.err);
    RfShapeResult clause_shape = sub_width_r(cs0.v, 1, where_span);
    if (!clause_shape.ok) return where_keyword_err(clause_shape.err);

    Span span_before, span_after;
    missing_span_before_after_where(span_end_before_where, predicates, where_span, &span_before, &span_after);
    // rewrite_comments_before_after_where
    RfResult before = rf_rewrite_missing_comment(span_before, shape, ctx);
    if (!before.ok) return where_keyword_err(before.err);
    RfResult after =
        rf_rewrite_missing_comment(span_after, rf_shape_block_indent(shape, rf_config_tab_spaces(ctx->config)), ctx);
    if (!after.ok) return where_keyword_err(after.err);
    StrView comment_before = before.v;
    StrView comment_after = after.v;

    StrView starting_newline;
    if (where_clause_option.snuggle == WCS_SPACE && comment_before.len == 0) {
        starting_newline = SV_LIT(" ");
    } else if (where_clause_option.snuggle == WCS_NONE) {
        starting_newline = SV_LIT("");
    } else {
        starting_newline = rf_indent_to_string_with_newline(block_shape.indent, config);
    }

    StrView newline_before_where = comment_separator(comment_before, shape, config);
    StrView newline_after_where = comment_separator(comment_after, clause_shape.v, config);
    RfBuf result = RF_BUF_INIT;
    rf_buf_push(&result, starting_newline);
    rf_buf_push(&result, comment_before);
    rf_buf_push(&result, newline_before_where);
    rf_buf_push_cstr(&result, "where");
    rf_buf_push(&result, newline_after_where);
    rf_buf_push(&result, comment_after);
    bool allow_single_line =
        where_clause_option.allow_single_line && comment_before.len == 0 && comment_after.len == 0;

    WhereKeywordResult out;
    out.ok = true;
    out.v.keyword = rf_buf_view(&result);
    out.v.allow_single_line = allow_single_line;
    out.err = rf_error_unknown();
    return out;
}

typedef struct {
    const RfCtx *ctx;
    const WherePredicatePtrVec *predicates;
    RfShape shape;
} WherePredsEnv;

static uint32_t where_pred_lo(void *env, size_t i) {
    WherePredsEnv *e = env;
    return rf_spanned_where_predicate(e->predicates->items[i]).lo;
}
static uint32_t where_pred_hi(void *env, size_t i) {
    WherePredsEnv *e = env;
    return rf_spanned_where_predicate(e->predicates->items[i]).hi;
}
static RfResult where_pred_item(void *env, size_t i) {
    WherePredsEnv *e = env;
    return rf_rewrite_where_predicate(e->ctx, e->predicates->items[i], e->shape);
}

/// Rewrite bounds on a where clause.
static RfResult rewrite_bounds_on_where_clause(const RfCtx *ctx, const WherePredicatePtrVec *predicates,
                                               RfShape shape, StrView terminator, RfOptU32 span_end,
                                               WhereClauseOption where_clause_option, bool force_single_line) {
    const RfConfig *config = ctx->config;
    uint32_t span_start = rf_spanned_where_predicate(predicates->items[0]).lo;
    // If we don't have the start of the next span, then use the end of the
    // predicates, but that means we miss comments.
    uint32_t end_of_preds = rf_spanned_where_predicate(predicates->items[predicates->len - 1]).hi;
    uint32_t span_end2 = span_end.has ? span_end.v : end_of_preds;
    WherePredsEnv env = {ctx, predicates, shape};
    RfListItemVec items = rf_itemize_list(ctx->snippet_provider, predicates->len, terminator, SV_LIT(","),
                                          where_pred_lo, where_pred_hi, where_pred_item, &env, span_start, span_end2,
                                          false);
    RfSeparatorTactic comma_tactic =
        where_clause_option.suppress_comma || force_single_line ? RF_SEP_TACTIC_NEVER : trailing_comma(config);

    // shape should be vertical only and only if we have `force_single_line` option enabled
    // and the number of items of the where-clause is equal to 1
    RfDefinitiveListTactic shape_tactic = force_single_line ? rf_dlt(RF_DLT_HORIZONTAL) : rf_dlt(RF_DLT_VERTICAL);

    bool preserve_newline = rf_config_style_edition(config) <= RF_STYLE_2021;

    RfListFormatting fmt = rf_list_formatting_new(shape, config);
    fmt.tactic = shape_tactic;
    fmt.trailing_separator = comma_tactic;
    fmt.preserve_newline = preserve_newline;
    return rf_write_list(&items, &fmt);
}

static RfResult rewrite_where_clause(const RfCtx *ctx, const WhereClause *where_clause, BraceStyle brace_style_,
                                     RfShape shape, bool on_new_line, StrView terminator, RfOptU32 span_end,
                                     uint32_t span_end_before_where, WhereClauseOption where_clause_option) {
    const WherePredicatePtrVec *predicates = &where_clause->predicates;
    Span where_span = where_clause->span;

    if (predicates->len == 0) return rf_ok(sv_make("", 0));

    // indent_style is always Block: the rfc style. (The Visual-style layout that
    // follows in rustfmt is a non-default config path.)
    (void)brace_style_;
    (void)on_new_line;
    return rewrite_where_clause_rfc_style(ctx, predicates, where_span, shape, terminator, span_end,
                                          span_end_before_where, where_clause_option);
}

static void missing_span_before_after_where(uint32_t before_item_span_end, const WherePredicatePtrVec *predicates,
                                            Span where_span, Span *before_out, Span *after_out) {
    Span missing_span_before = rf_mk_sp(before_item_span_end, where_span.lo);
    // 5 = `where`
    uint32_t pos_after_where = where_span.lo + 5;
    Span missing_span_after = rf_mk_sp(pos_after_where, rf_spanned_where_predicate(predicates->items[0]).lo);
    *before_out = missing_span_before;
    *after_out = missing_span_after;
}

static StrView format_header(const RfCtx *ctx, StrView item_name, Ident ident, const Visibility *vis,
                             RfIndent offset) {
    RfBuf result = RF_BUF_INIT;
    RfShape shape = rf_shape_indented(offset, ctx->config);

    rf_buf_push(&result, rf_trim(rf_format_visibility(ctx, vis)));

    // Check for a missing comment between the visibility and the item name.
    uint32_t after_vis = vis->span.hi;
    RfOptU32 before_item_name =
        rf_sp_opt_span_before(ctx->snippet_provider, rf_mk_sp(vis->span.lo, ident.span.hi), rf_trim(item_name));
    if (before_item_name.has) {
        Span missing_span = rf_mk_sp(after_vis, before_item_name.v);
        RfResult rwc = rf_combine_strs_with_missing_comments(ctx, rf_buf_view(&result), item_name, missing_span, shape,
                                                             /* allow_extend */ true);
        if (rwc.ok) result = rf_buf_from(rwc.v);
    }

    rf_buf_push(&result, rf_rewrite_ident(ctx, &ident));

    return rf_buf_view(&result);
}

static RfOpt format_generics(const RfCtx *ctx, const Generics *generics, BraceStyle brace_style_, BracePos brace_pos,
                             RfIndent offset, Span span, size_t used_width) {
    const RfConfig *config = ctx->config;
    RfShape shape = rf_shape_legacy(rf_ctx_budget(ctx, used_width + rf_indent_width(offset)), offset);
    StrView r0;
    TRY_OPT_RES(r0, rewrite_generics(ctx, SV_LIT(""), generics, shape));
    RfBuf result = rf_buf_from(r0);

    // If the generics are not parameterized then generics.span.hi() == 0,
    // so we use span.lo(), which is the position after `struct Foo`.
    uint32_t span_end_before_where = generics->params.len != 0 ? generics->span.hi : span.lo;
    bool same_line_brace;
    RfOpt missed_comments;
    if (generics->where_clause.predicates.len != 0) {
        size_t budget = rf_ctx_budget(ctx, rf_last_line_used_width(rf_buf_view(&result), rf_indent_width(offset)));
        WhereClauseOption option = wco_snuggled(rf_buf_view(&result));
        if (brace_pos == BRACE_POS_NONE) option.suppress_comma = true;
        RfOptU32 span_end = {true, span.hi};
        StrView where_clause_str;
        TRY_OPT_RES(where_clause_str,
                    rewrite_where_clause(ctx, &generics->where_clause, brace_style_,
                                         rf_shape_legacy(budget, rf_indent_block_only(offset)), true, SV_LIT("{"),
                                         span_end, span_end_before_where, option));
        rf_buf_push(&result, where_clause_str);
        same_line_brace = brace_pos == BRACE_POS_FORCE_SAME_LINE || brace_style_ == BRACE_PREFER_SAME_LINE;
        // missed comments are taken care of in #rewrite_where_clause
        missed_comments = rf_none();
    } else {
        same_line_brace = brace_pos == BRACE_POS_FORCE_SAME_LINE ||
                          ((rf_contains_char(rf_buf_view(&result), '\n') && brace_style_ == BRACE_PREFER_SAME_LINE) ||
                           brace_style_ != BRACE_ALWAYS_NEXT_LINE) ||
                          rf_trimmed_last_line_width(rf_buf_view(&result)) == 1;
        uint32_t hi = brace_pos == BRACE_POS_NONE ? span.hi
                                                  : rf_sp_span_before_last(ctx->snippet_provider, span, SV_LIT("{"));
        missed_comments = rf_opt(rf_rewrite_missing_comment(rf_mk_sp(span_end_before_where, hi), shape, ctx));
    }
    // add missing comments
    bool missed_line_comments = false;
    if (missed_comments.has && missed_comments.v.len != 0) {
        bool is_block = rf_is_last_comment_block(missed_comments.v);
        StrView sep = is_block ? SV_LIT(" ") : SV_LIT("\n");
        rf_buf_push(&result, sep);
        rf_buf_push(&result, missed_comments.v);
        missed_line_comments = !is_block;
    }
    if (brace_pos == BRACE_POS_NONE) return rf_some(rf_buf_view(&result));
    size_t total_used_width = rf_last_line_used_width(rf_buf_view(&result), used_width);
    size_t remaining_budget = rf_ctx_budget(ctx, total_used_width);
    // If the same line brace if forced, it indicates that we are rewriting an item with empty body,
    // and hence we take the closer into account as well for one line budget.
    // We assume that the closer has the same length as the opener.
    size_t overhead = brace_pos == BRACE_POS_FORCE_SAME_LINE ? 3 /* ` {}` */ : 2 /* ` {` */;
    bool forbid_same_line_brace = missed_line_comments || overhead > remaining_budget;
    if (!forbid_same_line_brace && same_line_brace) {
        rf_buf_push_char(&result, ' ');
    } else {
        rf_buf_push_char(&result, '\n');
        rf_buf_push(&result, rf_indent_to_string(rf_indent_block_only(offset), config));
    }
    rf_buf_push_char(&result, '{');

    return rf_some(rf_buf_view(&result));
}

// ---------------------------------------------------------------------------
// impl Rewrite for ast::ForeignItem

static RfResult rewrite_foreign_item(const RfCtx *ctx, const Item *self, RfShape shape) {
    StrView attrs_str;
    RF_TRY(attrs_str, rf_rewrite_attrs(ctx, &self->attrs, shape));
    // Drop semicolon or it will be interpreted as comment.
    // FIXME: this may be a faulty span from libsyntax.
    Span span = rf_mk_sp(self->span.lo, self->span.hi - 1);

    StrView item_str = sv_make("", 0);
    switch (self->kind) {
    case RUST_AST_ITEM_Fn: {
        if (self->body) {
            RfVisitor visitor = rf_visitor_from_context(ctx);
            visitor.block_indent = shape.indent;
            visitor.last_pos = self->span.lo;
            AttrVec inner_attrs = rf_inner_attributes(&self->attrs);
            rf_visitor_visit_fn(&visitor, self, self->span, &inner_attrs);
            item_str = rf_buf_view(&visitor.buffer);
            rf_visitor_drop(&visitor);
        } else {
            ItemFnSig sig = fn_sig_from_item(self);
            FnBaseResult base = rewrite_fn_base(ctx, shape.indent, self->ident, &sig, span, RF_FN_BRACE_NONE);
            if (!base.ok) return rf_err(base.err);
            item_str = rf_concat(base.v.result, SV_LIT(";"));
        }
        break;
    }
    case RUST_AST_ITEM_Static: {
        // FIXME(#21): we're dropping potential comments in between the
        // function kw here.
        StrView vis = rf_format_visibility(ctx, &self->vis);
        StrView safety = rf_format_safety(&self->safety);
        StrView mut_str = rf_format_mutability(self->mutbl);
        RfBuf prefix = RF_BUF_INIT;
        rf_buf_push(&prefix, vis);
        rf_buf_push(&prefix, safety);
        rf_buf_push_cstr(&prefix, "static ");
        rf_buf_push(&prefix, mut_str);
        rf_buf_push(&prefix, rf_rewrite_ident(ctx, &self->ident));
        rf_buf_push_cstr(&prefix, ":");
        // 1 = ;
        RfShape s1;
        TRY_SHAPE(s1, sub_width_r(shape, 1, self->ty->span));
        RfRwNode node = rf_rw_ty(self->ty);
        RfRhsAssignKind kind = rf_rhs_ty();
        RF_TRY(item_str, rf_rewrite_assign_rhs(ctx, rf_buf_view(&prefix), &node, &kind, s1));
        item_str = rf_concat(item_str, SV_LIT(";"));
        break;
    }
    case RUST_AST_ITEM_TyAlias: {
        RF_TRY(item_str, rf_rewrite_type_alias(self, ctx, shape.indent, RF_IVK_FOREIGN_ITEM, self->span));
        break;
    }
    case RUST_AST_ITEM_MacCall: {
        RF_TRY(item_str, rf_rewrite_macro(self->mac, ctx, shape, RF_MACRO_POS_ITEM, self->span));
        break;
    }
    default: rf_panic("rewrite_foreign_item: unexpected foreign item kind", self->span.lo);
    }

    Span missing_span = self->attrs.len == 0 ? rf_mk_sp(self->span.lo, self->span.lo)
                                             : rf_mk_sp(self->attrs.items[self->attrs.len - 1].span.hi, self->span.lo);
    return rf_combine_strs_with_missing_comments(ctx, attrs_str, item_str, missing_span, shape, false);
}

// ---------------------------------------------------------------------------
// mod / extern crate

/// Rewrite the attributes of an item.
static RfResult rewrite_item_attrs(const RfCtx *ctx, const Item *item, StrView item_str, RfShape shape) {
    AttrVec attrs = rf_filter_inline_attrs(&item->attrs, rf_spanned_item(item));
    StrView attrs_str;
    RF_TRY(attrs_str, rf_rewrite_attrs(ctx, &attrs, shape));

    Span missed_span = attrs.len == 0 ? rf_mk_sp(item->span.lo, item->span.lo)
                                      : rf_mk_sp(attrs.items[attrs.len - 1].span.hi, item->span.lo);

    bool allow_extend = false;
    if (attrs.len == 1) {
        size_t line_len = attrs_str.len + 1 + item_str.len;
        allow_extend = !attrs.items[0].is_doc_comment && rf_config_inline_attribute_width(ctx->config) >= line_len;
    }

    return rf_combine_strs_with_missing_comments(ctx, attrs_str, item_str, missed_span, shape, allow_extend);
}

/// Rewrite an inline mod.
/// The given shape is used to format the mod's attributes.
RfResult rf_rewrite_mod(const RfCtx *ctx, const Item *item, RfShape attrs_shape) {
    RfBuf result = RF_BUF_INIT;
    rf_buf_push(&result, rf_format_visibility(ctx, &item->vis));
    rf_buf_push_cstr(&result, "mod ");
    rf_buf_push(&result, rf_rewrite_ident(ctx, &item->ident));
    rf_buf_push_char(&result, ';');
    return rewrite_item_attrs(ctx, item, rf_buf_view(&result), attrs_shape);
}

/// Rewrite `extern crate foo;`.
/// The given shape is used to format the extern crate's attributes.
RfResult rf_rewrite_extern_crate(const RfCtx *ctx, const Item *item, RfShape attrs_shape) {
    if (!rf_is_extern_crate(item)) rf_panic("assertion failed: is_extern_crate(item)", item->span.lo);
    StrView new_str = rf_ctx_snippet(ctx, item->span);
    StrView item_str;
    if (rf_contains_comment(new_str)) {
        item_str = new_str;
    } else {
        StrView no_whitespace = split_whitespace_join(new_str);
        // Regex::new(r"\s;").replace(..): the first match only (only ' ' is left).
        size_t p = sv_find(no_whitespace, SV_LIT(" ;"), 0);
        if (p != SV_NPOS)
            no_whitespace = rf_concat3(sv_make(no_whitespace.ptr, p), SV_LIT(";"), sv_tail(no_whitespace, p + 2));
        item_str = no_whitespace;
    }
    return rewrite_item_attrs(ctx, item, item_str, attrs_shape);
}

/// Returns `true` for `mod foo;`, false for `mod foo { .. }`.
bool rf_is_mod_decl(const Item *item) { return !(item->kind == RUST_AST_ITEM_Mod && item->mod_inline); }

bool rf_is_use_item(const Item *item) { return item->kind == RUST_AST_ITEM_Use; }

bool rf_is_extern_crate(const Item *item) { return item->kind == RUST_AST_ITEM_ExternCrate; }
