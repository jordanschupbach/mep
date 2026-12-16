// rust_format_visitor.c -- rustfmt's visitor.rs: FmtVisitor, which walks
// the items and statements of a module / block and pushes their rewrites
// (and the missing spans between them) into its buffer.
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// rustfmt's `Module` is the crate here: out-of-line `mod x;` files are never
// followed. file_lines is "all", so out_of_file_lines_range! is always false
// and skip_out_of_file_lines_range_visitor! never fires.
#include <string.h>

#include "rust_format_internal.h"
#include "rust_format_comment_scan.h"
#include "rust_format_text.h"
#include "rust_format_visitor_core.h"

static Span next_span(const RfVisitor *v, uint32_t hi) { return rf_mk_sp(v->last_pos, hi); }

/// A present string for the C cores (they tell None by a NULL ptr).
static StrView present(StrView s) { return s.ptr ? s : sv_make("", s.len); }
static StrView absent(void) { return sv_make(NULL, 0); }

static Span mac_span(const MacCall *mac) { return span_to(mac->path->span, delim_args_span(&mac->args)); }

static void push_rewrite_inner(RfVisitor *v, Span span, RfOpt rewrite) {
    StrView text = rust_format_visitor_rewrite_text(rewrite.has ? present(rewrite.v) : absent(),
                                                    rewrite.has ? absent() : rf_visitor_snippet(v, span));
    rf_visitor_push_str(v, present(text));
    v->last_pos = span.hi;
}

static void visit_mac(RfVisitor *v, const MacCall *mac, RfMacroPosition pos) {
    Span mspan = mac_span(mac);
    // 1 = ;
    RfShape shape = rf_shape_saturating_sub_width(rf_visitor_shape(v), 1);
    RfOpt rewrite;
    {
        // with_context
        RfCtx ctx = rf_visitor_get_context(v);
        rewrite = rf_opt(rf_rewrite_macro(mac, &ctx, shape, pos, mspan));
        v->macro_rewrite_failure |= ctx.macro_rewrite_failure;
    }
    // As of v638 of the rustc-ap-* crates, the associated span no longer includes
    // the trailing semicolon. This determines the correct span to ensure scenarios
    // with whitespace between the delimiters and trailing semi (i.e. `foo!(abc)     ;`)
    // are formatted correctly.
    Span span = mspan;
    RfCtx style_ctx = rf_visitor_get_context(v);
    RfDelimiter style = rf_macro_style(mac, &style_ctx);
    if ((style == RF_DELIM_BRACKET || style == RF_DELIM_PARENTHESIS) && pos == RF_MACRO_POS_ITEM) {
        Span search_span = rf_mk_sp(mspan.hi, rf_sp_end_pos(v->snippet_provider));
        uint32_t hi = rf_sp_span_before(v->snippet_provider, search_span, SV_LIT(";"));
        span = rf_mk_sp(mspan.lo, hi + 1);
        if (rewrite.has && rust_format_visitor_macro_needs_semicolon(present(rewrite.v)))
            rewrite.v = rf_concat(rewrite.v, SV_LIT(";"));
    }

    rf_visitor_push_rewrite(v, span, rewrite);
}

static void check_comment_scan(uint8_t status) {
    switch (status) {
    case RUST_SCAN_DONE: return;
    case RUST_SCAN_BAD_DEPTH: rf_panic("comment.rs: CharClasses BlockComment(0)", 0);
    case RUST_SCAN_BAD_OPEN: rf_panic("comment.rs: CharClasses BlockCommentOpening", 0);
    default: rf_panic("comment.rs: CharClasses BlockCommentClosing", 0);
    }
}

// Remove spaces between the opening brace and the first statement or the inner attribute
// of the block.
static void trim_spaces_after_opening_brace(RfVisitor *v, const Block *b, const AttrVec *inner_attrs) {
    if (b->stmts.len == 0) return;
    const Stmt *first_stmt = b->stmts.items[0];
    RfStmtW first = rf_stmtw_from_ast_node(first_stmt, false);
    uint32_t hi = rf_spanned_stmtw(&first).lo;
    if (inner_attrs) {
        AttrVec inner = rf_inner_attributes(inner_attrs);
        if (inner.len != 0) hi = inner.items[0].span.lo;
    }
    Span missing_span = next_span(v, hi);
    size_t newline = 0;
    check_comment_scan(rust_format_visitor_open_block(rf_visitor_snippet(v, missing_span), &newline));
    v->last_pos += (uint32_t)newline;
}

static void close_block_emit(void *data, StrView text) { rf_visitor_push_str(data, present(text)); }

static void close_block_indent(void *data, RustFormatIndent indent) {
    RfVisitor *visitor = data;
    rf_visitor_push_str(visitor, rf_indent_to_string_with_newline(rf_indent_new(indent.block, indent.alignment),
                                                                  visitor->config));
}

static void close_block_comment(void *data, StrView text, RustFormatShape shape) {
    RfVisitor *visitor = data;
    RfShape inner = {shape.width, rf_indent_new(shape.indent.block, shape.indent.alignment), shape.offset};
    StrView original = present(text);
    RfResult result = rf_rewrite_comment(original, false, inner, visitor->config);
    rf_visitor_push_str(visitor, result.ok ? result.v : original);
}

static size_t close_block_line_width(const void *data) {
    const RfVisitor *visitor = data;
    return rf_last_line_width(rf_buf_view(&visitor->buffer));
}

static const RustFormatCloseBlockOps CLOSE_BLOCK_OPS = {
    close_block_emit,
    close_block_indent,
    close_block_comment,
    close_block_line_width,
};

static void close_block(RfVisitor *v, Span span, bool unindent_comment) {
    const RfConfig *config = v->config;
    RustFormatIndent indent = {v->block_indent.block_indent, v->block_indent.alignment};
    RustFormatCloseBlock options = {rf_config_tab_spaces(config), rf_config_max_width(config),
                                    rf_config_comment_width(config), unindent_comment,
                                    rf_config_style_edition(config) >= RF_STYLE_2024};
    check_comment_scan(
        rust_format_visitor_close_block(rf_visitor_snippet(v, span), &indent, options, &CLOSE_BLOCK_OPS, v));
    v->block_indent = rf_indent_new(indent.block, indent.alignment);
}

static bool unindent_comment_on_closing_brace(const RfVisitor *v, const Block *b) {
    return v->is_if_else_block && b->stmts.len != 0;
}

static void visit_stmt(RfVisitor *v, const RfStmtW *stmt, bool include_empty_semi) {
    Span stmt_span = rf_spanned_stmtw(stmt);
    if (rf_stmtw_is_empty(stmt)) {
        StrView comment = absent();
        bool newline = false;
        switch (rust_format_visitor_empty_stmt(rf_visitor_snippet(v, rf_mk_sp(v->last_pos, stmt_span.lo)),
                                               include_empty_semi, &comment, &newline)) {
        case RUST_VISITOR_EMPTY_MISSING: rf_visitor_format_missing(v, stmt_span.hi); break;
        case RUST_VISITOR_EMPTY_COMMENT:
            if (newline) rf_visitor_push_str(v, SV_LIT("\n"));
            rf_visitor_push_str(v, rf_indent_to_string(v->block_indent, v->config));
            rf_visitor_push_str(v, present(comment));
            break;
        case RUST_VISITOR_EMPTY_SEMI: rf_visitor_push_str(v, SV_LIT(";")); break;
        default: break;
        }
        v->last_pos = stmt_span.hi;
        return;
    }

    const Stmt *node = rf_stmtw_as_ast_node(stmt);
    switch (node->kind) {
    case RUST_AST_STMT_Item:
        rf_visitor_visit_item(v, node->item);
        v->last_pos = stmt_span.hi;
        break;
    case RUST_AST_STMT_Let:
    case RUST_AST_STMT_Expr:
    case RUST_AST_STMT_Semi: {
        const AttrVec *attrs = rf_get_attrs_from_stmt(node);
        RfCtx skip_ctx = rf_visitor_get_context(v);
        if (attrs && rf_contains_skip(&skip_ctx, attrs)) {
            rf_visitor_push_skipped_with_span(v, attrs, stmt_span, rf_get_span_without_attrs(node));
        } else {
            RfShape shape = rf_visitor_shape(v);
            RfOpt rewrite;
            {
                // with_context
                RfCtx ctx = rf_visitor_get_context(v);
                rewrite = rf_opt(rf_rewrite_stmtw(&ctx, stmt, shape));
                v->macro_rewrite_failure |= ctx.macro_rewrite_failure;
            }
            rf_visitor_push_rewrite(v, stmt_span, rewrite);
        }
        break;
    }
    case RUST_AST_STMT_MacCall: {
        const MacCallStmt *mac_stmt = node->mac;
        if (rf_visitor_visit_attrs(v, &mac_stmt->attrs, AttrStyle_Outer)) {
            rf_visitor_push_skipped_with_span(v, &mac_stmt->attrs, stmt_span, rf_get_span_without_attrs(node));
        } else {
            visit_mac(v, mac_stmt->mac, RF_MACRO_POS_STATEMENT);
        }
        rf_visitor_format_missing(v, stmt_span.hi);
        break;
    }
    case RUST_AST_STMT_Empty: break;
    default: break;
    }
}

static RustFormatVisitorTail block_tail(const Stmt *stmt) {
    if (stmt->kind != RUST_AST_STMT_Expr) return RUST_VISITOR_TAIL_NO_SEMICOLON;
    switch (stmt->expr->kind) {
    case RUST_AST_EXPR_Ret:
    case RUST_AST_EXPR_Continue:
    case RUST_AST_EXPR_Break: return RUST_VISITOR_TAIL_CONTROL_FLOW;
    case RUST_AST_EXPR_Loop:
    case RUST_AST_EXPR_While:
    case RUST_AST_EXPR_ForLoop:
    case RUST_AST_EXPR_Let:
    case RUST_AST_EXPR_If:
    case RUST_AST_EXPR_Match: return RUST_VISITOR_TAIL_NO_SEMICOLON;
    default: return RUST_VISITOR_TAIL_EXPRESSION;
    }
}

typedef struct {
    RfVisitor *visitor;
    const RfStmtWVec *stmts;
} WalkEnv;

static RustFormatVisitorStmtKind walk_kind(const void *data, size_t index) {
    const WalkEnv *walk = data;
    const RfStmtW *stmt = &walk->stmts->items[index];
    const Item *item = rf_stmtw_to_item(stmt);
    if (item) return rf_is_use_item(item) ? RUST_VISITOR_STMT_USE : RUST_VISITOR_STMT_ITEM;
    switch (rf_stmtw_as_ast_node(stmt)->kind) {
    case RUST_AST_STMT_Item: return RUST_VISITOR_STMT_ITEM;
    case RUST_AST_STMT_Empty: return RUST_VISITOR_STMT_EMPTY;
    default: return RUST_VISITOR_STMT_OTHER;
    }
}

static void walk_statement(void *data, size_t index, bool preserve_empty) {
    WalkEnv *walk = data;
    visit_stmt(walk->visitor, &walk->stmts->items[index], preserve_empty);
}

static void walk_imports(void *data, size_t start, size_t end) {
    WalkEnv *walk = data;
    RfConstItemVec items = {NULL, 0, 0};
    for (size_t index = start; index < end; ++index) {
        const Item *item = rf_stmtw_to_item(&walk->stmts->items[index]);
        rf_push(&items, item);
    }
    rf_visit_items_with_reordering(walk->visitor, items.items, items.len);
}

static const RustFormatVisitorWalkOps WALK_OPS = {walk_kind, walk_statement, walk_imports};

static void walk_block_stmts(RfVisitor *v, const Block *b) {
    const RfStmtWVec stmts = rf_stmtw_from_ast_nodes(&b->stmts);
    WalkEnv walk = {v, &stmts};
    rust_format_visitor_walk_stmts(stmts.len, &WALK_OPS, &walk);
}

typedef struct {
    RfVisitor *visitor;
    const Item *item;
    const AttrVec *attrs;
} ModuleEnv;

static void module_emit(void *data, StrView text) {
    ModuleEnv *state = data;
    rf_visitor_push_str(state->visitor, present(text));
}

static uint32_t module_opening_end(const void *data) {
    const ModuleEnv *state = data;
    return rf_sp_span_after(state->visitor->snippet_provider, state->item->span, SV_LIT("{"));
}

static bool module_snippet(const void *data, uint32_t start, uint32_t end, StrView *text) {
    const ModuleEnv *state = data;
    *text = present(rf_visitor_snippet(state->visitor, rf_mk_sp(start, end)));
    return true;
}

static void module_visit_body(void *data, uint32_t start, uint32_t end) {
    ModuleEnv *state = data;
    RfVisitor *visitor = state->visitor;
    visitor->last_pos = start;
    visitor->block_indent = rf_indent_block_indent(visitor->block_indent, visitor->config);
    rf_visitor_visit_attrs(visitor, state->attrs, AttrStyle_Inner);
    rf_visitor_walk_mod_items(visitor, &state->item->items);
    close_block(visitor, next_span(visitor, end), false);
}

static const RustFormatVisitorModuleOps MODULE_OPS = {module_emit, module_opening_end, module_snippet,
                                                      module_visit_body};

static void format_mod(RfVisitor *v, const Item *item, const AttrVec *attrs) {
    ModuleEnv module = {v, item, attrs};
    RfCtx vis_ctx = rf_visitor_get_context(v);
    StrView visibility = rf_format_visibility(&vis_ctx, &item->vis);
    RfCtx name_ctx = rf_visitor_get_context(v);
    StrView name = rf_rewrite_ident(&name_ctx, &item->ident);
    v->last_pos = rust_format_visitor_module(present(visibility), present(rf_format_safety(&item->safety)),
                                             present(name), item->mod_inline, item->span.hi,
                                             item->mod_inline ? item->mod_inner_span.hi : 0, &MODULE_OPS, &module);
}

static void visit_ty_alias_kind(RfVisitor *v, const Item *item, RfItemVisitorKind visitor_kind, Span span) {
    RfCtx ctx = rf_visitor_get_context(v);
    RfOpt rewrite = rf_opt(rf_rewrite_type_alias(item, &ctx, v->block_indent, visitor_kind, span));
    rf_visitor_push_rewrite(v, span, rewrite);
}

static void visit_assoc_item(RfVisitor *v, const Item *ai, RfItemVisitorKind visitor_kind) {
    if (visitor_kind != RF_IVK_ASSOC_TRAIT_ITEM && visitor_kind != RF_IVK_ASSOC_IMPL_ITEM)
        rf_panic("unreachable: visit_assoc_item", ai->span.lo);
    // TODO(calebcartwright): Not sure the skip spans are correct
    Span skip_span = ai->span;

    if (rf_visitor_visit_attrs(v, &ai->attrs, AttrStyle_Outer)) {
        rf_visitor_push_skipped_with_span(v, &ai->attrs, skip_span, skip_span);
        return;
    }

    switch (ai->kind) {
    case RUST_AST_ITEM_Const:
        // StaticParts::from_trait_item / from_impl_item
        rf_visit_static(v, ai);
        break;
    case RUST_AST_ITEM_Fn:
        if (ai->body != NULL) {
            AttrVec inner_attrs = rf_inner_attributes(&ai->attrs);
            rf_visitor_visit_fn(v, ai, ai->span, &inner_attrs);
        } else {
            RfIndent indent = v->block_indent;
            RfOpt rewrite = rf_opt(rf_rewrite_required_fn(v, indent, ai, ai->span));
            rf_visitor_push_rewrite(v, ai->span, rewrite);
        }
        break;
    case RUST_AST_ITEM_TyAlias: visit_ty_alias_kind(v, ai, visitor_kind, ai->span); break;
    case RUST_AST_ITEM_MacCall: visit_mac(v, ai->mac, RF_MACRO_POS_ITEM); break;
    default:
        // Delegation / DelegationMac:
        // TODO(ytmimi) #![feature(fn_delegation)]
        // add formatting for `AssocItemKind::Delegation` and `AssocItemKind::DelegationMac`
        rf_visitor_push_rewrite(v, ai->span, rf_none());
        break;
    }
}

// ===========================================================================

void rf_visitor_drop(RfVisitor *v) {
    if (v->parent_context && v->macro_rewrite_failure) rf_ctx_mut(v->parent_context)->macro_rewrite_failure = true;
}

RfVisitor rf_visitor_from_parse(ParseResult *pr, const RfConfig *config, const RfSnippetProvider *sp,
                                RfFormatState *state) {
    // (skip_macro_invocations is empty by default)
    RfVisitor v;
    memset(&v, 0, sizeof v);
    v.parent_context = NULL;
    v.pr = pr;
    // (the C++ reserved twice the source here: only a capacity hint, and an
    // arena reservation per nested visitor would never be given back)
    RfBuf empty = RF_BUF_INIT;
    v.buffer = empty;
    v.last_pos = 0;
    v.block_indent = rf_indent_empty();
    v.config = config;
    v.is_if_else_block = false;
    v.is_loop_block = false;
    v.snippet_provider = sp;
    v.line_number = 0;
    v.skipped_range = RF_NEW(RfRangeVec);
    v.is_macro_def = false;
    v.macro_rewrite_failure = false;
    v.state = state;
    return v;
}

RfVisitor rf_visitor_from_context(const RfCtx *ctx) {
    RfVisitor visitor = rf_visitor_from_parse(ctx->pr, ctx->config, ctx->snippet_provider, ctx->state);
    rf_skip_ctx_update(&visitor.skip_context, &ctx->skip_context);
    visitor.parent_context = ctx;
    return visitor;
}

StrView rf_visitor_snippet(const RfVisitor *v, Span span) {
    RfOpt s = rf_visitor_opt_snippet(v, span);
    if (!s.has) rf_panic("snippet: span out of range", span.lo);
    return s.v;
}

RfCtx rf_visitor_get_context(const RfVisitor *v) {
    RfCtx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.pr = v->pr;
    ctx.config = v->config;
    ctx.snippet_provider = v->snippet_provider;
    ctx.state = v->state;
    ctx.inside_macro = RF_NEW(bool);
    ctx.use_block = false;
    ctx.is_if_else_block = false;
    ctx.is_loop_block = false;
    ctx.force_one_line_chain = false;
    ctx.macro_rewrite_failure = false;
    ctx.is_macro_def = v->is_macro_def;
    ctx.skip_context = v->skip_context;
    ctx.skipped_range = v->skipped_range;
    return ctx;
}

void rf_visitor_visit_block(RfVisitor *v, const Block *b, const AttrVec *inner_attrs, bool has_braces) {
    rf_depth_enter(v->state);

    // Check if this block has braces.
    uint32_t brace_compensation = has_braces ? 1 : 0;

    v->last_pos = v->last_pos + brace_compensation;
    v->block_indent = rf_indent_block_indent(v->block_indent, v->config);
    rf_visitor_push_str(v, SV_LIT("{"));
    trim_spaces_after_opening_brace(v, b, inner_attrs);

    // Format inner attributes if available.
    if (inner_attrs) rf_visitor_visit_attrs(v, inner_attrs, AttrStyle_Inner);

    walk_block_stmts(v, b);

    if (b->stmts.len != 0 &&
        rust_format_visitor_tail_semicolon(block_tail(b->stmts.items[b->stmts.len - 1]), v->is_macro_def,
                                           rf_config_trailing_semicolon(v->config), v->is_loop_block,
                                           rf_config_edition(v->config) >= RUST_EDITION_E2024,
                                           rf_config_style_edition(v->config) >= RF_STYLE_2027)) {
        rf_visitor_push_str(v, SV_LIT(";"));
    }

    // (out_of_file_lines_range! is false) Ignore the closing brace.
    Span missing_span = next_span(v, b->span.hi - brace_compensation);
    close_block(v, missing_span, unindent_comment_on_closing_brace(v, b));
    v->last_pos = b->span.hi;
    rf_depth_leave(v->state);
}

// Note that this only gets called for function definitions. Required methods
// on traits do not get handled here.
void rf_visitor_visit_fn(RfVisitor *v, const Item *fn_item, Span s, const AttrVec *inner_attrs) {
    RfIndent indent = v->block_indent;
    const Block *block = fn_item->body;
    if (block == NULL) rf_panic("unreachable: visit_fn without a body", s.lo);
    RfFnBeforeBlock rewrite = rf_rewrite_fn_before_block(v, indent, fn_item, rf_mk_sp(s.lo, block->span.lo));

    if (rewrite.has) {
        StrView fn_str = rewrite.s;
        RfFnBraceStyle fn_brace_style = rewrite.brace_style;
        rf_visitor_format_missing_with_indent(v, s.lo);

        RfOpt rw = rf_single_line_fn(v, fn_str, block, inner_attrs);
        if (rw.has) {
            rf_visitor_push_str(v, rw.v);
            v->last_pos = s.hi;
            return;
        }

        rf_visitor_push_str(v, fn_str);
        switch (fn_brace_style) {
        case RF_FN_BRACE_SAME_LINE: rf_visitor_push_str(v, SV_LIT(" ")); break;
        case RF_FN_BRACE_NEXT_LINE:
            rf_visitor_push_str(v, rf_indent_to_string_with_newline(v->block_indent, v->config));
            break;
        default: rf_panic("unreachable: fn brace style", s.lo);
        }
        v->last_pos = block->span.lo;
    } else {
        rf_visitor_format_missing(v, block->span.lo);
    }

    rf_visitor_visit_block(v, block, inner_attrs, true);
}

static void visit_item_inner(RfVisitor *v, const Item *item) {
    // This is where we bail out if there is a skip attribute. This is only
    // complex in the module case. It is complex because the module could be
    // in a separate file and there might be attributes in both files, but
    // the AST lumps them all together.
    AttrVec filtered_attrs = {NULL, 0, 0};
    const AttrVec *attrs = &item->attrs;
    RfSkipContext skip_context_saved = v->skip_context;
    rf_skip_ctx_update_with_attrs(&v->skip_context, v->pr, attrs);

    bool should_visit_node_again;
    if (item->kind == RUST_AST_ITEM_Use || item->kind == RUST_AST_ITEM_ExternCrate) {
        // For use/extern crate items, skip rewriting attributes but check for a skip attribute.
        RfCtx ctx = rf_visitor_get_context(v);
        if (rf_contains_skip(&ctx, attrs)) {
            rf_visitor_push_skipped_with_span(v, attrs, rf_spanned_item(item), rf_spanned_item(item));
            should_visit_node_again = false;
        } else {
            should_visit_node_again = true;
        }
    } else if (!rf_is_mod_decl(item) || item->kind != RUST_AST_ITEM_Mod) {
        // `_ if !is_mod_decl(item)`: Module is inline, in this case we treat it like any other item.
        // `_`: (is_mod_decl is true for every item that is not an inline module) any other item.
        if (rf_visitor_visit_attrs(v, &item->attrs, AttrStyle_Outer)) {
            rf_visitor_push_skipped_with_span(v, &item->attrs, rf_spanned_item(item), rf_spanned_item(item));
            should_visit_node_again = false;
        } else {
            should_visit_node_again = true;
        }
    } else {
        RfCtx ctx = rf_visitor_get_context(v);
        if (rf_contains_skip(&ctx, &item->attrs)) {
            // Module is not inline, but should be skipped.
            should_visit_node_again = false;
        } else {
            // Module is not inline and should not be skipped. We want
            // to process only the attributes in the current file.
            filtered_attrs = rf_filter_inline_attrs(&item->attrs, rf_spanned_item(item));
            // Assert because if we should skip it should be caught by
            // the above case.
            if (rf_visitor_visit_attrs(v, &filtered_attrs, AttrStyle_Outer))
                rf_panic("assertion failed: mod decl skipped", item->span.lo);
            attrs = &filtered_attrs;
            should_visit_node_again = true;
        }
    }

    // TODO(calebcartwright): consider enabling box_patterns feature gate
    if (should_visit_node_again) {
        switch (item->kind) {
        case RUST_AST_ITEM_Use: rf_format_import(v, item); break;
        case RUST_AST_ITEM_Impl: {
            RfIndent bi = v->block_indent;
            RfCtx ctx = rf_visitor_get_context(v);
            RfResult rw = rf_format_impl(&ctx, item, bi);
            v->macro_rewrite_failure |= ctx.macro_rewrite_failure;
            rf_visitor_push_rewrite(v, item->span, rf_opt(rw));
            break;
        }
        case RUST_AST_ITEM_Trait: {
            RfIndent bi = v->block_indent;
            RfCtx ctx = rf_visitor_get_context(v);
            RfResult rw = rf_format_trait(&ctx, item, bi);
            v->macro_rewrite_failure |= ctx.macro_rewrite_failure;
            rf_visitor_push_rewrite(v, item->span, rf_opt(rw));
            break;
        }
        case RUST_AST_ITEM_TraitAlias: {
            RfShape shape = rf_shape_indented(v->block_indent, v->config);
            RfCtx ctx = rf_visitor_get_context(v);
            RfResult rw = rf_format_trait_alias(&ctx, item, shape);
            rf_visitor_push_rewrite(v, item->span, rf_opt(rw));
            break;
        }
        case RUST_AST_ITEM_ExternCrate: {
            RfCtx ctx = rf_visitor_get_context(v);
            RfResult rw = rf_rewrite_extern_crate(&ctx, item, rf_visitor_shape(v));
            Span span = attrs->len == 0 ? item->span : rf_mk_sp(attrs->items[0].span.lo, item->span.hi);
            rf_visitor_push_rewrite(v, span, rf_opt(rw));
            break;
        }
        case RUST_AST_ITEM_Struct:
        case RUST_AST_ITEM_Union: rf_visit_struct(v, item); break;
        case RUST_AST_ITEM_Enum:
            rf_visitor_format_missing_with_indent(v, item->span.lo);
            rf_visit_enum(v, item);
            v->last_pos = item->span.hi;
            break;
        case RUST_AST_ITEM_Mod:
            rf_visitor_format_missing_with_indent(v, item->span.lo);
            format_mod(v, item, attrs);
            break;
        case RUST_AST_ITEM_MacCall: visit_mac(v, item->mac, RF_MACRO_POS_ITEM); break;
        case RUST_AST_ITEM_ForeignMod:
            rf_visitor_format_missing_with_indent(v, item->span.lo);
            rf_format_foreign_mod(v, item);
            break;
        case RUST_AST_ITEM_Static:
        case RUST_AST_ITEM_Const: rf_visit_static(v, item); break;
        case RUST_AST_ITEM_ConstBlock: {
            RfCtx context = rf_visitor_get_context(v);
            RfIndent offset = v->block_indent;
            // ConstBlockItem::span: `const` .. the block's end.
            Span span = rf_mk_sp(item->span.lo, item->body->span.hi);
            RfOpt rw = rf_opt(rf_rewrite_block(
                &context, item->body,
                rf_shape_legacy(rf_ctx_budget(&context, offset.block_indent), rf_indent_block_only(offset))));
            if (rw.has) rw = rf_some(rf_recover_comment_removed(rf_concat(SV_LIT("const "), rw.v), span, &context));
            rf_visitor_push_rewrite(v, item->span, rw);
            break;
        }
        case RUST_AST_ITEM_Fn:
            if (item->body != NULL) {
                AttrVec inner_attrs = rf_inner_attributes(&item->attrs);
                rf_visitor_visit_fn(v, item, item->span, &inner_attrs);
            } else {
                RfIndent indent = v->block_indent;
                RfOpt rewrite = rf_opt(rf_rewrite_required_fn(v, indent, item, item->span));
                rf_visitor_push_rewrite(v, item->span, rewrite);
            }
            break;
        case RUST_AST_ITEM_TyAlias: visit_ty_alias_kind(v, item, RF_IVK_ITEM, item->span); break;
        case RUST_AST_ITEM_GlobalAsm: {
            RfOpt snippet_ = rf_some(rf_visitor_snippet(v, item->span));
            rf_visitor_push_rewrite(v, item->span, snippet_);
            break;
        }
        case RUST_AST_ITEM_MacroDef: {
            RfCtx ctx = rf_visitor_get_context(v);
            RfOpt rewrite =
                rf_opt(rf_rewrite_macro_def(&ctx, rf_visitor_shape(v), v->block_indent, item, item->span));
            rf_visitor_push_rewrite(v, item->span, rewrite);
            break;
        }
        case RUST_AST_ITEM_Delegation:
        case RUST_AST_ITEM_DelegationMac:
            // TODO: rewrite delegation items once syntax is established.
            // For now, leave the contents of the Span unformatted.
            rf_visitor_push_rewrite(v, item->span, rf_none());
            break;
        default: break;
        }
    }
    v->skip_context = skip_context_saved;
}

void rf_visitor_visit_item(RfVisitor *v, const Item *item) {
    rf_depth_enter(v->state);
    visit_item_inner(v, item);
    rf_depth_leave(v->state);
}

void rf_visitor_visit_trait_item(RfVisitor *v, const Item *ti) { visit_assoc_item(v, ti, RF_IVK_ASSOC_TRAIT_ITEM); }

void rf_visitor_visit_impl_item(RfVisitor *v, const Item *ii) { visit_assoc_item(v, ii, RF_IVK_ASSOC_IMPL_ITEM); }

void rf_visitor_push_str(RfVisitor *v, StrView s) {
    RustFormatNewlines lines = rust_format_count_lf_crlf(s);
    v->line_number += lines.lf + lines.crlf;
    rf_buf_push(&v->buffer, s);
}

void rf_visitor_push_rewrite(RfVisitor *v, Span span, RfOpt rewrite) {
    rf_visitor_format_missing_with_indent(v, span.lo);
    push_rewrite_inner(v, span, rewrite);
}

static uint32_t skipped_attr_end(const void *data, size_t index) {
    const AttrVec *attrs = data;
    return attrs->items[index].span.hi;
}

void rf_visitor_push_skipped_with_span(RfVisitor *v, const AttrVec *attrs, Span item_span, Span main_span) {
    rf_visitor_format_missing_with_indent(v, item_span.lo);
    size_t lo = rust_format_visitor_skip_start(rf_sp_entire_snippet(v->snippet_provider), main_span.lo, attrs->len,
                                               skipped_attr_end, attrs);
    push_rewrite_inner(v, item_span, rf_none());
    size_t hi = v->line_number + 1;
    RfRange range = {lo, hi};
    rf_push(v->skipped_range, range);
}

// Returns true if we should skip the following item.
bool rf_visitor_visit_attrs(RfVisitor *v, const AttrVec *attrs, AttrStyle style) {
    // (The C++ looped over the attributes here for `rustfmt_skip` (DeprecatedAttr)
    // and unknown `rustfmt::` attributes (BadAttr): FormatReport only, the
    // output is unchanged, so there is nothing to do.)
    RfCtx ctx = rf_visitor_get_context(v);
    if (rf_contains_skip(&ctx, attrs)) return true;

    AttrVec filtered = {NULL, 0, 0};
    for (size_t i = 0; i < attrs->len; i++) {
        if (attrs->items[i].style == style) rf_push(&filtered, attrs->items[i]);
    }
    if (filtered.len == 0) return false;

    RfOpt rewrite = rf_opt(rf_rewrite_attrs(&ctx, &filtered, rf_visitor_shape(v)));
    Span span = rf_mk_sp(filtered.items[0].span.lo, filtered.items[filtered.len - 1].span.hi);
    rf_visitor_push_rewrite(v, span, rewrite);

    return false;
}

void rf_visitor_walk_mod_items(RfVisitor *v, const ItemPtrVec *items) {
    rf_visit_items_with_reordering(v, (const Item *const *)items->items, items->len);
}

void rf_visitor_format_separate_mod(RfVisitor *v, const Crate *crate, uint32_t end_pos) {
    v->block_indent = rf_indent_empty();
    bool skipped = rf_visitor_visit_attrs(v, &crate->attrs, AttrStyle_Inner);
    if (skipped) rf_panic("Skipping module must be handled before reaching this line.", 0);
    rf_visitor_walk_mod_items(v, &crate->items);
    rf_visitor_format_missing_with_indent(v, end_pos);
}

static bool skip_empty_next_line(const void *data, uint32_t start, uint32_t end, uint32_t *next) {
    const RfVisitor *v = data;
    RfOptU32 position = rf_sp_opt_span_after(v->snippet_provider, rf_mk_sp(start, end), SV_LIT("\n"));
    if (!position.has) return false;
    *next = position.v;
    return true;
}

static bool skip_empty_snippet(const void *data, uint32_t start, uint32_t end, StrView *out) {
    const RfVisitor *v = data;
    RfOpt text = rf_visitor_opt_snippet(v, rf_mk_sp(start, end));
    if (!text.has) return false;
    *out = present(text.v);
    return true;
}

void rf_visitor_skip_empty_lines(RfVisitor *v, uint32_t end_pos) {
    v->last_pos = rust_format_visitor_skip_empty(v->last_pos, end_pos, skip_empty_next_line, skip_empty_snippet, v);
}
