#include "c_format_break_text.h"
#include "c_format_lex_support.h"

#include <ctype.h>

static bool blank(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\v' || ch == '\f' || ch == '\r';
}

static size_t find_forward(StrView text, size_t offset, bool want_blank) {
    for (; offset < text.len; ++offset)
        if (blank(text.ptr[offset]) == want_blank) return offset;
    return SV_NPOS;
}

static size_t find_backward(StrView text, size_t end, bool want_blank) {
    if (end > text.len) end = text.len;
    while (end > 0) {
        --end;
        if (blank(text.ptr[end]) == want_blank) return end;
    }
    return SV_NPOS;
}

static bool numbered_list(StrView text, bool require_space) {
    if (!text.len || text.ptr[0] < '1' || text.ptr[0] > '9') return false;
    size_t dot = 1;
    if (dot < text.len && text.ptr[dot] >= '0' && text.ptr[dot] <= '9') ++dot;
    if (dot >= text.len || text.ptr[dot] != '.') return false;
    return !require_space || (dot + 1 < text.len && text.ptr[dot + 1] == ' ');
}

CFmtTextSplit cfmt_comment_split(StrView text, unsigned column, unsigned limit, unsigned tab_width,
                                 bool decoration_ends_with_star) {
    CFmtTextSplit none = {SV_NPOS, 0};
    if (limit <= column + 1) return none;
    unsigned max_columns = limit - column + 1;
    size_t max_bytes = 0;
    for (unsigned width = 0; width < max_columns && max_bytes < text.len;) {
        unsigned bytes = cfmt_code_point_bytes(text.ptr[max_bytes]);
        width += cfmt_column_width_tabs(sv_sub(text, max_bytes, bytes), column + width, tab_width);
        max_bytes += bytes;
    }
    size_t space = find_backward(text, max_bytes, true);
    while (space != SV_NPOS) {
        size_t last_content = find_backward(text, space, false);
        if (last_content != SV_NPOS && text.ptr[last_content] == '\\') {
            space = find_backward(text, last_content, true);
            continue;
        }
        size_t content = find_forward(text, space, false);
        if (content != SV_NPOS && numbered_list(sv_sub(text, content, SV_NPOS), false)) {
            space = find_backward(text, space, true);
            continue;
        }
        break;
    }
    if (space == SV_NPOS || find_backward(text, space, false) == SV_NPOS) {
        size_t first_content = find_forward(text, 0, false);
        if (first_content == SV_NPOS) return none;
        space = find_forward(text, max_bytes > first_content ? max_bytes : first_content, true);
    }
    if (space == SV_NPOS || !space || (space == 1 && text.ptr[0] == '*')) return none;
    size_t offset = find_backward(text, space, false);
    offset = offset == SV_NPOS ? 0 : offset + 1;
    size_t after = decoration_ends_with_star ? space : find_forward(text, space, false);
    if (after == SV_NPOS) after = text.len;
    return (CFmtTextSplit){offset, (unsigned)(after - offset)};
}

CFmtTextSplit cfmt_string_split(StrView text, unsigned column, unsigned limit, unsigned tab_width) {
    if (!text.len || limit <= column) return (CFmtTextSplit){SV_NPOS, 0};
    unsigned max_columns = limit - column;
    size_t space = 0, slash = 0, word_start = 0, split = 0;
    for (unsigned width = 0;;) {
        char ch = text.ptr[0];
        unsigned advance;
        if (ch == '\\') {
            advance = cfmt_escape_length(text);
            width += advance;
        } else {
            advance = cfmt_code_point_bytes(ch);
            width += cfmt_column_width_tabs(sv_sub(text, 0, advance), column + width, tab_width);
        }
        if (width > max_columns || text.len <= advance) break;
        if (blank(ch)) space = split;
        if (ch == '/') slash = split;
        if (advance == 1 && !isalnum((unsigned char)ch)) word_start = split;
        split += advance;
        text = sv_sub(text, advance, SV_NPOS);
    }
    if (space) return (CFmtTextSplit){space + 1, 0};
    if (slash) return (CFmtTextSplit){slash + 1, 0};
    if (word_start) return (CFmtTextSplit){word_start + 1, 0};
    return (CFmtTextSplit){split ? split : SV_NPOS, 0};
}

StrView cfmt_comment_indent_prefix(StrView text) {
    static const StrView prefixes[] = {
        {"///<", 4}, {"//!<", 4}, {"///", 3}, {"//!", 3}, {"//:", 3}, {"//", 2},
    };
    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; ++i) {
        if (!sv_starts_with(text, prefixes[i])) continue;
        size_t end = prefixes[i].len;
        while (end < text.len && text.ptr[end] == ' ') ++end;
        return sv_sub(text, 0, end);
    }
    return (StrView){0};
}

bool cfmt_comment_may_reflow(StrView text) {
    size_t first = find_forward(text, 0, false);
    if (first == SV_NPOS) return false;
    size_t last = find_backward(text, text.len, false);
    if (first == last || text.ptr[last] == '\\') return false;
    text = sv_sub(text, first, last - first + 1);
    static const StrView special[] = {
        {"@", 1}, {"\\", 1}, {"TODO", 4}, {"FIXME", 5}, {"XXX", 3},
        {"-# ", 3}, {"- ", 2}, {"+ ", 2}, {"* ", 2},
    };
    for (size_t i = 0; i < sizeof special / sizeof special[0]; ++i)
        if (sv_starts_with(text, special[i])) return false;
    unsigned char a = (unsigned char)text.ptr[0], b = (unsigned char)text.ptr[1];
    return !numbered_list(text, true) && !(a < 0x80 && b < 0x80 && ispunct(a) && ispunct(b));
}

bool cfmt_comment_pragma(StrView text) {
    return sv_starts_with(text, (StrView){" IWYU pragma:", 13});
}
