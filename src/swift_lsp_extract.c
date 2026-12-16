#include "swift_lsp_internal.h"
typedef struct {
    size_t token;
    StrView type;
} Binding;
typedef ARRAY(Binding) Bindings;
typedef struct {
    int kind, decl;
    StrView container;
} Pending;
typedef struct {
    Arena *arena;
    StrView text;
    Tokens toks;
    FileDecls *out;
    bool want_locals;
    Frames frames;
    Locals locals;
    IntMap pending, frame_by_open;
} Extractor;
#define OPEN_BASE (SIZE_MAX / 2 + 1)
static size_t open_key(size_t frame) {
    return frame == SIZE_MAX ? OPEN_BASE : OPEN_BASE + frame + 1;
}
static size_t min_size(size_t a, size_t b) {
    return a < b ? a : b;
}
static bool modifier(StrView word) {
    static const char *const modifiers[] = {
        "public",   "private",     "fileprivate", "internal",    "open",        "static",   "final",       "override",
        "mutating", "nonmutating", "lazy",        "weak",        "unowned",     "required", "convenience", "dynamic",
        "optional", "indirect",    "nonisolated", "isolated",    "distributed", "prefix",   "postfix",     "infix",
        "package",  "consuming",   "borrowing",   "__consuming", "unsafe",
    };
    for (size_t i = 0; i < sizeof(modifiers) / sizeof(*modifiers); i++)
        if (sv_eq_cstr(word, modifiers[i])) return true;
    return false;
}
// The walk collected comments in reverse order, directly above the header.
static StrView doc_text(Arena *a, IndexedStrings parts) {
    Str out = {0};
    size_t blank = 0;
    for (size_t i = parts.len; i-- > 0;) {
        StrView c = parts.items[i], line;
        bool single = sv_starts_with(c, SV_LIT("///"));
        if (single || sv_starts_with(c, SV_LIT("/**"))) c = sv_tail(c, 3);
        if (!single && sv_ends_with(c, SV_LIT("*/"))) c.len -= 2;
        while (sv_split_next(&c, '\n', &line)) {
            if (!single) {
                line = sv_trim_left(line);
                if (line.len && line.ptr[0] == '*') line = sv_tail(line, 1);
            }
            if (line.len && line.ptr[0] == ' ') line = sv_tail(line, 1);
            line = sv_trim_right(line);
            if (!line.len) {
                if (out.len) blank++;
                continue;
            }
            if (out.len) str_push(&out, '\n');
            while (blank) {
                str_push(&out, '\n');
                blank--;
            }
            str_append(&out, line);
        }
    }
    return indexed_take(a, &out);
}
static size_t next_sig(Extractor *x, size_t i);
static StrView slice(Extractor *x, size_t s, size_t e);
static size_t skip_balanced(Extractor *x, size_t i);
static StrView doc_before(Extractor *x, size_t i);
static size_t expr_end(Extractor *x, size_t i, bool stop_comma, bool stop_brace);
static size_t parse_params(Extractor *x, size_t i, Params *out);
static size_t skip_prefix(Extractor *x, size_t i, bool *is_static);
static Decl start(Extractor *x, DeclKind kind, size_t first, size_t name_tok, StrView container, bool is_static);
static size_t header_start(Extractor *x, size_t i);
static size_t push(Extractor *x, Decl d);
static size_t header_end(Extractor *x, size_t from, bool *body);
static size_t declaration(Extractor *x, size_t i, StrView container, bool in_type);
static void closure_params(Extractor *x, size_t i, size_t frame);
static size_t local_statement(Extractor *x, size_t i, size_t frame);
static size_t next_sig(Extractor *x, size_t i) {
    while (i < x->toks.len && (x->toks.items[i].kind == SWIFT_TOK_NEWLINE || is_comment(x->toks.items[i])))
        i++;
    return i;
}

static StrView slice(Extractor *x, size_t s, size_t e) {
    if (s >= e || s >= x->toks.len) return SV_LIT("");
    const size_t a = x->toks.items[s].offset;
    const size_t b = x->toks.items[e - 1].offset + x->toks.items[e - 1].text.len;
    return indexed_collapse(x->arena, sv_sub(x->text, a, b - a));
}

static size_t skip_balanced(Extractor *x, size_t i) {
    if (i >= x->toks.len) return i;
    if (x->toks.items[i].kind == SWIFT_TOK_OPERATOR && x->toks.items[i].text.ptr[0] == '<') {
        int depth = 0;
        for (size_t j = i; j < x->toks.len; j++) {
            Token t = x->toks.items[j];
            if (t.kind == SWIFT_TOK_OPERATOR) {
                for (size_t index = 0; index < t.text.len; index++) {
                    char c = t.text.ptr[index];
                    if (c == '<') depth++;
                    if (c == '>') depth--;
                }
                if (depth <= 0) return j + 1;
            } else if (is_p(t, "{") || is_p(t, ";")) {
                return j; // not a generic clause after all
            }
        }
        return x->toks.len;
    }
    int depth = 0;
    for (size_t j = i; j < x->toks.len; j++) {
        Token t = x->toks.items[j];
        if (is_p(t, "(") || is_p(t, "[") || is_p(t, "{")) depth++;
        if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) {
            if (--depth == 0) return j + 1;
        }
    }
    return x->toks.len;
}

static StrView doc_before(Extractor *x, size_t i) {
    IndexedStrings parts = {0};
    size_t j = i;
    int newlines = 0;
    while (j > 0) {
        Token t = x->toks.items[j - 1];
        if (t.kind == SWIFT_TOK_NEWLINE) {
            if (++newlines > 1) break; // a blank line
            j--;
            continue;
        }
        if (t.kind == SWIFT_TOK_DOC_COMMENT) {
            arena_push(x->arena, &parts, t.text);
            newlines = 0;
            j--;
            continue;
        }
        break;
    }

    return doc_text(x->arena, parts);
}

static size_t expr_end(Extractor *x, size_t i, bool stop_comma, bool stop_brace) {
    int depth = 0;
    size_t j = i;
    while (j < x->toks.len) {
        Token t = x->toks.items[j];
        if (is_p(t, "(") || is_p(t, "[")) {
            depth++;
        } else if (is_p(t, "{")) {
            if (depth == 0 && stop_brace) return j;
            j = skip_balanced(x, j);
            continue;
        } else if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) {
            if (depth == 0) return j;
            depth--;
        } else if (depth == 0 && (is_p(t, ";") || (stop_comma && is_p(t, ",")))) {
            return j;
        } else if (depth == 0 && t.kind == SWIFT_TOK_NEWLINE) {
            // Continues when the next line starts with `.member` or a binary operator, or this
            // line ended with one.
            size_t prev = j;
            while (prev > i && is_comment(x->toks.items[prev - 1]))
                prev--;
            const size_t n = next_sig(x, j);
            const bool prev_op = prev > i && x->toks.items[prev - 1].kind == SWIFT_TOK_OPERATOR &&
                                 !sv_eq_cstr(x->toks.items[prev - 1].text, "?") &&
                                 !sv_eq_cstr(x->toks.items[prev - 1].text, "!");
            const bool next_chain =
                n < x->toks.len && (is_p(x->toks.items[n], ".") || (x->toks.items[n].kind == SWIFT_TOK_OPERATOR &&
                                                                    !sv_eq_cstr(x->toks.items[n].text, "!") &&
                                                                    !sv_eq_cstr(x->toks.items[n].text, "?")));
            const bool list =
                (!stop_comma && prev > i && is_p(x->toks.items[prev - 1], ",")) ||
                (stop_brace && n < x->toks.len && (is_p(x->toks.items[n], "{") || is_kw(x->toks.items[n], "else")));
            if (!prev_op && !next_chain && !list) return j;
        } else if (depth == 0 && t.kind == SWIFT_TOK_DIRECTIVE) {
            return j;
        }
        j++;
    }
    return j;
}

static size_t parse_params(Extractor *x, size_t i, Params *out) {
    const size_t close = skip_balanced(x, i);
    size_t j = i + 1;
    while (j < close - 1) {
        // One parameter: [label] name : type [= default], up to a comma at depth 0.
        size_t e = j;
        int depth = 0;
        while (e < close - 1) {
            Token t = x->toks.items[e];
            if (is_p(t, "(") || is_p(t, "[") || is_p(t, "{")) depth++;
            if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) depth--;
            if (t.kind == SWIFT_TOK_OPERATOR) {
                for (size_t index = 0; index < t.text.len; index++) {
                    char c = t.text.ptr[index];
                    if (c == '<') depth++;
                    if (c == '>' && !sv_eq_cstr(t.text, "->")) depth--;
                }
            }
            if (depth == 0 && is_p(t, ",")) break;
            e++;
        }
        Indices words = {0};
        size_t colon = e;
        for (size_t k = j; k < e; k++) {
            if (is_p(x->toks.items[k], ":")) {
                colon = k;
                break;
            }
            if (x->toks.items[k].kind == SWIFT_TOK_IDENTIFIER || x->toks.items[k].kind == SWIFT_TOK_KEYWORD)
                arena_push(x->arena, &words, k);
        }
        if (words.len) {
            Param p = {0};
            p.name = unticked(x->toks.items[words.items[words.len - 1]].text);
            p.label = words.len >= 2 ? unticked(x->toks.items[words.items[words.len - 2]].text) : p.name;
            size_t te = e;
            for (size_t k = colon; k < e; k++) {
                if (is_op_tok(x->toks.items[k], "=")) {
                    te = k;
                    p.has_default = true;
                    break;
                }
            }
            if (colon < e) p.type = slice(x, colon + 1, te);
            arena_push(x->arena, out, p);
        }
        j = e + 1;
    }
    return close;
}

static size_t skip_prefix(Extractor *x, size_t i, bool *is_static) {
    size_t j = i;
    while (j < x->toks.len) {
        Token t = x->toks.items[j];
        if (t.kind == SWIFT_TOK_NEWLINE || is_comment(t)) {
            j++;
            continue;
        }
        if (t.kind == SWIFT_TOK_ATTRIBUTE) {
            j++;
            if (j < x->toks.len && is_p(x->toks.items[j], "(") && x->toks.items[j].offset == t.offset + t.text.len)
                j = skip_balanced(x, j);
            continue;
        }
        if ((t.kind == SWIFT_TOK_IDENTIFIER || t.kind == SWIFT_TOK_KEYWORD) && modifier(t.text)) {
            // `open`/`optional`/... are also ordinary names: a modifier is followed by another word.
            const size_t n = next_sig(x, j + 1);
            if (n >= x->toks.len ||
                !(x->toks.items[n].kind == SWIFT_TOK_IDENTIFIER || x->toks.items[n].kind == SWIFT_TOK_KEYWORD)) {
                if (!(n < x->toks.len && is_p(x->toks.items[n], "("))) return j;
            }
            if (sv_eq_cstr(t.text, "static")) *is_static = true;
            j++;
            if (j < x->toks.len && is_p(x->toks.items[j], "(") && x->toks.items[j].offset == t.offset + t.text.len)
                j = skip_balanced(x, j);
            continue;
        }
        if (is_kw(t, "class")) {
            const size_t n = next_sig(x, j + 1);
            if (n < x->toks.len &&
                (is_kw(x->toks.items[n], "func") || is_kw(x->toks.items[n], "var") || is_kw(x->toks.items[n], "let") ||
                 is_kw(x->toks.items[n], "subscript") || is_kw(x->toks.items[n], "typealias") ||
                 (x->toks.items[n].kind == SWIFT_TOK_IDENTIFIER && modifier(x->toks.items[n].text)))) {
                *is_static = true;
                j++;
                continue;
            }
        }
        return j;
    }
    return j;
}

static Decl start(Extractor *x, DeclKind kind, size_t first, size_t name_tok, StrView container, bool is_static) {
    Decl d = {.body_line = -1, .body_end_line = -1};
    d.kind = kind;
    d.container = container;
    d.is_static = is_static;
    if (name_tok < x->toks.len) {
        d.name = unticked(x->toks.items[name_tok].text);
        d.line = x->toks.items[name_tok].line;
        d.col = x->toks.items[name_tok].col;
        d.end_col = d.col + (int)(x->toks.items[name_tok].text.len);
    }
    d.doc = doc_before(x, first);
    return d;
}

static size_t header_start(Extractor *x, size_t i) {
    size_t j = i;
    while (j < x->toks.len) {
        if (x->toks.items[j].kind == SWIFT_TOK_ATTRIBUTE) {
            size_t k = j + 1;
            if (k < x->toks.len && is_p(x->toks.items[k], "(") &&
                x->toks.items[k].offset == x->toks.items[j].offset + x->toks.items[j].text.len)
                k = skip_balanced(x, k);
            j = k;
            while (j < x->toks.len && (x->toks.items[j].kind == SWIFT_TOK_NEWLINE || is_comment(x->toks.items[j])))
                j++;
            continue;
        }
        break;
    }
    return j;
}

static size_t push(Extractor *x, Decl d) {
    arena_push(x->arena, &x->out->decls, d);
    return x->out->decls.len - 1;
}

static size_t header_end(Extractor *x, size_t from, bool *body) {
    // Up to the body's `{` at depth 0, or the end of the line(s).
    size_t j = from;
    int depth = 0;
    *body = false;
    while (j < x->toks.len) {
        Token t = x->toks.items[j];
        if (is_p(t, "(") || is_p(t, "[")) depth++;
        if (is_p(t, ")") || is_p(t, "]")) {
            if (depth == 0) return j;
            depth--;
        }
        if (depth == 0 && is_p(t, "{")) {
            *body = true;
            return j;
        }
        if (depth == 0 && (is_p(t, "}") || is_p(t, ";"))) return j;
        if (depth == 0 && t.kind == SWIFT_TOK_NEWLINE) {
            // A header continues onto the next line when it starts with `where`, `->`,
            // `throws`, `{` or a `,`/`:` list.
            size_t p = j;
            while (p > from && is_comment(x->toks.items[p - 1]))
                p--;
            const size_t n = next_sig(x, j);
            if (n >= x->toks.len) return j;
            Token nt = x->toks.items[n];
            const bool cont = is_p(nt, "{") || is_kw(nt, "where") || is_op_tok(nt, "->") || is_kw(nt, "throws") ||
                              is_word(nt, "async") || is_kw(nt, "rethrows") || is_p(nt, ",") || is_p(nt, ":") ||
                              (p > from && (is_p(x->toks.items[p - 1], ",") || is_p(x->toks.items[p - 1], ":") ||
                                            is_op_tok(x->toks.items[p - 1], "->")));
            if (!cont) return j;
            j = n;
            continue;
        }
        j++;
    }
    return j;
}

static size_t declaration(Extractor *x, size_t i, StrView container, bool in_type) {
    bool is_static = false;
    const size_t hs = header_start(x, i);
    const size_t k = skip_prefix(x, i, &is_static);
    if (k >= x->toks.len) return i;
    Token kw = x->toks.items[k];

    const StrView w = kw.text;
    DeclKind kind;
    if (is_kw(kw, "class") || is_kw(kw, "struct") || is_kw(kw, "enum") || is_kw(kw, "protocol") ||
        is_kw(kw, "extension") ||
        (is_word(kw, "actor") && next_sig(x, k + 1) < x->toks.len && is_name(x->toks.items[next_sig(x, k + 1)]))) {
        kind = sv_eq_cstr(w, "class")       ? DK_CLASS
               : sv_eq_cstr(w, "struct")    ? DK_STRUCT
               : sv_eq_cstr(w, "enum")      ? DK_ENUM
               : sv_eq_cstr(w, "protocol")  ? DK_PROTOCOL
               : sv_eq_cstr(w, "extension") ? DK_EXTENSION
                                            : DK_ACTOR;
        size_t n = next_sig(x, k + 1);
        if (n >= x->toks.len || !(is_name(x->toks.items[n]) || x->toks.items[n].kind == SWIFT_TOK_KEYWORD)) return k;
        // extension A.B: the name is the whole path.
        size_t name_end = n + 1;
        while (name_end + 1 < x->toks.len && is_p(x->toks.items[name_end], ".") &&
               (is_name(x->toks.items[name_end + 1]) || x->toks.items[name_end + 1].kind == SWIFT_TOK_KEYWORD)) {
            name_end += 2;
        }
        Decl d = start(x, kind, i, n, container, false);
        if (kind == DK_EXTENSION) {
            d.name.len = 0;
            for (size_t q = n; q < name_end; q++)
                d.name = indexed_concat(x->arena, d.name, x->toks.items[q].text);
        }
        bool body = false;
        const size_t he = header_end(x, name_end, &body);
        // The inheritance list: after `:` up to `where` / `{`.
        size_t q = name_end;
        if (q < he && x->toks.items[q].kind == SWIFT_TOK_OPERATOR && x->toks.items[q].text.ptr[0] == '<')
            q = skip_balanced(x, q);
        if (q < he && is_p(x->toks.items[q], ":")) {
            size_t s = q + 1;
            int depth = 0;
            for (size_t r = q + 1; r <= he; r++) {
                const bool end = r == he || is_kw(x->toks.items[r], "where");
                if (r < he && x->toks.items[r].kind == SWIFT_TOK_OPERATOR) {
                    for (size_t index = 0; index < x->toks.items[r].text.len; index++) {
                        char c = x->toks.items[r].text.ptr[index];
                        if (c == '<') depth++;
                        if (c == '>') depth--;
                    }
                }
                if (end || (depth == 0 && is_p(x->toks.items[r], ","))) {
                    StrView base = slice(x, s, r);
                    if (base.len) arena_push(x->arena, &d.inherits, base);
                    s = r + 1;
                    if (end) break;
                }
            }
        }
        d.signature = slice(x, hs, he);
        const StrView inner =
            kind == DK_EXTENSION
                ? d.name
                : ((!container.len)
                       ? d.name
                       : indexed_concat(x->arena, indexed_concat(x->arena, container, SV_LIT(".")), d.name));
        const int idx = (int)(push(x, d));
        if (body) *(Pending *)intmap_put(&x->pending, he, NULL) = (Pending){1, idx, inner};
        return body ? he - 1 : he;
    }
    if (is_kw(kw, "func") || is_kw(kw, "init") || is_kw(kw, "subscript") || is_kw(kw, "deinit") ||
        (is_word(kw, "macro") && next_sig(x, k + 1) < x->toks.len && is_name(x->toks.items[next_sig(x, k + 1)]))) {
        kind = sv_eq_cstr(w, "func")        ? DK_FUNC
               : sv_eq_cstr(w, "init")      ? DK_INIT
               : sv_eq_cstr(w, "subscript") ? DK_SUBSCRIPT
               : sv_eq_cstr(w, "deinit")    ? DK_DEINIT
                                            : DK_MACRO;
        size_t n = k;
        if (kind == DK_FUNC || kind == DK_MACRO) {
            n = next_sig(x, k + 1);
            if (n >= x->toks.len) return k;
        }
        Decl d = start(x, kind, i, n, container, is_static);
        if (kind == DK_INIT) d.name = SV_LIT("init");
        size_t q = n + 1;
        if (kind == DK_INIT && q < x->toks.len && x->toks.items[q].kind == SWIFT_TOK_OPERATOR &&
            (sv_eq_cstr(x->toks.items[q].text, "?") || sv_eq_cstr(x->toks.items[q].text, "!")))
            q++;
        if (q < x->toks.len && x->toks.items[q].kind == SWIFT_TOK_OPERATOR && x->toks.items[q].text.ptr[0] == '<')
            q = skip_balanced(x, q);
        if (q < x->toks.len && is_p(x->toks.items[q], "(")) {
            d.has_params = true;
            q = parse_params(x, q, &d.params);
        }
        bool body = false;
        const size_t he = header_end(x, q, &body);
        for (size_t r = q; r < he; r++) {
            if (is_op_tok(x->toks.items[r], "->")) {
                size_t e = he;
                for (size_t s = r + 1; s < he; s++) {
                    if (is_kw(x->toks.items[s], "where")) {
                        e = s;
                        break;
                    }
                }
                d.type = slice(x, r + 1, e);
                break;
            }
        }
        if (kind == DK_INIT) {
            d.type = container;
            if (n + 1 < x->toks.len && is_op_tok(x->toks.items[n + 1], "?"))
                d.type = indexed_concat(x->arena, d.type, SV_LIT("?"));
        }
        d.signature = slice(x, hs, he);
        const int idx = (int)(push(x, d));
        if (body) *(Pending *)intmap_put(&x->pending, he, NULL) = (Pending){2, idx, SV_LIT("")};
        return body ? he - 1 : he;
    }
    if (is_kw(kw, "var") || is_kw(kw, "let")) {
        kind = sv_eq_cstr(w, "var") ? DK_VAR : DK_LET;
        size_t n = next_sig(x, k + 1);
        size_t last = k;
        while (n < x->toks.len) {
            Indices names = {0};
            size_t q = n;
            if (is_p(x->toks.items[n], "(")) {
                q = skip_balanced(x, n);
                for (size_t r = n + 1; r + 1 < q; r++) {
                    if (is_name(x->toks.items[r])) arena_push(x->arena, &names, r);
                }
            } else if (is_name(x->toks.items[n]) || x->toks.items[n].kind == SWIFT_TOK_KEYWORD) {
                arena_push(x->arena, &names, n);
                q = n + 1;
            } else {
                break;
            }
            StrView type = {0};
            size_t init_s = 0, init_e = 0;
            bool body = false;
            size_t he = q;
            size_t eq = SIZE_MAX;
            if (q < x->toks.len && is_p(x->toks.items[q], ":")) {
                // The type: up to `=`, `{`, `,` or the end of the line at depth 0.
                size_t e = q + 1;
                int depth = 0;
                while (e < x->toks.len) {
                    Token t = x->toks.items[e];
                    if (is_p(t, "(") || is_p(t, "[")) depth++;
                    if (is_p(t, ")") || is_p(t, "]")) {
                        if (depth == 0) break;
                        depth--;
                    }
                    if (t.kind == SWIFT_TOK_OPERATOR) {
                        for (size_t index = 0; index < t.text.len; index++) {
                            char c = t.text.ptr[index];
                            if (c == '<') depth++;
                            if (c == '>' && !sv_eq_cstr(t.text, "->")) depth--;
                        }
                    }
                    if (depth <= 0 && (is_op_tok(t, "=") || is_p(t, "{") || is_p(t, ",") || is_p(t, ";") ||
                                       is_p(t, "}") || t.kind == SWIFT_TOK_NEWLINE || is_comment(t))) {
                        break;
                    }
                    e++;
                }
                type = slice(x, q + 1, e);
                he = e;
            }
            const size_t sig_end = he;
            if (he < x->toks.len && is_op_tok(x->toks.items[he], "=")) {
                eq = he;
                init_s = he + 1;
                init_e = expr_end(x, he + 1, true, false);
                he = init_e;
            } else if (he < x->toks.len && is_p(x->toks.items[he], "{")) {
                body = true;
            }
            for (size_t index = 0; index < names.len; index++) {
                size_t nt = names.items[index];
                Decl d = start(x, kind, i, nt, container, is_static);
                d.type = type;
                d.init_s = init_s;
                d.init_e = init_e;
                d.signature = slice(x, hs, sig_end);
                if (names.len > 1)
                    d.signature = indexed_concat(
                        x->arena, indexed_concat(x->arena, indexed_concat(x->arena, w, SV_LIT(" ")), d.name),
                        ((!type.len) ? SV_LIT("") : indexed_concat(x->arena, SV_LIT(": "), type)));
                const int idx = (int)(push(x, d));
                if (body) *(Pending *)intmap_put(&x->pending, he, NULL) = (Pending){2, idx, SV_LIT("")};
            }
            // The walk goes on into the initializer (closures in it are frames of their own).
            last = body ? he - 1 : eq != SIZE_MAX ? eq + 1 : he;
            if (body || eq != SIZE_MAX) break;
            if (he < x->toks.len && is_p(x->toks.items[he], ",")) {
                n = next_sig(x, he + 1);
                continue;
            }
            break;
        }
        return last > k ? last - 1 : k;
    }
    if (is_kw(kw, "case") && in_type) {
        size_t n = next_sig(x, k + 1);
        size_t last = k;
        while (n < x->toks.len && (is_name(x->toks.items[n]) || x->toks.items[n].kind == SWIFT_TOK_KEYWORD)) {
            Decl d = start(x, DK_CASE, i, n, container, true);
            size_t q = n + 1;
            if (q < x->toks.len && is_p(x->toks.items[q], "(")) {
                d.has_params = true;
                q = parse_params(x, q, &d.params);
            }
            if (q < x->toks.len && is_op_tok(x->toks.items[q], "=")) q = expr_end(x, q + 1, true, false);
            d.signature = indexed_concat(x->arena, SV_LIT("case "), slice(x, n, q));
            d.type = container;
            push(x, d);
            last = q;
            if (q < x->toks.len && is_p(x->toks.items[q], ",")) {
                n = next_sig(x, q + 1);
                continue;
            }
            break;
        }
        return last > k ? last - 1 : k;
    }
    if (is_kw(kw, "typealias") || is_kw(kw, "associatedtype")) {
        const size_t n = next_sig(x, k + 1);
        if (n >= x->toks.len) return k;
        Decl d = start(x, sv_eq_cstr(w, "typealias") ? DK_TYPEALIAS : DK_ASSOCIATEDTYPE, i, n, container, false);
        const size_t e = expr_end(x, n + 1, false, true);
        for (size_t q = n + 1; q < e; q++) {
            if (is_op_tok(x->toks.items[q], "=")) {
                d.type = slice(x, q + 1, e);
                break;
            }
        }
        d.signature = slice(x, hs, e);
        push(x, d);
        return e > k ? e - 1 : k;
    }
    if (is_kw(kw, "import") && (!container.len)) {
        size_t n = next_sig(x, k + 1);
        // import struct Foo.Bar / import Foo
        if (n < x->toks.len && x->toks.items[n].kind == SWIFT_TOK_KEYWORD && n + 1 < x->toks.len)
            n = next_sig(x, n + 1);
        if (n >= x->toks.len || !is_name(x->toks.items[n])) return k;
        Decl d = start(x, DK_IMPORT, i, n, container, false);
        size_t e = n + 1;
        while (e + 1 < x->toks.len && is_p(x->toks.items[e], ".") && is_name(x->toks.items[e + 1]))
            e += 2;
        d.signature = slice(x, hs, e);
        push(x, d);
        return e - 1;
    }
    return i;
}

static void closure_params(Extractor *x, size_t i, size_t frame) {
    size_t j = next_sig(x, i + 1);
    if (j < x->toks.len && is_p(x->toks.items[j], "[")) j = next_sig(x, skip_balanced(x, j)); // a capture list
    Bindings names = {0};
    if (j < x->toks.len && is_p(x->toks.items[j], "(")) {
        Params ps = {0};
        const size_t close = parse_params(x, j, &ps);
        size_t r = j + 1;
        for (size_t index = 0; index < ps.len; index++) {
            Param p = ps.items[index];
            for (; r < close; r++) {
                if (is_name(x->toks.items[r]) && sv_eq(x->toks.items[r].text, p.name)) break;
            }
            if (r < close) arena_push(x->arena, &names, ((Binding){r, p.type}));
        }
        j = close;
    } else {
        while (j < x->toks.len && is_name(x->toks.items[j])) {
            arena_push(x->arena, &names, ((Binding){j, SV_LIT("")}));
            j++;
            if (j < x->toks.len && is_p(x->toks.items[j], ",")) {
                j++;
                continue;
            }
            break;
        }
    }
    // throws / async / -> T before `in`
    while (j < x->toks.len && !is_kw(x->toks.items[j], "in") && x->toks.items[j].kind != SWIFT_TOK_NEWLINE &&
           !is_p(x->toks.items[j], "{") && !is_p(x->toks.items[j], "}") &&
           (is_kw(x->toks.items[j], "throws") || is_word(x->toks.items[j], "async") ||
            is_op_tok(x->toks.items[j], "->") || is_name(x->toks.items[j]) || is_p(x->toks.items[j], "?") ||
            x->toks.items[j].kind == SWIFT_TOK_OPERATOR)) {
        j++;
    }
    if (j >= x->toks.len || !is_kw(x->toks.items[j], "in")) return;
    for (size_t index = 0; index < names.len; index++) {
        Binding nt = names.items[index];
        Local l = {.body_tok = SIZE_MAX};
        l.name = unticked(x->toks.items[nt.token].text);
        l.type = nt.type;
        l.param = true;
        l.decl_tok = nt.token;
        l.scope_s = i;
        l.scope_e = open_key(frame);
        arena_push(x->arena, &x->locals, l);
    }
}

static size_t local_statement(Extractor *x, size_t i, size_t frame) {
    bool is_static = false;
    const size_t k = skip_prefix(x, i, &is_static);
    if (k >= x->toks.len) return i;
    Token kw = x->toks.items[k];
    if (is_kw(kw, "let") || is_kw(kw, "var")) {
        size_t n = next_sig(x, k + 1);
        size_t last = k;
        while (n < x->toks.len) {
            Indices names = {0};
            size_t q = n;
            if (is_p(x->toks.items[n], "(")) {
                q = skip_balanced(x, n);
                for (size_t r = n + 1; r + 1 < q; r++) {
                    if (is_name(x->toks.items[r])) arena_push(x->arena, &names, r);
                }
            } else if (is_name(x->toks.items[n])) {
                arena_push(x->arena, &names, n);
                q = n + 1;
            } else {
                break;
            }
            Local proto = {.body_tok = SIZE_MAX};
            if (q < x->toks.len && is_p(x->toks.items[q], ":")) {
                size_t e = q + 1;
                int depth = 0;
                while (e < x->toks.len) {
                    Token t = x->toks.items[e];
                    if (is_p(t, "(") || is_p(t, "[")) depth++;
                    if (is_p(t, ")") || is_p(t, "]")) {
                        if (depth == 0) break;
                        depth--;
                    }
                    if (t.kind == SWIFT_TOK_OPERATOR) {
                        for (size_t index = 0; index < t.text.len; index++) {
                            char c = t.text.ptr[index];
                            if (c == '<') depth++;
                            if (c == '>' && !sv_eq_cstr(t.text, "->")) depth--;
                        }
                    }
                    if (depth <= 0 && (is_op_tok(t, "=") || is_p(t, "{") || is_p(t, ",") || is_p(t, ";") ||
                                       is_p(t, "}") || t.kind == SWIFT_TOK_NEWLINE)) {
                        break;
                    }
                    e++;
                }
                proto.type = slice(x, q + 1, e);
                q = e;
            }
            size_t eq = SIZE_MAX;
            if (q < x->toks.len && is_op_tok(x->toks.items[q], "=")) {
                eq = q;
                proto.init_s = q + 1;
                proto.init_e = expr_end(x, q + 1, true, false);
                q = proto.init_e;
            }
            for (size_t index = 0; index < names.len; index++) {
                size_t nt = names.items[index];
                Local l = proto;
                if (names.len > 1) {
                    l.type.len = 0;
                    l.init_s = l.init_e = 0;
                }
                l.name = unticked(x->toks.items[nt].text);
                l.decl_tok = nt;
                l.scope_s = nt;
                l.scope_e = open_key(frame);
                l.doc = doc_before(x, i);
                arena_push(x->arena, &x->locals, l);
            }
            last = eq != SIZE_MAX ? eq + 1 : q;
            if (eq != SIZE_MAX) break;
            if (q < x->toks.len && is_p(x->toks.items[q], ",")) {
                n = next_sig(x, q + 1);
                continue;
            }
            break;
        }
        return last > k ? last - 1 : k;
    }
    if (is_kw(kw, "if") || is_kw(kw, "guard") || is_kw(kw, "while")) {
        // Condition bindings up to the body's `{`.
        const bool guard = is_kw(kw, "guard");
        const size_t body = expr_end(x, k + 1, false, true);
        size_t j = k + 1;
        Locals found = {0};
        while (j < body) {
            if ((is_kw(x->toks.items[j], "let") || is_kw(x->toks.items[j], "var")) && j + 1 < body &&
                is_name(x->toks.items[j + 1])) {
                Local l = {.body_tok = SIZE_MAX};
                l.name = unticked(x->toks.items[j + 1].text);
                l.decl_tok = j + 1;
                size_t q = j + 2;
                if (q < body && is_p(x->toks.items[q], ":")) {
                    size_t e = q + 1;
                    while (e < body && !is_op_tok(x->toks.items[e], "=") && !is_p(x->toks.items[e], ","))
                        e++;
                    l.type = slice(x, q + 1, e);
                    q = e;
                }
                if (q < body && is_op_tok(x->toks.items[q], "=")) {
                    l.init_s = q + 1;
                    l.init_e = expr_end(x, q + 1, true, true);
                    l.init_e = min_size(l.init_e, body);
                    l.unwrap = true;
                    q = l.init_e;
                } else if ((!l.type.len)) {
                    // `if let x {`: the outer x, unwrapped.
                    l.init_s = j + 1;
                    l.init_e = j + 2;
                    l.unwrap = true;
                }
                arena_push(x->arena, &found, l);
                j = q;
                continue;
            }
            j++;
        }
        for (size_t index = 0; index < found.len; index++) {
            Local l = found.items[index];
            if (guard) {
                l.scope_s = body;
                l.scope_e = open_key(frame);
            } else {
                l.scope_s = body;
                l.body_tok = body;
            }
            arena_push(x->arena, &x->locals, l);
        }
        return k;
    }
    if (is_kw(kw, "for")) {
        // for [case] [let] pattern in expr {
        size_t j = next_sig(x, k + 1);
        if (j < x->toks.len && is_kw(x->toks.items[j], "case")) j = next_sig(x, j + 1);
        if (j < x->toks.len && (is_kw(x->toks.items[j], "let") || is_kw(x->toks.items[j], "var")))
            j = next_sig(x, j + 1);
        Indices names = {0};
        size_t q = j;
        if (j < x->toks.len && is_p(x->toks.items[j], "(")) {
            q = skip_balanced(x, j);
            for (size_t r = j + 1; r + 1 < q; r++) {
                if (is_name(x->toks.items[r])) arena_push(x->arena, &names, r);
            }
        } else if (j < x->toks.len && is_name(x->toks.items[j])) {
            arena_push(x->arena, &names, j);
            q = j + 1;
        }
        StrView type = {0};
        if (q < x->toks.len && is_p(x->toks.items[q], ":")) {
            size_t e = q + 1;
            while (e < x->toks.len && !is_kw(x->toks.items[e], "in"))
                e++;
            type = slice(x, q + 1, e);
            q = e;
        }
        if (q >= x->toks.len || !is_kw(x->toks.items[q], "in")) return k;
        const size_t body = expr_end(x, q + 1, false, true);
        for (size_t index = 0; index < names.len; index++) {
            size_t nt = names.items[index];
            Local l = {.body_tok = SIZE_MAX};
            l.name = unticked(x->toks.items[nt].text);
            l.decl_tok = nt;
            l.type = names.len == 1 ? type : SV_LIT("");
            if (names.len == 1 && (!type.len)) {
                l.init_s = q + 1;
                l.init_e = body;
                l.element = true;
            }
            l.scope_s = body;
            l.body_tok = body;
            arena_push(x->arena, &x->locals, l);
        }
        return q;
    }
    if (is_kw(kw, "catch")) {
        const size_t body = expr_end(x, k + 1, false, true);
        Local l = {.body_tok = SIZE_MAX};
        l.name = SV_LIT("error");
        l.type = SV_LIT("Error");
        l.decl_tok = k;
        l.scope_s = body;
        l.body_tok = body;
        for (size_t j = k + 1; j < body; j++) {
            if (is_kw(x->toks.items[j], "let") && j + 1 < body && is_name(x->toks.items[j + 1])) {
                l.name = unticked(x->toks.items[j + 1].text);
                l.decl_tok = j + 1;
                l.type.len = 0;
                for (size_t r = j + 2; r + 1 < body; r++) {
                    if (is_kw(x->toks.items[r], "as")) l.type = slice(x, r + 1, body);
                }
                if ((!l.type.len)) l.type = SV_LIT("Error");
            }
        }
        arena_push(x->arena, &x->locals, l);
        return k;
    }
    // Nested functions and types are declarations of the document (no container).
    if (is_kw(kw, "func") || is_kw(kw, "struct") || is_kw(kw, "class") || is_kw(kw, "enum")) {
        const size_t before = x->out->decls.len;
        const size_t r = declaration(x, i, SV_LIT(""), false);
        for (size_t d = before; d < x->out->decls.len; d++)
            x->out->decls.items[d].depth = -1; // local
        // The function's parameters are locals of its body.
        return r;
    }
    return i;
}

static void param_locals(Extractor *x) {
    for (size_t i = 0; i < x->frames.len; i++) {
        Frame f = x->frames.items[i];
        if (f.kind != 2 || f.decl < 0) continue;
        const Decl *d = &x->out->decls.items[f.decl];
        for (size_t j = 0; j < d->params.len; j++) {
            Param p = d->params.items[j];
            Local l = {.name = p.name,
                       .type = p.type,
                       .param = true,
                       .scope_s = f.open,
                       .scope_e = f.close,
                       .decl_tok = f.open,
                       .body_tok = SIZE_MAX};
            for (size_t k = f.open; k-- > 0;) {
                Token t = x->toks.items[k];
                if (t.line < d->line) break;
                if (is_name(t) && sv_eq(t.text, p.name)) {
                    l.decl_tok = k;
                    break;
                }
            }
            arena_push(x->arena, &x->locals, l);
        }
    }
}
static void run(Extractor *x) {
    Indices stack = {0};
    bool stmt = true;
    for (size_t i = 0; i < x->toks.len; i++) {
        Token t = x->toks.items[i];
        if (t.kind == SWIFT_TOK_NEWLINE || t.kind == SWIFT_TOK_DIRECTIVE) {
            stmt = true;
            continue;
        }
        if (is_comment(t)) continue;
        size_t frame = stack.len ? stack.items[stack.len - 1] : SIZE_MAX;
        const Frame *top = stack.len ? &x->frames.items[frame] : NULL;
        int ctx = top ? (top->ch == '{' ? top->kind : -1) : 1;
        StrView container = top ? top->container : SV_LIT("");
        if (is_p(t, "{") || is_p(t, "(") || is_p(t, "[")) {
            Frame f = {.ch = t.text.ptr[0], .open = i, .close = x->toks.len, .decl = -1, .container = container};
            if (f.ch == '{') {
                const Pending *p = intmap_get(&x->pending, i);
                if (p) {
                    f.kind = p->kind;
                    f.decl = p->decl;
                    if (f.kind == 1) f.container = p->container;
                    if (f.decl >= 0) x->out->decls.items[f.decl].body_line = t.line;
                } else if (x->want_locals)
                    closure_params(x, i, x->frames.len);
            }
            arena_push(x->arena, &x->frames, f);
            *(size_t *)intmap_put(&x->frame_by_open, i, NULL) = x->frames.len - 1;
            arena_push(x->arena, &stack, x->frames.len - 1);
            stmt = f.ch == '{';
            continue;
        }
        if (is_p(t, "}") || is_p(t, ")") || is_p(t, "]")) {
            if (stack.len) {
                Frame *f = &x->frames.items[frame];
                f->close = i;
                if (f->decl >= 0) x->out->decls.items[f->decl].body_end_line = t.line;
                stack.len--;
            }
            stmt = is_p(t, "}");
            continue;
        }
        if (is_p(t, ";")) {
            stmt = true;
            continue;
        }
        if (!stmt || ctx < 0) continue;
        stmt = false;
        if (ctx == 2 || ctx == 0) {
            if (x->want_locals) i = local_statement(x, i, frame);
            continue;
        }
        size_t r = declaration(x, i, container, top && top->kind == 1);
        i = r == i && !top && x->want_locals ? local_statement(x, i, SIZE_MAX) : r;
    }
    // Resolve scope ends once all frames are closed, avoiding a scan of all
    // preceding locals on every closing bracket.
    for (size_t i = 0; i < x->locals.len; i++) {
        Local *l = &x->locals.items[i];
        if (l->body_tok != SIZE_MAX) {
            const size_t *idx = intmap_get(&x->frame_by_open, l->body_tok);
            l->scope_e = idx ? x->frames.items[*idx].close : x->toks.len;
        } else if (l->scope_e >= OPEN_BASE) {
            size_t key = l->scope_e - OPEN_BASE;
            l->scope_e = key && key <= x->frames.len ? x->frames.items[key - 1].close : x->toks.len;
        }
    }
}
void swift_extract(FileDecls *f, IndexedDocument *doc, StrView text, Tokens tokens) {
    Extractor x = {.arena = &f->arena, .text = text, .toks = tokens, .out = f, .want_locals = doc != NULL};
    intmap_init(&x.pending, sizeof(Pending));
    intmap_init(&x.frame_by_open, sizeof(size_t));
    run(&x);
    if (doc) {
        param_locals(&x);
        doc->frames = x.frames;
        doc->locals = x.locals;
    }
    intmap_free(&x.pending);
    intmap_free(&x.frame_by_open);
}
