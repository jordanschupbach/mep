#include "rust_format_comment_layout.h"

#include "rust_format_text.h"
#include "rust_lex_text.h"

static bool multiline(StrView text) { return sv_find_char(text, '\n', 0) != SV_NPOS; }

static bool comment_starts_inline(StrView source) {
    size_t slash = sv_find_char(source, '/', 0);
    return !multiline(slash == SV_NPOS ? source : sv_make(source.ptr, slash));
}

void rust_format_comment_bridge(Str* out, StrView left, StrView right, StrView comment, StrView original,
                                StrView indent, size_t width, bool extend) {
    str_append(out, left);
    size_t left_width = rust_format_last_line_width(left);
    size_t joined_width = left_width + rust_format_first_line_width(right);
    if (!comment.len) {
        StrView last = rust_format_last_line(left);
        last = rust_format_trim_end(rust_format_trim_start(last));
        bool space = left.len && right.len && rust_format_display_width(last);
        if (extend && joined_width + space <= width) {
            if (space) str_push(out, ' ');
        } else if (left.len) {
            str_append(out, indent);
        }
        str_append(out, right);
        return;
    }

    bool inline_comment = comment_starts_inline(original);
    size_t separator_width = 0;
    if (left.len) {
        if (inline_comment && left_width + rust_format_first_line_width(comment) + 1 <= width) {
            str_push(out, ' ');
            separator_width = 1;
        } else {
            str_append(out, indent);
            separator_width = indent.len;
        }
    }
    str_append(out, comment);

    if (right.len) {
        bool fit = inline_comment && !multiline(left) && !multiline(right) && !multiline(comment) &&
                   !sv_starts_with(comment, SV_LIT("//")) &&
                   joined_width + comment.len + separator_width + 1 <= width;
        if (fit) str_push(out, ' ');
        else str_append(out, indent);
        str_append(out, right);
    }
}

bool rust_format_comment_recover(Str* out, StrView comment, StrView original, StrView indent,
                                 size_t used_width, size_t max_width) {
    if (!comment.len) return true;
    if (sv_find_char(original, '/', 0) == SV_NPOS) return false;
    if (!comment_starts_inline(original) || comment.len + used_width + 1 > max_width)
        str_append(out, indent);
    else
        str_push(out, ' ');
    str_append(out, comment);
    return true;
}

bool rust_format_comment_light(Str* out, StrView original, StrView indent, bool doc) {
    StrView line;
    bool first = true;
    while (rust_format_next_line(&original, &line)) {
        StrView trimmed = rust_format_trim_start(line);
        size_t prefix = line.len - trimmed.len;
        if (prefix && sv_starts_with(trimmed, SV_LIT("*"))) {
            if (((unsigned char)line.ptr[prefix - 1] & 0xc0) == 0x80) return false;
            trimmed = sv_tail(line, prefix - 1);
        }
        if (!first) str_append(out, indent);
        first = false;
        if (!doc || !sv_ends_with(trimmed, SV_LIT("  "))) trimmed = rust_format_trim_end(trimmed);
        str_append(out, trimmed);
    }
    return true;
}

bool rust_format_comment_alphanumeric(uint32_t c) {
    if (c < 0x80) return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (c == 0xb7 || c == 0x203f || c == 0x2040 || c == 0x2054 || c == 0xfe33 || c == 0xfe34 ||
        (c >= 0xfe4d && c <= 0xfe4f) || c == 0xff3f || c == 0x387 || (c >= 0x300 && c <= 0x36f))
        return false;
    return rust_lex_is_id_continue(c);
}

uint8_t rust_format_comment_style(StrView original, bool normalize, StrView* custom) {
    *custom = sv_make(NULL, 0);
    bool outer_line = sv_starts_with(original, SV_LIT("///")) && !sv_starts_with(original, SV_LIT("////"));
    bool outer_block = sv_starts_with(original, SV_LIT("/**")) && !sv_starts_with(original, SV_LIT("/**/"));
    bool inner_block = sv_starts_with(original, SV_LIT("/*!"));
    if (!normalize && outer_block) return RUST_STYLE_OUTER_BLOCK_DOC;
    if (!normalize && inner_block) return RUST_STYLE_INNER_BLOCK_DOC;
    if (!normalize && sv_starts_with(original, SV_LIT("/*"))) return RUST_STYLE_BLOCK;
    if (outer_line || outer_block) return RUST_STYLE_OUTER_DOC;
    if (inner_block || sv_starts_with(original, SV_LIT("//!"))) return RUST_STYLE_INNER_DOC;
    if (original.len > 2 && sv_starts_with(original, SV_LIT("//"))) {
        size_t len;
        uint32_t c = rust_lex_decode_utf8(original.ptr, original.len, 2, &len);
        if (!rust_format_comment_alphanumeric(c) && !rust_format_unicode_whitespace(c)) {
            StrView line;
            rust_format_next_line(&original, &line);
            size_t space = sv_find_char(line, ' ', 0);
            *custom = space == SV_NPOS ? line : sv_make(line.ptr, space + 1);
            return RUST_STYLE_CUSTOM;
        }
    }
    return RUST_STYLE_LINE;
}

RustFormatCommentStyle rust_format_comment_style_parts(uint8_t kind, StrView custom) {
    static const char* const markers[] = {"// ", "/// ", "//! ", "/* ", "/** ", "/*! "};
    if (kind == RUST_STYLE_CUSTOM) {
        return (RustFormatCommentStyle){custom, sv_make(NULL, 0), custom, true, false, false};
    }
    if (kind >= sizeof(markers) / sizeof(markers[0])) return (RustFormatCommentStyle){0};
    StrView opener = sv_from_cstr(markers[kind]);
    bool block = kind >= RUST_STYLE_BLOCK;
    bool doc = kind == RUST_STYLE_OUTER_DOC || kind == RUST_STYLE_INNER_DOC;
    return (RustFormatCommentStyle){opener, block ? SV_LIT(" */") : sv_make(NULL, 0),
                                    block ? SV_LIT(" * ") : opener, !block, block, doc};
}

static bool comment_boundary(StrView text, size_t offset) {
    return offset <= text.len &&
           (offset == text.len || ((unsigned char)text.ptr[offset] & 0xc0) != 0x80);
}

static bool comment_group(StrView text, uint8_t style, StrView custom, size_t* consumed, bool* bare) {
    RustFormatCommentStyle parts = rust_format_comment_style_parts(style, custom);
    StrView remaining = text;
    StrView line;
    *bare = false;
    *consumed = 0;
    if (parts.line) {
        StrView marker = style == RUST_STYLE_CUSTOM ? rust_format_trim_end(custom)
                                                   : rust_format_trim_start(parts.continuation);
        while (rust_format_next_line(&remaining, &line)) {
            line = rust_format_trim_start(line);
            if (!line.len) {
                *bare = true;
                break;
            }
            if (!sv_starts_with(line, marker)) {
                StrView other;
                if (rust_format_comment_style(line, false, &other) != style ||
                    (style == RUST_STYLE_CUSTOM && !sv_eq(custom, other))) break;
            }
            *consumed = text.len - remaining.len;
        }
        return true;
    }

    StrView closer = rust_format_trim_start(parts.closer);
    size_t closers = 0;
    size_t offset = 0;
    size_t found;
    while ((found = sv_find(text, closer, offset)) != SV_NPOS) {
        ++closers;
        offset = found + closer.len;
    }
    bool first = true;
    while (rust_format_next_line(&remaining, &line)) {
        *consumed = text.len - remaining.len;
        line = rust_format_trim_start(line);
        if (!sv_starts_with(line, SV_LIT("*")) && !sv_starts_with(line, SV_LIT("//")) &&
            !sv_starts_with(line, SV_LIT("/*"))) *bare = true;
        if (first) {
            size_t opener = rust_format_trim_end(parts.opener).len;
            if (!comment_boundary(line, opener)) return false;
            line = sv_tail(line, opener);
            first = false;
        }
        if (sv_ends_with(line, closer) && --closers == 0) break;
    }
    return true;
}

uint8_t rust_format_render_comment(Str* out, StrView original, StrView indent, bool normalize, bool wrap,
                                   bool format_code, bool doc, RustFormatCommentRender render, void* context) {
    for (;;) {
        StrView custom;
        uint8_t style = rust_format_comment_style(original, false, &custom);
        RustFormatCommentStyle parts = rust_format_comment_style_parts(style, custom);
        size_t consumed;
        bool bare;
        if (!comment_group(original, style, custom, &consumed, &bare)) return RUST_COMMENT_LAYOUT_BOUNDARY;

        uint8_t mode = RUST_COMMENT_RENDER_FULL;
        if (!normalize && bare && parts.block) mode = RUST_COMMENT_RENDER_PRESERVE;
        else if (!normalize && !wrap && !(doc && format_code)) mode = RUST_COMMENT_RENDER_LIGHT;
        StrView group = sv_make(original.ptr, consumed);
        if (!render(context, group, style, custom, doc || (mode == RUST_COMMENT_RENDER_FULL && parts.doc), mode, out))
            return RUST_COMMENT_LAYOUT_FAILED;
        if (consumed == original.len) return RUST_COMMENT_LAYOUT_OK;

        str_push(out, '\n');
        if (bare && parts.line) str_push(out, '\n');
        str_append(out, indent);
        StrView rest = rust_format_trim_start(sv_tail(original, consumed));
        if (rest.len == original.len) return RUST_COMMENT_LAYOUT_FAILED;
        original = rest;
    }
}

bool rust_format_doc_rust_fence(StrView attributes) {
    static const char* const rust_tags[] = {"rust", "should_panic", "no_run", "edition2015", "edition2018",
                                           "edition2021"};
    for (;;) {
        size_t comma = sv_find_char(attributes, ',', 0);
        StrView tag = comma == SV_NPOS ? attributes : sv_make(attributes.ptr, comma);
        tag = rust_format_trim_end(rust_format_trim_start(tag));
        if (tag.len) {
            bool known = false;
            for (size_t i = 0; i < sizeof(rust_tags) / sizeof(rust_tags[0]); ++i) {
                if (sv_eq_cstr(tag, rust_tags[i])) { known = true; break; }
            }
            if (!known) return false;
        }
        if (comma == SV_NPOS) return true;
        attributes = sv_tail(attributes, comma + 1);
    }
}

size_t rust_format_doc_list_marker(StrView line) {
    if (line.len >= 2 && line.ptr[1] == ' ' &&
        (line.ptr[0] == '*' || line.ptr[0] == '-' || line.ptr[0] == '>' || line.ptr[0] == '+')) return 2;
    const StrView suffix[] = {SV_LIT(". "), SV_LIT(") ")};
    for (size_t i = 0; i < sizeof(suffix) / sizeof(suffix[0]); ++i) {
        size_t width = sv_find(line, suffix[i], 0);
        if (width != 1 && width != 2) continue;
        bool digits = true;
        for (size_t j = 0; j < width; ++j) digits &= line.ptr[j] >= '0' && line.ptr[j] <= '9';
        if (digits) return width + 2;
    }
    return 0;
}

size_t rust_format_doc_quote_depth(StrView line) {
    size_t depth = 0;
    for (size_t i = 0; i < line.len;) {
        size_t len;
        uint32_t c = rust_lex_decode_utf8(line.ptr, line.len, i, &len);
        if (rust_format_comment_alphanumeric(c)) break;
        if (c == '>') ++depth;
        i += len;
    }
    return depth;
}

bool rust_format_doc_has_url(StrView text) {
    if (sv_find(text, SV_LIT("https://"), 0) != SV_NPOS || sv_find(text, SV_LIT("http://"), 0) != SV_NPOS ||
        sv_find(text, SV_LIT("ftp://"), 0) != SV_NPOS || sv_find(text, SV_LIT("file://"), 0) != SV_NPOS) return true;
    if (!sv_starts_with(text, SV_LIT("["))) return false;
    StrView line = rust_format_first_line(text);
    for (size_t i = 2; i < line.len; ++i) {
        if (line.ptr[i] != ']') continue;
        StrView after = sv_tail(line, i + 1);
        if (sv_starts_with(after, SV_LIT(":"))) return true;
        if (after.len) {
            size_t len;
            uint32_t c = rust_lex_decode_utf8(after.ptr, after.len, 0, &len);
            if (rust_format_unicode_whitespace(c) && sv_starts_with(sv_tail(after, len), SV_LIT(":"))) return true;
        } else if (line.len < text.len && sv_starts_with(sv_tail(text, line.len + 1), SV_LIT(":"))) {
            return true;
        }
    }
    return false;
}

bool rust_format_doc_table_row(StrView line) {
    line = rust_format_trim_start(line);
    return sv_starts_with(line, SV_LIT("|")) && sv_rfind_char(line, '|') > 0;
}

void rust_format_doc_hide_line(Str* out, StrView line) {
    StrView trimmed = rust_format_trim_end(rust_format_trim_start(line));
    if (sv_eq_cstr(trimmed, "#") || sv_starts_with(trimmed, SV_LIT("# "))) str_append_cstr(out, "//#### ");
    str_append(out, line);
}

void rust_format_doc_restore_lines(Str* out, StrView text) {
    StrView line;
    bool first = true;
    while (rust_format_next_line(&text, &line)) {
        StrView left = rust_format_trim_start(line);
        if (sv_starts_with(left, SV_LIT("//#### "))) {
            do {
                left = sv_tail(left, sizeof("//#### ") - 1);
            } while (sv_starts_with(left, SV_LIT("//#### ")));
            line = left;
        }
        if (!first) str_push(out, '\n');
        first = false;
        str_append(out, line);
    }
}

void rust_format_comment_join_block(Str* out, StrView text, StrView separator) {
    StrView line;
    bool first = true;
    while (rust_format_next_line(&text, &line)) {
        if (!first) str_append(out, line.len ? separator : rust_format_trim_end(separator));
        first = false;
        str_append(out, line);
    }
}

RustFormatDocLine rust_format_doc_line(StrView opener, StrView result, StrView line, bool leading_space,
                                     bool previous_multiline, bool last, bool multiline_original, bool has_closer) {
    RustFormatDocLine decision = {RUST_DOC_LINE_CONTINUE, RUST_DOC_PREFIX_NONE, false};
    if (sv_eq(result, opener)) {
        bool force_space = !multiline_original && sv_eq_cstr(opener, "/* ");
        decision.trim_space = !leading_space && !force_space;
        if (!line.len) decision.action = RUST_DOC_LINE_SKIP;
    } else if (previous_multiline && line.len) {
        decision.prefix = RUST_DOC_PREFIX_SPACE;
    } else if (last && !line.len) {
        decision.action = RUST_DOC_LINE_FINISH;
        if (has_closer) decision.prefix = RUST_DOC_PREFIX_INDENT;
    } else {
        decision.prefix = RUST_DOC_PREFIX_COMMENT;
        decision.trim_space = !leading_space;
    }
    return decision;
}

bool rust_format_doc_wrap_line(StrView line, bool doc, bool wrap, size_t width) {
    return wrap && !(doc && sv_starts_with(line, SV_LIT("#"))) &&
           rust_format_display_width(line) > width && !rust_format_doc_has_url(line) &&
           !rust_format_doc_table_row(line);
}

size_t rust_format_doc_wrap_offset(StrView result, size_t marker_width) {
    return 1 + rust_format_last_line_width(result) - marker_width;
}

static void flush_fence(RustFormatDocFence* fence, StrView separator, Str* out, bool closing) {
    Str restored = STR_INIT;
    rust_format_doc_restore_lines(&restored, str_view(&fence->buffer));
    if (!closing || restored.len) {
        str_append(out, separator);
        rust_format_comment_join_block(out, str_view(&restored), separator);
    }
    str_free(&restored);
    str_clear(&fence->buffer);
}

bool rust_format_doc_fence_start(RustFormatDocFence* fence, StrView line) {
    if (!sv_starts_with(line, SV_LIT("```"))) return false;
    fence->kind = rust_format_doc_rust_fence(sv_tail(line, 3)) ? 1 : 2;
    return true;
}

void rust_format_doc_fence_line(RustFormatDocFence* fence, StrView line, StrView separator, Str* out) {
    if (sv_starts_with(line, SV_LIT("```"))) {
        flush_fence(fence, separator, out, true);
        str_append(out, separator);
        str_append(out, line);
        fence->kind = 0;
    } else {
        rust_format_doc_hide_line(&fence->buffer, line);
        str_push(&fence->buffer, '\n');
    }
}

void rust_format_doc_fence_finish(RustFormatDocFence* fence, StrView separator, Str* out) {
    if (fence->buffer.len) flush_fence(fence, separator, out, false);
}

static bool peel_comment_markup(StrView* line, uint8_t style, StrView custom, bool* space) {
    StrView text = *line;
    size_t prefix = 0;
    if (sv_starts_with(text, SV_LIT("//! ")) || sv_starts_with(text, SV_LIT("/// ")) ||
        sv_starts_with(text, SV_LIT("/*! ")) || sv_starts_with(text, SV_LIT("/** "))) {
        prefix = 4;
        *space = true;
    } else if (style == RUST_STYLE_CUSTOM) {
        *space = sv_starts_with(text, custom);
        prefix = *space ? custom.len : rust_format_trim_end(custom).len;
        if (!comment_boundary(text, prefix)) return false;
    } else if (sv_starts_with(text, SV_LIT("/* ")) || sv_starts_with(text, SV_LIT("// ")) ||
               sv_starts_with(text, SV_LIT("//!")) || sv_starts_with(text, SV_LIT("///")) ||
               sv_starts_with(text, SV_LIT("** ")) || sv_starts_with(text, SV_LIT("/*!")) ||
               (sv_starts_with(text, SV_LIT("/**")) && !sv_starts_with(text, SV_LIT("/**/")))) {
        prefix = 3;
        *space = text.ptr[2] == ' ';
    } else if (sv_starts_with(text, SV_LIT("/*")) || sv_starts_with(text, SV_LIT("* ")) ||
               sv_starts_with(text, SV_LIT("//")) || sv_starts_with(text, SV_LIT("**"))) {
        prefix = 2;
        *space = text.ptr[1] == ' ';
    } else if (sv_starts_with(text, SV_LIT("*"))) {
        prefix = 1;
        *space = false;
    } else {
        *space = sv_starts_with(text, SV_LIT(" "));
    }
    if (prefix) *line = sv_tail(text, prefix);
    return true;
}

static size_t count_lines(StrView text) {
    RustFormatNewlines counts = rust_format_count_lf_crlf(text);
    return counts.lf + counts.crlf;
}

bool rust_format_doc_content(StrView original, uint8_t style, StrView custom, bool doc, bool normalize,
                             RustFormatDocContentLine emit, void* context) {
    size_t tail_line = count_lines(rust_format_trim_end(original));
    size_t original_lines = count_lines(original);
    bool single_block = !tail_line && sv_starts_with(original, SV_LIT("/*"));
    StrView line;
    size_t index = 0;
    while (rust_format_next_line(&original, &line)) {
        line = rust_format_trim_start(line);
        if (!doc || !sv_ends_with(line, SV_LIT("  "))) line = rust_format_trim_end(line);
        if (index == tail_line && sv_ends_with(line, SV_LIT("*/")) && !sv_starts_with(line, SV_LIT("//")))
            line = rust_format_trim_end(sv_make(line.ptr, line.len - 2));
        bool space;
        if (!peel_comment_markup(&line, style, custom, &space)) return false;
        if (single_block) line = rust_format_trim_start(line);
        if (emit(context, line, normalize || space, index == original_lines, original_lines != 0)) break;
        ++index;
    }
    return true;
}
