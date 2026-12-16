// rust_format_imports.c -- rustfmt's imports.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// imports.rs translates each `use` tree into its own representation
// (RfUseTree / RfUseSegment, rust_format_internal.h), normalises it, orders
// it and prints it back. Only the default config is ported:
// imports_granularity = Preserve (so the flatten / merge machinery is never
// reached), group_imports = Preserve, imports_layout = Mixed,
// imports_indent = Block.
//
// Not ported (only reachable with imports_granularity != Preserve, a
// non-default config): contains_comment, same_visibility, share_prefix,
// flatten, merge, nest_trailing_self, merge_rest, merge_use_trees_inner,
// flatten_use_trees, UseSegment::{equal_except_alias, get_alias, contains_comment}.
//
// The trees are values (Rust moves them): a tree is consumed by the call
// that takes it, so struct copies that share a vector's buffer never both
// stay live.
#include <string.h>

#include "rust_format_internal.h"
#include "rust_format_reorder_core.h"
#include "rust_format_use_order.h"

/// A present string for the C cores (they tell None by a NULL ptr).
static StrView present(StrView s) { return s.ptr ? s : sv_make("", s.len); }
static StrView absent(void) { return sv_make(NULL, 0); }
static StrView opt_view(RfOpt o) { return o.has ? present(o.v) : absent(); }

static RustFormatUseSegment use_segment(const RfUseSegment *segment) {
    RustFormatUseSegment s;
    s.ident = present(segment->ident);
    s.alias = opt_view(segment->alias);
    s.list = &segment->list;
    s.count = segment->list.len;
    s.tag = (uint8_t)segment->tag;
    s.edition = (uint8_t)segment->style_edition;
    s.modern = segment->style_edition >= RF_STYLE_2024;
    return s;
}

static RustFormatUsePath use_path(const RfUseSegmentVec *path) {
    RustFormatUsePath p = {path, path->len};
    return p;
}

_Static_assert((int)RF_USE_SEG_IDENT == RUST_USE_IDENT, "use segment tags");
_Static_assert((int)RF_USE_SEG_SLF == RUST_USE_SELF, "use segment tags");
_Static_assert((int)RF_USE_SEG_SUPER == RUST_USE_SUPER, "use segment tags");
_Static_assert((int)RF_USE_SEG_CRATE == RUST_USE_CRATE, "use segment tags");
_Static_assert((int)RF_USE_SEG_GLOB == RUST_USE_GLOB, "use segment tags");
_Static_assert((int)RF_USE_SEG_LIST == RUST_USE_LIST, "use segment tags");

static RustFormatUseSegment use_order_segment(const void *path, size_t index) {
    const RfUseSegmentVec *p = path;
    return use_segment(&p->items[index]);
}

static RustFormatUsePath use_order_tree(const void *list, size_t index) {
    const RfUseTreeVec *l = list;
    return use_path(&l->items[index].path);
}

static const RustFormatUseOrder USE_ORDER = {use_order_segment, use_order_tree};

/// `ast::Path::is_global`: the first segment is `{{root}}` (kw::PathRoot).
static bool path_is_global_(const Path *path) {
    return path != NULL && path->segments.len != 0 && sv_eq(path->segments.items[0].ident.name, SV_LIT("{{root}}"));
}

/// ast::UseTree::hi_span (rustc_ast).
static Span hi_span(const UseTree *a) {
    switch (a->kind) {
    case UseTree_Simple: return a->has_rename ? a->rename.span : a->prefix->span;
    case UseTree_Nested: return a->nested_span;
    case UseTree_Glob: return a->glob_span;
    default: break;
    }
    return a->span;
}

static RfUseSegment make_segment(RfUseSegmentKindTag tag, StrView ident, RfOpt alias, RfStyleEdition style_edition) {
    RfUseSegment s;
    memset(&s, 0, sizeof s);
    s.tag = tag;
    s.ident = ident;
    s.alias = alias;
    s.list.items = NULL;
    s.list.len = 0;
    s.list.cap = 0;
    s.style_edition = style_edition;
    return s;
}

RF_OPT_TYPE(OptUseSegment, RfUseSegment);

// UseSegment::from_path_segment
static OptUseSegment from_path_segment(const RfCtx *ctx, const PathSegment *path_seg, bool modsep) {
    OptUseSegment r;
    memset(&r, 0, sizeof r);
    StrView name = rf_rewrite_ident(ctx, &path_seg->ident);
    if (name.len == 0) return r;
    RfUseSegmentKindTag tag = (RfUseSegmentKindTag)rust_format_use_name_tag(name);
    StrView ident = SV_LIT("");
    if (tag == RF_USE_SEG_IDENT) ident = modsep ? rf_concat(SV_LIT("::"), name) : name;
    r.has = true;
    r.v = make_segment(tag, ident, rf_none(), rf_config_style_edition(ctx->config));
    return r;
}

static RfResult exceeds(RfShape shape, Span span) { return rf_err(rf_shape_exceeds(shape, span)); }

// --- rewrite_nested_use_tree -----------------------------------------------

typedef struct {
    const RfCtx *rewrite;
    const RfUseTreeVec *trees;
    RfListItemVec items;
    RfResult failure;
} NestedEnv;

static bool nested_has_comments(const void *data, size_t index) {
    const NestedEnv *c = data;
    return c->trees->items[index].list_item.has;
}

static bool nested_rewrite(void *data, size_t index, RustFormatShape nested, bool defer_error) {
    NestedEnv *c = data;
    const RfUseTree *tree = &c->trees->items[index];
    RfShape inner = {nested.width, rf_indent_new(nested.indent.block, nested.indent.alignment), nested.offset};
    RfResult text = rf_rewrite_use_tree(c->rewrite, tree, inner);
    if (defer_error) {
        RfListItem item = tree->list_item.v;
        item.item = text;
        rf_push(&c->items, item);
    } else if (text.ok) {
        RfListItem item = rf_list_item_from_str(text.v);
        rf_push(&c->items, item);
    } else {
        c->failure = text;
        return false;
    }
    return true;
}

static bool nested_is_nested(const void *data, size_t index) {
    const RfUseSegmentVec *path = &((const NestedEnv *)data)->trees->items[index].path;
    return path->len != 0 && path->items[path->len - 1].tag == RF_USE_SEG_LIST;
}

static RustFormatListMeasure nested_measure(const void *data, size_t index) {
    const RfListItem *item = &((const NestedEnv *)data)->items.items[index];
    RustFormatListMeasure m;
    m.text = item->item.ok ? present(item->item.v) : absent();
    m.pre_comment = opt_view(item->pre_comment);
    m.post_comment = opt_view(item->post_comment);
    return m;
}

static const RustFormatNestedUseOps NESTED_OPS = {nested_has_comments, nested_rewrite, nested_is_nested,
                                                  nested_measure};

static RfResult rewrite_nested_use_tree(const RfCtx *ctx, const RfUseTreeVec *use_tree_list, RfShape shape) {
    NestedEnv context;
    context.rewrite = ctx;
    context.trees = use_tree_list;
    context.items.items = NULL;
    context.items.len = 0;
    context.items.cap = 0;
    context.failure = rf_err_unknown();
    RustFormatShape outer = {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    RustFormatNestedUseLayout layout;
    memset(&layout, 0, sizeof layout);
    if (!rust_format_prepare_nested_uses(outer, rf_config_max_width(ctx->config), rf_config_tab_spaces(ctx->config),
                                         use_tree_list->len, &NESTED_OPS, &context, &layout)) {
        return context.failure;
    }
    RustFormatShape nested = layout.shape;
    RfShape nested_shape = {nested.width, rf_indent_new(nested.indent.block, nested.indent.alignment), nested.offset};
    RfDefinitiveListTactic tactic = rf_dlt((RfDefinitiveListTacticKind)layout.tactic);

    // imports_indent = Block
    bool ends_with_newline = !rf_dlt_eq(tactic, rf_dlt(RF_DLT_HORIZONTAL));
    // trailing_comma = Vertical
    RfSeparatorTactic trailing_separator = ends_with_newline ? RF_SEP_TACTIC_VERTICAL : RF_SEP_TACTIC_NEVER;
    RfListFormatting fmt = rf_list_formatting_new(nested_shape, ctx->config);
    fmt.tactic = tactic;
    fmt.trailing_separator = trailing_separator;
    fmt.ends_with_newline = ends_with_newline;
    fmt.preserve_newline = true;
    fmt.nested = layout.nested;

    RfResult list_str_r = rf_write_list(&context.items, &fmt);
    if (!list_str_r.ok) return list_str_r;
    StrView list_str = list_str_r.v;

    StrView inner = rf_indent_to_string(nested_shape.indent, ctx->config);
    StrView outer_indent = rf_indent_to_string(shape.indent, ctx->config);
    Str out = STR_INIT;
    rust_format_wrap_use_list(&out, present(list_str), present(inner), present(outer_indent), layout.width,
                              rf_dlt_eq(tactic, rf_dlt(RF_DLT_VERTICAL)));
    return rf_ok(rf_take_str(&out));
}

/// path_to_imported_ident: the last segment's ident (`Ordering` for
/// `std::cmp::Ordering`, `self` for `std::cmp::self`).
static const Ident *path_to_imported_ident(const Path *path) {
    if (path == NULL || path->segments.len == 0) rf_panic("path_to_imported_ident: empty path", 0);
    return &path->segments.items[path->segments.len - 1].ident;
}

// ---------------------------------------------------------------------------
// UseSegment

StrView rf_use_segment_to_string(const RfUseSegment *s) {
    Str out = STR_INIT;
    rust_format_spell_use_segment(&out, use_segment(s), &USE_ORDER);
    return rf_take_str(&out);
}

bool rf_use_segment_eq(const RfUseSegment *a, const RfUseSegment *b) {
    return rust_format_equal_use_segment(use_segment(a), use_segment(b), &USE_ORDER);
}

// impl Ord for UseSegment
int rf_use_segment_cmp(const RfUseSegment *a, const RfUseSegment *b) {
    return rust_format_compare_use_segment(use_segment(a), use_segment(b), &USE_ORDER);
}

// ---------------------------------------------------------------------------
// UseTree

Span rf_use_tree_span(const RfUseTree *t) {
    uint32_t lo = t->span.lo;
    if (t->attrs != NULL && t->attrs->len != 0) lo = t->attrs->items[0].span.lo;
    return rf_mk_sp(lo, t->span.hi);
}

StrView rf_use_tree_to_string(const RfUseTree *t) {
    Str out = STR_INIT;
    rust_format_spell_use_path(&out, use_path(&t->path), &USE_ORDER);
    return rf_take_str(&out);
}

// impl Ord for UseTree
int rf_use_tree_cmp(const RfUseTree *a, const RfUseTree *b) {
    return rust_format_compare_use_path(use_path(&a->path), use_path(&b->path), &USE_ORDER);
}

bool rf_use_tree_eq(const RfUseTree *a, const RfUseTree *b) {
    return rust_format_equal_use_path(use_path(&a->path), use_path(&b->path), &USE_ORDER);
}

// Rewrite use tree with `use ` and a trailing `;`.
RfResult rf_use_tree_rewrite_top_level(const RfUseTree *t, const RfCtx *ctx, RfShape shape) {
    StrView vis = t->visibility != NULL ? rf_format_visibility(ctx, t->visibility) : SV_LIT("");
    RfOptShape s = rf_shape_offset_left(shape, vis.len);
    if (!s.has) return exceeds(shape, rf_use_tree_span(t));
    RfResult r = rf_rewrite_use_tree(ctx, t, s.v);
    if (!r.ok) return r;
    Str statement = STR_INIT;
    rust_format_spell_use_statement(&statement, present(vis), present(r.v));
    StrView use_str = rf_take_str(&statement);
    if (t->attrs != NULL && t->attrs->len != 0) {
        const AttrVec *attrs = t->attrs;
        RfResult attr_str = rf_rewrite_attrs(ctx, attrs, shape);
        if (!attr_str.ok) return attr_str;
        uint32_t lo = attrs->items[attrs->len - 1].span.hi;
        uint32_t hi = t->span.lo;
        Span sp = rf_mk_sp(lo, hi);

        bool allow_extend = rust_format_inline_use_attribute(attrs->len, attrs->items[0].is_doc_comment,
                                                             rf_config_inline_attribute_width(ctx->config),
                                                             present(attr_str.v), present(use_str));
        return rf_combine_strs_with_missing_comments(ctx, attr_str.v, use_str, sp, shape, allow_extend);
    }
    return rf_ok(use_str);
}

// FIXME: Use correct span? (rustfmt): the span of a reconstructed tree is not
// used for comments afterwards.
RfUseTree rf_use_tree_from_path(RfUseSegmentVec p, Span sp) {
    RfUseTree t;
    memset(&t, 0, sizeof t);
    t.path = p;
    t.span = sp;
    t.list_item.has = false;
    t.visibility = NULL;
    t.attrs = NULL;
    return t;
}

RfOptUseTree rf_use_tree_from_ast_with_normalization(const RfCtx *ctx, const Item *item) {
    RfOptUseTree r;
    memset(&r, 0, sizeof r);
    if (item->kind != RUST_AST_ITEM_Use) return r;
    RfOptListItem no_item;
    memset(&no_item, 0, sizeof no_item);
    RfOptU32 lo = {true, item->span.lo};
    RfUseTree t = rf_use_tree_from_ast(ctx, item->use_tree, no_item, &item->vis, lo,
                                       item->attrs.len == 0 ? NULL : &item->attrs);
    r.has = true;
    r.v = rf_use_tree_normalize(t);
    return r;
}

typedef struct {
    const UseTreePtrVec *list;
} NestedItemsEnv;

static uint32_t nested_items_lo(void *env, size_t i) {
    NestedItemsEnv *e = env;
    return e->list->items[i]->prefix->span.lo;
}

static uint32_t nested_items_hi(void *env, size_t i) {
    NestedItemsEnv *e = env;
    return hi_span(e->list->items[i]).hi;
}

// We only need comments for now.
static RfResult nested_items_empty(void *env, size_t i) {
    (void)env;
    (void)i;
    return rf_ok(SV_LIT(""));
}

static RfUseTree from_ast_inner(const RfCtx *ctx, const UseTree *a, RfOptListItem list_item,
                                const Visibility *visibility, RfOptU32 opt_lo, const AttrVec *attrs) {
    Span sp = opt_lo.has ? rf_mk_sp(opt_lo.v, hi_span(a).hi) : a->span;
    RfUseTree result;
    memset(&result, 0, sizeof result);
    result.span = sp;
    result.list_item = list_item;
    result.visibility = visibility;
    result.attrs = attrs;

    const Path *prefix = a->prefix;
    const bool leading_modsep = rf_config_edition(ctx->config) >= RUST_EDITION_E2018 && path_is_global_(prefix);

    bool modsep = leading_modsep;

    for (size_t i = 0; i < prefix->segments.len; i++) {
        OptUseSegment use_segment_ = from_path_segment(ctx, &prefix->segments.items[i], modsep);
        if (use_segment_.has) {
            rf_push(&result.path, use_segment_.v);
            modsep = false;
        }
    }

    const RfStyleEdition style_edition = rf_config_style_edition(ctx->config);

    switch (a->kind) {
    case UseTree_Glob: {
        // in case of a global path and the glob starts at the root, e.g., "::*"
        if (prefix->segments.len == 1 && leading_modsep) {
            RfUseSegment root = make_segment(RF_USE_SEG_IDENT, SV_LIT(""), rf_none(), style_edition);
            rf_push(&result.path, root);
        }
        RfUseSegment glob = make_segment(RF_USE_SEG_GLOB, SV_LIT(""), rf_none(), style_edition);
        rf_push(&result.path, glob);
        break;
    }
    case UseTree_Nested: {
        // Extract comments between nested use items.
        // This needs to be done before sorting use items.
        const UseTreePtrVec *list = &a->items;
        NestedItemsEnv env = {list};
        uint32_t list_lo = rf_sp_span_after(ctx->snippet_provider, a->span, SV_LIT("{"));
        RfListItemVec items = rf_itemize_list(ctx->snippet_provider, list->len, SV_LIT("}"), SV_LIT(","),
                                              nested_items_lo, nested_items_hi, nested_items_empty, &env, list_lo,
                                              hi_span(a).hi, false);

        // in case of a global path and the nested list starts at the root,
        // e.g., "::{foo, bar}"
        if (prefix->segments.len == 1 && leading_modsep) {
            RfUseSegment root = make_segment(RF_USE_SEG_IDENT, SV_LIT(""), rf_none(), style_edition);
            rf_push(&result.path, root);
        }
        RfUseSegment seg = make_segment(RF_USE_SEG_LIST, SV_LIT(""), rf_none(), style_edition);
        size_t n = list->len < items.len ? list->len : items.len;
        for (size_t i = 0; i < n; i++) {
            RfOptListItem li = {true, items.items[i]};
            RfOptU32 no_lo = {false, 0};
            RfUseTree sub = rf_use_tree_from_ast(ctx, list->items[i], li, NULL, no_lo, NULL);
            rf_push(&seg.list, sub);
        }
        rf_push(&result.path, seg);
        break;
    }
    case UseTree_Simple: {
        // If the path has leading double colons and is composed of only 2 segments, then we
        // bypass the call to path_to_imported_ident which would get only the ident and
        // lose the path root, e.g., `that` in `::that`.
        // The span of `a.prefix` contains the leading colons.
        StrView name;
        if (prefix->segments.len == 2 && leading_modsep)
            name = rf_ctx_snippet(ctx, prefix->span);
        else
            name = rf_rewrite_ident(ctx, path_to_imported_ident(prefix));
        RfOpt alias = rf_none();
        if (a->has_rename) {
            const Ident *ident = &a->rename;
            switch (rust_format_use_alias_action(present(path_to_imported_ident(prefix)->name), present(ident->name))) {
            case RUST_USE_ALIAS_UNDERSCORE: alias = rf_some(SV_LIT("_")); break;
            case RUST_USE_ALIAS_EXPLICIT: alias = rf_some(rf_rewrite_ident(ctx, ident)); break;
            default: break;
            }
        }
        RfUseSegmentKindTag tag = (RfUseSegmentKindTag)rust_format_use_name_tag(name);
        RfUseSegment segment =
            make_segment(tag, tag == RF_USE_SEG_IDENT ? name : SV_LIT(""), alias, style_edition);

        // `name` is already in result.
        if (result.path.len != 0) result.path.len--;
        rf_push(&result.path, segment);
        break;
    }
    default: break;
    }
    return result;
}

RfUseTree rf_use_tree_from_ast(const RfCtx *ctx, const UseTree *a, RfOptListItem list_item,
                               const Visibility *visibility, RfOptU32 opt_lo, const AttrVec *attrs) {
    rf_depth_enter(ctx->state);
    RfUseTree t = from_ast_inner(ctx, a, list_item, visibility, opt_lo, attrs);
    rf_depth_leave(ctx->state);
    return t;
}

// Do the adjustments that rustfmt does elsewhere to use paths.
RfUseTree rf_use_tree_normalize(RfUseTree t) {
    if (t.path.len == 0) rf_panic("Empty use tree?", 0);
    RfUseSegment last = t.path.items[t.path.len - 1];
    t.path.len--;
    RustFormatUseSegment previous;
    bool has_previous = false;
    if (t.path.len != 0) {
        previous = use_segment(&t.path.items[t.path.len - 1]);
        has_previous = true;
    }
    bool sole_list = last.tag == RF_USE_SEG_LIST && last.list.len == 1;
    bool sole_self = sole_list && sv_eq(rf_use_tree_to_string(&last.list.items[0]), SV_LIT("self"));
    bool sole_comment = sole_list && rf_use_tree_has_comment(&last.list.items[0]);
    switch (rust_format_use_normalize(use_segment(&last), has_previous ? &previous : NULL, t.attrs != NULL,
                                      t.visibility != NULL, sole_self, sole_comment)) {
    case RUST_USE_CLEAR:
        t.path.len = 0;
        return t;
    case RUST_USE_DROP_LAST:
        return t;
    case RUST_USE_MOVE_ALIAS:
        t.path.items[t.path.len - 1].alias = last.alias;
        return t;
    case RUST_USE_FLATTEN_LIST: {
        const RfUseSegmentVec *inner = &last.list.items[0].path;
        for (size_t i = 0; i < inner->len; i++) {
            RfUseSegment seg = inner->items[i];
            rf_push(&t.path, seg);
        }
        return rf_use_tree_normalize(t);
    }
    case RUST_USE_NORMALIZE_LIST: {
        RfUseTreeVec list = {NULL, 0, 0};
        for (size_t i = 0; i < last.list.len; i++) {
            RfUseTree normalized = rf_use_tree_normalize(last.list.items[i]);
            rf_push(&list, normalized);
        }
        rf_sort_use_trees(&list);
        rf_dedup_use_trees(&list);
        last = make_segment(RF_USE_SEG_LIST, SV_LIT(""), rf_none(), last.style_edition);
        last.list = list;
        break;
    }
    default:
        break;
    }

    rf_push(&t.path, last);
    return t;
}

bool rf_use_tree_has_comment(const RfUseTree *t) {
    return t->list_item.has && rf_list_item_has_comment(&t->list_item.v);
}

// impl Rewrite for UseTree: does NOT format attributes and visibility or add a trailing `;`.
typedef struct {
    const RfCtx *rewrite;
    RfResult failed;
} RenderEnv;

static bool render_nested(void *opaque, const void *list, RustFormatShape inner, Str *render) {
    RenderEnv *c = opaque;
    RfShape nested = {inner.width, rf_indent_new(inner.indent.block, inner.indent.alignment), inner.offset};
    RfResult text = rewrite_nested_use_tree(c->rewrite, (const RfUseTreeVec *)list, nested);
    if (!text.ok) {
        c->failed = text;
        return false;
    }
    str_append(render, present(text.v));
    return true;
}

static RfResult rewrite_use_tree_inner(const RfCtx *ctx, const RfUseTree *t, RfShape shape) {
    RenderEnv context;
    context.rewrite = ctx;
    context.failed = rf_err_unknown();
    RustFormatShape c_shape = {shape.width, {shape.indent.block_indent, shape.indent.alignment}, shape.offset};
    Str out = STR_INIT;
    uint8_t status = rust_format_render_use_path(&out, use_path(&t->path), &USE_ORDER, &c_shape, render_nested,
                                                 &context);
    if (status == RUST_USE_RENDER_OK) return rf_ok(rf_take_str(&out));
    str_free(&out);
    if (status == RUST_USE_RENDER_WIDTH) {
        return rf_err(rf_error_exceeds(c_shape.width, rf_use_tree_span(t)));
    }
    return context.failed;
}

RfResult rf_rewrite_use_tree(const RfCtx *ctx, const RfUseTree *t, RfShape shape) {
    rf_depth_enter(ctx->state);
    RfResult r = rewrite_use_tree_inner(ctx, t, shape);
    rf_depth_leave(ctx->state);
    return r;
}

// ---------------------------------------------------------------------------
// Sorting: lists of up to 20 trees go through rust_format_sort_indices; longer
// ones keep libstdc++'s std::stable_sort (the C++ port's), reproduced here
// step for step over an index array, since UseTree's alias ordering can be
// inconsistent and then the exact merge order shows.

typedef struct {
    const RfUseTreeVec *v;
} TreeSortEnv;

static bool tree_less(const TreeSortEnv *e, size_t a, size_t b) {
    return rf_use_tree_cmp(&e->v->items[a], &e->v->items[b]) < 0;
}

static void std_insertion_sort(size_t *first, size_t *last, const TreeSortEnv *e) {
    if (first == last) return;
    for (size_t *i = first + 1; i != last; ++i) {
        if (tree_less(e, *i, *first)) {
            const size_t val = *i;
            memmove(first + 1, first, (size_t)(i - first) * sizeof *first);
            *first = val;
        } else {
            const size_t val = *i;
            size_t *at = i, *next = i - 1;
            while (tree_less(e, val, *next)) {
                *at = *next;
                at = next;
                --next;
            }
            *at = val;
        }
    }
}

static size_t *std_move_merge(size_t *f1, size_t *l1, size_t *f2, size_t *l2, size_t *out, const TreeSortEnv *e) {
    while (f1 != l1 && f2 != l2) {
        if (tree_less(e, *f2, *f1)) *out++ = *f2++;
        else *out++ = *f1++;
    }
    const size_t n1 = (size_t)(l1 - f1);
    if (n1) memmove(out, f1, n1 * sizeof *out);
    out += n1;
    const size_t n2 = (size_t)(l2 - f2);
    if (n2) memmove(out, f2, n2 * sizeof *out);
    return out + n2;
}

static void std_merge_sort_loop(size_t *first, size_t *last, size_t *result, ptrdiff_t step, const TreeSortEnv *e) {
    const ptrdiff_t two_step = 2 * step;
    while (last - first >= two_step) {
        result = std_move_merge(first, first + step, first + step, first + two_step, result, e);
        first += two_step;
    }
    if (last - first < step) step = last - first;
    std_move_merge(first, first + step, first + step, last, result, e);
}

static void std_merge_sort_with_buffer(size_t *first, size_t *last, size_t *buffer, const TreeSortEnv *e) {
    const ptrdiff_t len = last - first;
    size_t *buffer_last = buffer + len;
    ptrdiff_t step = 7;  // _S_chunk_size
    size_t *f = first;
    while (last - f >= step) {
        std_insertion_sort(f, f + step, e);
        f += step;
    }
    std_insertion_sort(f, last, e);
    while (step < len) {
        std_merge_sort_loop(first, last, buffer, step, e);
        step *= 2;
        std_merge_sort_loop(buffer, buffer_last, first, step, e);
        step *= 2;
    }
}

static void std_merge_adaptive(size_t *first, size_t *middle, size_t *last, size_t *buffer, const TreeSortEnv *e) {
    if (middle - first <= last - middle) {
        const size_t n = (size_t)(middle - first);
        memmove(buffer, first, n * sizeof *buffer);
        size_t *f1 = buffer, *l1 = buffer + n, *f2 = middle, *out = first;
        while (f1 != l1 && f2 != last) {
            if (tree_less(e, *f2, *f1)) *out++ = *f2++;
            else *out++ = *f1++;
        }
        if (f1 != l1) memmove(out, f1, (size_t)(l1 - f1) * sizeof *out);
    } else {
        const size_t n = (size_t)(last - middle);
        memmove(buffer, middle, n * sizeof *buffer);
        // __move_merge_adaptive_backward(first, middle, buffer, buffer + n, last)
        size_t *first1 = first, *last1 = middle, *first2 = buffer, *last2 = buffer + n, *result = last;
        if (first1 == last1) {
            memmove(result - n, first2, n * sizeof *result);
            return;
        }
        if (first2 == last2) return;
        --last1;
        --last2;
        for (;;) {
            if (tree_less(e, *last2, *last1)) {
                *--result = *last1;
                if (first1 == last1) {
                    const size_t k = (size_t)(last2 + 1 - first2);
                    memmove(result - k, first2, k * sizeof *result);
                    return;
                }
                --last1;
            } else {
                *--result = *last2;
                if (first2 == last2) return;
                --last2;
            }
        }
    }
}

/// std::stable_sort (libstdc++ __stable_sort_adaptive with a half-size buffer).
static void std_stable_sort(size_t *first, size_t n, const TreeSortEnv *e) {
    if (n == 0) return;
    const size_t half = (n + 1) / 2;
    size_t *buffer = arena_alloc(rf_arena(), half * sizeof *buffer);
    size_t *middle = first + half, *last = first + n;
    std_merge_sort_with_buffer(first, middle, buffer, e);
    std_merge_sort_with_buffer(middle, last, buffer, e);
    std_merge_adaptive(first, middle, last, buffer, e);
}

static int tree_index_compare(const void *data, size_t a, size_t b) {
    const RfUseTreeVec *items = data;
    return rf_use_tree_cmp(&items->items[a], &items->items[b]);
}

void rf_sort_use_trees(RfUseTreeVec *v) {
    if (v->len < 2) return;
    // Preserve the existing stable-sort behavior for longer lists whose alias ordering can be inconsistent.
    size_t small[20];
    size_t *order = small;
    if (v->len > sizeof(small) / sizeof(small[0])) {
        order = arena_alloc(rf_arena(), v->len * sizeof *order);
        for (size_t i = 0; i < v->len; ++i) order[i] = i;
        TreeSortEnv env = {v};
        std_stable_sort(order, v->len, &env);
    } else {
        rust_format_sort_indices(order, v->len, tree_index_compare, v);
    }
    RfUseTree *sorted = arena_alloc(rf_arena(), v->len * sizeof *sorted);
    for (size_t i = 0; i < v->len; ++i) sorted[i] = v->items[order[i]];
    memcpy(v->items, sorted, v->len * sizeof *sorted);
}

static bool dedup_equal(const void *data, size_t a, size_t b) {
    const RfUseTreeVec *items = data;
    return rf_use_tree_eq(&items->items[a], &items->items[b]);
}

static void dedup_move(void *data, size_t to, size_t from) {
    RfUseTreeVec *items = data;
    items->items[to] = items->items[from];
}

void rf_dedup_use_trees(RfUseTreeVec *v) {
    size_t count = rust_format_dedup_uses(v->len, dedup_equal, dedup_move, v);
    v->len = count;
}

// ---------------------------------------------------------------------------
// FmtVisitor::format_import

static void use_visitor_missing(void *data, uint32_t end, bool indent) {
    RfVisitor *fmt = data;
    if (indent) rf_visitor_format_missing_with_indent(fmt, end);
    else rf_visitor_format_missing(fmt, end);
}

static void use_visitor_trim_removed_newline(void *data) {
    RfVisitor *fmt = data;
    if (fmt->buffer.len != 0 && fmt->buffer.ptr[fmt->buffer.len - 1] == '\n') {
        rf_buf_truncate(&fmt->buffer, fmt->buffer.len - 1);
        --fmt->line_number;
    }
}

static void use_visitor_emit(void *data, StrView text) { rf_visitor_push_str(data, present(text)); }

static void use_visitor_advance(void *data, uint32_t end) {
    RfVisitor *fmt = data;
    fmt->last_pos = end;
}

static const RustFormatUseVisitor USE_VISITOR = {use_visitor_missing, use_visitor_trim_removed_newline,
                                                 use_visitor_emit, use_visitor_advance};

void rf_format_import(RfVisitor *v, const Item *item) {
    Span span = rf_spanned_item(item);
    RfShape shape = rf_visitor_shape(v);
    RfCtx ctx = rf_visitor_get_context(v);
    RfOptListItem no_item;
    memset(&no_item, 0, sizeof no_item);
    RfOptU32 lo = {true, item->span.lo};
    RfUseTree tree = rf_use_tree_from_ast(&ctx, item->use_tree, no_item, &item->vis, lo, &item->attrs);
    RfOpt rw = rf_opt(rf_use_tree_rewrite_top_level(&tree, &ctx, shape));
    StrView gap = absent();
    if (rw.has && rw.v.len == 0) gap = present(rf_visitor_snippet(v, rf_mk_sp(v->last_pos, span.lo)));
    rust_format_visit_use(span.lo, span.hi, v->last_pos, gap, opt_view(rw), &USE_VISITOR, v);
}
