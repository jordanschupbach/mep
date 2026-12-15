#include "cobol_format_render.h"

enum {
    FIXED_CODE_START = 7,
    FIXED_CODE_END = 72,
    FREE_LINE_LIMIT = 255,
    PICTURE_OFFSET = 32,
};

static void append_spaces(Str *out, size_t count) {
    while (count > 0) {
        str_push(out, ' ');
        count--;
    }
}

Str cobol_fmt_render_line(StrView line, CobolSourceFormat format, int first, int column,
                          int name_end, int picture_start) {
    const bool fixed = format == COBOL_FORMAT_FIXED;
    const int area_start = fixed ? FIXED_CODE_START : 0;
    const int limit = fixed ? FIXED_CODE_END : FREE_LINE_LIMIT;
    if (first < area_start || column < area_start || column > limit) return str_from(line);

    StrView code = sv_tail(fixed ? sv_sub(line, 0, FIXED_CODE_END) : line, (size_t)first);
    while (code.len && (code.ptr[code.len - 1] == ' ' || code.ptr[code.len - 1] == '\t')) code.len--;

    StrView prefix = code;
    StrView suffix = {0};
    size_t spaces = 0;
    const int picture_column = area_start + PICTURE_OFFSET;
    if (name_end >= first && picture_start >= name_end && (size_t)(picture_start - first) <= code.len &&
        column < picture_column && name_end - first < picture_column - column) {
        prefix = sv_sub(code, 0, (size_t)(name_end - first));
        suffix = sv_tail(code, (size_t)(picture_start - first));
        spaces = (size_t)(picture_column - column) - prefix.len;
    }
    if (prefix.len + spaces + suffix.len > (size_t)(limit - column)) return str_from(line);

    Str out = str_from(sv_sub(line, 0, (size_t)area_start));
    append_spaces(&out, (size_t)(column - area_start));
    str_append(&out, prefix);
    append_spaces(&out, spaces);
    str_append(&out, suffix);
    if (fixed && line.len > FIXED_CODE_END) {
        append_spaces(&out, FIXED_CODE_END - out.len);
        str_append(&out, sv_tail(line, FIXED_CODE_END));
    }
    return out;
}
