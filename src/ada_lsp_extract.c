// Walk significant tokens only. Keep original token offsets for documentation
// and lexical scopes, including newlines and comments skipped by the walk.
#include "ada_lsp_internal.h"

typedef struct {
    Arena *arena;
    Tokens toks;
    FileDecls *out;
    bool want_locals;
    Indices sig;
    IndexedStrings lw;
    size_t pos;
    bool pending_generic;
    size_t generic_start;
    StrView display_sep;
    Locals locals;
    Frames frames;
} Extractor;

static size_t min_size(size_t a, size_t b) {
    return a < b ? a : b;
}
static StrView word(Extractor *x, size_t k) {
    return k < x->lw.len ? x->lw.items[k] : SV_LIT("");
}
static Token tok(Extractor *x, size_t k) {
    return x->toks.items[x->sig.items[min_size(k, x->sig.len - 1)]];
}
static StrView raw(Extractor *x, size_t k) {
    return k < x->sig.len ? tok(x, k).text : SV_LIT("");
}
static bool is_name(Extractor *x, size_t k) {
    return k < x->sig.len && tok(x, k).kind == TK_IDENT && !ada_reserved(word(x, k));
}
static int bracket_depth(int depth, StrView t) {
    if (sv_eq_cstr(t, "(") || sv_eq_cstr(t, "[")) return depth + 1;
    if (depth && (sv_eq_cstr(t, ")") || sv_eq_cstr(t, "]"))) return depth - 1;
    return depth;
}
static size_t skip_to(Extractor *x, size_t k, StrView what) {
    int depth = 0;
    for (; k < x->sig.len; k++) {
        StrView t = word(x, k);
        depth = bracket_depth(depth, t);
        if (!depth && sv_eq(t, what)) return k;
    }
    return x->sig.len;
}
static size_t skip_to_any(Extractor *x, size_t k, const char *const *what, size_t limit) {
    int depth = 0;
    for (; k < limit && k < x->sig.len; k++) {
        StrView t = word(x, k);
        if (!depth)
            for (size_t i = 0; what[i]; i++)
                if (sv_eq_cstr(t, what[i])) return k;
        depth = bracket_depth(depth, t);
    }
    return limit;
}
static StrView shorten(Extractor *x, StrView s, size_t max) {
    if (s.len <= max) return s;
    s.len = max;
    while (s.len && ((unsigned char)s.ptr[s.len - 1] & 0xc0) == 0x80)
        s.len--;
    if (s.len) s.len--;
    return indexed_concat(x->arena, s, SV_LIT(" ..."));
}
static StrView comment_text(StrView s) {
    if (sv_starts_with(s, SV_LIT("--"))) s = sv_tail(s, 2);
    for (int i = 0; i < 2 && s.len && s.ptr[0] == ' '; i++)
        s = sv_tail(s, 1);
    return s;
}
static StrView doc_after(Extractor *x, size_t e) {
    if (e >= x->sig.len) return SV_LIT("");
    size_t i = x->sig.items[e] + 1, n = x->toks.len;
    const Token *t = x->toks.items;
    Str out = {0};
    if (i < n && t[i].kind == TK_COMMENT) str_append(&out, comment_text(t[i++].text));
    if (i >= n || t[i].kind != TK_NEWLINE) return sv_trim(indexed_take(x->arena, &out));
    i++;
    while (i < n && t[i].kind == TK_COMMENT && (i + 1 >= n || t[i + 1].kind == TK_NEWLINE)) {
        if (out.len) str_push(&out, '\n');
        str_append(&out, comment_text(t[i].text));
        i += 2;
    }
    StrView s = indexed_take(x->arena, &out);
    while (s.len && (s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == ' '))
        s.len--;
    return s;
}
static StrView doc_before(Extractor *x, size_t k) {
    if (k >= x->sig.len) return SV_LIT("");
    const Token *t = x->toks.items;
    size_t i = x->sig.items[k];
    if (!i || t[i - 1].kind != TK_NEWLINE) return SV_LIT("");
    size_t j = i - 1, first = i;
    while (j && t[j - 1].kind == TK_COMMENT && (j == 1 || t[j - 2].kind == TK_NEWLINE)) {
        first = j - 1;
        j = first ? first - 1 : 0;
    }
    if (first == i) return SV_LIT("");
    // Leave comments that follow a semicolon with the previous declaration.
    if (j && t[j].kind == TK_NEWLINE) {
        size_t b = j - 1;
        while (b && t[b].kind == TK_COMMENT)
            b--;
        if (sv_eq_cstr(t[b].text, ";")) return SV_LIT("");
    }
    Str out = {0};
    for (; first < i; first += 2) {
        if (out.len) str_push(&out, '\n');
        str_append(&out, comment_text(t[first].text));
    }
    return indexed_take(x->arena, &out);
}
static void run(Extractor *x);
static StrView span_raw(Extractor *x, size_t a, size_t b);
static StrView doc_of(Extractor *x, size_t start, size_t end);
static Decl start_decl(Extractor *x, size_t name_k, DeclKind kind, StrView container, StrView cdisplay, int depth);
static int add(Extractor *x, Decl d);
static void add_local(Extractor *x, size_t name_k, StrView type, bool param, size_t scope_s);
static void parse_params(Extractor *x, size_t a, size_t b, Params *out, Indices *name_toks);
static bool item(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private,
                 bool member);
static void decl_list(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private,
                      bool member);
static void statements(Extractor *x, Frame *frame, StrView container, StrView cdisplay, int depth);
static void close_frame(Extractor *x, Frame f, size_t first_local);
static void parse_body(Extractor *x, int idx, size_t start, StrView key, StrView kdisplay, int depth, Params params,
                       Indices param_toks, StrView result);
static size_t dotted_name(Extractor *x, size_t k, StrView *text);
static void subprogram(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private,
                       bool member);
static void package(Extractor *x, StrView container, StrView cdisplay, int depth, bool in_private);
static size_t components(Extractor *x, size_t k, StrView key, StrView kdisplay, int depth, bool in_private);
static void discriminants(Extractor *x, size_t open, size_t close, StrView key, StrView kdisplay, int depth,
                          bool in_private);
static void type_decl(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private);
static void subtype_decl(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private);
static void object_decl(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private,
                        bool member);
static void entry(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private);
static void task_or_protected(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame,
                              bool in_private);
static void run(Extractor *x) {
    x->pos = 0;
    const size_t n = x->sig.len;
    while (x->pos < n) {
        const size_t before = x->pos;
        StrView container = {0};
        if (sv_eq_cstr(word(x, x->pos), "separate") && sv_eq_cstr(raw(x, x->pos + 1), "(")) {
            const size_t close = skip_to(x, x->pos + 1, SV_LIT(")"));
            container = indexed_lower(x->arena, span_raw(x, x->pos + 2, close - 1));
            x->display_sep = span_raw(x, x->pos + 2, close - 1);
            x->pos = close + 1;
        }
        if (sv_eq_cstr(word(x, x->pos), "private") &&
            (sv_eq_cstr(word(x, x->pos + 1), "package") || sv_eq_cstr(word(x, x->pos + 1), "procedure") ||
             sv_eq_cstr(word(x, x->pos + 1), "function") || sv_eq_cstr(word(x, x->pos + 1), "generic"))) {
            x->pos++;
        }
        if (sv_eq_cstr(word(x, x->pos), "with") || sv_eq_cstr(word(x, x->pos), "use") ||
            sv_eq_cstr(word(x, x->pos), "limited") || sv_eq_cstr(word(x, x->pos), "private")) {
            x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        } else if (!item(x, container, !container.len ? SV_LIT("") : x->display_sep, 0, NULL, false, false)) {
            x->pos++;
        }
        if (x->pos == before) x->pos++;
    }
}

static StrView span_raw(Extractor *x, size_t a, size_t b) {
    if (a >= x->sig.len || b < a) return SV_LIT("");
    b = min_size(b, x->sig.len - 1);
    Str out = {0};
    for (size_t k = a; k <= b; k++) {
        Token t = x->toks.items[x->sig.items[k]];
        if (k > a) {
            Token pt = x->toks.items[x->sig.items[k - 1]];
            bool space = pt.offset + pt.text.len < t.offset;
            if (sv_eq_cstr(t.text, ",") || sv_eq_cstr(t.text, ";") || sv_eq_cstr(t.text, ")") ||
                sv_eq_cstr(t.text, "]") || sv_eq_cstr(t.text, ".") || sv_eq_cstr(t.text, "'") ||
                sv_eq_cstr(pt.text, "(") || sv_eq_cstr(pt.text, "[") || sv_eq_cstr(pt.text, ".") ||
                sv_eq_cstr(pt.text, "'")) {
                space = false;
            }
            if (sv_eq_cstr(pt.text, ",") || sv_eq_cstr(pt.text, ";") || sv_eq_cstr(pt.text, ":") ||
                sv_eq_cstr(t.text, ":") || sv_eq_cstr(t.text, ":=") || sv_eq_cstr(pt.text, ":=") ||
                sv_eq_cstr(t.text, "=>") || sv_eq_cstr(pt.text, "=>")) {
                space = true;
            }
            if (space) str_push(&out, ' ');
        }
        str_append(&out, t.text);
    }
    return indexed_take(x->arena, &out);
}

static StrView doc_of(Extractor *x, size_t start, size_t end) {
    StrView d = doc_after(x, end);
    if (!d.len) d = doc_before(x, start);
    return d;
}

static Decl start_decl(Extractor *x, size_t name_k, DeclKind kind, StrView container, StrView cdisplay, int depth) {
    Decl d = {0};
    d.kind = kind;
    Token t = tok(x, name_k);
    d.name = t.text;
    d.lname = indexed_lower(x->arena, d.name);
    d.line = t.line;
    d.col = t.col;
    d.end_col = t.col + (int)(t.text.len);
    d.end_line = t.line;
    d.container = container;
    d.display_container = cdisplay;
    d.depth = depth;
    return d;
}

static int add(Extractor *x, Decl d) {
    if (!x->out->unit.len && !d.container.len && (ada_package_kind(d.kind) || ada_subprogram_kind(d.kind))) {
        x->out->unit = d.lname;
    }
    arena_push(x->arena, &x->out->decls, d);
    return (int)(x->out->decls.len) - 1;
}

static void add_local(Extractor *x, size_t name_k, StrView type, bool param, size_t scope_s) {
    if (!x->want_locals) return;
    Local l = {0};
    l.name = tok(x, name_k).text;
    l.lname = indexed_lower(x->arena, l.name);
    l.type = type;
    l.param = param;
    l.decl_tok = x->sig.items[name_k];
    l.scope_s = scope_s;
    arena_push(x->arena, &x->locals, l);
}

static void parse_params(Extractor *x, size_t a, size_t b, Params *out, Indices *name_toks) {
    size_t k = a;
    while (k <= b && k < x->sig.len) {
        size_t e = min_size(skip_to(x, k, SV_LIT(";")), b + 1);
        const size_t colon = skip_to_any(x, k, (const char *[]){":", NULL}, e);
        if (colon >= e) {
            k = e + 1;
            continue;
        }
        Indices names = {0};
        for (size_t q = k; q < colon; q++) {
            if (!sv_eq_cstr(raw(x, q), ",")) arena_push(x->arena, &names, q);
        }
        size_t q = colon + 1;
        StrView mode = {0};
        while (q < e &&
               (sv_eq_cstr(word(x, q), "in") || sv_eq_cstr(word(x, q), "out") || sv_eq_cstr(word(x, q), "aliased"))) {
            mode = indexed_concat(x->arena, mode,
                                  indexed_concat(x->arena, (!mode.len ? SV_LIT("") : SV_LIT(" ")), word(x, q)));
            q++;
        }
        const size_t assign = skip_to_any(x, q, (const char *[]){":=", NULL}, e);
        const StrView type = span_raw(x, q, assign - 1);
        const StrView def = assign < e ? span_raw(x, assign + 1, e - 1) : SV_LIT("");
        for (size_t j_ = 0; j_ < names.len; j_++) {
            size_t nk = names.items[j_];
            Param p = {0};
            p.name = raw(x, nk);
            p.mode = mode;
            p.type = type;
            p.def = shorten(x, def, 60);
            arena_push(x->arena, out, p);
            if (name_toks) arena_push(x->arena, name_toks, nk);
        }
        k = e + 1;
    }
}

static bool item(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private,
                 bool member) {
    if (x->pos >= x->sig.len) return false;
    StrView w = word(x, x->pos);
    if (sv_eq_cstr(w, "begin") || sv_eq_cstr(w, "end") || sv_eq_cstr(w, "private") || sv_eq_cstr(w, "exception"))
        return false;
    if (sv_eq_cstr(w, "pragma") || sv_eq_cstr(w, "use") || sv_eq_cstr(w, "with") || sv_eq_cstr(w, "limited")) {
        x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        return true;
    }
    if (sv_eq_cstr(w, "for")) {
        const size_t use = skip_to(x, x->pos, SV_LIT("use"));
        if (sv_eq_cstr(word(x, use + 1), "record")) {
            size_t k = use + 2;
            while (k < x->sig.len && !(sv_eq_cstr(word(x, k), "end") && sv_eq_cstr(word(x, k + 1), "record")))
                k++;
            x->pos = skip_to(x, k, SV_LIT(";")) + 1;
        } else {
            x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        }
        return true;
    }
    if (sv_eq_cstr(w, "overriding")) {
        x->pos++;
        return true;
    }
    if (sv_eq_cstr(w, "not") && sv_eq_cstr(word(x, x->pos + 1), "overriding")) {
        x->pos += 2;
        return true;
    }
    if (sv_eq_cstr(w, "generic")) {
        x->generic_start = x->pos;
        x->pos++;
        while (x->pos < x->sig.len) {
            StrView g = word(x, x->pos);
            if (sv_eq_cstr(g, "procedure") || sv_eq_cstr(g, "function") || sv_eq_cstr(g, "package")) break;
            x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        }
        x->pending_generic = true;
        return true;
    }
    if (sv_eq_cstr(w, "procedure") || sv_eq_cstr(w, "function")) {
        subprogram(x, container, cdisplay, depth, frame, in_private, member);
        return true;
    }
    if (sv_eq_cstr(w, "package")) {
        package(x, container, cdisplay, depth, in_private);
        return true;
    }
    if (sv_eq_cstr(w, "type")) {
        type_decl(x, container, cdisplay, depth, frame, in_private);
        return true;
    }
    if (sv_eq_cstr(w, "subtype")) {
        subtype_decl(x, container, cdisplay, depth, frame, in_private);
        return true;
    }
    if (sv_eq_cstr(w, "task") || sv_eq_cstr(w, "protected")) {
        task_or_protected(x, container, cdisplay, depth, frame, in_private);
        return true;
    }
    if (sv_eq_cstr(w, "entry")) {
        entry(x, container, cdisplay, depth, frame, in_private);
        return true;
    }
    if (is_name(x, x->pos) && (sv_eq_cstr(raw(x, x->pos + 1), ":") || sv_eq_cstr(raw(x, x->pos + 1), ","))) {
        object_decl(x, container, cdisplay, depth, frame, in_private, member);
        return true;
    }
    x->pending_generic = false;
    x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
    return true;
}

static void decl_list(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private,
                      bool member) {
    while (x->pos < x->sig.len) {
        const size_t before = x->pos;
        if (!item(x, container, cdisplay, depth, frame, in_private, member)) return;
        if (x->pos == before) x->pos++;
    }
}

static void statements(Extractor *x, Frame *frame, StrView container, StrView cdisplay, int depth) {
    int nest = 0, paren = 0;
    while (x->pos < x->sig.len) {
        StrView w = word(x, x->pos);
        if (sv_eq_cstr(w, "(") || sv_eq_cstr(w, "[")) {
            paren++;
        } else if (sv_eq_cstr(w, ")") || sv_eq_cstr(w, "]")) {
            if (paren > 0) paren--;
        } else if (paren > 0) {
            // inside an expression: if/case/declare expressions have no `end`
        } else if (sv_eq_cstr(w, "declare")) {
            x->pos++;
            decl_list(x, container, cdisplay, depth, frame, false, false);
            continue; // at the block's `begin`
        } else if (sv_eq_cstr(w, "begin") || sv_eq_cstr(w, "if") || sv_eq_cstr(w, "case") || sv_eq_cstr(w, "select") ||
                   sv_eq_cstr(w, "loop") || sv_eq_cstr(w, "do")) {
            nest++;
        } else if (sv_eq_cstr(w, "end")) {
            StrView nx = word(x, x->pos + 1);
            if (sv_eq_cstr(nx, "if") || sv_eq_cstr(nx, "case") || sv_eq_cstr(nx, "select") || sv_eq_cstr(nx, "loop") ||
                sv_eq_cstr(nx, "return") || sv_eq_cstr(nx, "record")) {
                nest--;
                x->pos += 2;
                continue;
            }
            if (nest == 0) {
                x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
                return;
            }
            nest--;
        } else if (frame && x->want_locals && sv_eq_cstr(w, "for") && is_name(x, x->pos + 1) &&
                   (sv_eq_cstr(word(x, x->pos + 2), "in") || sv_eq_cstr(word(x, x->pos + 2), "of"))) {
            add_local(x, x->pos + 1, SV_LIT(""), false, x->sig.items[x->pos]);
        } else if (frame && x->want_locals && sv_eq_cstr(w, "return") && is_name(x, x->pos + 1) &&
                   sv_eq_cstr(raw(x, x->pos + 2), ":")) {
            const size_t e = skip_to_any(x, x->pos + 3, (const char *[]){"do", ";", ":=", NULL}, x->sig.len);
            size_t q = x->pos + 3;
            while (sv_eq_cstr(word(x, q), "aliased") || sv_eq_cstr(word(x, q), "constant"))
                q++;
            add_local(x, x->pos + 1, span_raw(x, q, e - 1), false, x->sig.items[x->pos]);
        } else if (frame && x->want_locals && sv_eq_cstr(w, "when") && is_name(x, x->pos + 1) &&
                   sv_eq_cstr(raw(x, x->pos + 2), ":")) {
            add_local(x, x->pos + 1, SV_LIT("Ada.Exceptions.Exception_Occurrence"), false, x->sig.items[x->pos]);
        }
        x->pos++;
    }
}

static void close_frame(Extractor *x, Frame f, size_t first_local) {
    f.e = x->sig.items[min_size(x->pos == 0 ? 0 : x->pos - 1, x->sig.len - 1)];
    for (size_t i = first_local; i < x->locals.len; i++) {
        if (x->locals.items[i].scope_e == 0) x->locals.items[i].scope_e = f.e;
    }
    arena_push(x->arena, &x->frames, f);
}

static void parse_body(Extractor *x, int idx, size_t start, StrView key, StrView kdisplay, int depth, Params params,
                       Indices param_toks, StrView result) {
    Frame f = {0};
    f.s = x->sig.items[start];
    f.key = key;
    f.result = result;
    f.decl = idx;
    const size_t first_local = x->locals.len;
    for (size_t i = 0; i < params.len && i < param_toks.len; i++) {
        add_local(x, param_toks.items[i], params.items[i].type, true, f.s);
    }
    decl_list(x, key, kdisplay, depth + 1, &f, false, false);
    if (sv_eq_cstr(word(x, x->pos), "begin")) {
        x->pos++;
        statements(x, &f, key, kdisplay, depth + 1);
    } else if (sv_eq_cstr(word(x, x->pos), "end")) {
        x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
    }
    if (idx >= 0) x->out->decls.items[(size_t)(idx)].end_line = tok(x, x->pos == 0 ? 0 : x->pos - 1).line;
    close_frame(x, f, first_local);
}

static size_t dotted_name(Extractor *x, size_t k, StrView *text) {
    *text = raw(x, k);
    while (sv_eq_cstr(raw(x, k + 1), ".") && k + 2 < x->sig.len &&
           (is_name(x, k + 2) || tok(x, k + 2).kind == TK_STRING)) {
        *text = indexed_concat(x->arena, *text, indexed_concat(x->arena, SV_LIT("."), raw(x, k + 2)));
        k += 2;
    }
    return k;
}

static void subprogram(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private,
                       bool member) {
    const bool generic = x->pending_generic;
    x->pending_generic = false;
    const size_t start = generic ? x->generic_start : x->pos;
    const size_t kw = x->pos;
    const bool is_function = sv_eq_cstr(word(x, x->pos), "function");
    StrView full = {0};
    const size_t name_k = dotted_name(x, x->pos + 1, &full);
    size_t q = name_k + 1;
    Decl d = start_decl(x, name_k, is_function ? DK_FUNCTION : DK_PROCEDURE, container, cdisplay, depth);
    if (sv_find_char(full, '.', 0) != SV_NPOS) { // a child unit: `procedure Pkg.Child`
        d.display_container = ada_prefix(full);
        d.container = indexed_lower(x->arena, d.display_container);
    }
    if (tok(x, name_k).kind == TK_STRING) d.lname = indexed_lower(x->arena, d.name);
    d.member = member;
    d.in_private = in_private;
    d.generic = generic;
    Indices param_toks = {0};
    if (sv_eq_cstr(raw(x, q), "(")) {
        const size_t close = skip_to(x, q, SV_LIT(")"));
        parse_params(x, q + 1, close - 1, &d.params, &param_toks);
        d.has_params = true;
        q = close + 1;
    }
    if (is_function && sv_eq_cstr(word(x, q), "return")) {
        const size_t e = skip_to_any(x, q + 1, (const char *[]){";", "is", "with", "renames", NULL}, x->sig.len);
        d.type = span_raw(x, q + 1, e - 1);
        q = e;
    }
    d.signature = span_raw(x, kw, q - 1);
    if (d.params.len) d.first = ada_last_segment(ada_nominal(x->arena, d.params.items[0].type));
    if (sv_eq_cstr(word(x, q), "with")) q = skip_to_any(x, q, (const char *[]){"is", ";", NULL}, x->sig.len);
    if (sv_eq_cstr(word(x, q), "is") && !sv_eq_cstr(word(x, q + 1), "abstract") &&
        !sv_eq_cstr(word(x, q + 1), "null") && !sv_eq_cstr(word(x, q + 1), "separate") &&
        !sv_eq_cstr(word(x, q + 1), "new") && !sv_eq_cstr(raw(x, q + 1), "(")) {
        // A body.
        d.body = true;
        d.doc = doc_before(x, start);
        const int idx = add(x, d);
        x->pos = q + 1;
        parse_body(x, idx, start, ada_join(x->arena, d.container, d.lname),
                   ada_join(x->arena, d.display_container, d.name), depth, d.params, param_toks, d.type);
        return;
    }
    if (sv_eq_cstr(word(x, q), "is") && sv_eq_cstr(word(x, q + 1), "new")) {
        const size_t e = skip_to_any(x, q + 2, (const char *[]){"(", ";", "with", NULL}, x->sig.len);
        d.type = span_raw(x, q + 2, e - 1);
    }
    const size_t e = skip_to(x, q, SV_LIT(";"));
    if (frame && !x->want_locals && !member) {
        // Nested in a body of an indexed file: not worth the index.
    }
    d.doc = doc_of(x, start, e);
    d.end_line = tok(x, e).line;
    add(x, d);
    x->pos = e + 1;
}

static void package(Extractor *x, StrView container, StrView cdisplay, int depth, bool in_private) {
    const bool generic = x->pending_generic;
    x->pending_generic = false;
    const size_t start = generic ? x->generic_start : x->pos;
    size_t q = x->pos + 1;
    const bool body = sv_eq_cstr(word(x, q), "body");
    if (body) q++;
    StrView full = {0};
    const size_t name_k = dotted_name(x, q, &full);
    q = name_k + 1;
    Decl d = start_decl(x, name_k, DK_PACKAGE, container, cdisplay, depth);
    if (sv_find_char(full, '.', 0) != SV_NPOS) {
        d.display_container = ada_prefix(full);
        d.container = indexed_lower(x->arena, d.display_container);
    }
    d.body = body;
    d.generic = generic;
    d.in_private = in_private;
    if (sv_eq_cstr(word(x, q), "renames")) {
        const size_t e = skip_to(x, q, SV_LIT(";"));
        d.kind = DK_INSTANCE;
        d.type = span_raw(x, q + 1, e - 1);
        d.signature = span_raw(x, x->pos, e - 1);
        d.doc = doc_of(x, start, e);
        add(x, d);
        x->pos = e + 1;
        return;
    }
    if (sv_eq_cstr(word(x, q), "with")) q = skip_to(x, q, SV_LIT("is"));
    if (!sv_eq_cstr(word(x, q), "is")) {
        x->pos = skip_to(x, q, SV_LIT(";")) + 1;
        return;
    }
    if (sv_eq_cstr(word(x, q + 1), "new")) {
        const size_t e = skip_to(x, q, SV_LIT(";"));
        const size_t g = skip_to_any(x, q + 2, (const char *[]){"(", ";", "with", NULL}, x->sig.len);
        d.kind = DK_INSTANCE;
        d.type = span_raw(x, q + 2, g - 1);
        d.signature = shorten(x, span_raw(x, x->pos, e - 1), 200);
        d.doc = doc_of(x, start, e);
        add(x, d);
        x->pos = e + 1;
        return;
    }
    if (sv_eq_cstr(word(x, q + 1), "separate")) {
        x->pos = skip_to(x, q, SV_LIT(";")) + 1;
        return;
    }
    d.signature = span_raw(x, x->pos, q - 1);
    if (!body) {
        // GNATdoc: a package's comment follows its `is` (then a blank line), else precedes it.
        StrView after = doc_after(x, q);
        if (after.len) {
            size_t i = x->sig.items[q] + 1;
            while (i < x->toks.len && x->toks.items[i].kind != TK_NEWLINE)
                i++;
            i++;
            while (i + 1 < x->toks.len && x->toks.items[i].kind == TK_COMMENT)
                i += 2;
            if (i < x->toks.len && x->toks.items[i].kind != TK_NEWLINE) after.len = 0;
        }
        d.doc = !after.len ? doc_before(x, start) : after;
    }
    const int idx = add(x, d);
    const StrView key = ada_join(x->arena, d.container, d.lname);
    const StrView kdisplay = ada_join(x->arena, d.display_container, d.name);
    x->pos = q + 1;
    decl_list(x, key, kdisplay, depth + 1, NULL, false, false);
    if (!body && sv_eq_cstr(word(x, x->pos), "private")) {
        x->pos++;
        decl_list(x, key, kdisplay, depth + 1, NULL, true, false);
    }
    if (sv_eq_cstr(word(x, x->pos), "begin")) {
        Frame f = {0};
        f.s = x->sig.items[start];
        f.key = key;
        f.decl = idx;
        const size_t first_local = x->locals.len;
        x->pos++;
        statements(x, &f, key, kdisplay, depth + 1);
        close_frame(x, f, first_local);
    } else if (sv_eq_cstr(word(x, x->pos), "end")) {
        x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
    }
    x->out->decls.items[(size_t)(idx)].end_line = tok(x, x->pos == 0 ? 0 : x->pos - 1).line;
}

static size_t components(Extractor *x, size_t k, StrView key, StrView kdisplay, int depth, bool in_private) {
    int cases = 0;
    while (k < x->sig.len) {
        StrView w = word(x, k);
        if (sv_eq_cstr(w, "end")) {
            if (sv_eq_cstr(word(x, k + 1), "case")) {
                cases--;
                k = skip_to(x, k, SV_LIT(";")) + 1;
                continue;
            }
            return k;
        }
        if (sv_eq_cstr(w, "case")) {
            cases++;
            k = skip_to(x, k, SV_LIT("is")) + 1;
            continue;
        }
        if (sv_eq_cstr(w, "when")) {
            k = skip_to(x, k, SV_LIT("=>")) + 1;
            continue;
        }
        if (is_name(x, k) && (sv_eq_cstr(raw(x, k + 1), ":") || sv_eq_cstr(raw(x, k + 1), ","))) {
            const size_t e = skip_to(x, k, SV_LIT(";"));
            const size_t colon = skip_to_any(x, k, (const char *[]){":", NULL}, e);
            size_t q = colon + 1;
            while (sv_eq_cstr(word(x, q), "aliased"))
                q++;
            const size_t assign = skip_to_any(x, q, (const char *[]){":=", NULL}, e);
            const StrView type = span_raw(x, q, assign - 1);
            const StrView doc = doc_of(x, k, e);
            for (size_t nk = k; nk < colon; nk++) {
                if (sv_eq_cstr(raw(x, nk), ",")) continue;
                Decl c = start_decl(x, nk, DK_COMPONENT, key, kdisplay, depth);
                c.type = type;
                c.member = true;
                c.in_private = in_private;
                c.signature = indexed_concat(
                    x->arena, indexed_concat(x->arena, indexed_concat(x->arena, c.name, SV_LIT(" : ")), type),
                    (assign < e
                         ? indexed_concat(x->arena, SV_LIT(" := "), shorten(x, span_raw(x, assign + 1, e - 1), 60))
                         : SV_LIT("")));
                c.doc = doc;
                add(x, c);
            }
            k = e + 1;
            continue;
        }
        k = skip_to(x, k, SV_LIT(";")) + 1;
    }
    (void)cases;
    return x->sig.len;
}

static void discriminants(Extractor *x, size_t open, size_t close, StrView key, StrView kdisplay, int depth,
                          bool in_private) {
    if (sv_eq_cstr(raw(x, open + 1), "<>")) return;
    Params ps = {0};
    Indices toks = {0};
    parse_params(x, open + 1, close - 1, &ps, &toks);
    for (size_t i = 0; i < ps.len && i < toks.len; i++) {
        Decl c = start_decl(x, toks.items[i], DK_COMPONENT, key, kdisplay, depth);
        c.type = ps.items[i].type;
        c.member = true;
        c.in_private = in_private;
        c.signature = indexed_concat(x->arena, ada_param_text(x->arena, ps.items[i]), SV_LIT(" (discriminant)"));
        add(x, c);
    }
}

static void type_decl(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private) {
    const size_t start = x->pos;
    const size_t name_k = x->pos + 1;
    size_t q = x->pos + 2;
    x->pending_generic = false;
    if (!is_name(x, name_k)) {
        x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        return;
    }
    Decl d = start_decl(x, name_k, DK_TYPE, container, cdisplay, depth);
    d.in_private = in_private;
    const StrView key = ada_join(x->arena, container, d.lname);
    const StrView kdisplay = ada_join(x->arena, cdisplay, d.name);
    size_t disc_open = 0, disc_close = 0;
    if (sv_eq_cstr(raw(x, q), "(")) {
        disc_open = q;
        disc_close = skip_to(x, q, SV_LIT(")"));
        q = disc_close + 1;
    }
    if (!sv_eq_cstr(word(x, q), "is")) { // an incomplete declaration: the full one follows
        x->pos = skip_to(x, q, SV_LIT(";")) + 1;
        return;
    }
    q++;
    while (sv_eq_cstr(word(x, q), "abstract") || sv_eq_cstr(word(x, q), "tagged") ||
           sv_eq_cstr(word(x, q), "limited") || sv_eq_cstr(word(x, q), "synchronized")) {
        if (sv_eq_cstr(word(x, q), "tagged")) d.tagged = true;
        q++;
    }
    size_t e = 0;
    size_t sig_end = 0;
    Decls values = {0};
    StrView w = word(x, q);
    if (sv_eq_cstr(raw(x, q), ";")) { // `type T is tagged;`
        x->pos = q + 1;
        return;
    }
    if (sv_eq_cstr(w, "(")) {
        d.def = SV_LIT("enum");
        const size_t close = skip_to(x, q, SV_LIT(")"));
        for (size_t k = q + 1; k < close; k++) {
            if (!is_name(x, k)) continue; // `,`, and character literals (`type Hex is ('0', 'A')`)
            Decl v = start_decl(x, k, DK_VALUE, container, cdisplay, depth + 1);
            v.enum_of = key;
            v.type = d.name;
            v.in_private = in_private;
            v.signature = indexed_concat(x->arena, indexed_concat(x->arena, v.name, SV_LIT(" : ")), d.name);
            arena_push(x->arena, &values, v);
        }
        e = skip_to(x, close, SV_LIT(";"));
        sig_end = close;
    } else if (sv_eq_cstr(w, "record") || (sv_eq_cstr(w, "null") && sv_eq_cstr(word(x, q + 1), "record"))) {
        d.def = SV_LIT("record");
        if (sv_eq_cstr(w, "record")) {
            const int idx = add(x, d);
            if (disc_open) discriminants(x, disc_open, disc_close, key, kdisplay, depth + 1, in_private);
            const size_t end_k = components(x, q + 1, key, kdisplay, depth + 1, in_private);
            e = skip_to(x, end_k, SV_LIT(";"));
            Decl *dd = &x->out->decls.items[(size_t)(idx)];
            dd->signature = indexed_concat(x->arena, span_raw(x, start, q), SV_LIT(" ... end record"));
            dd->doc = doc_of(x, start, e);
            dd->end_line = tok(x, e).line;
            x->pos = e + 1;
            return;
        }
        e = skip_to(x, q, SV_LIT(";"));
        sig_end = e - 1;
    } else if (sv_eq_cstr(w, "new")) {
        d.def = SV_LIT("derived");
        const size_t pe =
            skip_to_any(x, q + 1, (const char *[]){"with", ";", "and", "range", "digits", "delta", NULL}, x->sig.len);
        d.parent = span_raw(x, q + 1, pe - 1);
        q = pe;
        while (sv_eq_cstr(word(x, q), "and"))
            q = skip_to_any(x, q + 1, (const char *[]){"with", ";", "and", NULL}, x->sig.len);
        if (sv_eq_cstr(word(x, q), "with")) {
            d.tagged = true;
            if (sv_eq_cstr(word(x, q + 1), "record")) {
                const int idx = add(x, d);
                if (disc_open) discriminants(x, disc_open, disc_close, key, kdisplay, depth + 1, in_private);
                const size_t end_k = components(x, q + 2, key, kdisplay, depth + 1, in_private);
                e = skip_to(x, end_k, SV_LIT(";"));
                Decl *dd = &x->out->decls.items[(size_t)(idx)];
                dd->signature = indexed_concat(x->arena, span_raw(x, start, q + 1), SV_LIT(" ... end record"));
                dd->doc = doc_of(x, start, e);
                dd->end_line = tok(x, e).line;
                x->pos = e + 1;
                return;
            }
            if (sv_eq_cstr(word(x, q + 1), "private")) d.def = SV_LIT("private");
        }
        e = skip_to(x, q, SV_LIT(";"));
        sig_end = e - 1;
    } else if (sv_eq_cstr(w, "private")) {
        d.def = SV_LIT("private");
        e = skip_to(x, q, SV_LIT(";"));
        sig_end = e - 1;
    } else if (sv_eq_cstr(w, "access") || (sv_eq_cstr(w, "not") && sv_eq_cstr(word(x, q + 2), "access"))) {
        d.def = SV_LIT("access");
        size_t a = sv_eq_cstr(w, "not") ? q + 3 : q + 1;
        while (sv_eq_cstr(word(x, a), "all") || sv_eq_cstr(word(x, a), "constant"))
            a++;
        if (!sv_eq_cstr(word(x, a), "procedure") && !sv_eq_cstr(word(x, a), "function") &&
            !sv_eq_cstr(word(x, a), "protected")) {
            const size_t ae = skip_to_any(x, a, (const char *[]){";", "with", NULL}, x->sig.len);
            d.designated = span_raw(x, a, ae - 1);
        }
        e = skip_to(x, q, SV_LIT(";"));
        sig_end = e - 1;
    } else if (sv_eq_cstr(w, "array")) {
        d.def = SV_LIT("array");
        e = skip_to(x, q, SV_LIT(";"));
        const size_t of = skip_to_any(x, q, (const char *[]){"of", NULL}, e);
        if (of < e) {
            size_t a = of + 1;
            while (sv_eq_cstr(word(x, a), "aliased"))
                a++;
            const size_t ae = skip_to_any(x, a, (const char *[]){"with", ":=", NULL}, e);
            d.element = span_raw(x, a, ae - 1);
        }
        sig_end = e - 1;
    } else if (sv_eq_cstr(w, "interface") || ((sv_eq_cstr(w, "limited") || sv_eq_cstr(w, "task") ||
                                               sv_eq_cstr(w, "protected") || sv_eq_cstr(w, "synchronized")) &&
                                              sv_eq_cstr(word(x, q + 1), "interface"))) {
        d.def = SV_LIT("interface");
        d.tagged = true;
        e = skip_to(x, q, SV_LIT(";"));
        sig_end = e - 1;
    } else {
        d.def = SV_LIT("scalar");
        e = skip_to(x, q, SV_LIT(";"));
        sig_end = e - 1;
    }
    const size_t with = skip_to_any(x, start, (const char *[]){"with", NULL}, sig_end + 1);
    if (with <= sig_end && !sv_eq_cstr(d.def, "derived") && !sv_eq_cstr(d.def, "private")) sig_end = with - 1;
    if (sv_eq_cstr(d.def, "derived") || sv_eq_cstr(d.def, "private")) {
        // `with private` / `with null record` stay; aspects after them go.
        size_t k2 = skip_to_any(x, start, (const char *[]){"with", NULL}, sig_end + 1);
        if (k2 <= sig_end && !sv_eq_cstr(word(x, k2 + 1), "private") && !sv_eq_cstr(word(x, k2 + 1), "null") &&
            !sv_eq_cstr(word(x, k2 + 1), "record"))
            sig_end = k2 - 1;
        else if (k2 <= sig_end) {
            const size_t k3 = skip_to_any(x, k2 + 1, (const char *[]){"with", NULL}, sig_end + 1);
            if (k3 <= sig_end) sig_end = k3 - 1;
        }
    }
    d.signature = shorten(x, span_raw(x, start, sig_end), 400);
    d.doc = doc_of(x, start, e);
    d.end_line = tok(x, e).line;
    (void)frame;
    add(x, d);
    if (disc_open) discriminants(x, disc_open, disc_close, key, kdisplay, depth + 1, in_private);
    for (size_t j_ = 0; j_ < values.len; j_++) {
        Decl v = values.items[j_];
        v.doc = SV_LIT("");
        add(x, v);
    }
    x->pos = e + 1;
}

static void subtype_decl(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private) {
    const size_t start = x->pos;
    x->pending_generic = false;
    if (!is_name(x, x->pos + 1) || !sv_eq_cstr(word(x, x->pos + 2), "is")) {
        x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        return;
    }
    Decl d = start_decl(x, x->pos + 1, DK_SUBTYPE, container, cdisplay, depth);
    d.in_private = in_private;
    const size_t e = skip_to(x, x->pos, SV_LIT(";"));
    size_t q = x->pos + 3;
    const size_t te = skip_to_any(x, q, (const char *[]){"with", ";", NULL}, e + 1);
    d.type = span_raw(x, q, te - 1);
    d.signature = shorten(x, span_raw(x, start, te - 1), 300);
    d.doc = doc_of(x, start, e);
    d.end_line = tok(x, e).line;
    (void)frame;
    add(x, d);
    x->pos = e + 1;
}

static void object_decl(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private,
                        bool member) {
    x->pending_generic = false;
    const size_t start = x->pos;
    const size_t e = skip_to(x, x->pos, SV_LIT(";"));
    const size_t colon = skip_to_any(x, x->pos, (const char *[]){":", NULL}, e);
    Indices names = {0};
    for (size_t k = x->pos; k < colon; k++) {
        if (is_name(x, k)) arena_push(x->arena, &names, k);
    }
    size_t q = colon + 1;
    bool constant = false;
    while (sv_eq_cstr(word(x, q), "aliased") || sv_eq_cstr(word(x, q), "constant")) {
        if (sv_eq_cstr(word(x, q), "constant")) constant = true;
        q++;
    }
    DeclKind kind = constant ? DK_CONSTANT : DK_OBJECT;
    StrView type = {0};
    size_t te = skip_to_any(x, q, (const char *[]){":=", "renames", "with", NULL}, e);
    if (sv_eq_cstr(word(x, q), "exception")) {
        kind = DK_EXCEPTION;
    } else {
        type = span_raw(x, q, te - 1);
    }
    if (frame) {
        for (size_t j_ = 0; j_ < names.len; j_++) {
            size_t nk = names.items[j_];
            add_local(x, nk, type, false, x->sig.items[start]);
        }
        x->pos = e + 1;
        return;
    }
    const StrView doc = doc_of(x, start, e);
    for (size_t j_ = 0; j_ < names.len; j_++) {
        size_t nk = names.items[j_];
        Decl d = start_decl(x, nk, kind, container, cdisplay, depth);
        d.type = type;
        d.member = member;
        d.in_private = in_private;
        if (kind == DK_EXCEPTION) {
            d.signature = indexed_concat(x->arena, d.name, SV_LIT(" : exception"));
        } else {
            StrView sig = indexed_concat(x->arena,
                                         indexed_concat(x->arena, indexed_concat(x->arena, d.name, SV_LIT(" :")),
                                                        constant ? SV_LIT(" constant") : SV_LIT("")),
                                         (!type.len ? SV_LIT("") : indexed_concat(x->arena, SV_LIT(" "), type)));
            if (te < e && sv_eq_cstr(word(x, te), ":="))
                sig = indexed_concat(
                    x->arena, sig,
                    indexed_concat(x->arena, SV_LIT(" := "), shorten(x, span_raw(x, te + 1, e - 1), 80)));
            if (te < e && sv_eq_cstr(word(x, te), "renames"))
                sig = indexed_concat(
                    x->arena, sig,
                    indexed_concat(x->arena, SV_LIT(" renames "), shorten(x, span_raw(x, te + 1, e - 1), 80)));
            d.signature = sig;
        }
        d.doc = doc;
        d.end_line = tok(x, e).line;
        add(x, d);
    }
    x->pos = e + 1;
}

static void entry(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame, bool in_private) {
    x->pending_generic = false;
    const size_t start = x->pos;
    if (!is_name(x, x->pos + 1)) {
        x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        return;
    }
    Decl d = start_decl(x, x->pos + 1, DK_ENTRY, container, cdisplay, depth);
    d.member = true;
    d.in_private = in_private;
    size_t q = x->pos + 2;
    Indices param_toks = {0};
    // A family index `(for I in ...)` or `(1 .. 3)` then the formal part.
    while (sv_eq_cstr(raw(x, q), "(")) {
        const size_t close = skip_to(x, q, SV_LIT(")"));
        const size_t colon = skip_to_any(x, q + 1, (const char *[]){":", NULL}, close);
        if (colon < close && !sv_eq_cstr(word(x, q + 1), "for")) {
            d.params.len = 0;
            param_toks.len = 0;
            parse_params(x, q + 1, close - 1, &d.params, &param_toks);
            d.has_params = true;
        }
        q = close + 1;
    }
    d.signature = span_raw(x, start, q - 1);
    if (sv_eq_cstr(word(x, q), "when")) q = skip_to_any(x, q, (const char *[]){"is", ";", NULL}, x->sig.len);
    if (sv_eq_cstr(word(x, q), "with")) q = skip_to_any(x, q, (const char *[]){"is", ";", NULL}, x->sig.len);
    if (sv_eq_cstr(word(x, q), "is")) {
        d.body = true;
        const int idx = add(x, d);
        x->pos = q + 1;
        parse_body(x, idx, start, ada_join(x->arena, container, d.lname), ada_join(x->arena, cdisplay, d.name), depth,
                   d.params, param_toks, SV_LIT(""));
        return;
    }
    const size_t e = skip_to(x, q, SV_LIT(";"));
    d.doc = doc_of(x, start, e);
    (void)frame;
    add(x, d);
    x->pos = e + 1;
}

static void task_or_protected(Extractor *x, StrView container, StrView cdisplay, int depth, Frame *frame,
                              bool in_private) {
    x->pending_generic = false;
    const size_t start = x->pos;
    const bool is_task = sv_eq_cstr(word(x, x->pos), "task");
    size_t q = x->pos + 1;
    const bool body = sv_eq_cstr(word(x, q), "body");
    if (body) q++;
    if (sv_eq_cstr(word(x, q), "type")) q++;
    if (!is_name(x, q)) {
        x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        return;
    }
    Decl d = start_decl(x, q, is_task ? DK_TASK : DK_PROTECTED, container, cdisplay, depth);
    d.in_private = in_private;
    d.body = body;
    d.def = is_task ? SV_LIT("task") : SV_LIT("protected");
    const StrView key = ada_join(x->arena, container, d.lname);
    const StrView kdisplay = ada_join(x->arena, cdisplay, d.name);
    q++;
    if (sv_eq_cstr(raw(x, q), "(")) q = skip_to(x, q, SV_LIT(")")) + 1;
    if (sv_eq_cstr(word(x, q), "with")) q = skip_to_any(x, q, (const char *[]){"is", ";", NULL}, x->sig.len);
    if (sv_eq_cstr(raw(x, q), ";")) {
        d.signature = span_raw(x, start, q - 1);
        d.doc = doc_of(x, start, q);
        add(x, d);
        x->pos = q + 1;
        return;
    }
    if (!sv_eq_cstr(word(x, q), "is") || sv_eq_cstr(word(x, q + 1), "separate")) {
        x->pos = skip_to(x, q, SV_LIT(";")) + 1;
        return;
    }
    d.signature = span_raw(x, start, q - 1);
    if (!body) d.doc = doc_before(x, start);
    const int idx = add(x, d);
    x->pos = q + 1;
    if (body) {
        if (is_task) {
            parse_body(x, idx, start, key, kdisplay, depth, (Params){0}, (Indices){0}, SV_LIT(""));
            return;
        }
        decl_list(x, key, kdisplay, depth + 1, NULL, false, true);
        if (sv_eq_cstr(word(x, x->pos), "end")) x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
        x->out->decls.items[(size_t)(idx)].end_line = tok(x, x->pos == 0 ? 0 : x->pos - 1).line;
        return;
    }
    if (sv_eq_cstr(word(x, x->pos), "new")) { // `is new I1 and I2 with`
        const size_t w = skip_to(x, x->pos, SV_LIT("with"));
        x->pos = w + 1;
    }
    decl_list(x, key, kdisplay, depth + 1, NULL, false, true);
    if (sv_eq_cstr(word(x, x->pos), "private")) {
        x->pos++;
        decl_list(x, key, kdisplay, depth + 1, NULL, true, true);
    }
    if (sv_eq_cstr(word(x, x->pos), "end")) x->pos = skip_to(x, x->pos, SV_LIT(";")) + 1;
    x->out->decls.items[(size_t)(idx)].end_line = tok(x, x->pos == 0 ? 0 : x->pos - 1).line;
    (void)frame;
}
void ada_extract(FileDecls *file, IndexedDocument *doc, Tokens tokens) {
    Extractor x = {.arena = &file->arena, .toks = tokens, .out = file, .want_locals = doc != NULL};
    for (size_t i = 0; i < tokens.len; i++) {
        Token t = tokens.items[i];
        if (!ada_code_token(t)) continue;
        arena_push(x.arena, &x.sig, i);
        StrView w = t.kind == TK_IDENT ? indexed_lower(x.arena, t.text) : t.text;
        arena_push(x.arena, &x.lw, w);
    }
    run(&x);
    if (doc) {
        doc->sig = x.sig;
        doc->lw = x.lw;
        doc->locals = x.locals;
        doc->frames = x.frames;
    }
}
