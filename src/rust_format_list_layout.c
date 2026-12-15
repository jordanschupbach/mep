// List formatting rules ported from rustfmt (MIT OR Apache-2.0).
#include "rust_format_list_layout.h"

#include "rust_format_text.h"

static size_t comment_width(StrView text) {
    size_t len = rust_format_trim_end(rust_format_trim_start(text)).len;
    return len ? len + 6 : 0;
}

size_t rust_format_list_item_width(RustFormatListMeasure item) {
    return comment_width(item.pre_comment) + comment_width(item.post_comment) + rust_format_display_width(item.text);
}

static bool has_line_comment(StrView text) {
    return sv_starts_with(rust_format_trim_start(text), SV_LIT("//"));
}

static bool multiline_item(RustFormatListMeasure item) {
    return sv_find_char(item.text, '\n', 0) != SV_NPOS ||
           sv_find_char(item.pre_comment, '\n', 0) != SV_NPOS ||
           sv_find_char(item.post_comment, '\n', 0) != SV_NPOS;
}

uint8_t rust_format_choose_list_layout(size_t count, RustFormatListMeasureAt measure, const void* context,
                                       uint8_t tactic, size_t limit, size_t width, size_t separator_width) {
    for (size_t i = 0; i < count; ++i) {
        RustFormatListMeasure item = measure(context, i);
        if (has_line_comment(item.pre_comment) || has_line_comment(item.post_comment)) return RUST_LIST_VERTICAL;
    }
    if (tactic == RUST_LIST_WANT_HORIZONTAL) return RUST_LIST_HORIZONTAL;
    if (tactic == RUST_LIST_WANT_VERTICAL) return RUST_LIST_VERTICAL;
    if (tactic != RUST_LIST_WANT_LIMITED || width < limit) limit = width;

    bool multiline = false;
    size_t total = count ? (count - 1) * separator_width : 0;
    for (size_t i = 0; i < count; ++i) {
        RustFormatListMeasure item = measure(context, i);
        total += rust_format_list_item_width(item);
        multiline |= multiline_item(item);
    }
    if (total <= limit && !multiline) return RUST_LIST_HORIZONTAL;
    return tactic == RUST_LIST_WANT_MIXED ? RUST_LIST_MIXED : RUST_LIST_VERTICAL;
}

uint8_t rust_format_list_separator_place(uint8_t place, uint8_t layout, StrView separator) {
    if (layout != RUST_LIST_VERTICAL && sv_eq_cstr(separator, ",")) return RUST_LIST_SEPARATOR_BACK;
    return place;
}

bool rust_format_list_trailing_separator(uint8_t trailing, uint8_t layout, uint8_t place) {
    switch (trailing) {
    case RUST_LIST_TRAILING_ALWAYS: return true;
    case RUST_LIST_TRAILING_VERTICAL: return layout == RUST_LIST_VERTICAL;
    case RUST_LIST_TRAILING_NEVER: return layout == RUST_LIST_VERTICAL && place == RUST_LIST_SEPARATOR_FRONT;
    default: return false;
    }
}

char rust_format_list_item_break(uint8_t layout, size_t index, size_t special,
                                 bool item_empty, bool output_empty, bool force_break,
                                 size_t item_width, size_t width, size_t* line_width) {
    switch (layout) {
    case RUST_LIST_HORIZONTAL:
        return index ? ' ' : 0;
    case RUST_LIST_SPECIAL_MACRO:
        if (!index) return 0;
        return index >= special && index - special <= 1 ? '\n' : ' ';
    case RUST_LIST_VERTICAL:
        return index && !item_empty && !output_empty ? '\n' : 0;
    case RUST_LIST_MIXED: {
        char whitespace = 0;
        if (force_break || (*line_width && *line_width + 1 + item_width > width)) {
            whitespace = '\n';
            *line_width = 0;
        } else if (*line_width) {
            whitespace = ' ';
            ++*line_width;
        }
        *line_width += item_width;
        return whitespace;
    }
    default:
        return 0;
    }
}

bool rust_format_list_emit_separator(uint8_t place, bool first, bool last, bool trailing) {
    return place == RUST_LIST_SEPARATOR_FRONT ? !first : !last || trailing;
}

bool rust_format_list_inline_pre_comment(uint8_t layout, bool normalize, uint8_t style,
                                         size_t item_width, size_t separator_width, size_t width) {
    return layout == RUST_LIST_HORIZONTAL ||
           (!normalize && style != RUST_LIST_COMMENT_DIFFERENT_LINE && item_width + separator_width + 1 <= width);
}

RustFormatListPostLayout rust_format_list_post_layout(StrView comment, size_t width, size_t last_line_width,
                                                      bool aligned, size_t aligned_width,
                                                      bool last, bool ends_with_newline) {
    bool newline = sv_starts_with(comment, SV_LIT("\n")) || sv_starts_with(comment, SV_LIT("\r\n"));
    size_t offset = 0;
    if (!newline) offset = aligned ? aligned_width + 2 : last_line_width + 1;
    width = offset <= width ? width - offset : 1;

    StrView text = rust_format_trim_start(comment);
    StrView trimmed = rust_format_trim_end(text);
    bool block = (!ends_with_newline && last) ||
                 (!newline && (sv_find_char(trimmed, '\n', 0) != SV_NPOS ||
                               rust_format_display_width(trimmed) > width));
    return (RustFormatListPostLayout){text, width, offset, block};
}

static bool starts_comment(StrView text) {
    return sv_starts_with(text, SV_LIT("//")) || sv_starts_with(text, SV_LIT("/*"));
}

StrView rust_format_list_pre_comment(StrView snippet, uint8_t* style) {
    StrView trimmed = rust_format_trim_end(rust_format_trim_start(snippet));
    /* A final inline block comment can follow earlier line comments. */
    if (sv_ends_with(trimmed, SV_LIT("*/"))) {
        size_t close = sv_rfind_char(snippet, '/');
        *style = sv_find_char(snippet, '\n', close) == SV_NPOS
            ? RUST_LIST_COMMENT_SAME_LINE : RUST_LIST_COMMENT_DIFFERENT_LINE;
        return trimmed;
    }
    if (starts_comment(trimmed)) {
        *style = RUST_LIST_COMMENT_DIFFERENT_LINE;
        return trimmed;
    }
    *style = RUST_LIST_COMMENT_NONE;
    return sv_make(NULL, 0);
}

static StrView trim_space_tab(StrView text) {
    size_t first = 0;
    size_t end = text.len;
    while (first < end && (text.ptr[first] == ' ' || text.ptr[first] == '\t')) ++first;
    while (end > first && (text.ptr[end - 1] == ' ' || text.ptr[end - 1] == '\t')) --end;
    return sv_sub(text, first, end - first);
}

StrView rust_format_list_post_comment(StrView snippet, StrView separator, bool last) {
    StrView text = rust_format_trim_end(rust_format_trim_start(snippet));
    if (!text.len) return sv_make(NULL, 0);
    bool ends_with_separator = sv_ends_with(text, separator);
    size_t newline = sv_rfind_char(text, '\n');
    size_t final_line_start = newline == SV_NPOS ? 0 : newline + 1;
    StrView final_line = rust_format_trim_start(sv_sub(text, final_line_start, text.len - final_line_start));
    if (text.len && (text.ptr[0] == ',' || text.ptr[0] == ':')) {
        text = trim_space_tab(sv_sub(text, 1, text.len - 1));
    } else if (sv_starts_with(text, separator)) {
        text = trim_space_tab(sv_sub(text, separator.len, text.len - separator.len));
    } else if (last && ends_with_separator && sv_starts_with(final_line, SV_LIT("//"))) {
        text = trim_space_tab(text);
    } else if (ends_with_separator &&
               (!sv_starts_with(text, SV_LIT("//")) || newline != SV_NPOS)) {
        text = trim_space_tab(sv_sub(text, 0, text.len - 1));
    }
    return starts_comment(rust_format_trim_start(text)) ? text : sv_make(NULL, 0);
}

size_t rust_format_list_comment_end(StrView snippet, StrView separator, StrView terminator, bool last,
                                    RustFormatListSearch search, RustFormatListCommentEnd block_end) {
    if (last) {
        size_t end = search(snippet, terminator);
        return end == SV_NPOS ? snippet.len : end;
    }

    size_t block = sv_find(snippet, SV_LIT("/*"), 0);
    /* An earlier slash means this opener may be inside a line comment. */
    if (block != SV_NPOS && sv_find_char(snippet, '/', 0) < block) block = SV_NPOS;
    size_t newline = sv_find_char(snippet, '\n', 0);
    size_t sep = search(snippet, separator);
    if (sep == SV_NPOS) {
        /* Match arms without commas leave the next line for the next arm. */
        return newline == SV_NPOS ? 0 : newline + 1;
    }

    if (block < newline) {
        if (newline == SV_NPOS && block > sep) return sep + 1;
        size_t end = block_end(sv_tail(snippet, block));
        if (end == SV_NPOS) return SV_NPOS;
        end += block;
        return end > sep ? end : sep + 1;
    }
    if (newline != SV_NPOS && newline > sep) return newline + 1;
    return snippet.len;
}

bool rust_format_list_extra_newline(StrView snippet, size_t comment_end) {
    if (!snippet.len || !comment_end) return false;

    size_t start = comment_end - 1;
    while (start && ((unsigned char)snippet.ptr[start] & 0xc0) == 0x80) --start;
    size_t newline = sv_find_char(snippet, '\n', start);
    if (newline == SV_NPOS) return false;
    StrView tail = sv_sub(snippet, newline, snippet.len - newline);
    size_t whitespace = tail.len - rust_format_trim_start(tail).len;
    return sv_find_char(tail, '\n', 1) < whitespace;
}

bool rust_format_itemize_list(const RustFormatListSource* source, void* context, size_t count,
                              StrView terminator, StrView separator, uint32_t previous_end,
                              uint32_t next_start, bool leave_last) {
    for (size_t index = 0; index < count; ++index) {
        StrView before = source->snippet(context, previous_end, source->lo(context, index));
        uint8_t style;
        StrView pre = rust_format_list_pre_comment(before, &style);

        bool last = index + 1 == count;
        uint32_t next = last ? next_start : source->lo(context, index + 1);
        uint32_t hi = source->hi(context, index);
        StrView after = source->snippet(context, hi, next);
        size_t end = rust_format_list_comment_end(after, separator, terminator, last,
                                                  source->search, source->block_end);
        if (end == SV_NPOS || end > after.len) return false;
        bool blank_line = rust_format_list_extra_newline(after, end);
        StrView post = rust_format_list_post_comment(sv_make(after.ptr, end), separator, last);
        previous_end = source->hi(context, index) + (uint32_t)end;
        source->append(context, index, pre, style, post, blank_line, last && leave_last);
    }
    return true;
}

static size_t group_width(RustFormatListRenderAt at, void* context, size_t index, size_t count,
                          size_t overhead, size_t budget) {
    size_t widest = 0;
    for (size_t k = index; k < count; ++k) {
        RustFormatListRenderItem item = at(context, k);
        RustFormatListMeasure m = item.measure;
        size_t width = rust_format_display_width(m.text);
        if (k != index && (!m.post_comment.ptr || m.pre_comment.ptr ||
                           sv_find_char(m.text, '\n', 0) != SV_NPOS ||
                           sv_find_char(m.post_comment, '\n', 0) != SV_NPOS || width + overhead > budget)) break;
        if (width > widest) widest = width;
        if (item.new_lines) break;
    }
    return widest;
}

static void append_newline(Str* out, StrView indent) {
    str_push(out, '\n');
    str_append(out, indent);
}

bool rust_format_render_list(Str* out, size_t count, RustFormatListRenderOptions o,
                             RustFormatListRenderAt at, RustFormatListRewrite rewrite, void* context) {
    uint8_t place = rust_format_list_separator_place(o.place, o.layout, o.separator);
    bool trailing = rust_format_list_trailing_separator(o.trailing, o.layout, o.place);
    bool horizontal = o.layout == RUST_LIST_HORIZONTAL;
    bool mixed = o.layout == RUST_LIST_MIXED;
    bool previous_post_comment = false;
    bool previous_nested = false;
    size_t line_width = 0;
    size_t aligned_width = 0;
    bool aligned = false;
    for (size_t i = 0; i < count; ++i) {
        RustFormatListRenderItem item = at(context, i);
        if (!item.valid) return false;
        RustFormatListMeasure m = item.measure;
        if (!m.text.len && !m.pre_comment.len && !m.post_comment.len) continue;

        bool first = i == 0;
        bool last = i + 1 == count;
        bool separate = rust_format_list_emit_separator(place, first, last, trailing);
        size_t separator_width = separate ? o.separator.len : 0;
        bool nested = sv_find(m.text, SV_LIT("::"), 0) != SV_NPOS;
        bool force_break = previous_post_comment || (o.nested && (previous_nested || (!first && nested)));
        size_t item_width = !horizontal ? rust_format_list_item_width(m) : 0;
        char space = rust_format_list_item_break(o.layout, i, o.special, !m.text.len, !out->len,
                                                  force_break, item_width + separator_width, o.width, &line_width);
        if (space == '\n') {
            append_newline(out, o.indent);
            if (mixed && o.ends_with_newline) trailing = true;
        } else if (space) {
            str_push(out, space);
        }
        if (mixed && last && o.ends_with_newline) separate = o.trailing != RUST_LIST_TRAILING_NEVER;

        StrView formatted;
        if (m.pre_comment.ptr) {
            if (!rewrite(context, m.pre_comment, RUST_LIST_REWRITE_PRE, horizontal, o.width, 0, &formatted))
                return false;
            str_append(out, formatted);
            if (m.text.len) {
                if (rust_format_list_inline_pre_comment(o.layout, o.normalize, item.pre_style,
                                                        item_width, separator_width, o.width)) {
                    str_push(out, ' ');
                } else {
                    append_newline(out, o.indent);
                    line_width = rust_format_display_width(m.text);
                }
            }
            aligned = false;
        }
        if (separate && place == RUST_LIST_SEPARATOR_FRONT && !first) {
            str_append(out, rust_format_trim_end(rust_format_trim_start(o.separator)));
            str_push(out, ' ');
        }
        str_append(out, m.text);
        if (horizontal && m.post_comment.ptr) {
            if (!rewrite(context, m.post_comment, RUST_LIST_REWRITE_INLINE_POST, true, o.width, 0, &formatted))
                return false;
            str_push(out, ' ');
            str_append(out, formatted);
        }
        if (separate && place == RUST_LIST_SEPARATOR_BACK) str_append(out, o.separator);

        if (!horizontal && m.post_comment.ptr) {
            StrView last_line = multiline_item(m) ? rust_format_last_content_line(m.text) : m.text;
            size_t last_width = rust_format_display_width(last_line) + separator_width;
            if (sv_starts_with(last_line, o.indent)) last_width -= rust_format_display_width(o.indent);
            size_t output_width = rust_format_last_line_width(str_view(out));
            size_t overhead = output_width +
                rust_format_first_line_width(rust_format_trim_end(rust_format_trim_start(m.post_comment)));
            bool starts_newline = sv_starts_with(m.post_comment, SV_LIT("\n")) ||
                                  sv_starts_with(m.post_comment, SV_LIT("\r\n"));
            size_t text_width = rust_format_display_width(m.text);
            size_t padding = 0;
            for (unsigned attempt = 0; attempt < 2; ++attempt) {
                if (!aligned && !last && sv_find_char(m.text, '\n', 0) == SV_NPOS) {
                    aligned_width = group_width(at, context, i, count, overhead, o.max_width);
                    aligned = true;
                }
                RustFormatListPostLayout layout = rust_format_list_post_layout(m.post_comment, o.width, last_width,
                                                                               aligned, aligned_width, last,
                                                                               o.ends_with_newline);
                if (!rewrite(context, layout.text, RUST_LIST_REWRITE_POST, layout.block,
                             layout.width, layout.indent_offset, &formatted)) return false;
                padding = aligned && aligned_width > text_width ? aligned_width - text_width : 0;
                if (attempt || starts_newline || !o.align ||
                    rust_format_first_line_width(formatted) + output_width + padding + 1 <= o.max_width) break;
                aligned = false;
            }
            if (starts_newline) {
                append_newline(out, o.indent);
            } else {
                if (o.align) {
                    for (size_t k = 0; k <= padding; ++k) str_push(out, ' ');
                }
                if (!o.align || (last && aligned && !separate && o.separator.len)) str_push(out, ' ');
            }
            if (sv_find_char(formatted, '\n', 0) != SV_NPOS) aligned = false;
            str_append(out, formatted);
        } else {
            aligned = false;
        }

        if (o.preserve_newline && !last && o.layout == RUST_LIST_VERTICAL && item.new_lines) {
            aligned = false;
            str_push(out, '\n');
        }
        previous_post_comment = m.post_comment.ptr != NULL;
        previous_nested = nested;
    }
    return true;
}
