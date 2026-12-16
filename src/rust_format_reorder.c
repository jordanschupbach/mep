// rust_format_reorder.c -- rustfmt's reorder.rs and sort.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// reorder.rs: `mod`, `extern crate` and `use` declarations are reordered in
// alphabetical order (reorder_imports = reorder_modules = true,
// group_imports = Preserve, imports_granularity = Preserve).
// sort.rs: version_sort, the style guide's natural sort.
#include "rust_format_internal.h"
#include "rust_format_reorder_core.h"

int rf_version_sort(StrView a, StrView b) { return rust_format_version_compare(a, b); }

static RustFormatDeclName decl_name(const Item *item) {
    bool aliased = item->kind == RUST_AST_ITEM_ExternCrate && item->has_orig_name;
    RustFormatDeclName n;
    n.name = item->ident.name.ptr ? item->ident.name : sv_make("", item->ident.name.len);
    n.original = aliased ? (item->orig_name.name.ptr ? item->orig_name.name : sv_make("", item->orig_name.name.len))
                         : sv_make(NULL, 0);
    n.aliased = aliased;
    return n;
}

static int compare_items(const Item *a, const Item *b, const RfCtx *ctx) {
    if (a->kind != b->kind || (a->kind != RUST_AST_ITEM_Mod && a->kind != RUST_AST_ITEM_ExternCrate)) {
        rf_panic("internal error: entered unreachable code", 0);
    }
    return rust_format_compare_declarations(decl_name(a), decl_name(b),
                                            rf_config_style_edition(ctx->config) > RF_STYLE_2024);
}

static RfResult wrap_reorderable_items(const RfCtx *ctx, const RfListItemVec *list_items, RfShape shape) {
    RfListFormatting fmt = rf_list_formatting_new(shape, ctx->config);
    fmt.separator = SV_LIT("");
    fmt.align_comments = false;
    return rf_write_list(list_items, &fmt);
}

static RfResult rewrite_reorderable_item(const RfCtx *ctx, const Item *item, RfShape shape) {
    switch (item->kind) {
    case RUST_AST_ITEM_ExternCrate: return rf_rewrite_extern_crate(ctx, item, shape);
    case RUST_AST_ITEM_Mod: return rf_rewrite_mod(ctx, item, shape);
    default: return rf_err_unknown();
    }
}

// --- use items -------------------------------------------------------------

typedef struct {
    const RfCtx *rewrite;
    const Item *const *original;
    RfShape shape;
    Span span;
    RfUseTreeVec normalized;
    RfListItemVec items;
} UsesEnv;

static bool uses_normalize(void *data, size_t index) {
    UsesEnv *u = data;
    RfOptUseTree tree = rf_use_tree_from_ast_with_normalization(u->rewrite, u->original[index]);
    if (!tree.has) return false;
    rf_push(&u->normalized, tree.v);
    return true;
}

static uint32_t uses_lo(void *env, size_t i) {
    UsesEnv *u = env;
    return rf_use_tree_span(&u->normalized.items[i]).lo;
}

static uint32_t uses_hi(void *env, size_t i) {
    UsesEnv *u = env;
    return rf_use_tree_span(&u->normalized.items[i]).hi;
}

static RfResult empty_item(void *env, size_t i) {
    (void)env;
    (void)i;
    return rf_ok(SV_LIT(""));
}

static void uses_attach_comments(void *data, size_t count) {
    UsesEnv *u = data;
    RfListItemVec comments = rf_itemize_list(u->rewrite->snippet_provider, count, SV_LIT(""), SV_LIT(";"), uses_lo,
                                             uses_hi, empty_item, u, u->span.lo, u->span.hi, false);
    for (size_t i = 0; i < comments.len; ++i) {
        u->normalized.items[i].list_item.has = true;
        u->normalized.items[i].list_item.v = comments.items[i];
    }
}

static void uses_sort(void *data) {
    UsesEnv *u = data;
    rf_sort_use_trees(&u->normalized);
}

static void uses_rewrite(void *data, size_t index, size_t width, size_t prefix) {
    UsesEnv *u = data;
    const RfUseTree *tree = &u->normalized.items[index];
    RfShape nested = rf_shape_add_offset(u->shape, prefix);
    nested.width = width;
    RfResult rewritten = rf_use_tree_rewrite_top_level(tree, u->rewrite, nested);
    RfListItem item = tree->list_item.has ? tree->list_item.v : rf_list_item_empty();
    item.item = rewritten;
    rf_push(&u->items, item);
}

static const RustFormatReorderUses USES_OPS = {uses_normalize, uses_attach_comments, uses_sort, uses_rewrite};

// --- mod / extern crate items ----------------------------------------------

typedef struct {
    const RfCtx *ctx;
    const Item *const *items;
    RfShape shape;
} ItemsEnv;

static uint32_t items_lo(void *env, size_t i) {
    ItemsEnv *e = env;
    return rf_spanned_item(e->items[i]).lo;
}

static uint32_t items_hi(void *env, size_t i) {
    ItemsEnv *e = env;
    return rf_spanned_item(e->items[i]).hi;
}

static RfResult items_rewrite(void *env, size_t i) {
    ItemsEnv *e = env;
    return rewrite_reorderable_item(e->ctx, e->items[i], e->shape);
}

static int items_compare(const void *opaque, size_t left, size_t right) {
    const ItemsEnv *c = opaque;
    return compare_items(c->items[left], c->items[right], c->ctx);
}

/// Rewrite a list of items with reordering and/or regrouping. Every item
/// in `items` must have the same `ast::ItemKind`.
static RfResult rewrite_reorderable_or_regroupable_items(const RfCtx *ctx, const Item *const *reorderable_items,
                                                         size_t count, RfShape shape, Span span) {
    if (reorderable_items[0]->kind == RUST_AST_ITEM_Use) {
        UsesEnv uses;
        uses.rewrite = ctx;
        uses.original = reorderable_items;
        uses.shape = shape;
        uses.span = span;
        uses.normalized.items = NULL;
        uses.normalized.len = 0;
        uses.normalized.cap = 0;
        uses.items.items = NULL;
        uses.items.len = 0;
        uses.items.cap = 0;
        size_t failed_width = 0;
        if (!rust_format_prepare_uses(count, shape.width, &USES_OPS, &uses, &failed_width)) {
            return rf_err(rf_error_exceeds(failed_width, span));
        }
        if (uses.items.len == 0) return rf_ok(SV_LIT(""));
        RfShape nested = rf_shape_add_offset(shape, 4);
        nested.width -= 5;
        return wrap_reorderable_items(ctx, &uses.items, nested);
    }

    ItemsEnv env = {ctx, reorderable_items, shape};
    RfListItemVec list_items = rf_itemize_list(ctx->snippet_provider, count, SV_LIT(""), SV_LIT(";"), items_lo,
                                               items_hi, items_rewrite, &env, span.lo, span.hi, false);

    size_t n = list_items.len < count ? list_items.len : count;
    size_t *order = arena_alloc(rf_arena(), (n ? n : 1) * sizeof *order);
    rust_format_sort_indices(order, n, items_compare, &env);

    RfListItemVec item_vec = {NULL, 0, 0};
    for (size_t k = 0; k < n; k++) {
        RfListItem item = list_items.items[order[k]];
        rf_push(&item_vec, item);
    }

    return wrap_reorderable_items(ctx, &item_vec, shape);
}

/// attr::contains_name(&item.attrs, sym::macro_use)
static bool contains_macro_use_attr(const Item *item) {
    for (size_t i = 0; i < item->attrs.len; i++) {
        const Attribute *a = &item->attrs.items[i];
        if (a->is_doc_comment || a->path == NULL) continue;
        if (a->path->segments.len == 1 && sv_eq(a->path->segments.items[0].ident.name, SV_LIT("macro_use"))) return true;
    }
    return false;
}

typedef struct {
    RfVisitor *visitor;
    const Item *const *items;
} ReorderEnv;

static RustFormatReorderItem reorder_item(void *data, size_t index) {
    ReorderEnv *ctx = data;
    const Item *item = ctx->items[index];
    bool macro_use = contains_macro_use_attr(item);
    RfCtx c = rf_visitor_get_context(ctx->visitor);
    bool skip = rf_contains_skip(&c, &item->attrs);
    RustFormatReorderItem r;
    r.kind = (RustAstItemKind)item->kind;
    r.module_declaration = item->kind == RUST_AST_ITEM_Mod && rf_is_mod_decl(item);
    r.macro_use = macro_use;
    r.skip = skip;
    return r;
}

static RustFormatReorderRange reorder_range(void *data, size_t index) {
    ReorderEnv *ctx = data;
    Span span = rf_spanned_item(ctx->items[index]);
    RustFormatReorderRange r = {span.lo, span.hi};
    return r;
}

static void reorder_visit(void *data, size_t index) {
    ReorderEnv *ctx = data;
    rf_visitor_visit_item(ctx->visitor, ctx->items[index]);
}

static void reorder_rewrite(void *data, size_t first, size_t end, RustFormatReorderRange range) {
    ReorderEnv *ctx = data;
    Span span = rf_mk_sp(range.lo, range.hi);
    RfCtx c = rf_visitor_get_context(ctx->visitor);
    RfResult out = rewrite_reorderable_or_regroupable_items(&c, ctx->items + first, end - first,
                                                            rf_visitor_shape(ctx->visitor), span);
    rf_visitor_push_rewrite(ctx->visitor, span, rf_opt(out));
}

static const RustFormatReorderOps REORDER_OPS = {reorder_item, reorder_range, reorder_visit, reorder_rewrite};

void rf_visit_items_with_reordering(RfVisitor *v, const Item *const *items, size_t len) {
    ReorderEnv context = {v, items};
    StrView source = rf_sp_entire_snippet(v->snippet_provider);
    rust_format_reorder_items(len, source, rf_config_reorder_imports(v->config), rf_config_reorder_modules(v->config),
                              &REORDER_OPS, &context);
}
