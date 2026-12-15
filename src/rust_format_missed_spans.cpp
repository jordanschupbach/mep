// rust_format_missed_spans.cpp -- rustfmt's missed_spans.rs: the source
// between formatted AST nodes (comments, blank lines, unformattable code).
// Ported from rustfmt (rust-lang/rust 1.97.1 src/tools/rustfmt, MIT OR Apache-2.0).
// See rust_format_internal.h for the conventions.
//
// Default config: file_lines is "all" (every within_file_lines_range check is
// true, out_of_file_lines_range! is false) and emit_mode is not Coverage
// (transform_missing_snippet is the identity).
#include "rust_format_internal.h"
#include "rust_format_text.h"

namespace rustfmt {

namespace {

StrView view(std::string_view s) { return sv_make(s.data(), s.size()); }

std::string_view cpp_view(StrView text) {
    return std::string_view(text.ptr ? text.ptr : "", text.len);
}

const RustFormatMissingOps missing_ops{
    [](void* opaque, StrView text) { static_cast<FmtVisitor*>(opaque)->push_str(cpp_view(text)); },
    [](void* opaque, bool newline) {
        auto& v = *static_cast<FmtVisitor*>(opaque);
        v.push_str(newline ? v.block_indent.to_string_with_newline(*v.config) : v.block_indent.to_string(*v.config));
    },
    [](void* opaque) { return static_cast<FmtVisitor*>(opaque)->buffer.empty(); },
    [](void* opaque, size_t requested) {
        auto& v = *static_cast<FmtVisitor*>(opaque);
        size_t count = rust_format_vertical_spacing(view(v.buffer), requested,
                                                   v.config->blank_lines_lower_bound(),
                                                   v.config->blank_lines_upper_bound());
        v.push_str(std::string(count, '\n'));
    },
    [](void* opaque, StrView text, bool block_indent) {
        auto& v = *static_cast<FmtVisitor*>(opaque);
        Indent indent = block_indent ? v.block_indent : Indent::from_width(*v.config, last_line_width(v.buffer));
        size_t width = std::min(v.config->comment_width(), v.config->max_width() - v.block_indent.width());
        RewriteResult result = rewrite_comment(cpp_view(text), false, Shape::legacy(width, indent), *v.config);
        v.push_str(result ? std::string_view(*result) : cpp_view(text));
    },
    [](void*, StrView text) { return is_last_comment_block(cpp_view(text)); },
};

void write_snippet_inner(FmtVisitor& v, std::string_view big_snippet, std::string_view snippet, size_t big_diff,
                         RustFormatSnippetMode mode) {
    std::vector<RustFormatMissingSlice> slices;
    for (const auto& [kind, offset, text] : comment_code_slices(snippet))
        slices.push_back({offset, view(text), kind == CodeCharKind::Comment});
    size_t invalid;
    if (!rust_format_missing_slices(view(snippet), view(big_snippet), big_diff, slices.data(), slices.size(), mode,
                                    v.config->style_edition() >= StyleEdition::E2024, &missing_ops, &v, &invalid))
        panic("slice index starts after its end", static_cast<uint32_t>(invalid));
}

void write_snippet(FmtVisitor& v, Span span, RustFormatSnippetMode how) {
    // Get a snippet from the file start to the span's hi without allocating.
    // We need it to determine what precedes the current comment. If the comment
    // follows code on the same line, we won't touch it.
    uint32_t big_span_lo = v.snippet_provider->start_pos();
    std::string_view big_snippet = v.snippet_provider->entire_snippet();
    size_t big_diff = span.lo - big_span_lo;

    std::string_view snippet = v.snippet(span);

    write_snippet_inner(v, big_snippet, snippet, big_diff, how);
}

void format_missing_inner(FmtVisitor& v, uint32_t end, RustFormatSnippetMode how) {
    uint32_t start = v.last_pos;

    if (start == end) {
        // Do nothing if this is the beginning of the file.
        if (!v.buffer.empty()) rust_format_missing_tail(view(""), view(""), how, &missing_ops, &v);
        return;
    }

    if (!(start < end)) panic("Request to format inverted span", start);

    v.last_pos = end;
    Span span = mk_sp(start, end);
    std::string_view snippet = v.snippet(span);

    // Do nothing for spaces in the beginning of the file
    if (start == 0 && end == snippet.size() && trim(snippet).empty()) return;

    if (trim(snippet).empty()) {
        // Keep vertical spaces within range.
        missing_ops.vertical_spaces(&v, count_newlines(snippet));
        rust_format_missing_tail(view(""), view(snippet), how, &missing_ops, &v);
    } else {
        write_snippet(v, span, how);
    }
}

void format_missing_indent(FmtVisitor& v, uint32_t end, bool should_indent) {
    format_missing_inner(v, end, should_indent ? RUST_SNIPPET_INDENT : RUST_SNIPPET_NO_INDENT);
}

}  // namespace

void FmtVisitor::format_missing(uint32_t end) {
    // HACK(topecongiro): we use `format_missing()` to extract a missing comment between
    // a macro (or similar) and a trailing semicolon. Here we just try to avoid calling
    // `format_missing_inner` in the common case where there is no such comment.
    // This is a hack, ideally we should fix a possible bug in `format_missing_inner`
    // or refactor `visit_mac` and `rewrite_macro`, but this should suffice to fix the
    // issue (#2727).
    std::string_view missing_snippet = snippet(mk_sp(last_pos, end));
    if (trim(missing_snippet) == ";") {
        push_str(";");
        last_pos = end;
        return;
    }
    format_missing_inner(*this, end, RUST_SNIPPET_PLAIN);
}

void FmtVisitor::format_missing_with_indent(uint32_t end) { format_missing_indent(*this, end, true); }

void FmtVisitor::format_missing_no_indent(uint32_t end) { format_missing_indent(*this, end, false); }

}  // namespace rustfmt
