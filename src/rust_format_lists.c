// rust_format_lists.c -- rustfmt's lists.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
#include "rust_format_internal.h"
#include "rust_format_list_layout.h"

_Static_assert((int)RF_DLT_VERTICAL == (int)RUST_LIST_VERTICAL, "dlt");
_Static_assert((int)RF_DLT_HORIZONTAL == (int)RUST_LIST_HORIZONTAL, "dlt");
_Static_assert((int)RF_DLT_MIXED == (int)RUST_LIST_MIXED, "dlt");
_Static_assert((int)RF_DLT_SPECIAL_MACRO == (int)RUST_LIST_SPECIAL_MACRO, "dlt");
_Static_assert((int)RF_LT_VERTICAL == (int)RUST_LIST_WANT_VERTICAL, "lt");
_Static_assert((int)RF_LT_HORIZONTAL == (int)RUST_LIST_WANT_HORIZONTAL, "lt");
_Static_assert((int)RF_LT_HORIZONTAL_VERTICAL == (int)RUST_LIST_WANT_HORIZONTAL_VERTICAL, "lt");
_Static_assert((int)RF_LT_LIMITED_HORIZONTAL_VERTICAL == (int)RUST_LIST_WANT_LIMITED, "lt");
_Static_assert((int)RF_LT_MIXED == (int)RUST_LIST_WANT_MIXED, "lt");
_Static_assert((int)RF_SEP_TACTIC_ALWAYS == (int)RUST_LIST_TRAILING_ALWAYS, "st");
_Static_assert((int)RF_SEP_TACTIC_NEVER == (int)RUST_LIST_TRAILING_NEVER, "st");
_Static_assert((int)RF_SEP_TACTIC_VERTICAL == (int)RUST_LIST_TRAILING_VERTICAL, "st");
_Static_assert((int)RF_SEP_PLACE_FRONT == (int)RUST_LIST_SEPARATOR_FRONT, "sp");
_Static_assert((int)RF_SEP_PLACE_BACK == (int)RUST_LIST_SEPARATOR_BACK, "sp");
_Static_assert((int)RF_LICS_SAME_LINE == (int)RUST_LIST_COMMENT_SAME_LINE, "lics");
_Static_assert((int)RF_LICS_DIFFERENT_LINE == (int)RUST_LIST_COMMENT_DIFFERENT_LINE, "lics");
_Static_assert((int)RF_LICS_NONE == (int)RUST_LIST_COMMENT_NONE, "lics");

static size_t search_uncommented(StrView text, StrView pattern) {
    RfOptSize r = rf_find_uncommented(text, pattern);
    return r.has ? r.v : SV_NPOS;
}

static size_t block_comment_end(StrView text) {
    RfOptSize r = rf_find_comment_end(text);
    return r.has ? r.v : SV_NPOS;
}

static RfOpt copy_comment(StrView comment) { return comment.len ? rf_some(comment) : rf_none(); }

static bool opt_contains_nl(RfOpt s) { return s.has && rf_contains_char(s.v, '\n'); }

// A present string must have a non-NULL pointer (the C layer tests .ptr for presence).
static StrView present(StrView s) { return s.ptr ? s : sv_make("", 0); }

static RustFormatListMeasure measure_item(const RfListItem *item) {
    RustFormatListMeasure m;
    m.text = item->item.ok ? present(item->item.v) : sv_make(NULL, 0);
    m.pre_comment = item->pre_comment.has ? present(item->pre_comment.v) : sv_make(NULL, 0);
    m.post_comment = item->post_comment.has ? present(item->post_comment.v) : sv_make(NULL, 0);
    return m;
}

static RustFormatListMeasure measure_at(const void *opaque, size_t idx) {
    return measure_item(&((const RfListItem *)opaque)[idx]);
}

RfDefinitiveListTactic rf_definitive_tactic(const RfListItem *items, size_t len, RfListTactic tactic,
                                            RfSeparator sep, size_t width) {
    uint8_t layout = rust_format_choose_list_layout(len, measure_at, items, (uint8_t)tactic.kind, tactic.limit, width,
                                                    rf_separator_len(sep));
    switch (layout) {
    case RUST_LIST_HORIZONTAL: return rf_dlt(RF_DLT_HORIZONTAL);
    case RUST_LIST_MIXED: return rf_dlt(RF_DLT_MIXED);
    default: return rf_dlt(RF_DLT_VERTICAL);
    }
}

// ---------------------------------------------------------------------------
// config/lists.rs bits

RfSeparatorPlace rf_separator_place_from_tactic(RfSeparatorPlace def, RfDefinitiveListTactic tactic, StrView sep) {
    return (RfSeparatorPlace)rust_format_list_separator_place((uint8_t)def, (uint8_t)tactic.kind, sep);
}

// ---------------------------------------------------------------------------
// ListFormatting / ListItem

bool rf_list_formatting_needs_trailing_separator(const RfListFormatting *f) {
    return rust_format_list_trailing_separator((uint8_t)f->trailing_separator, (uint8_t)f->tactic.kind,
                                               (uint8_t)f->separator_place);
}

RfListItem rf_list_item_from_item(RfResult item) {
    RfListItem li = rf_list_item_empty();
    li.item = item;
    return li;
}

RfListItem rf_list_item_from_str(StrView s) {
    RfListItem li = rf_list_item_empty();
    li.item = rf_ok(s);
    return li;
}

bool rf_list_item_is_different_group(const RfListItem *it) {
    return rf_contains_char(rf_list_item_inner_as_ref(it), '\n') || it->pre_comment.has ||
           opt_contains_nl(it->post_comment);
}

bool rf_list_item_is_multiline(const RfListItem *it) {
    return rf_contains_char(rf_list_item_inner_as_ref(it), '\n') || opt_contains_nl(it->pre_comment) ||
           opt_contains_nl(it->post_comment);
}

bool rf_list_item_has_single_line_comment(const RfListItem *it) {
    return (it->pre_comment.has && rf_starts_with(rf_trim_start(it->pre_comment.v), SV_LIT("//"))) ||
           (it->post_comment.has && rf_starts_with(rf_trim_start(it->post_comment.v), SV_LIT("//")));
}

bool rf_list_item_has_comment(const RfListItem *it) { return it->pre_comment.has || it->post_comment.has; }

// Returns `true` if the item causes something to be written.
bool rf_list_item_is_substantial(const RfListItem *it) {
    bool pre_empty = !(it->pre_comment.has && it->pre_comment.v.len != 0);
    bool item_empty = !(it->item.ok && it->item.v.len != 0);
    bool post_empty = !(it->post_comment.has && it->post_comment.v.len != 0);
    return !(pre_empty && item_empty && post_empty);
}

// Format a list of commented items into a string.
typedef struct {
    const RfListItemVec *items;
    const RfListFormatting *formatting;
    RfResult rewritten;
    size_t failed_item;
    bool comment_failed;
} WriteListCtx;

static RustFormatListRenderItem write_list_at(void *data, size_t index) {
    WriteListCtx *ctx = data;
    const RfListItem *item = &ctx->items->items[index];
    if (!item->item.ok && index < ctx->failed_item) ctx->failed_item = index;
    RustFormatListRenderItem r;
    r.measure = measure_item(item);
    r.pre_style = (uint8_t)item->pre_comment_style;
    r.valid = item->item.ok;
    r.new_lines = item->new_lines;
    return r;
}

static bool write_list_rewrite(void *data, StrView text, uint8_t kind, bool block, size_t width, size_t offset,
                               StrView *rendered) {
    WriteListCtx *ctx = data;
    RfShape shape = ctx->formatting->shape;
    if (kind == RUST_LIST_REWRITE_INLINE_POST) shape = rf_shape_legacy(width, rf_indent_empty());
    if (kind == RUST_LIST_REWRITE_POST) shape = rf_shape_legacy(width, rf_indent_add_usize(shape.indent, offset));
    ctx->rewritten = rf_rewrite_comment(text, block, shape, ctx->formatting->config);
    if (!ctx->rewritten.ok) {
        ctx->comment_failed = true;
        return false;
    }
    *rendered = present(ctx->rewritten.v);
    return true;
}

RfResult rf_write_list(const RfListItemVec *items, const RfListFormatting *formatting) {
    WriteListCtx context;
    context.items = items;
    context.formatting = formatting;
    context.rewritten = rf_err(rf_error_skip());
    context.failed_item = items->len;
    context.comment_failed = false;

    const RfConfig *config = formatting->config;
    StrView indent = rf_indent_to_string(formatting->shape.indent, config);
    RustFormatListRenderOptions options;
    options.separator = formatting->separator;
    options.indent = indent;
    options.width = formatting->shape.width;
    options.max_width = rf_config_max_width(config);
    options.special = formatting->tactic.special;
    options.layout = (uint8_t)formatting->tactic.kind;
    options.place = (uint8_t)formatting->separator_place;
    options.trailing = (uint8_t)formatting->trailing_separator;
    options.normalize = rf_config_normalize_comments(config);
    options.nested = formatting->nested;
    options.ends_with_newline = formatting->ends_with_newline;
    options.align = formatting->align_comments;
    options.preserve_newline = formatting->preserve_newline;
    Str out = STR_INIT;
    str_reserve(&out, 128);
    bool ok = rust_format_render_list(&out, items->len, options, write_list_at, write_list_rewrite, &context);
    if (!ok) {
        str_free(&out);
        if (context.comment_failed) return context.rewritten;
        return rf_err(items->items[context.failed_item].item.err);
    }
    return rf_ok(rf_take_str(&out));
}

RfPreComment rf_extract_pre_comment(StrView pre_snippet) {
    uint8_t style;
    StrView comment = rust_format_list_pre_comment(pre_snippet, &style);
    RfPreComment r;
    r.comment = copy_comment(comment);
    r.style = (RfListItemCommentStyle)style;
    return r;
}

RfOpt rf_extract_post_comment(StrView post_snippet, size_t comment_end, StrView separator, bool is_last) {
    if (comment_end > post_snippet.len) rf_panic("extract_post_comment: comment_end out of range", 0);
    StrView comment = rust_format_list_post_comment(sv_make(post_snippet.ptr, comment_end), separator, is_last);
    return copy_comment(comment);
}

size_t rf_get_comment_end(StrView post_snippet, StrView separator, StrView terminator, bool is_last) {
    size_t end = rust_format_list_comment_end(post_snippet, separator, terminator, is_last, search_uncommented,
                                              block_comment_end);
    if (end == SV_NPOS) rf_panic("get_comment_end: unterminated block comment", 0);
    return end;
}

// Account for extra whitespace between items. This is fiddly
// because of the way we divide pre- and post- comments.
bool rf_has_extra_newline(StrView post_snippet, size_t comment_end) {
    return rust_format_list_extra_newline(post_snippet, comment_end);
}

// itemize_list + ListItems::next, eagerly.
typedef struct {
    const RfSnippetProvider *snippets;
    RfSpanPosFn lo;
    RfSpanPosFn hi;
    RfItemStringFn rewrite;
    void *env;
    RfListItemVec items;
} ItemizeCtx;

static uint32_t itemize_lo(void *data, size_t index) {
    ItemizeCtx *c = data;
    return c->lo(c->env, index);
}

static uint32_t itemize_hi(void *data, size_t index) {
    ItemizeCtx *c = data;
    return c->hi(c->env, index);
}

static StrView itemize_snippet(void *data, uint32_t lo, uint32_t hi) {
    ItemizeCtx *c = data;
    RfOpt s = rf_sp_span_to_snippet(c->snippets, rf_mk_sp(lo, hi));
    return s.has ? s.v : SV_LIT("");
}

static void itemize_append(void *data, size_t index, StrView pre, uint8_t style, StrView post, bool blank_line,
                           bool defer) {
    ItemizeCtx *c = data;
    RfListItem item = rf_list_item_empty();
    item.pre_comment = copy_comment(pre);
    item.pre_comment_style = (RfListItemCommentStyle)style;
    item.post_comment = copy_comment(post);
    item.new_lines = blank_line;
    item.item = defer ? rf_err(rf_error_skip()) : c->rewrite(c->env, index);
    rf_push(&c->items, item);
}

RfListItemVec rf_itemize_list(const RfSnippetProvider *sp, size_t n, StrView terminator, StrView separator,
                              RfSpanPosFn get_lo, RfSpanPosFn get_hi, RfItemStringFn get_item_string, void *env,
                              uint32_t prev_span_end, uint32_t next_span_start, bool leave_last) {
    static const RustFormatListSource source = {
        itemize_lo, itemize_hi, itemize_snippet, search_uncommented, block_comment_end, itemize_append,
    };
    ItemizeCtx context;
    context.snippets = sp;
    context.lo = get_lo;
    context.hi = get_hi;
    context.rewrite = get_item_string;
    context.env = env;
    context.items.items = NULL;
    context.items.len = 0;
    context.items.cap = 0;
    if (!rust_format_itemize_list(&source, &context, n, terminator, separator, prev_span_end, next_span_start,
                                  leave_last)) {
        rf_panic("itemize_list: invalid comment boundary", 0);
    }
    return context.items;
}

size_t rf_total_item_width(const RfListItem *item) { return rust_format_list_item_width(measure_item(item)); }

// Compute horizontal and vertical shapes for a struct-lit-like thing.
RfStructLitShape rf_struct_lit_shape(RfShape shape, const RfCtx *ctx, size_t prefix_width, size_t suffix_width) {
    // non-default config: indent_style = Visual
    RfShape v_shape = rf_shape_block_indent(shape, rf_config_tab_spaces(ctx->config));
    v_shape.width = rf_ctx_budget(ctx, rf_indent_width(v_shape.indent));
    RfOptShape h_shape = rf_none_shape();
    RfOptSize w = rf_checked_sub(shape.width, prefix_width + suffix_width);
    if (w.has) {
        size_t shape_width = w.v < rf_config_struct_lit_width(ctx->config) ? w.v : rf_config_struct_lit_width(ctx->config);
        h_shape = rf_some_shape(rf_shape_legacy(shape_width, shape.indent));
    }
    RfStructLitShape r;
    r.has = true;
    r.h_shape = h_shape;
    r.v_shape = v_shape;
    return r;
}

// Compute the tactic for the internals of a struct-lit-like thing.
RfDefinitiveListTactic rf_struct_lit_tactic(RfOptShape h_shape, const RfCtx *ctx, const RfListItemVec *items) {
    if (h_shape.has) {
        // non-default config: indent_style = Visual, struct_lit_single_line = false
        (void)ctx;
        RfListTactic prelim_tactic = rf_lt(RF_LT_HORIZONTAL_VERTICAL);
        return rf_definitive_tactic(items->items, items->len, prelim_tactic, RF_SEPARATOR_COMMA, h_shape.v.width);
    }
    return rf_dlt(RF_DLT_VERTICAL);
}

// Given a tactic and possible shapes for horizontal and vertical layout,
// come up with the actual shape to use.
RfShape rf_shape_for_tactic(RfDefinitiveListTactic tactic, RfOptShape h_shape, RfShape v_shape) {
    if (tactic.kind == RF_DLT_HORIZONTAL) {
        if (!h_shape.has) rf_panic("shape_for_tactic: no horizontal shape", 0);
        return h_shape.v;
    }
    return v_shape;
}

// Create a ListFormatting object for formatting the internals of a
// struct-lit-like thing, that is a series of fields.
RfListFormatting rf_struct_lit_formatting(RfShape shape, RfDefinitiveListTactic tactic, const RfCtx *ctx,
                                          bool force_no_trailing_comma) {
    bool ends_with_newline = rf_dlt_eq(tactic, rf_dlt(RF_DLT_VERTICAL));
    RfListFormatting f = rf_list_formatting_new(shape, ctx->config);
    f.tactic = tactic;
    f.separator = SV_LIT(",");
    // trailing_comma = Vertical (default)
    f.trailing_separator = force_no_trailing_comma ? RF_SEP_TACTIC_NEVER : RF_SEP_TACTIC_VERTICAL;
    f.separator_place = RF_SEP_PLACE_BACK;
    f.ends_with_newline = ends_with_newline;
    f.preserve_newline = true;
    f.nested = false;
    f.align_comments = true;
    return f;
}
