// Keep literal segments as strings while exposing names inside interpolation
// to navigation. Inner tokens refer to the original document's byte offsets.
#include "swift_lsp_internal.h"

static void advance(StrView s, size_t *j, size_t to, int *line, int *col) {
    for (; *j < to && *j < s.len; (*j)++) {
        if (s.ptr[*j] == '\n') {
            (*line)++;
            *col = 0;
        } else
            (*col)++;
    }
}
static void split(Arena *a, Tokens *out, Token t, int depth) {
    StrView s = t.text;
    if (t.kind != SWIFT_TOK_STRING || depth > 8 || sv_find_char(s, '\\', 0) == SV_NPOS) {
        arena_push(a, out, t);
        return;
    }
    size_t hashes = 0;
    while (hashes < s.len && s.ptr[hashes] == '#')
        hashes++;
    size_t part = 0, j = hashes;
    int line = t.line, col = t.col, part_line = line, part_col = col;
    while (j < s.len) {
        if (s.ptr[j] != '\\') {
            advance(s, &j, j + 1, &line, &col);
            continue;
        }
        size_t q = j + 1, h = 0;
        while (h < hashes && q < s.len && s.ptr[q] == '#') {
            h++;
            q++;
        }
        if (h != hashes || q >= s.len || s.ptr[q] != '(') {
            advance(s, &j, q + 1, &line, &col);
            continue;
        }
        size_t code = q + 1;
        advance(s, &j, code, &line, &col);
        Tokens sub = swift_lex(sv_tail(s, code));
        int nesting = 0;
        size_t end = 0;
        for (; end < sub.len; end++) {
            Token c = sub.items[end];
            if (is_p(c, "(")) nesting++;
            if (is_p(c, ")") && nesting-- == 0) break;
        }
        if (end == sub.len) {
            array_free(&sub);
            break;
        }
        Token lit = t;
        lit.text = sv_sub(s, part, code - part);
        lit.offset += part;
        lit.line = part_line;
        lit.col = part_col;
        lit.end_line = line;
        arena_push(a, out, lit);
        for (size_t i = 0; i < end; i++) {
            Token c = sub.items[i];
            c.offset += t.offset + code;
            if (!c.line) c.col += col;
            c.line += line;
            c.end_line += line;
            split(a, out, c, depth + 1);
        }
        advance(s, &j, code + sub.items[end].offset, &line, &col);
        array_free(&sub);
        part = j;
        part_line = line;
        part_col = col;
        advance(s, &j, j + 1, &line, &col);
    }
    t.text = sv_tail(s, part);
    t.offset += part;
    t.line = part_line;
    t.col = part_col;
    arena_push(a, out, t);
}
Tokens swift_interpolations(Arena *a, StrView text) {
    Tokens toks = swift_lex(text), out = {0};
    for (size_t i = 0; i < toks.len; i++)
        split(a, &out, toks.items[i], 0);
    array_free(&toks);
    return out;
}
