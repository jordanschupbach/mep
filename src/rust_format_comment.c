// rust_format_comment.c -- rustfmt's comment.rs and string.rs
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// Rust iterates `char`s; this port iterates UTF-8 code points (byte offsets
// are kept, exactly like `char_indices`). `char::is_whitespace` is Unicode
// White_Space (is_uws below), not the lexer's Pattern_White_Space.
#include "rust_format_internal.h"
#include "rust_format_comment_layout.h"
#include "rust_format_comment_scan.h"
#include "rust_format_string.h"
#include "rust_format_text.h"
#include "rust_lex_text.h"

// ---------------------------------------------------------------------------
// Small char helpers.

/// char::is_whitespace (Unicode White_Space).
static bool is_uws(uint32_t c) { return rust_format_unicode_whitespace(c); }

static size_t leading_ws_chars(StrView s) {
    size_t i = 0, n = 0;
    while (i < s.len) {
        size_t len = 1;
        uint32_t c = rust_lex_decode_utf8(s.ptr, s.len, i, &len);
        if (!is_uws(c)) break;
        n++;
        i += len;
    }
    return n;
}

/// String::pop(): removes the last char.
static void pop_char(RfBuf *s) {
    if (s->len == 0) return;
    size_t i = s->len - 1;
    while (i > 0 && ((unsigned char)s->ptr[i] & 0xc0) == 0x80) i--;
    rf_buf_truncate(s, i);
}

/// &s[from..] with Rust's char-boundary panic.
static StrView slice_from(StrView s, size_t from) {
    if (from > s.len || (from < s.len && ((unsigned char)s.ptr[from] & 0xc0) == 0x80))
        rf_panic("comment.rs: byte index is not a char boundary", 0);
    return sv_tail(s, from);
}

/// A core's marker view: NULL becomes "".
static StrView marker(StrView text) { return text.ptr ? text : sv_make("", 0); }

// ===========================================================================
// CommentStyle

_Static_assert((int)RF_CS_DOUBLE_SLASH == RUST_STYLE_LINE, "style");
_Static_assert((int)RF_CS_TRIPLE_SLASH == RUST_STYLE_OUTER_DOC, "style");
_Static_assert((int)RF_CS_DOC == RUST_STYLE_INNER_DOC, "style");
_Static_assert((int)RF_CS_SINGLE_BULLET == RUST_STYLE_BLOCK, "style");
_Static_assert((int)RF_CS_DOUBLE_BULLET == RUST_STYLE_OUTER_BLOCK_DOC, "style");
_Static_assert((int)RF_CS_EXCLAMATION == RUST_STYLE_INNER_BLOCK_DOC, "style");
_Static_assert((int)RF_CS_CUSTOM == RUST_STYLE_CUSTOM, "style");

static RustFormatCommentStyle style_parts(RfCommentStyle style) {
    return rust_format_comment_style_parts((uint8_t)style.kind, style.custom);
}

bool rf_comment_style_is_line_comment(RfCommentStyle cs) { return style_parts(cs).line; }
bool rf_comment_style_is_block_comment(RfCommentStyle cs) { return style_parts(cs).block; }
bool rf_comment_style_is_doc_comment(RfCommentStyle cs) { return style_parts(cs).doc; }
StrView rf_comment_style_opener(RfCommentStyle cs) { return marker(style_parts(cs).opener); }
StrView rf_comment_style_closer(RfCommentStyle cs) { return marker(style_parts(cs).closer); }
StrView rf_comment_style_line_start(RfCommentStyle cs) { return marker(style_parts(cs).continuation); }

static RfCommentStyle mk_style(RfCommentStyleKind k, StrView custom) {
    RfCommentStyle s;
    s.kind = k;
    s.custom = custom;
    return s;
}

RfCommentStyle rf_comment_style(StrView orig, bool normalize_comments) {
    StrView custom = sv_make(NULL, 0);
    uint8_t kind = rust_format_comment_style(orig, normalize_comments, &custom);
    return mk_style((RfCommentStyleKind)kind, custom.ptr ? custom : sv_make(NULL, 0));
}

bool rf_is_last_comment_block(StrView s) { return rf_ends_with(rf_trim_end(s), SV_LIT("*/")); }

// ===========================================================================
// combine_strs_with_missing_comments

RfResult rf_combine_strs_with_missing_comments(const RfCtx *ctx, StrView prev_str, StrView next_str, Span span,
                                               RfShape shape, bool allow_extend) {
    RfResult missing = rf_rewrite_missing_comment(span, shape, ctx);
    if (!missing.ok) return missing;
    StrView indent = rf_indent_to_string_with_newline(shape.indent, ctx->config);
    StrView original = missing.v.len == 0 ? sv_make(NULL, 0) : rf_ctx_snippet(ctx, span);
    Str out = STR_INIT;
    rust_format_comment_bridge(&out, prev_str, next_str, missing.v, original, indent, shape.width, allow_extend);
    return rf_ok(rf_take_str(&out));
}

// ===========================================================================
// identify_comment and friends

static RfResult identify_comment(StrView orig, bool block_style, RfShape shape, const RfConfig *config,
                                 bool is_doc_comment);

RfResult rf_rewrite_doc_comment(StrView orig, RfShape shape, const RfConfig *config) {
    return identify_comment(orig, false, shape, config, true);
}

RfResult rf_rewrite_comment(StrView orig, bool block_style, RfShape shape, const RfConfig *config) {
    return identify_comment(orig, block_style, shape, config, false);
}

static StrView light_rewrite_comment(StrView orig, RfIndent offset, const RfConfig *config, bool is_doc_comment);
static RfResult rewrite_comment_inner(StrView orig, bool block_style, RfCommentStyle style, RfShape shape,
                                      const RfConfig *config, bool is_doc_comment);

typedef struct {
    const RfConfig *config;
    RfShape shape;
    bool block_style;
    RfResult failure;
} IdentifyEnv;

static bool identify_render(void *data, StrView group, uint8_t style, StrView custom, bool doc, uint8_t mode,
                            Str *buffer) {
    IdentifyEnv *c = data;
    StrView text = marker(group);
    RfResult rewritten;
    if (mode == RUST_COMMENT_RENDER_PRESERVE) {
        rewritten = rf_unknown_error(rf_trim_left_preserve_layout(text, c->shape.indent, c->config));
    } else if (mode == RUST_COMMENT_RENDER_LIGHT) {
        rewritten = rf_ok(light_rewrite_comment(text, c->shape.indent, c->config, doc));
    } else {
        rewritten = rewrite_comment_inner(text, c->block_style, mk_style((RfCommentStyleKind)style, marker(custom)),
                                          c->shape, c->config, doc);
    }
    if (!rewritten.ok) {
        c->failure = rewritten;
        return false;
    }
    str_append(buffer, rewritten.v);
    return true;
}

static RfResult identify_comment(StrView orig, bool block_style, RfShape shape, const RfConfig *config,
                                 bool is_doc_comment) {
    IdentifyEnv state = {config, shape, block_style, rf_err_unknown()};
    StrView indent = rf_indent_to_string(shape.indent, config);
    Str out = STR_INIT;
    uint8_t status = rust_format_render_comment(&out, orig, indent, rf_config_normalize_comments(config),
                                                rf_config_wrap_comments(config),
                                                rf_config_format_code_in_doc_comments(config), is_doc_comment,
                                                identify_render, &state);
    StrView rewritten = rf_take_str(&out);
    if (status == RUST_COMMENT_LAYOUT_BOUNDARY) rf_panic("comment.rs: byte index is not a char boundary", 0);
    if (status == RUST_COMMENT_LAYOUT_FAILED) return state.failure;
    return rf_ok(rewritten);
}

// ---------------------------------------------------------------------------
// CodeBlockAttribute, ItemizedBlock, CommentRewrite (only fully exercised with
// wrap_comments / normalize_comments / format_code_in_doc_comments on).

static StrView itemized_block_quote_start(StrView line, StrView line_start, size_t remove_indent);

typedef struct {
    StrViewVec lines_;
    size_t indent;
    StrView opener;
    StrView line_start;
} ItemizedBlock;

static RfOptSize ib_get_marker_length(StrView trimmed) {
    size_t width = rust_format_doc_list_marker(trimmed);
    return width ? rf_some_size(width) : rf_none_size();
}

/// ItemizedBlock::new; false = None.
static bool ib_new(StrView line, ItemizedBlock *out) {
    RfOptSize marker_length = ib_get_marker_length(rf_trim_start(line));
    if (!marker_length.has) return false;
    size_t space_to_marker = leading_ws_chars(line);
    size_t ind = space_to_marker + marker_length.v;
    StrView ls = rf_repeat(SV_LIT(" "), ind);
    // Markdown blockquote start with a "> "
    if (rf_starts_with(rf_trim_start(line), SV_LIT(">"))) {
        ls = itemized_block_quote_start(line, ls, 2);
        ind = ls.len;
    }
    ItemizedBlock ib;
    ib.lines_ = (StrViewVec){NULL, 0, 0};
    rf_push(&ib.lines_, slice_from(line, ind));
    ib.indent = ind;
    ib.opener = sv_sub(line, 0, ind);
    ib.line_start = ls;
    *out = ib;
    return true;
}

static RfStringFormat ib_create_string_format(const ItemizedBlock *ib, const RfStringFormat *fmt) {
    RfStringFormat f =
        rf_string_format_new(rf_shape_legacy(rf_sat_sub(fmt->shape.width, ib->indent), rf_indent_empty()), fmt->config);
    f.opener = SV_LIT("");
    f.closer = SV_LIT("");
    f.line_start = SV_LIT("");
    f.line_end = SV_LIT("");
    f.trim_end = true;
    return f;
}

static bool ib_add_line(ItemizedBlock *ib, StrView line) {
    if (!ib_get_marker_length(rf_trim_start(line)).has && ib->indent <= leading_ws_chars(line)) {
        rf_push(&ib->lines_, line);
        return true;
    }
    return false;
}

static StrView ib_trimmed_block_as_string(const ItemizedBlock *ib) {
    RfBuf acc = RF_BUF_INIT;
    for (size_t i = 0; i < ib->lines_.len; i++) {
        rf_buf_push(&acc, rf_trim_start(ib->lines_.items[i]));
        rf_buf_push_char(&acc, ' ');
    }
    return rf_buf_view(&acc);
}

static StrView ib_original_block_as_string(const ItemizedBlock *ib) { return rf_join(&ib->lines_, SV_LIT("\n")); }

static StrView itemized_block_quote_start(StrView line, StrView line_start_in, size_t remove_indent) {
    size_t quote_level = rust_format_doc_quote_depth(line);
    RfBuf line_start = rf_buf_from(line_start_in);
    for (size_t k = 0; k < remove_indent; k++) pop_char(&line_start);
    for (size_t k = 0; k < quote_level; k++) rf_buf_push(&line_start, SV_LIT("> "));
    return rf_buf_view(&line_start);
}

typedef struct {
    RfBuf result;
    RustFormatDocFence fence;
    bool is_prev_line_multi_line;
    bool has_item_block;
    ItemizedBlock item_block;
    StrView comment_line_separator;
    StrView indent_str;
    size_t max_width;
    RfIndent fmt_indent;
    RfStringFormat fmt;

    StrView opener;
    StrView closer;
    StrView line_start;
    RfCommentStyle style;
} CommentRewrite;

static void cr_init(CommentRewrite *cr, StrView orig, bool block_style, RfShape shape, const RfConfig *config) {
    cr->result = (RfBuf)RF_BUF_INIT;
    cr->fence.buffer = (Str)STR_INIT;
    cr->fence.kind = 0;
    cr->is_prev_line_multi_line = false;
    cr->has_item_block = false;
    cr->fmt = rf_string_format_new(shape, config);
    RfCommentStyle st = block_style ? mk_style(RF_CS_SINGLE_BULLET, sv_make(NULL, 0))
                                    : rf_comment_style(orig, rf_config_normalize_comments(config));
    StrView op = rf_comment_style_opener(st), cl = rf_comment_style_closer(st), ls = rf_comment_style_line_start(st);
    RfOptSize mw = rf_checked_sub(shape.width, cl.len + op.len);
    cr->max_width = mw.has ? mw.v : 1;
    cr->indent_str = rf_indent_to_string_with_newline(shape.indent, config);
    rf_buf_reserve(&cr->result, orig.len * 2);
    cr->comment_line_separator = rf_concat(cr->indent_str, ls);
    cr->fmt_indent = shape.indent;
    cr->fmt.opener = SV_LIT("");
    cr->fmt.closer = SV_LIT("");
    cr->fmt.line_start = ls;
    cr->fmt.line_end = SV_LIT("");
    cr->fmt.shape = rf_shape_legacy(cr->max_width, shape.indent);
    cr->fmt.trim_end = true;
    cr->opener = op;
    cr->closer = cl;
    cr->line_start = ls;
    cr->style = st;
    rf_buf_push(&cr->result, op);
}

static StrView cr_join_block(StrView s, StrView sep) {
    Str out = STR_INIT;
    rust_format_comment_join_block(&out, s, sep);
    return rf_take_str(&out);
}

static bool cr_buffer_contains_comment(const CommentRewrite *cr) { return cr->result.len != cr->opener.len; }

static void cr_push_item_block(CommentRewrite *cr, const ItemizedBlock *ib) {
    cr->fmt.shape = rf_shape_legacy(cr->max_width, cr->fmt_indent);
    RfStringFormat item_fmt = ib_create_string_format(ib, &cr->fmt);
    rf_buf_push(&cr->result, ib->opener);
    RfOpt s = rf_rewrite_string(ib_trimmed_block_as_string(ib), &item_fmt, rf_sat_sub(cr->max_width, ib->indent));
    if (s.has) {
        rf_buf_push(&cr->result, cr_join_block(s.v, rf_concat(cr->comment_line_separator, ib->line_start)));
    } else {
        rf_buf_push(&cr->result, cr_join_block(ib_original_block_as_string(ib), cr->comment_line_separator));
    }
}

static StrView cr_finish(CommentRewrite *cr) {
    Str rendered = STR_INIT;
    rust_format_doc_fence_finish(&cr->fence, cr->comment_line_separator, &rendered);
    rf_buf_push(&cr->result, rf_take_str(&rendered));
    if (cr->has_item_block) {
        // the last few lines are part of an itemized block
        cr->fmt.shape = rf_shape_legacy(cr->max_width, cr->fmt_indent);
        // only push a comment_line_separator for ItemizedBlocks if the comment is not empty
        if (cr_buffer_contains_comment(cr)) rf_buf_push(&cr->result, cr->comment_line_separator);
        cr_push_item_block(cr, &cr->item_block);
    }
    rf_buf_push(&cr->result, cr->closer);
    if (rf_ends_with(rf_buf_view(&cr->result), cr->opener) && rf_ends_with(cr->opener, SV_LIT(" "))) {
        // Trailing space.
        pop_char(&cr->result);
    }
    return rf_buf_view(&cr->result);
}

static bool cr_handle_line(CommentRewrite *cr, StrView line, bool has_leading_whitespace, bool is_last,
                           bool multiline_original, bool is_doc_comment) {
    bool needs_new_comment_line =
        (rf_comment_style_is_block_comment(cr->style) && multiline_original) || cr_buffer_contains_comment(cr);

    if (cr->has_item_block) {
        if (ib_add_line(&cr->item_block, line)) return false;
        cr->is_prev_line_multi_line = false;
        // only push a comment_line_separator if we need to start a new comment line
        if (needs_new_comment_line) rf_buf_push(&cr->result, cr->comment_line_separator);
        cr_push_item_block(cr, &cr->item_block);
    } else if (cr->fence.kind) {
        Str rendered = STR_INIT;
        rust_format_doc_fence_line(&cr->fence, line, cr->comment_line_separator, &rendered);
        rf_buf_push(&cr->result, rf_take_str(&rendered));
        return false;
    }

    cr->has_item_block = false;
    if (!rust_format_doc_fence_start(&cr->fence, line) && rf_config_wrap_comments(cr->fmt.config)) {
        ItemizedBlock ib;
        if (ib_new(line, &ib)) {
            cr->item_block = ib;
            cr->has_item_block = true;
            return false;
        }
    }

    RustFormatDocLine decision =
        rust_format_doc_line(cr->opener, rf_buf_view(&cr->result), line, has_leading_whitespace,
                             cr->is_prev_line_multi_line, is_last, multiline_original, cr->closer.len != 0);
    switch (decision.prefix) {
    case RUST_DOC_PREFIX_SPACE: rf_buf_push_char(&cr->result, ' '); break;
    case RUST_DOC_PREFIX_COMMENT: rf_buf_push(&cr->result, cr->comment_line_separator); break;
    case RUST_DOC_PREFIX_INDENT: rf_buf_push(&cr->result, cr->indent_str); break;
    default: break;
    }
    if (decision.trim_space && rf_ends_with(rf_buf_view(&cr->result), SV_LIT(" "))) pop_char(&cr->result);
    if (decision.action == RUST_DOC_LINE_SKIP) return false;
    if (decision.action == RUST_DOC_LINE_FINISH) return true;

    bool should_wrap_comment =
        rust_format_doc_wrap_line(line, is_doc_comment, rf_config_wrap_comments(cr->fmt.config), cr->fmt.shape.width);
    if (should_wrap_comment) {
        RfOpt s = rf_rewrite_string(line, &cr->fmt, cr->max_width);
        if (s.has) {
            cr->is_prev_line_multi_line = rf_contains_char(s.v, '\n');
            rf_buf_push(&cr->result, s.v);
        } else if (cr->is_prev_line_multi_line) {
            // We failed to put the current `line` next to the previous `line`.
            // Remove the trailing space, then start rewrite on the next line.
            pop_char(&cr->result);
            rf_buf_push(&cr->result, cr->comment_line_separator);
            cr->fmt.shape = rf_shape_legacy(cr->max_width, cr->fmt_indent);
            RfOpt s2 = rf_rewrite_string(line, &cr->fmt, cr->max_width);
            if (s2.has) {
                cr->is_prev_line_multi_line = rf_contains_char(s2.v, '\n');
                rf_buf_push(&cr->result, s2.v);
            } else {
                cr->is_prev_line_multi_line = false;
                rf_buf_push(&cr->result, line);
            }
        } else {
            cr->is_prev_line_multi_line = false;
            rf_buf_push(&cr->result, line);
        }

        if (cr->is_prev_line_multi_line) {
            // 1 = " "
            size_t offset = rust_format_doc_wrap_offset(rf_buf_view(&cr->result), cr->line_start.len);
            RfShape sh = {rf_sat_sub(cr->max_width, offset), cr->fmt_indent, cr->fmt.shape.offset + offset};
            cr->fmt.shape = sh;
        } else {
            cr->fmt.shape = rf_shape_legacy(cr->max_width, cr->fmt_indent);
        }
    } else {
        if (line.len == 0 && rf_ends_with(rf_buf_view(&cr->result), SV_LIT(" ")) && !is_last) {
            // Remove space if this is an empty comment or a doc comment.
            pop_char(&cr->result);
        }
        if (cr->fence.kind && cr->is_prev_line_multi_line) rf_buf_push(&cr->result, cr->comment_line_separator);
        rf_buf_push(&cr->result, line);
        cr->fmt.shape = rf_shape_legacy(cr->max_width, cr->fmt_indent);
        cr->is_prev_line_multi_line = false;
    }
    return false;
}

typedef struct {
    CommentRewrite *rewriter;
    bool doc;
} RewriteInnerEnv;

static bool rewrite_inner_line(void *opaque, StrView line, bool leading, bool last, bool multiline) {
    RewriteInnerEnv *c = opaque;
    return cr_handle_line(c->rewriter, marker(line), leading, last, multiline, c->doc);
}

static RfResult rewrite_comment_inner(StrView orig, bool block_style, RfCommentStyle style, RfShape shape,
                                      const RfConfig *config, bool is_doc_comment) {
    CommentRewrite rewriter;
    cr_init(&rewriter, orig, block_style, shape, config);
    RewriteInnerEnv state = {&rewriter, is_doc_comment};
    bool valid = rust_format_doc_content(orig, (uint8_t)style.kind, style.custom, is_doc_comment,
                                         rf_config_normalize_comments(config), rewrite_inner_line, &state);
    if (!valid) {
        str_free(&rewriter.fence.buffer);
        rf_panic("comment.rs: byte index is not a char boundary", 0);
    }
    StrView result = cr_finish(&rewriter);
    str_free(&rewriter.fence.buffer);
    return rf_ok(result);
}

/// Given the span, rewrite the missing comment inside it if available.
RfResult rf_rewrite_missing_comment(Span span, RfShape shape, const RfCtx *ctx) {
    StrView missing_snippet = rf_ctx_snippet(ctx, span);
    StrView trimmed_snippet = rf_trim(missing_snippet);
    // check the span starts with a comment
    if (trimmed_snippet.len != 0 && rf_contains_char(trimmed_snippet, '/')) {
        return rf_rewrite_comment(trimmed_snippet, false, shape, ctx->config);
    }
    return rf_ok(SV_LIT(""));
}

RfResult rf_recover_missing_comment_in_span(Span span, RfShape shape, const RfCtx *ctx, size_t used_width) {
    RfResult mc = rf_rewrite_missing_comment(span, shape, ctx);
    if (!mc.ok) return mc;
    if (mc.v.len == 0) return rf_ok(SV_LIT(""));
    StrView indent = rf_indent_to_string_with_newline(shape.indent, ctx->config);
    Str out = STR_INIT;
    if (!rust_format_comment_recover(&out, mc.v, rf_ctx_snippet(ctx, span), indent, used_width,
                                     rf_config_max_width(ctx->config))) {
        str_free(&out);
        return rf_err_unknown();
    }
    return rf_ok(rf_take_str(&out));
}

/// Trims whitespace and aligns to indent, but otherwise does not change comments.
static StrView light_rewrite_comment(StrView orig, RfIndent offset, const RfConfig *config, bool is_doc_comment) {
    StrView indent = rf_indent_to_string_with_newline(offset, config);
    Str out = STR_INIT;
    if (!rust_format_comment_light(&out, orig, indent, is_doc_comment)) {
        str_free(&out);
        rf_panic("comment.rs: byte index is not a char boundary", 0);
    }
    return rf_take_str(&out);
}

// ===========================================================================
// CharClasses

_Static_assert((int)RF_FCCK_NORMAL == RUST_COMMENT_NORMAL, "fcck");
_Static_assert((int)RF_FCCK_START_COMMENT == RUST_COMMENT_START, "fcck");
_Static_assert((int)RF_FCCK_IN_COMMENT == RUST_COMMENT_BODY, "fcck");
_Static_assert((int)RF_FCCK_END_COMMENT == RUST_COMMENT_END, "fcck");
_Static_assert((int)RF_FCCK_IN_STRING_COMMENTED == RUST_COMMENT_STRING, "fcck");
_Static_assert((int)RF_FCCK_IN_STRING == RUST_CODE_STRING, "fcck");

static bool scan_found(uint8_t status) {
    switch (status) {
    case RUST_SCAN_BAD_DEPTH: rf_panic("comment.rs: CharClasses BlockComment(0)", 0);
    case RUST_SCAN_BAD_OPEN: rf_panic("comment.rs: CharClasses BlockCommentOpening", 0);
    case RUST_SCAN_BAD_CLOSE: rf_panic("comment.rs: CharClasses BlockCommentClosing", 0);
    case RUST_SCAN_BAD_BOUNDARY: rf_panic("comment.rs: byte index is not a char boundary", 0);
    case RUST_SCAN_BAD_SLICE: rf_panic("comment.rs: UngroupedCommentCodeSlices", 0);
    case RUST_SCAN_BAD_HEADER: rf_panic("comment.rs: remove_comment_header slice", 0);
    case RUST_SCAN_NOT_COMMENT: rf_panic("comment.rs: string is not a comment", 0);
    default: return status == RUST_SCAN_CHAR;
    }
}

bool rf_fcck_is_comment(RfFullCodeCharKind k) { return rust_format_class_is_comment((uint8_t)k); }

bool rf_fcck_inside_comment(RfFullCodeCharKind k) {
    switch (k) {
    case RF_FCCK_IN_COMMENT:
    case RF_FCCK_START_STRING_COMMENTED:
    case RF_FCCK_IN_STRING_COMMENTED:
    case RF_FCCK_END_STRING_COMMENTED: return true;
    default: return false;
    }
}

bool rf_fcck_is_string(RfFullCodeCharKind k) { return k == RF_FCCK_IN_STRING || k == RF_FCCK_START_STRING; }

bool rf_fcck_is_commented_string(RfFullCodeCharKind k) {
    return k == RF_FCCK_IN_STRING_COMMENTED || k == RF_FCCK_START_STRING_COMMENTED;
}

RfCodeCharKind rf_fcck_to_codecharkind(RfFullCodeCharKind k) {
    return rf_fcck_is_comment(k) ? RF_CCK_COMMENT : RF_CCK_NORMAL;
}

RfClassifiedCharVec rf_char_classes(StrView s) {
    RfClassifiedCharVec out = {NULL, 0, 0};
    RustFormatCommentScan scan = {s, 0, 0, 0, 0};
    for (;;) {
        RustFormatScannedChar ch;
        if (!scan_found(rust_format_comment_next(&scan, &ch))) break;
        RfClassifiedChar c = {(RfFullCodeCharKind)ch.kind, ch.pos, ch.codepoint, ch.len};
        rf_push(&out, c);
    }
    return out;
}

RfOptSize rf_find_uncommented(StrView s, StrView pat) {
    size_t offset;
    if (!scan_found(rust_format_find_uncommented(s, pat, false, &offset))) return rf_none_size();
    return rf_some_size(offset);
}

RfOptSize rf_find_last_uncommented(StrView s, StrView pat) {
    size_t offset;
    if (!scan_found(rust_format_find_uncommented(s, pat, true, &offset))) return rf_none_size();
    return rf_some_size(offset);
}

RfOptSize rf_find_comment_end(StrView s) {
    size_t offset;
    if (!scan_found(rust_format_find_comment_end(s, &offset))) return rf_none_size();
    return rf_some_size(offset);
}

bool rf_contains_comment(StrView text) { return scan_found(rust_format_contains_comment(text)); }

RfLineClassVec rf_line_classes(StrView s) {
    RfLineClassVec out = {NULL, 0, 0};
    RustFormatCommentScan scan = {s, 0, 0, 0, 0};
    StrView line;
    uint8_t kind;
    while (scan_found(rust_format_comment_line(&scan, &line, &kind))) {
        RfLineClass lc = {(RfFullCodeCharKind)kind, marker(line)};
        rf_push(&out, lc);
    }
    return out;
}

static void push_comment_slice(void *data, bool comment, size_t offset, StrView text) {
    RfCodeSlice slice = {comment ? RF_CCK_COMMENT : RF_CCK_NORMAL, offset, text};
    rf_push((RfCodeSliceVec *)data, slice);
}

static RfCodeSliceVec collect_comment_slices(StrView source, bool grouped) {
    RfCodeSliceVec out = {NULL, 0, 0};
    scan_found(rust_format_comment_slices(source, grouped, push_comment_slice, &out));
    return out;
}

RfCodeSliceVec rf_ungrouped_comment_code_slices(StrView s) { return collect_comment_slices(s, false); }

RfCodeSliceVec rf_comment_code_slices(StrView s) { return collect_comment_slices(s, true); }

// ---------------------------------------------------------------------------
// recover_comment_removed / changed_comment_content / CommentReducer

static bool changed_comment_content(StrView original, StrView rewritten) {
    bool changed;
    scan_found(rust_format_comment_content_changed(original, rewritten, &changed));
    return changed;
}

StrView rf_recover_comment_removed(StrView new_, Span span, const RfCtx *ctx) {
    StrView snippet = rf_ctx_snippet(ctx, span);
    if (!sv_eq(snippet, new_) && changed_comment_content(snippet, new_)) {
        // We missed some comments. Warn and keep the original text.
        if (rf_config_error_on_unformatted(ctx->config)) ctx->state->has_unformatted_code = true;  // LostComment
        return snippet;
    }
    return new_;
}

bool rf_filtered_str_fits(StrView source, size_t max_width, RfShape shape) {
    bool fits;
    scan_found(rust_format_filtered_fits(source, shape.width, max_width, rf_shape_used_width(shape) + shape.width,
                                         &fits));
    return fits;
}

// ===========================================================================
// string.rs

RfOpt rf_rewrite_string(StrView orig, const RfStringFormat *fmt, size_t newline_max_chars) {
    StrView indent = rf_indent_to_string(fmt->shape.indent, fmt->config);
    RustFormatStringLayout layout = {fmt->opener,
                                     fmt->closer,
                                     fmt->line_start,
                                     fmt->line_end,
                                     indent,
                                     fmt->shape.width,
                                     rf_config_max_width(fmt->config),
                                     newline_max_chars,
                                     fmt->trim_end};
    Str out = STR_INIT;
    bool ok = rust_format_wrap_string(&out, orig, layout);
    StrView rewritten = rf_take_str(&out);
    if (!ok) return rf_none();
    return rf_wrap_str(rewritten, rf_config_max_width(fmt->config), fmt->shape);
}
