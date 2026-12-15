// Go AST comment text rules. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.
#include "go_comment_text.h"

bool go_comment_is_directive(StrView text) {
    if (sv_starts_with(text, SV_LIT("line ")) || sv_starts_with(text, SV_LIT("extern ")) ||
        sv_starts_with(text, SV_LIT("export "))) return true;
    const size_t colon = sv_find_char(text, ':', 0);
    if (colon == SV_NPOS || colon == 0 || colon + 1 >= text.len) return false;
    for (size_t i = 0; i <= colon + 1; ++i) {
        if (i == colon) continue;
        const char ch = text.ptr[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))) return false;
    }
    return true;
}

static StrView trim_line_end(StrView text) {
    while (text.len) {
        const char ch = text.ptr[text.len - 1];
        if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') break;
        --text.len;
    }
    return text;
}

void go_comment_group_text(const StrView *comments, size_t count, Str *out) {
    str_clear(out);
    bool pending_blank = false;
    for (size_t i = 0; i < count; ++i) {
        StrView text = comments[i];
        if (!text.len) {
            pending_blank = true;
            continue;
        }
        if (text.len >= 2 && text.ptr[1] == '/') {
            text = sv_tail(text, 2);
            if (text.len && text.ptr[0] == ' ') text = sv_tail(text, 1);
            else if (go_comment_is_directive(text)) continue;
        } else if (text.len >= 4) {
            text = sv_sub(text, 2, text.len - 4);
        }
        size_t start = 0;
        for (;;) {
            const size_t newline = sv_find_char(text, '\n', start);
            const size_t end = newline == SV_NPOS ? text.len : newline;
            const StrView line = trim_line_end(sv_sub(text, start, end - start));
            if (line.len) {
                if (pending_blank && out->len) str_push(out, '\n');
                str_append(out, line);
                str_push(out, '\n');
                pending_blank = false;
            } else {
                pending_blank = true;
            }
            if (newline == SV_NPOS) break;
            start = newline + 1;
        }
    }
}
