#pragma once
#include "bash_format_layout.h"
#include "bash_format_text.h"
#include "bash_parse.h"

typedef struct {
    StrView text;
    StrList lines;
    BashFormatLineStarts starts;
    BashParseResult parse;
} BashFormatSource;

static inline StrView bash_source_line(const void *data, size_t i) {
    const BashFormatSource *s = data;
    return str_view(&s->lines.items[i]);
}

static inline size_t bash_fmt_offset(const BashFormatSource *s, BashFormatPoint pos) {
    return bash_format_offset(&s->starts, s->text.len, pos.line, pos.col);
}

static inline StrView bash_source_slice(const BashFormatSource *s, BashFormatPoint a, BashFormatPoint b) {
    size_t x = bash_fmt_offset(s, a), y = bash_fmt_offset(s, b);
    return sv_sub(s->text, x, y > x ? y - x : 0);
}

BashFormatSource bash_source_parse(StrView text);
void bash_source_free(BashFormatSource *source);
bool bash_verify_format(const BashFormatSource *before, const BashFormatSource *after, int *bad_line);
Str bash_print_script(const BashFormatSource *src, StrView unit, bool case_indent);
