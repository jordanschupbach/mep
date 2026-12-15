// go/build/constraint and go/printer's gobuild.go.
// Copyright 2020 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.
#include "go_printer_internal.h"

#include "base/array.h"
#include "base/mem.h"
#include "go_tabwriter.h"
#include "go_token.h"

typedef enum ExprKind { TAG, NOT, AND, OR } ExprKind;

typedef struct Expr {
    ExprKind kind;
    StrView tag;
    const struct Expr *left;
    const struct Expr *right;
} Expr;

static const Expr *new_expr(Arena *arena, ExprKind kind, StrView tag, const Expr *left, const Expr *right) {
    Expr *expr = arena_alloc(arena, sizeof *expr);
    *expr = (Expr){kind, tag, left, right};
    return expr;
}

static const Expr *combine(Arena *arena, ExprKind kind, const Expr *left, const Expr *right) {
    return new_expr(arena, kind, SV_LIT(""), left, right);
}

static void write_expr(Str *out, const Expr *expr);

static void write_arg(Str *out, const Expr *arg, bool parens) {
    if (parens) str_push(out, '(');
    write_expr(out, arg);
    if (parens) str_push(out, ')');
}

static void write_expr(Str *out, const Expr *expr) {
    switch (expr->kind) {
        case TAG:
            str_append(out, expr->tag);
            break;
        case NOT:
            str_push(out, '!');
            write_arg(out, expr->left, expr->left->kind == AND || expr->left->kind == OR);
            break;
        case AND:
        case OR: {
            const ExprKind nested = expr->kind == AND ? OR : AND;
            write_arg(out, expr->left, expr->left->kind == nested);
            str_append_cstr(out, expr->kind == AND ? " && " : " || ");
            write_arg(out, expr->right, expr->right->kind == nested);
            break;
        }
    }
}

static bool split_go_build(StrView line, StrView *expr) {
    if (line.len && line.ptr[line.len - 1] == '\n') --line.len;
    if (sv_find_char(line, '\n', 0) != SV_NPOS || !sv_starts_with(line, SV_LIT("//go:build"))) return false;
    line = sv_tail(go_unicode_trim_space(line), 10);
    *expr = go_unicode_trim_space(line);
    return !line.len || expr->len != line.len;
}

static bool split_plus_build(StrView line, StrView *expr) {
    if (line.len && line.ptr[line.len - 1] == '\n') --line.len;
    if (sv_find_char(line, '\n', 0) != SV_NPOS || !sv_starts_with(line, SV_LIT("//"))) return false;
    line = go_unicode_trim_space(sv_tail(line, 2));
    if (!sv_starts_with(line, SV_LIT("+build"))) return false;
    line = sv_tail(line, 6);
    *expr = go_unicode_trim_space(line);
    return !line.len || expr->len != line.len;
}

bool go_is_build_line(StrView line) {
    StrView expr;
    return split_go_build(line, &expr);
}

bool go_is_plus_build_line(StrView line) {
    StrView expr;
    return split_plus_build(line, &expr);
}

typedef struct ExprParser {
    StrView input;
    size_t pos;
    StrView token;
    bool tag;
    int size;
    Arena *arena;
} ExprParser;

static bool is_tag_rune(uint32_t rune) {
    return go_unicode_is_letter(rune) || go_unicode_is_digit(rune) || rune == '_' || rune == '.';
}

static bool lex(ExprParser *p) {
    p->tag = false;
    while (p->pos < p->input.len && (p->input.ptr[p->pos] == ' ' || p->input.ptr[p->pos] == '\t')) ++p->pos;
    if (p->pos == p->input.len) {
        p->token = SV_LIT("");
        return true;
    }
    const char ch = p->input.ptr[p->pos];
    switch (ch) {
        case '(':
        case ')':
        case '!':
            p->token = sv_sub(p->input, p->pos++, 1);
            return true;
        case '&':
        case '|':
            if (p->pos + 1 == p->input.len || p->input.ptr[p->pos + 1] != ch) return false;
            p->token = sv_sub(p->input, p->pos, 2);
            p->pos += 2;
            return true;
        default:
            break;
    }
    const size_t start = p->pos;
    while (p->pos < p->input.len) {
        uint32_t rune;
        const size_t width = utf8_decode(p->input.ptr + p->pos, p->input.len - p->pos, &rune);
        if (!is_tag_rune(rune)) break;
        p->pos += width;
    }
    if (p->pos == start) return false;
    p->token = sv_sub(p->input, start, p->pos - start);
    p->tag = true;
    return true;
}

static const Expr *parse_or(ExprParser *p);

static const Expr *parse_atom(ExprParser *p) {
    if (sv_eq_cstr(p->token, "(")) {
        const Expr *expr = parse_or(p);
        if (!expr || !sv_eq_cstr(p->token, ")") || !lex(p)) return NULL;
        return expr;
    }
    if (!p->tag) return NULL;
    const StrView tag = p->token;
    if (!lex(p)) return NULL;
    return new_expr(p->arena, TAG, tag, NULL, NULL);
}

static const Expr *parse_not(ExprParser *p) {
    if (++p->size > 1000 || !lex(p)) return NULL;
    if (!sv_eq_cstr(p->token, "!")) return parse_atom(p);
    if (!lex(p) || sv_eq_cstr(p->token, "!")) return NULL;
    const Expr *arg = parse_atom(p);
    return arg ? combine(p->arena, NOT, arg, NULL) : NULL;
}

static const Expr *parse_and(ExprParser *p) {
    const Expr *expr = parse_not(p);
    while (expr && sv_eq_cstr(p->token, "&&")) {
        const Expr *right = parse_not(p);
        expr = right ? combine(p->arena, AND, expr, right) : NULL;
    }
    return expr;
}

static const Expr *parse_or(ExprParser *p) {
    const Expr *expr = parse_and(p);
    while (expr && sv_eq_cstr(p->token, "||")) {
        const Expr *right = parse_and(p);
        expr = right ? combine(p->arena, OR, expr, right) : NULL;
    }
    return expr;
}

static StrView next_field(StrView *text) {
    while (text->len) {
        uint32_t rune;
        const size_t width = utf8_decode(text->ptr, text->len, &rune);
        if (!go_unicode_is_space(rune)) break;
        *text = sv_tail(*text, width);
    }
    size_t end = 0;
    while (end < text->len) {
        uint32_t rune;
        const size_t width = utf8_decode(text->ptr + end, text->len - end, &rune);
        if (go_unicode_is_space(rune)) break;
        end += width;
    }
    if (!end) return SV_LIT("");
    const StrView field = sv_sub(*text, 0, end);
    *text = sv_tail(*text, end);
    return field;
}

static bool valid_tag(StrView tag) {
    for (size_t pos = 0; pos < tag.len;) {
        uint32_t rune;
        const size_t width = utf8_decode(tag.ptr + pos, tag.len - pos, &rune);
        if (!is_tag_rune(rune)) return false;
        pos += width;
    }
    return tag.len != 0;
}

static const Expr *parse_plus_build(Arena *arena, StrView text) {
    int size = 0;
    const Expr *expr = NULL;
    const StrView ignore = SV_LIT("ignore");
    for (StrView clause = next_field(&text); clause.len; clause = next_field(&text)) {
        const Expr *term = NULL;
        StrView literal;
        while (sv_split_next(&clause, ',', &literal)) {
            const Expr *part;
            if (sv_starts_with(literal, SV_LIT("!!")) || sv_eq_cstr(literal, "!")) {
                part = new_expr(arena, TAG, ignore, NULL, NULL);
            } else {
                const bool negated = sv_starts_with(literal, SV_LIT("!"));
                const StrView tag = negated ? sv_tail(literal, 1) : literal;
                part = new_expr(arena, TAG, valid_tag(tag) ? tag : ignore, NULL, NULL);
                if (negated) part = combine(arena, NOT, part, NULL);
            }
            if (term && ++size > 100) return NULL;
            term = term ? combine(arena, AND, term, part) : part;
        }
        if (expr && ++size > 100) return NULL;
        expr = expr ? combine(arena, OR, expr, term) : term;
    }
    return expr ? expr : new_expr(arena, TAG, ignore, NULL, NULL);
}

static const Expr *parse_line(Arena *arena, StrView line) {
    StrView text;
    if (split_go_build(line, &text)) {
        ExprParser parser = {.input = text, .arena = arena};
        const Expr *expr = parse_or(&parser);
        return parser.token.len ? NULL : expr;
    }
    return split_plus_build(line, &text) ? parse_plus_build(arena, text) : NULL;
}

static const Expr *push_not(Arena *arena, const Expr *expr, bool negated) {
    if (expr->kind == NOT) {
        if (expr->left->kind == TAG && !negated) return expr;
        return push_not(arena, expr->left, !negated);
    }
    if (expr->kind == TAG) return negated ? combine(arena, NOT, expr, NULL) : expr;
    const Expr *left = push_not(arena, expr->left, negated);
    const Expr *right = push_not(arena, expr->right, negated);
    if (negated) return combine(arena, expr->kind == AND ? OR : AND, left, right);
    if (left == expr->left && right == expr->right) return expr;
    return combine(arena, expr->kind, left, right);
}

typedef ARRAY(const Expr *) ExprList;

static void split(ExprList *list, const Expr *expr, ExprKind kind) {
    if (expr->kind == kind) {
        split(list, expr->left, kind);
        split(list, expr->right, kind);
    } else {
        array_push(list, expr);
    }
}

static bool write_literals(Str *out, const Expr *expr, bool comma) {
    if (expr->kind == AND) {
        return write_literals(out, expr->left, comma) && write_literals(out, expr->right, true);
    }
    if (expr->kind != TAG && expr->kind != NOT) return false;
    if (comma) str_push(out, ',');
    write_expr(out, expr);
    return true;
}

static bool write_alternatives(Str *out, const Expr *expr) {
    if (expr->kind == OR) {
        return write_alternatives(out, expr->left) && write_alternatives(out, expr->right);
    }
    str_push(out, ' ');
    return write_literals(out, expr, false);
}

static bool write_plus_lines(Str *out, Arena *arena, const Expr *expr) {
    ExprList groups = ARRAY_INIT;
    split(&groups, push_not(arena, expr, false), AND);
    bool single_line = true;
    for (size_t i = 0; i < groups.len; ++i) {
        if (groups.items[i]->kind == OR) {
            single_line = false;
            break;
        }
    }
    bool ok = true;
    if (single_line) {
        str_append_cstr(out, "\xff// +build ");
        for (size_t i = 0; i < groups.len && ok; ++i) ok = write_literals(out, groups.items[i], i != 0);
        str_append_cstr(out, "\xff\n");
    } else {
        for (size_t i = 0; i < groups.len && ok; ++i) {
            str_append_cstr(out, "\xff// +build");
            ok = write_alternatives(out, groups.items[i]);
            str_append_cstr(out, "\xff\n");
        }
    }
    array_free(&groups);
    return ok;
}

static bool is_newline(char ch) { return ch == '\n' || ch == '\f'; }

static StrView line_at(StrView text, size_t start) {
    size_t pos = start;
    while (pos < text.len && !is_newline(text.ptr[pos])) ++pos;
    if (pos < text.len) ++pos;
    return sv_sub(text, start, pos - start);
}

static StrView comment_at(StrView text, size_t start) {
    if (start < text.len && text.ptr[start] == GO_TAB_ESCAPE) ++start;
    size_t pos = start;
    while (pos < text.len && text.ptr[pos] != GO_TAB_ESCAPE && !is_newline(text.ptr[pos])) ++pos;
    return sv_sub(text, start, pos - start);
}

static bool ends_with_blank_line(const Str *out) {
    return out->len >= 2 && is_newline(out->ptr[out->len - 1]) && is_newline(out->ptr[out->len - 2]);
}

static void append_lines(Str *out, StrView text) {
    if (text.len && is_newline(text.ptr[0]) && (!out->len || ends_with_blank_line(out))) {
        text = sv_tail(text, 1);
    }
    str_append(out, text);
}

static size_t insertion_offset(StrView text, const int *go_build, size_t go_count,
                              const int *plus_build, size_t plus_count) {
    size_t insert = 0;
    for (size_t pos = 0;;) {
        while (pos < text.len && (text.ptr[pos] == ' ' || text.ptr[pos] == '\t')) ++pos;
        bool blank = true;
        if (pos + 3 < text.len && text.ptr[pos] == GO_TAB_ESCAPE &&
            text.ptr[pos + 1] == '/' && text.ptr[pos + 2] == '/') {
            blank = false;
            while (pos < text.len && !is_newline(text.ptr[pos])) ++pos;
        }
        if (pos >= text.len || !is_newline(text.ptr[pos])) break;
        ++pos;
        if (blank) insert = pos;
    }
    if (go_count && (size_t)go_build[0] < insert) return (size_t)go_build[0];
    if (plus_count && (size_t)plus_build[0] < insert) return (size_t)plus_build[0];
    return insert;
}

static int compare_offset(const void *a, const void *b) {
    const int x = *(const int *)a;
    const int y = *(const int *)b;
    return (x > y) - (x < y);
}

void go_fix_build_lines(Str *output, const int *go_build, size_t go_count,
                        const int *plus_build, size_t plus_count) {
    if (!go_count && !plus_count) return;
    const StrView text = sv_make(str_cstr(output), output->len);
    const size_t insert = insertion_offset(text, go_build, go_count, plus_build, plus_count);
    Arena arena;
    arena_init(&arena);

    const Expr *expr = NULL;
    if (!go_count) {
        for (size_t i = 0; i < plus_count; ++i) {
            const Expr *part = parse_line(&arena, comment_at(text, (size_t)plus_build[i]));
            if (!part) {
                expr = NULL;
                break;
            }
            expr = expr ? combine(&arena, AND, expr, part) : part;
        }
    } else if (go_count == 1) {
        expr = parse_line(&arena, comment_at(text, (size_t)go_build[0]));
    }

    Str block = STR_INIT;
    if (!expr) {
        for (size_t i = 0; i < go_count; ++i) str_append(&block, line_at(text, (size_t)go_build[i]));
        for (size_t i = 0; i < plus_count; ++i) str_append(&block, line_at(text, (size_t)plus_build[i]));
    } else {
        str_append_cstr(&block, "\xff//go:build ");
        write_expr(&block, expr);
        str_append_cstr(&block, "\xff\n");
        const size_t modern_end = block.len;
        if (plus_count && !write_plus_lines(&block, &arena, expr)) {
            str_truncate(&block, modern_end);
            str_append_cstr(&block, "\xff// +build error: expression too complex for // +build lines\xff\n");
        }
    }
    str_push(&block, '\n');

    const size_t remove_count = go_count + plus_count;
    int *remove = arena_alloc(&arena, xmul(remove_count, sizeof *remove));
    if (go_count) memcpy(remove, go_build, go_count * sizeof *remove);
    if (plus_count) memcpy(remove + go_count, plus_build, plus_count * sizeof *remove);
    qsort(remove, remove_count, sizeof *remove, compare_offset);
    Str after = STR_INIT;
    size_t start = insert;
    for (size_t i = 0; i < remove_count; ++i) {
        const size_t end = (size_t)remove[i];
        if (end < start) continue;
        append_lines(&after, sv_sub(text, start, end - start));
        start = end + line_at(text, end).len;
    }
    append_lines(&after, sv_tail(text, start));
    if (ends_with_blank_line(&after)) str_truncate(&after, after.len - 1);
    str_truncate(output, insert);
    str_append(output, str_view(&block));
    str_append(output, str_view(&after));

    str_free(&after);
    str_free(&block);
    arena_free(&arena);
}
