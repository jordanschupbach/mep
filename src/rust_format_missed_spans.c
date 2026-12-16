// rust_format_missed_spans.c -- rustfmt's missed_spans.rs: the source
// between formatted AST nodes (comments, blank lines, unformattable code).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// Default config: file_lines is "all" (every within_file_lines_range check is
// true, out_of_file_lines_range! is false) and emit_mode is not Coverage
// (transform_missing_snippet is the identity).
#include "rust_format_internal.h"
#include "rust_format_text.h"

static StrView present(StrView s) { return s.ptr ? s : sv_make("", s.len); }

static void missing_emit(void *opaque, StrView text) { rf_visitor_push_str(opaque, present(text)); }

static void missing_indent(void *opaque, bool newline) {
    RfVisitor *v = opaque;
    rf_visitor_push_str(v, newline ? rf_indent_to_string_with_newline(v->block_indent, v->config)
                                   : rf_indent_to_string(v->block_indent, v->config));
}

static bool missing_output_empty(void *opaque) {
    RfVisitor *v = opaque;
    return v->buffer.len == 0;
}

static void missing_vertical_spaces(void *opaque, size_t requested) {
    RfVisitor *v = opaque;
    size_t count = rust_format_vertical_spacing(rf_buf_view(&v->buffer), requested,
                                                rf_config_blank_lines_lower_bound(v->config),
                                                rf_config_blank_lines_upper_bound(v->config));
    rf_visitor_push_str(v, rf_repeat(SV_LIT("\n"), count));
}

static void missing_rewrite_comment(void *opaque, StrView text, bool block_indent) {
    RfVisitor *v = opaque;
    StrView original = present(text);
    RfIndent indent = block_indent ? v->block_indent
                                   : rf_indent_from_width(v->config, rf_last_line_width(rf_buf_view(&v->buffer)));
    size_t comment_width = rf_config_comment_width(v->config);
    size_t room = rf_config_max_width(v->config) - rf_indent_width(v->block_indent);
    size_t width = comment_width < room ? comment_width : room;
    RfResult result = rf_rewrite_comment(original, false, rf_shape_legacy(width, indent), v->config);
    rf_visitor_push_str(v, result.ok ? result.v : original);
}

static bool missing_last_comment_is_block(void *opaque, StrView text) {
    (void)opaque;
    return rf_is_last_comment_block(present(text));
}

static const RustFormatMissingOps MISSING_OPS = {
    missing_emit,
    missing_indent,
    missing_output_empty,
    missing_vertical_spaces,
    missing_rewrite_comment,
    missing_last_comment_is_block,
};

typedef ARRAY(RustFormatMissingSlice) MissingSliceVec;

static void write_snippet_inner(RfVisitor *v, StrView big_snippet, StrView snippet, size_t big_diff,
                                RustFormatSnippetMode mode) {
    MissingSliceVec slices = {NULL, 0, 0};
    RfCodeSliceVec code = rf_comment_code_slices(snippet);
    for (size_t i = 0; i < code.len; i++) {
        RustFormatMissingSlice slice = {code.items[i].start, code.items[i].text, code.items[i].kind == RF_CCK_COMMENT};
        rf_push(&slices, slice);
    }
    size_t invalid = 0;
    if (!rust_format_missing_slices(snippet, big_snippet, big_diff, slices.items, slices.len, mode,
                                    rf_config_style_edition(v->config) >= RF_STYLE_2024, &MISSING_OPS, v, &invalid))
        rf_panic("slice index starts after its end", (uint32_t)invalid);
}

static void write_snippet(RfVisitor *v, Span span, RustFormatSnippetMode how) {
    // Get a snippet from the file start to the span's hi without allocating.
    // We need it to determine what precedes the current comment. If the comment
    // follows code on the same line, we won't touch it.
    uint32_t big_span_lo = rf_sp_start_pos(v->snippet_provider);
    StrView big_snippet = rf_sp_entire_snippet(v->snippet_provider);
    size_t big_diff = span.lo - big_span_lo;

    StrView snippet = rf_visitor_snippet(v, span);

    write_snippet_inner(v, big_snippet, snippet, big_diff, how);
}

static void format_missing_inner(RfVisitor *v, uint32_t end, RustFormatSnippetMode how) {
    uint32_t start = v->last_pos;

    if (start == end) {
        // Do nothing if this is the beginning of the file.
        if (v->buffer.len != 0) rust_format_missing_tail(SV_LIT(""), SV_LIT(""), how, &MISSING_OPS, v);
        return;
    }

    if (!(start < end)) rf_panic("Request to format inverted span", start);

    v->last_pos = end;
    Span span = rf_mk_sp(start, end);
    StrView snippet = rf_visitor_snippet(v, span);

    // Do nothing for spaces in the beginning of the file
    if (start == 0 && end == snippet.len && rf_trim(snippet).len == 0) return;

    if (rf_trim(snippet).len == 0) {
        // Keep vertical spaces within range.
        missing_vertical_spaces(v, rf_count_newlines(snippet));
        rust_format_missing_tail(SV_LIT(""), present(snippet), how, &MISSING_OPS, v);
    } else {
        write_snippet(v, span, how);
    }
}

static void format_missing_indent(RfVisitor *v, uint32_t end, bool should_indent) {
    format_missing_inner(v, end, should_indent ? RUST_SNIPPET_INDENT : RUST_SNIPPET_NO_INDENT);
}

void rf_visitor_format_missing(RfVisitor *v, uint32_t end) {
    // HACK(topecongiro): we use `format_missing()` to extract a missing comment between
    // a macro (or similar) and a trailing semicolon. Here we just try to avoid calling
    // `format_missing_inner` in the common case where there is no such comment.
    // This is a hack, ideally we should fix a possible bug in `format_missing_inner`
    // or refactor `visit_mac` and `rewrite_macro`, but this should suffice to fix the
    // issue (#2727).
    StrView missing_snippet = rf_visitor_snippet(v, rf_mk_sp(v->last_pos, end));
    if (sv_eq(rf_trim(missing_snippet), SV_LIT(";"))) {
        rf_visitor_push_str(v, SV_LIT(";"));
        v->last_pos = end;
        return;
    }
    format_missing_inner(v, end, RUST_SNIPPET_PLAIN);
}

void rf_visitor_format_missing_with_indent(RfVisitor *v, uint32_t end) { format_missing_indent(v, end, true); }

void rf_visitor_format_missing_no_indent(RfVisitor *v, uint32_t end) { format_missing_indent(v, end, false); }
